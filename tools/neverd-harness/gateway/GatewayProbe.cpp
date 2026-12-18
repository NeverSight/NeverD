//===- GatewayProbe.cpp - Read-only discovery ----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A live tools/list supplies the catalog and provider kinds. Where the
/// installed client can enumerate tools without a prompt, intersect with
/// what that client actually reports. No client diagnostic crosses the wire.
//===----------------------------------------------------------------------===//

#include "GatewayProbe.h"

#include "Config.h"
#include "ToolCommands.h"
#include "client/HarnessProtocol.h"
#include "models/ModelProfile.h"

#include "neverd/plugin/Config.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace neverd::harness {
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
    args = {"--pure", "mcp", "list"};
  } else {
    return finish("gateway");
  }
  const auto exe = QStandardPaths::findExecutable(program);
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
  QFile file(profile.filePath(relative));
  if (!QDir().mkpath(QFileInfo(file).absolutePath()) ||
      !file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
      file.write(Profile) != Profile.size() || !file.flush())
    return finish("client-failed");
  file.close();
  const auto inherited = QProcessEnvironment::systemEnvironment();
  QProcessEnvironment env;
  for (const auto *key :
       {"PATH", "LANG", "SystemRoot", "TEMP", "TMP", "TMPDIR"})
    if (inherited.contains(key))
      env.insert(key, inherited.value(key));
  env.insert("HOME", profile.path());
  env.insert("USERPROFILE", profile.path());
  env.insert("APPDATA", profile.filePath("AppData"));
  env.insert("LOCALAPPDATA", profile.filePath("LocalAppData"));
  env.insert("XDG_CONFIG_HOME", profile.filePath(".config"));
  env.insert("CODEX_HOME", profile.filePath(".codex"));
  env.insert("CLAUDE_CONFIG_DIR", profile.filePath(".claude"));
  env.insert("OPENCODE_DISABLE_AUTOUPDATE", "1");
  env.insert("OPENCODE_DISABLE_MODELS_FETCH", "1");
  env.insert("NO_COLOR", "1");
  Process.setProcessEnvironment(env);
  Process.setWorkingDirectory(Home->path());
  Process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
  Process.setCreateProcessArgumentsModifier(
      [](QProcess::CreateProcessArguments *a) {
        a->flags |= CREATE_NO_WINDOW;
      });
#endif
  connect(&Process, &QProcess::errorOccurred, this,
          [this](auto) { finish("client-failed"); });
  connect(&Process, &QProcess::readyReadStandardOutput, this,
          &GatewayProbe::readOutput);
  connect(&Process, &QProcess::started, this, [this] {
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
    else
      Process.closeWriteChannel();
  });
  connect(&Process, &QProcess::finished, this, [this](int code, auto status) {
    if (code || status != QProcess::NormalExit || Client == "codex" ||
        Client == "claude-code")
      return finish("client-failed");
    auto text = QString::fromUtf8(Output);
    text.remove(QRegularExpression("\\x1b\\[[0-9;]*m"));
    if (Client == "opencode") {
      // OpenCode reports health here, not an agent-side tools array.
      const QRegularExpression connected("\\bneverd\\s+connected\\b");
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
  });
  Process.start(exe, args);
}

void GatewayProbe::send(const QJsonObject &frame) {
  if (Process.write(wire::encode(frame)) < 0)
    finish("client-failed");
}

void GatewayProbe::readOutput() {
  Output += Process.readAllStandardOutput();
  if (Output.size() > wire::kMaxFrameBytes)
    return finish("client-failed");
  if (Client != "codex" && Client != "claude-code")
    return;
  while (Done) {
    const auto newline = Output.indexOf('\n');
    if (newline < 0)
      return;
    const auto frame = wire::decode(Output.left(newline + 1));
    Output.remove(0, newline + 1);
    if (!frame.isObject())
      return finish("client-failed");
    receive(frame.object());
  }
}

void GatewayProbe::claudeStatus() {
  send({{"type", "control_request"},
        {"request_id", QString::number(++Request)},
        {"request", QJsonObject{{"subtype", "mcp_status"}}}});
}

void GatewayProbe::receive(const QJsonObject &frame) {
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
    return claudeStatus();
  }
  const auto servers =
      response.value("response").toObject().value("mcpServers").toArray();
  for (const auto &value : servers) {
    const auto server = value.toObject();
    if (server.value("name") != kGatewayServerName)
      continue;
    if (server.value("status") == "pending") {
      QTimer::singleShot(kClaudeStatusPollMs, this,
                         &GatewayProbe::claudeStatus);
      return;
    }
    if (server.value("status") != "connected" ||
        !server.value("tools").isArray())
      return finish("client-failed");
    QSet<QString> names;
    for (const auto &tool : server.value("tools").toArray())
      names.insert(tool.toObject().value("name").toString());
    return listed(names);
  }
  finish("client-failed");
}

void GatewayProbe::listed(const QSet<QString> &names) {
  QJsonArray visible;
  for (const auto &value : std::as_const(Tools))
    if (names.contains(value.toObject().value("name").toString()))
      visible.append(value);
  if (visible.size() != names.size())
    return finish("changed");
  Tools = visible;
  finish("client");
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
  std::exchange(Done, nullptr)(
      {{"scope", scope}, {"tools", scope == "changed" ? QJsonArray{} : Tools}});
}
} // namespace neverd::harness
