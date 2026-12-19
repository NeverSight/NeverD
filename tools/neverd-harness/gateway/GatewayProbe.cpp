//===- GatewayProbe.cpp - Read-only discovery ----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A live tools/list supplies the catalog and provider kinds. Where the
/// installed client can enumerate tools without a model, intersect with
/// what that client actually reports. No client diagnostic crosses the wire.
//===----------------------------------------------------------------------===//

#include "GatewayProbe.h"

#include "ClientListing.h"
#include "Config.h"
#include "ToolCommands.h"
#include "client/HarnessProtocol.h"
#include "models/ModelProfile.h"

#include "neverd/plugin/Config.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace neverd::harness {
namespace {
// Follow the selected executable into its own npm installation. Never search
// the open project, ask a package runner to download code, or require a global
// module search path. npm also uses sibling node_modules for Windows shims.
QString packageRoot(const QString &exe, const QString &name) {
  const auto root = QDir::cleanPath(QFileInfo(exe).canonicalPath() + "/..");
  if (root.endsWith("/" + name))
    return root;
  return QFileInfo(exe).absolutePath() + "/node_modules/" + name;
}

QString geminiCore(const QString &exe) {
  const auto root = packageRoot(exe, "@google/gemini-cli");
  for (const auto &dir : {root + "/node_modules/@google", root + "/.."}) {
    const QFileInfo module(dir + "/gemini-cli-core/dist/index.js");
    if (module.isFile())
      return module.canonicalFilePath();
  }
  return {};
}

QString codeExecutable() {
  auto exe = QStandardPaths::findExecutable("code");
#ifdef Q_OS_MACOS
  // Use the app directly, not the CLI shim that delegates to Launch Services.
  // Cancellation must only close the test instance, never the user's window.
  if (exe.isEmpty())
    exe = "/Applications/Visual Studio Code.app/Contents/MacOS/Code";
  const auto bin = QFileInfo(exe).canonicalPath();
  if (bin.endsWith("/Contents/Resources/app/bin"))
    exe = QDir(bin).absoluteFilePath("../../../MacOS/Code");
#elif defined(Q_OS_WIN)
  if (exe.endsWith(".cmd", Qt::CaseInsensitive))
    exe = QFileInfo(exe).dir().absoluteFilePath("../Code.exe");
#endif
  return QFileInfo(exe).isExecutable() ? QDir::cleanPath(exe) : QString{};
}

bool prepareEditor(const QTemporaryDir &home, QStringList &args) {
  const auto probe = home.filePath("probe");
  const auto script = probe + "/vscode.js";
  QFile settings(home.filePath("user-data/User/settings.json"));
  const QByteArray options = R"({
    "workbench.startupEditor":"none", "update.mode":"none",
    "telemetry.telemetryLevel":"off", "extensions.autoCheckUpdates":false,
    "extensions.autoUpdate":false, "chat.mcp.discovery.enabled":{},
    "chat.mcp.autostart":"never"
  })";
  if (!QDir().mkpath(probe) || !QDir().mkpath(home.filePath("extensions")) ||
      !QFile::copy(":/harness/gateway/vscode-package.json",
                   probe + "/package.json") ||
      !QFile::copy(":/harness/gateway/vscode.js", script) ||
      !settings.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
      settings.write(options) != options.size() || !settings.flush())
    return false;
  args = {"--user-data-dir", home.filePath("user-data"), "--extensions-dir",
          home.filePath("extensions"), "--new-window", "--skip-welcome",
          "--skip-release-notes", "--disable-extensions",
          "--use-inmemory-secretstorage",
          // Keep the workbench's deferred MCP discovery running when the
          // user switches back to the Tool Center during startup.
          "--disable-renderer-backgrounding",
          "--disable-background-timer-throttling", "--disable-updates",
          "--disable-telemetry", "--extensionDevelopmentPath=" + probe,
          "--extensionTestsPath=" + script};
  return true;
}

// The OpenCode tool endpoint only lists built-ins. This file provider is
// the sole enabled model (including title generation). It echoes just the
// MCP names OpenCode supplies to it, with no HTTP listener or inference.
QString openCodeConfig(const QString &path) {
  const QJsonObject provider{
      {"name", "Tool Center"},
      {"npm", QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded)},
      {"options", QJsonObject{{"apiKey", "local-only"}}},
      {"models", QJsonObject{{"probe", QJsonObject{{"name", "probe"}}}}}};
  const QJsonObject config{{"enabled_providers", QJsonArray{"toolcenter"}},
                           {"provider", QJsonObject{{"toolcenter", provider}}},
                           {"model", "toolcenter/probe"},
                           {"small_model", "toolcenter/probe"},
                           {"snapshot", false},
                           {"share", "disabled"},
                           {"autoupdate", false}};
  return QString::fromUtf8(
      QJsonDocument(config).toJson(QJsonDocument::Compact));
}
} // namespace

GatewayProbe::GatewayProbe(QObject *parent) : QObject(parent) {
  Deadline.setSingleShot(true);
  connect(&Deadline, &QTimer::timeout, this, [this] { finish("timeout"); });
}

GatewayProbe::~GatewayProbe() {
  Process.disconnect(this);
  if (Process.state() != QProcess::NotRunning) {
    Process.kill();
    Process.waitForFinished(model_limits::kProcessExitWaitMs);
  }
}

void GatewayProbe::start(const QString &client, const QString &command,
                         const QStringList &arguments,
                         const QByteArray &profile,
                         std::function<void(QJsonObject)> done) {
  Client = client;
  Profile = profile;
  Directory = arguments.last();
  Done = std::move(done);
  Deadline.start(plugin::limits::kDefaultActionTimeoutMs);
  Gateway.start(
      command, arguments, plugin::limits::kDefaultActionTimeoutMs / 1000,
      [this](QJsonObject result) {
        if (!result.value("ready").toBool())
          return finish("failed");
        for (const auto &item : Gateway.tools()) {
          const auto tool = item.toObject();
          Tools.append(QJsonObject{
              {"name", tool.value("name")},
              {"type",
               tool.value("_meta").toObject().value("neversight.dev/source")}});
        }
        // Do not hold a provider open while a CLI starts its own session.
        Gateway.close([this] { checkClient(); });
      });
}

void GatewayProbe::checkClient() {
  if (!Done)
    return;
  QString program, relative;
  QStringList args;
  if (Client == "codex") {
    program = "codex";
    relative = ".codex/config.toml";
    args = {"app-server"};
  } else if (Client == "claude-code") {
    program = "claude";
    relative = "probe.json";
    args = {"-p",
            "--no-session-persistence",
            "--disable-slash-commands",
            "--strict-mcp-config",
            "--mcp-config",
            "profile/" + relative,
            "--tools",
            "",
            "--permission-mode",
            "dontAsk",
            "--setting-sources",
            "",
            "--input-format",
            "stream-json",
            "--output-format",
            "stream-json",
            "--verbose"};
  } else if (Client == "grok" || Client == "cursor") {
    program = Client == "grok" ? "grok" : "cursor-agent";
    relative = Client == "grok" ? ".grok/config.toml" : ".cursor/mcp.json";
    args = {"mcp", "list-tools", kGatewayServerName};
  } else if (Client == "opencode") {
    program = "opencode";
    relative = ".config/opencode/opencode.json";
    args = {"--pure",   "run",  "--model", "toolcenter/probe",
            "--format", "json", "--",      "tool discovery"};
  } else if (Client == "omp") {
    program = "omp";
    relative = ".omp/agent/mcp.json";
  } else if (Client == "gemini") {
    program = "gemini";
    relative = ".gemini/settings.json";
  } else if (Client == "qwen") {
    program = "qwen";
    relative = ".qwen/settings.json";
    // /about is local. Its system/init event carries the resolved inventory.
    args = {"--auth-type",     "openai",      "--model", "local",
            "--output-format", "stream-json", "-p",      "/about"};
  } else if (Client == "copilot") {
    program = "copilot";
    relative = ".copilot/mcp-config.json";
    args = {"--headless", "--stdio", "--no-auto-update", "--no-auto-login",
            "--disable-builtin-mcps"};
  } else {
    const auto group = Client == "vscode" ? "servers" : "mcpServers";
    const auto server = QJsonDocument::fromJson(Profile)
                            .object()
                            .value(group)
                            .toObject()
                            .value(kGatewayServerName)
                            .toObject();
    Registration = server.value("env")
                       .toObject()
                       .value(kGatewayRegistrationVar)
                       .toString()
                       .toUtf8();
    if (Client != "vscode" || Tools.isEmpty())
      return finish("gateway");
    Check = Mode::Editor;
    relative = "user-data/User/mcp.json";
    // The temporary editor must not impersonate a user's open registration.
    auto isolated = server;
    isolated.remove("env");
    Profile =
        QJsonDocument(
            QJsonObject{{group, QJsonObject{{kGatewayServerName, isolated}}}})
            .toJson(QJsonDocument::Compact);
  }
  auto exe = Check == Mode::Editor ? codeExecutable()
                                   : QStandardPaths::findExecutable(program);
  if (exe.isEmpty())
    return finish("not-installed");

  // Client discovery must not start unrelated servers, load project hooks
  // or write to the real client profile. Use only the verified registration.
  Home = std::make_unique<QTemporaryDir>();
  if (!Home->isValid())
    return finish("client-failed");
  // Keep the working directory outside the user profile. Otherwise a
  // user-level .cursor/mcp.json can also be read as project-local.
  const QDir profile(Home->filePath("profile"));
  QFile file(Check == Mode::Editor ? Home->filePath(relative)
                                   : profile.filePath(relative));
  if (!QDir().mkpath(QFileInfo(file).absolutePath()) ||
      !file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
      file.write(Profile) != Profile.size() || !file.flush())
    return finish("client-failed");
  file.close();
  const auto inherited = QProcessEnvironment::systemEnvironment();
  QProcessEnvironment env;
  for (const auto *key : {"PATH", "LANG", "SystemRoot"})
    if (inherited.contains(key))
      env.insert(key, inherited.value(key));
  env.insert("HOME", profile.path());
  env.insert("USERPROFILE", profile.path());
  env.insert("APPDATA", profile.filePath("AppData"));
  env.insert("LOCALAPPDATA", profile.filePath("LocalAppData"));
  env.insert("XDG_CONFIG_HOME", profile.filePath(".config"));
  env.insert("CODEX_HOME", profile.filePath(".codex"));
  env.insert("CLAUDE_CONFIG_DIR", profile.filePath(".claude"));
  env.insert("NO_COLOR", "1");
  // Isolate CLI caches, diagnostics and locks as well as their configuration.
  for (const auto *key : {"TMPDIR", "TEMP", "TMP"})
    env.insert(key, Home->path());
  const auto script = Home->filePath(Client + ".mjs");
  if (Check == Mode::Editor) {
    if (!QDir().mkpath(profile.path()) || !prepareEditor(*Home, args))
      return finish("client-failed");
    // Portable installations can prefer their adjacent data directory to
    // --user-data-dir. Point both modes at the same disposable profile.
    env.insert("VSCODE_PORTABLE", Home->path());
#ifdef Q_OS_LINUX
    for (const auto *key :
         {"DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "XAUTHORITY"})
      if (inherited.contains(key))
        env.insert(key, inherited.value(key));
#endif
    Process.setStandardOutputFile(QProcess::nullDevice());
  } else if (Client == "opencode") {
    env.insert("OPENCODE_DISABLE_AUTOUPDATE", "1");
    env.insert("OPENCODE_DISABLE_MODELS_FETCH", "1");
    env.insert("OPENCODE_CONFIG_CONTENT", openCodeConfig(script));
    env.insert("OPENCODE_DISABLE_PROJECT_CONFIG", "1");
  } else if (Client == "omp") {
    const auto dir = packageRoot(exe, "@oh-my-pi/pi-coding-agent") + "/src/mcp";
    exe = QStandardPaths::findExecutable("bun");
    if (exe.isEmpty() || !QFileInfo(dir + "/config.ts").isFile() ||
        !QFileInfo(dir + "/client.ts").isFile())
      return finish("omp-missing");
    env.insert("PI_CODING_AGENT_DIR", QFileInfo(file).absolutePath());
    Check = Mode::Module;
    args = {"--no-install", script, dir, file.fileName()};
  } else if (Client == "gemini") {
    const auto module = geminiCore(exe);
    const auto node = QStandardPaths::findExecutable("node");
    if (!module.isEmpty() && !node.isEmpty()) {
      Check = Mode::Module;
      exe = node;
      args = {script, module, file.fileName()};
    } else {
      // The bundled CLI prints connection status to stderr, not tool names.
      Check = Mode::Health;
      env.insert("GEMINI_CLI_TRUST_WORKSPACE", "true");
      Process.setProcessChannelMode(QProcess::MergedChannels);
      args = {"mcp", "list"};
    }
  } else if (Client == "copilot" || Client == "qwen") {
    // These CLIs require a provider even for local commands. Never inherit
    // credentials or target a real endpoint. There is no session.send.
    const auto offline = "http://127.0.0.1:0/v1";
    if (Client == "copilot") {
      env.insert("COPILOT_HOME", QFileInfo(file).absolutePath());
      env.insert("COPILOT_OFFLINE", "true");
      env.insert("COPILOT_MODEL", "local");
      env.insert("COPILOT_PROVIDER_BASE_URL", offline);
    } else {
      env.insert("OPENAI_API_KEY", "local-only");
      args << "--openai-base-url" << offline;
    }
  }
  if ((Check == Mode::Module || Client == "opencode") &&
      !QFile::copy(":/harness/gateway/" + Client + ".mjs", script))
    return finish("client-failed");
  Process.setProcessEnvironment(env);
  Process.setWorkingDirectory(Home->path());
  if (Process.processChannelMode() != QProcess::MergedChannels)
    Process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
  Process.setCreateProcessArgumentsModifier(
      [](QProcess::CreateProcessArguments *a) {
        a->flags |= CREATE_NO_WINDOW;
      });
#endif
  connect(&Process, &QProcess::errorOccurred, this, [this](auto) {
    if (Check == Mode::Editor)
      readEditorResult();
    finish("client-failed");
  });
  connect(&Process, &QProcess::readyReadStandardOutput, this,
          &GatewayProbe::readOutput);
  connect(&Process, &QProcess::started, this, [this] {
    if (Check == Mode::Editor) {
      Process.closeWriteChannel();
      return readEditorResult();
    }
    if (Client == "codex")
      send({{"id", 1},
            {"method", "initialize"},
            {"params",
             QJsonObject{{"clientInfo", QJsonObject{{"name", "neverd-harness"},
                                                    {"version", "1"}}}}}});
    else if (Client == "claude-code")
      send({{"type", "control_request"},
            {"request_id", "1"},
            {"request", QJsonObject{{"subtype", "initialize"}}}});
    else if (Client == "copilot")
      send({{"id", 1},
            {"method", "session.create"},
            {"params", QJsonObject{{"workingDirectory", Home->path()},
                                   {"requestPermission", true},
                                   {"enableConfigDiscovery", false},
                                   {"enableFileHooks", false}}}});
    else
      Process.closeWriteChannel();
  });
  connect(&Process, &QProcess::finished, this, [this](int code, auto status) {
    completed(code == 0 && status == QProcess::NormalExit);
  });
  Process.start(exe, args);
}

// Some editor builds keep the main process alive even after the extension
// host exits. Only the atomic report from this test host is evidence.
void GatewayProbe::readEditorResult() {
  if (!Done)
    return;
  QFile report(Home->filePath("probe/result.json"));
  if (!report.exists() && Process.state() != QProcess::NotRunning)
    return QTimer::singleShot(kClientStatusPollMs, this,
                              &GatewayProbe::readEditorResult);
  if (!report.open(QIODevice::ReadOnly) || report.size() > wire::kMaxFrameBytes)
    return finish("client-failed");
  const auto result = QJsonDocument::fromJson(report.readAll());
  if (!result.isArray() || result.array().isEmpty())
    return finish("client-failed");
  parseNames(result.array());
}

void GatewayProbe::completed(bool success) {
  if (Check == Mode::Editor)
    return readEditorResult();
  if (Check == Mode::Module) {
    // Libraries may log progress first. Only the adapter's final JSON
    // record, after a successful disconnect, is evidence.
    if (!success)
      return finish("client-failed");
    const auto output = Output.trimmed();
    const auto record =
        QJsonDocument::fromJson(output.mid(output.lastIndexOf('\n') + 1));
    return parseNames(record.object().value(kGatewayServerName));
  }
  if (Client == "opencode" && Check != Mode::Health) {
    if (success) {
      for (const auto &line : Output.split('\n')) {
        const auto event = QJsonDocument::fromJson(line).object();
        if (event.value("type") != "text")
          continue;
        const auto text =
            event.value("part").toObject().value("text").toString();
        const auto names = QJsonDocument::fromJson(text.toUtf8());
        if (names.isArray() && !names.array().isEmpty())
          return parseNames(names.array(), "neverd_");
      }
    }
    // Older versions and sessions still starting MCP may provide no
    // declarations. Keep the existing health check, never invent names.
    Check = Mode::Health;
    Output.clear();
    Process.start(Process.program(), {"--pure", "mcp", "list"});
    return;
  }
  if (!success || Client == "codex" || Client == "claude-code" ||
      Client == "copilot")
    return finish("client-failed");
  if (Client == "qwen") {
    for (const auto &line : Output.split('\n')) {
      const auto event = QJsonDocument::fromJson(line).object();
      if (event.value("type") != "system" || event.value("subtype") != "init")
        continue;
      const auto servers = event.value("mcp_servers").toArray();
      for (const auto &entry : servers) {
        const auto server = entry.toObject();
        if (server.value("name") == kGatewayServerName &&
            server.value("status") == "connected")
          return parseNames(event.value("tools"), "mcp__neverd__");
      }
    }
    return finish("client-failed");
  }

  auto text = QString::fromUtf8(Output);
  text.remove(QRegularExpression("\\x1b\\[[0-9;]*m"));
  if (Check == Mode::Health) {
    const QRegularExpression connected(
        Client == "opencode"
            ? "\\bneverd\\s+connected\\b"
            : "\\bneverd: [^\\r\\n]*\\(stdio\\) - Connected\\b");
    return finish(text.contains(connected) ? "health" : "client-failed");
  }
  const auto lines = text.trimmed().split('\n');
  const auto heading = QRegularExpression("^Tools for neverd \\((\\d+)\\):$")
                           .match(lines.first().trimmed());
  QSet<QString> names;
  for (const auto &line : lines)
    if (line.startsWith("- "))
      names.insert(line.mid(2).section(' ', 0, 0).trimmed());
  if (!heading.hasMatch() || names.size() != heading.captured(1).toInt())
    return finish("client-failed");
  listed(names);
}

void GatewayProbe::parseNames(const QJsonValue &tools, const QString &prefix) {
  if (!tools.isArray())
    return finish("client-failed");
  QSet<QString> names;
  for (const auto &tool : tools.toArray()) {
    auto name = tool.toString();
    if (name.isEmpty())
      return finish("client-failed");
    if (!name.startsWith(prefix))
      continue;
    name.remove(0, prefix.size());
    if (name.isEmpty() || names.contains(name))
      return finish("client-failed");
    names.insert(name);
  }
  listed(names);
}

void GatewayProbe::send(const QJsonObject &frame) {
  QByteArray message;
  if (Client == "copilot") {
    auto rpc = frame;
    rpc.insert("jsonrpc", "2.0");
    const auto data = QJsonDocument(rpc).toJson(QJsonDocument::Compact);
    message = "Content-Length: " + QByteArray::number(data.size()) +
              "\r\n\r\n" + data;
  } else {
    message = wire::encode(frame);
  }
  if (message.isEmpty() || Process.write(message) < 0)
    finish("client-failed");
}

void GatewayProbe::readOutput() {
  Output += Process.readAllStandardOutput();
  if (Output.size() > wire::kMaxFrameBytes)
    return finish("client-failed");
  if (Client != "codex" && Client != "claude-code" && Client != "copilot")
    return;
  while (Done) {
    QJsonDocument frame;
    if (Client == "copilot") {
      // Copilot's SDK uses VS Code JSON-RPC framing rather than JSONL.
      const auto end = Output.indexOf("\r\n\r\n");
      if (end < 0)
        return;
      const auto header = Output.first(end).split('\n').first();
      const QByteArray prefix = "Content-Length:";
      bool ok = false;
      const auto size = header.mid(prefix.size()).trimmed().toInt(&ok);
      if (!header.startsWith(prefix) || !ok || size <= 0 ||
          size > wire::kMaxFrameBytes)
        return finish("client-failed");
      if (Output.size() - end - 4 < size)
        return;
      frame = QJsonDocument::fromJson(Output.mid(end + 4, size));
      Output.remove(0, end + 4 + size);
    } else {
      const auto newline = Output.indexOf('\n');
      if (newline < 0)
        return;
      frame = wire::decode(Output.left(newline + 1));
      Output.remove(0, newline + 1);
    }
    if (!frame.isObject())
      return finish("client-failed");
    receive(frame.object());
  }
}

void GatewayProbe::requestStatus() {
  if (Client == "copilot")
    return send({{"id", 2},
                 {"method", "session.mcp.list"},
                 {"params", QJsonObject{{"sessionId", Session}}}});
  send({{"type", "control_request"},
        {"request_id", QString::number(++Request)},
        {"request", QJsonObject{{"subtype", "mcp_status"}}}});
}

void GatewayProbe::receiveCopilot(const QJsonObject &frame) {
  if (!frame.contains("id"))
    return;
  if (frame.value("jsonrpc") != "2.0" || !frame.value("result").isObject())
    return finish("client-failed");
  const auto result = frame.value("result").toObject();
  const auto id = frame.value("id").toInt();
  if (id == 1) {
    Session = result.value("sessionId").toString();
    if (Session.isEmpty())
      return finish("client-failed");
    return requestStatus();
  }
  if (id == 2 && !Session.isEmpty())
    return statusReceived(result.value("servers").toArray());
  if (id == 3 && !Session.isEmpty() && result.value("tools").isArray()) {
    // Let the CLI release the server before dropping its temporary profile.
    PendingTools = result.value("tools");
    return send({{"id", 4},
                 {"method", "session.destroy"},
                 {"params", QJsonObject{{"sessionId", Session}}}});
  }
  if (id == 4 && result.value("success").toBool())
    return parseToolObjects(PendingTools);
  finish("client-failed");
}

void GatewayProbe::receive(const QJsonObject &frame) {
  if (Client == "copilot")
    return receiveCopilot(frame);
  if (Client == "codex") {
    if (!frame.contains("id"))
      return;
    if (frame.contains("error"))
      return finish("client-failed");
    const auto id = frame.value("id").toInt();
    if (id == 1) {
      send({{"method", "initialized"}});
      return send({{"id", 2},
                   {"method", "mcpServerStatus/list"},
                   {"params", QJsonObject{}}});
    }
    if (id != 2)
      return;
    const auto data = frame.value("result").toObject().value("data").toArray();
    for (const auto &value : data) {
      const auto server = value.toObject();
      if (server.value("name") != kGatewayServerName)
        continue;
      if (!server.value("tools").isObject())
        return finish("client-failed");
      const auto keys = server.value("tools").toObject().keys();
      return listed(QSet<QString>(keys.begin(), keys.end()));
    }
    return finish("client-failed");
  }

  if (frame.value("type") != "control_response")
    return;
  const auto response = frame.value("response").toObject();
  if (response.value("subtype") != "success")
    return finish("client-failed");
  if (response.value("request_id") == "1") {
    Request = 1;
    return requestStatus();
  }
  statusReceived(
      response.value("response").toObject().value("mcpServers").toArray());
}

void GatewayProbe::statusReceived(const QJsonArray &servers) {
  for (const auto &value : servers) {
    const auto server = value.toObject();
    if (server.value("name") != kGatewayServerName)
      continue;
    if (server.value("status") == "pending")
      return QTimer::singleShot(kClientStatusPollMs, this,
                                &GatewayProbe::requestStatus);
    if (server.value("status") != "connected")
      break;
    if (Client == "copilot")
      return send(
          {{"id", 3},
           {"method", "session.mcp.listTools"},
           {"params", QJsonObject{{"sessionId", Session},
                                  {"serverName", kGatewayServerName}}}});
    return parseToolObjects(server.value("tools"));
  }
  finish("client-failed");
}

void GatewayProbe::parseToolObjects(const QJsonValue &tools) {
  if (!tools.isArray())
    return finish("client-failed");
  QJsonArray names;
  for (const auto &tool : tools.toArray())
    names.append(tool.toObject().value("name"));
  parseNames(names);
}

void GatewayProbe::listed(const QSet<QString> &names) {
  QJsonArray visible;
  for (const auto &value : std::as_const(Tools))
    if (names.contains(value.toObject().value("name").toString()))
      visible.append(value);
  if (visible.size() != names.size())
    return finish("changed");
  Tools = visible;
  finish(Check == Mode::Module ? "module" : "client");
}

void GatewayProbe::finish(const QString &scope) {
  if (!Done)
    return;
  Deadline.stop();
  Process.disconnect(this);
  if (Process.state() == QProcess::NotRunning) {
    deleteLater();
  } else {
    // Give streaming clients time to close their own MCP child via EOF.
    connect(&Process, &QProcess::finished, this, &QObject::deleteLater);
    QTimer::singleShot(model_limits::kProcessExitWaitMs, this,
                       &QObject::deleteLater);
    Process.closeWriteChannel();
  }
  const bool observed = (scope == "gateway" || scope == "not-installed" ||
                         scope == "client-failed" || scope == "timeout") &&
                        hasListing(Directory, Registration, Gateway.tools());
  std::exchange(Done, nullptr)(
      {{"scope", observed ? "observed" : scope},
       {"tools", scope == "changed" ? QJsonArray{} : Tools}});
}
} // namespace neverd::harness
