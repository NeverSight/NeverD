//===- ClientRegistration.cpp - Gateway registration lifecycle ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The desktop registers a single user-scoped server. Unlike neverd-mcp
/// --setup, it must never replace an existing endpoint or project settings.
//===----------------------------------------------------------------------===//

#include "ClientListing.h"
#include "Config.h"
#include "ToolCommands.h"
#include "common/transport/Json.h"
#include "neverd-mcp/ClientSetup.h"
#include "platform/AppPaths.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <toml++/toml.hpp>
#include <vector>

namespace neverd::harness {
namespace {
using binmcp::SetupClient;

// User registrations are separate from neverd-mcp --setup (which can
// target a project). Reuse its paths and entries wherever they coincide.
enum class Syntax { Toml, Stdio, Command, OpenCode, VSCode, Copilot };
struct Client {
  const char *Id;
  const char *Title;
  Syntax Format;
  const char *Relative = nullptr;
};
constexpr Client Clients[] = {
    {"codex", "Codex CLI", Syntax::Toml},
    {"claude-code", "Claude Code", Syntax::Stdio},
    {"opencode", "OpenCode", Syntax::OpenCode},
    {"grok", "Grok Build", Syntax::Toml, ".grok/config.toml"},
    {"omp", "OMP (Oh My Pi)", Syntax::Command, ".omp/agent/mcp.json"},
    {"cursor", "Cursor", Syntax::Command},
    {"gemini", "Gemini CLI", Syntax::Command, ".gemini/settings.json"},
    {"copilot", "GitHub Copilot CLI", Syntax::Copilot,
     ".copilot/mcp-config.json"},
    {"qwen", "Qwen Code", Syntax::Command, ".qwen/settings.json"},
    {"kiro", "Kiro", Syntax::Command, ".kiro/settings/mcp.json"},
    {"vscode", "VS Code", Syntax::VSCode},
    {"windsurf", "Windsurf", Syntax::Command},
    {"claude-desktop", "Claude Desktop", Syntax::Command},
};

QString userConfig(const Client &client) {
  const auto env = binmcp::SetupEnvironment::current();
  const auto home = QFileInfo(env.Home).filePath();
  const QString id = client.Id;
  if (id == "claude-code") {
    const auto folder = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    return QDir(folder.isEmpty() ? home : folder).filePath(".claude.json");
  }
  if (id == "opencode") {
    const auto custom = qEnvironmentVariable("OPENCODE_CONFIG");
    if (!custom.isEmpty())
      return custom;
    auto folder = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (folder.isEmpty())
      folder = QDir(home).filePath(".config");
    const QFileInfo json(QDir(folder).filePath("opencode/opencode.json"));
    const QFileInfo jsonc(json.filePath() + "c");
    // Neither a second default file nor a dangling link is permission
    // to shadow a user's server in the other file.
    if (!jsonc.exists() && !jsonc.isSymLink())
      return json.filePath();
    if (json.exists() || json.isSymLink())
      return {};
    return jsonc.filePath();
  }
  if (id == "omp" && !qEnvironmentVariableIsEmpty("PI_CODING_AGENT_DIR"))
    return QDir(qEnvironmentVariable("PI_CODING_AGENT_DIR"))
        .filePath("mcp.json");
  if (id == "copilot" && !qEnvironmentVariableIsEmpty("COPILOT_HOME"))
    return QDir(qEnvironmentVariable("COPILOT_HOME"))
        .filePath("mcp-config.json");
  if (client.Relative)
    return QDir(home).filePath(client.Relative);
  const auto target = binmcp::setupClientNamed(client.Id);
  return QFileInfo(binmcp::setupConfigPath(target.value(), env)).filePath();
}

QByteArray registrationLabel(const QString &client, const QString &path,
                             const QString &command,
                             const QStringList &arguments) {
  const auto identity = QStringList{client, path, command} + arguments;
  return "v1-" + QCryptographicHash::hash(identity.join(QChar::Null).toUtf8(),
                                          QCryptographicHash::Sha256)
                     .toHex();
}

// A user may already have registered exactly this endpoint. Only new Tool
// Center entries get the private management label (a standard stdio env
// field). Bind it to the client file and the complete gateway command.
// This is provenance for cooperative editing, not an authentication token.
struct Registration {
  QString Action;
  std::string Command;
  std::vector<std::string> Arguments;
  std::string Label;
  std::optional<std::string> Update;
  // A probe profile contains just the verified server, never adjacent client
  // settings, hooks, credentials or additional environment variables.
  QByteArray Standalone;

  QString tomlEntry(const std::string &original);
  QString json(const std::string &original, const Client &client);
};

QString Registration::tomlEntry(const std::string &original) {
  const auto root = toml::parse(original);
  const auto servers = root["mcp_servers"];
  if (servers && !servers.is_table())
    return "invalid";
  const auto existing = servers[kGatewayServerName];
  const auto newline =
      original.find("\r\n") != std::string::npos ? "\r\n" : "\n";
  const auto block = [&](const std::string &label) {
    auto entry = binmcp::setupEntryText(SetupClient::Codex, kGatewayServerName,
                                        Command, Arguments);
    entry += std::string("env = { ") + kGatewayRegistrationVar + " = \"" +
             label + "\" }\n";
    return QByteArray::fromStdString(entry)
        .replace("\n", newline)
        .toStdString();
  };
  if (!existing) {
    if (servers && servers.as_table()->is_inline())
      return "invalid";
    if (Action == "connect") {
      const bool separator = !original.empty() && original.back() != '\n';
      Update = original + (separator ? newline : "") +
               block(separator ? Label + "-nl" : Label);
    }
    return "missing";
  }

  const auto *args = existing["args"].as_array();
  if (existing["url"] || existing["command"] != Command || !args ||
      *args != Arguments)
    return "conflict";
  if (existing["enabled"] == false)
    return "disabled";
  const auto label =
      existing["env"][kGatewayRegistrationVar].value_or(std::string{});
  if (label != Label && label != Label + "-nl") {
    if (existing.as_table()->size() == 2)
      Standalone = QByteArray::fromStdString(binmcp::setupEntryText(
          SetupClient::Codex, kGatewayServerName, Command, Arguments));
    return "unmanaged";
  }

  // Delete only the exact block at the parsed table's source position.
  // table::size also catches nested tool policies declared elsewhere.
  const auto *table = existing.as_table();
  if (table->size() != 3 || table->is_inline())
    return "modified";
  std::size_t begin = 0;
  for (auto line = table->source().begin.line; line > 1; --line)
    begin = original.find('\n', begin) + 1;
  const auto text = block(label);
  if (original.compare(begin, text.size(), text) != 0)
    return "modified";
  Standalone = QByteArray::fromStdString(text);
  if (Action == "disconnect") {
    const auto end = begin + text.size();
    // Restore a missing final newline only when nothing follows our entry.
    if (label != Label && end == original.size() && begin)
      begin -= begin >= 2 && original[begin - 2] == '\r' ? 2 : 1;
    Update = original.substr(0, begin) + original.substr(end);
  }
  return "connected";
}

using transport::Json;

// Edit a member in place rather than reserializing unrelated user settings.
// The shared reader has already checked syntax, depth and key uniqueness.
// The JSON parser locates the named objects even after the client reformats
// them or inserts other servers. Never match a project's nested mcpServers.
struct ObjectSpan {
  std::size_t Begin = 0, End = 0;
};

ObjectSpan jsonObject(const std::string &text, const std::string &groupKey,
                      bool server) {
  std::istringstream stream(text);
  ObjectSpan span;
  bool inServers = false, inEntry = false;
  using Event = Json::parse_event_t;
  const auto locate = [&](int depth, Event event, Json &value) {
    if (event == Event::key) {
      if (depth == 1)
        inServers = value == groupKey;
      if (depth == 2)
        inEntry = value == kGatewayServerName;
    }
    if (inServers && depth == (server ? 2 : 1) && (!server || inEntry)) {
      if (event == Event::object_start)
        span.Begin = static_cast<std::size_t>(stream.tellg()) - 1;
      if (event == Event::object_end)
        span.End = static_cast<std::size_t>(stream.tellg());
    }
    return true;
  };
  const auto parsed = Json::parse(stream, locate);
  return span;
}

QString Registration::json(const std::string &text, const Client &client) {
  auto root = transport::parseJson(text, kMaxStateBytes);
  if (!root.is_object())
    return "invalid";
  const auto format = client.Format;
  const bool openCode = format == Syntax::OpenCode;
  const std::string groupKey = openCode                   ? "mcp"
                               : format == Syntax::VSCode ? "servers"
                                                          : "mcpServers";
  const char *envKey = openCode ? "environment" : "env";
  if (QString(client.Id) == "omp" && root.contains("disabledServers")) {
    const auto &disabled = root.at("disabledServers");
    if (!disabled.is_array())
      return "invalid";
    if (std::find(disabled.begin(), disabled.end(), kGatewayServerName) !=
        disabled.end())
      return "disabled";
  }
  const bool newGroup = !root.contains(groupKey);
  if (!newGroup && !root[groupKey].is_object())
    return "invalid";
  if (newGroup)
    root[groupKey] = Json::object();
  auto &servers = root[groupKey];
  const auto it = servers.find(kGatewayServerName);
  const bool adding = it == servers.end();
  if (adding && Action != "connect")
    return "missing";

  const auto setup = format == Syntax::VSCode  ? SetupClient::VSCode
                     : format == Syntax::Stdio ? SetupClient::ClaudeCode
                                               : SetupClient::Cursor;
  Json config;
  if (openCode) {
    auto argv = Arguments;
    argv.insert(argv.begin(), Command);
    config = {{groupKey,
               {{kGatewayServerName, {{"type", "local"}, {"command", argv}}}}}};
  } else {
    config = Json::parse(
        binmcp::setupEntryText(setup, kGatewayServerName, Command, Arguments));
  }
  auto &entry = config.at(groupKey).at(kGatewayServerName);
  if (format == Syntax::Copilot) {
    entry["type"] = "local";
    entry["tools"] = Json::array({"*"});
  }
  if (adding) {
    entry[envKey] = {
        {kGatewayRegistrationVar, newGroup ? Label + "-group" : Label}};
    const auto begin =
        newGroup ? text.find('{') : jsonObject(text, groupKey, false).Begin;
    const bool comma = newGroup ? root.size() > 1 : !servers.empty();
    const auto member = (newGroup ? config : config.at(groupKey)).dump();
    servers[kGatewayServerName] = entry;
    Update = text;
    Update->insert(begin + 1,
                   member.substr(1, member.size() - 2) + (comma ? "," : ""));
  } else {
    const auto &saved = *it;
    if (!saved.is_object())
      return "conflict";
    if (saved.value("disabled", false) || !saved.value("enabled", true))
      return "disabled";
    if (saved.contains("url") || !saved.contains("command") ||
        saved.at("command") != entry.at("command") ||
        saved.value("type", "stdio") != entry.value("type", "stdio") ||
        (!openCode &&
         (!saved.contains("args") || saved.at("args") != Arguments)))
      return "conflict";
    if (!saved.contains(envKey) || !saved.at(envKey).is_object()) {
      if (!saved.contains("type") && format == Syntax::Stdio)
        entry.erase("type");
      if (saved == entry)
        Standalone = QByteArray::fromStdString(config.dump());
      return "unmanaged";
    }
    const auto label = saved.at(envKey).value(kGatewayRegistrationVar, "");
    if (label != Label && label != Label + "-group")
      return "unmanaged";
    entry[envKey] = {{kGatewayRegistrationVar, label}};
    if (saved != entry)
      return "modified";
    Standalone = QByteArray::fromStdString(config.dump());
    if (Action != "disconnect")
      return "connected";
    const bool group = label != Label && servers.size() == 1;
    const auto object = jsonObject(text, groupKey, !group);
    const auto quote = text.rfind('"', object.Begin);
    auto begin = text.rfind('"', quote - 1);
    auto end = object.End;
    const auto after = text.find_first_not_of(" \t\r\n", end);
    const auto before = text.find_last_not_of(" \t\r\n", begin - 1);
    if (text.at(after) == ',')
      end = after + 1;
    else if (text.at(before) == ',')
      begin = before;
    if (group)
      root.erase(groupKey);
    else
      servers.erase(it);
    Update = text;
    Update->erase(begin, end - begin);
  }
  // Never commit a splice unless it represents exactly the requested edit.
  if (transport::parseJson(*Update, kMaxStateBytes) != root)
    return "invalid";
  return adding ? "missing" : "connected";
}

// Check before creating any directories. For example, .codeium may be
// linked even when the windsurf subdirectory does not exist yet.
bool linkedDirectory(const QString &path) {
  const auto home = QDir::homePath();
  auto directory = QFileInfo(path).absolutePath();
  for (;;) {
    const QFileInfo info(directory);
    if (info.isSymLink() || info.isJunction())
      return true;
    if (directory == home || info.isRoot())
      return false;
    directory = info.absolutePath();
  }
}

struct ConfigFile {
  std::string Text;
  bool Exists = false;
  bool operator==(const ConfigFile &) const = default;
};

std::optional<ConfigFile> readConfig(const QString &path, Syntax format) {
  const QFileInfo info(path);
  if (info.isSymLink() || info.isJunction())
    return std::nullopt;
  if (!info.exists())
    return ConfigFile{format == Syntax::Toml ? "" : "{}\n"};
  // An atomic replacement would silently sever a shared dotfile.
  std::error_code error;
  QFile file(path);
  if (!info.isFile() ||
      std::filesystem::hard_link_count(info.filesystemFilePath(), error) != 1 ||
      !file.open(QIODevice::ReadOnly))
    return std::nullopt;
  auto bytes = file.read(kMaxStateBytes + 1);
  // A literal NUL can make a JSON reader accept only a valid prefix.
  if (file.error() != QFileDevice::NoError || bytes.size() > kMaxStateBytes ||
      bytes.contains('\0'))
    return std::nullopt;
  return ConfigFile{bytes.toStdString(), true};
}
} // namespace

QByteArray desktopRegistration() {
  const auto marker = qgetenv(kGatewayRegistrationVar);
  if (marker.isEmpty())
    return {};
  // Reuse registration provenance without opening anyone's client settings.
  // Isolated test profiles do not belong to the user's desktop registration.
  for (const auto &client : Clients) {
    const QString id = client.Id;
    if (id != "kiro" && id != "vscode" && id != "windsurf" &&
        id != "claude-desktop")
      continue;
    const auto label = registrationLabel(
        id, userConfig(client), QCoreApplication::applicationFilePath(),
        QCoreApplication::arguments().mid(1));
    if (marker == label || marker == label + "-group")
      return marker;
  }
  return {};
}

QVariantMap manageGatewayClient(const QString &action, const QString &client,
                                const QString &command,
                                const QStringList &arguments, QByteArray *probe,
                                const QString &expectedPath) {
  const auto *target =
      std::find_if(std::begin(Clients), std::end(Clients),
                   [&](const Client &item) { return client == item.Id; });
  if (target == std::end(Clients))
    return {{"error", "Unsupported gateway client."}};
  QString path;
  auto result = [&](const QString &status) {
    return QVariantMap{{"registration", status}, {"path", path}};
  };
  try {
    path = userConfig(*target);
    if (!QDir::isAbsolutePath(path) || isRemotePath(path) ||
        (!expectedPath.isEmpty() && path != expectedPath) ||
        linkedDirectory(path))
      return result("invalid");
    QLockFile lock(path + ".neverd.lock");
    // Age alone cannot establish that an existing sidecar is our lock.
    lock.setStaleLockTime(0);
    if (action == "connect" && !QDir().mkpath(QFileInfo(path).absolutePath()))
      return result("unavailable");
    if (action == "disconnect" && !QFileInfo(path).dir().exists())
      return result("missing");
    if (action != "status" &&
        (QFileInfo(lock.fileName()).isSymLink() || !lock.tryLock()))
      return result("unavailable");
    const auto original = readConfig(path, target->Format);
    if (!original)
      return result("invalid");
    Registration entry;
    entry.Action = action;
    entry.Command = command.toStdString();
    for (const auto &arg : arguments)
      entry.Arguments.push_back(arg.toStdString());
    entry.Label =
        registrationLabel(client, path, command, arguments).toStdString();
    const auto state = target->Format == Syntax::Toml
                           ? entry.tomlEntry(original->Text)
                           : entry.json(original->Text, *target);
    if (state == "invalid")
      return result(state);
    if (probe)
      *probe = entry.Standalone;
    if (!entry.Update) {
      if (action == "connect" && state != "conflict")
        return result("existing");
      return result(state);
    }

    // Other applications don't take our lock. Recheck the contents before
    // replacing the file so edits made while preparing the update win.
    QSaveFile file(path);
    const auto &updated = *entry.Update;
    const auto size = static_cast<qint64>(updated.size());
    if (size > kMaxStateBytes || !file.open(QIODevice::WriteOnly) ||
        (!original->Exists && !file.setPermissions(QFileDevice::ReadOwner |
                                                   QFileDevice::WriteOwner)) ||
        file.write(updated.data(), size) != size ||
        userConfig(*target) != path || linkedDirectory(path) ||
        readConfig(path, target->Format) != original || !file.commit())
      return result("unavailable");
    return result(action == "disconnect" ? "removed" : "added");
  } catch (const std::exception &) {
    // Neither parser diagnostics nor client settings belong on the wire.
    return result("invalid");
  }
}

QVariantList gatewayClients(const QString &command,
                            const QStringList &arguments) {
  QVariantList rows;
  for (const auto &client : Clients) {
    QByteArray probe;
    auto row =
        manageGatewayClient("status", client.Id, command, arguments, &probe);
    row.insert("testable", !probe.isEmpty());
    row.insert("id", client.Id);
    row.insert("title", client.Title);
    rows.append(row);
  }
  return rows;
}
} // namespace neverd::harness
