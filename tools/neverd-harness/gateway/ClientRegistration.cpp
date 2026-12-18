//===- ClientRegistration.cpp - Gateway registration lifecycle ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The desktop registers a single user-scoped server. Unlike neverd-mcp
/// --setup, it must never replace an existing endpoint or project settings.
//===----------------------------------------------------------------------===//

#include "Config.h"
#include "ToolCommands.h"
#include "common/transport/Json.h"
#include "neverd-mcp/ClientSetup.h"
#include "platform/AppPaths.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <cstddef>
#include <exception>
#include <optional>
#include <sstream>
#include <string>
#include <toml++/toml.hpp>
#include <vector>

namespace neverd::harness {
namespace {
using binmcp::SetupClient;

QString userConfig(SetupClient client) {
  const auto env = binmcp::SetupEnvironment::current();
  if (client == SetupClient::Codex)
    return QFileInfo(binmcp::setupConfigPath(client, env)).filePath();
  // --setup claude-code targets a project's .mcp.json. Tool Center must
  // instead work across projects, including when opened from Finder.
  auto folder = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
  if (folder.isEmpty())
    folder = QFileInfo(env.Home).filePath();
  return QDir(folder).filePath(".claude.json");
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

  QString codex(const std::string &original);
  QString claude(const std::string &original);
};

QString Registration::codex(const std::string &original) {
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
  if (label != Label && label != Label + "-nl")
    return "unmanaged";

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

ObjectSpan claudeObject(const std::string &text, bool server) {
  std::istringstream stream(text);
  ObjectSpan span;
  bool inServers = false, inEntry = false;
  using Event = Json::parse_event_t;
  const auto locate = [&](int depth, Event event, Json &value) {
    if (event == Event::key) {
      if (depth == 1)
        inServers = value == "mcpServers";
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

QString Registration::claude(const std::string &original) {
  const std::string text = original.empty() ? "{}\n" : original;
  auto root = transport::parseJson(text, kMaxStateBytes);
  if (!root.is_object())
    return "invalid";
  const bool newGroup = !root.contains("mcpServers");
  if (!newGroup && !root["mcpServers"].is_object())
    return "invalid";
  if (newGroup)
    root["mcpServers"] = Json::object();
  auto &servers = root["mcpServers"];
  const auto it = servers.find(kGatewayServerName);
  const bool adding = it == servers.end();
  if (adding) {
    if (Action != "connect")
      return "missing";
    auto config = Json::parse(binmcp::setupEntryText(
        SetupClient::ClaudeCode, kGatewayServerName, Command, Arguments));
    auto &entry = config.at("mcpServers");
    entry[kGatewayServerName]["env"] = {
        {kGatewayRegistrationVar, newGroup ? Label + "-group" : Label}};
    const auto begin =
        newGroup ? text.find('{') : claudeObject(text, false).Begin;
    const bool comma = newGroup ? root.size() > 1 : !servers.empty();
    const auto member = (newGroup ? config : entry).dump();
    servers.update(entry);
    Update = text;
    Update->insert(begin + 1,
                   member.substr(1, member.size() - 2) + (comma ? "," : ""));
  } else {
    const auto &entry = *it;
    if (!entry.is_object() || entry.contains("url") ||
        entry.value("type", "stdio") != "stdio" ||
        entry.value("command", "") != Command || !entry.contains("args") ||
        entry.at("args") != Arguments)
      return "conflict";
    if (!entry.contains("env") || !entry.at("env").is_object())
      return "unmanaged";
    const auto &env = entry.at("env");
    const auto label = env.value(kGatewayRegistrationVar, "");
    if (label != Label && label != Label + "-group")
      return "unmanaged";
    if (env.size() != 1 || entry.size() != 4 || !entry.contains("type"))
      return "modified";
    if (Action != "disconnect")
      return "connected";
    const bool group = label != Label && servers.size() == 1;
    const auto object = claudeObject(text, !group);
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
      root.erase("mcpServers");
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

std::optional<QByteArray> readConfig(const QString &path) {
  const QFileInfo info(path);
  if (info.isSymLink())
    return std::nullopt;
  if (!info.exists())
    return QByteArray{};
  QFile file(path);
  if (!info.isFile() || !file.open(QIODevice::ReadOnly))
    return std::nullopt;
  auto bytes = file.read(kMaxStateBytes + 1);
  if (file.error() != QFileDevice::NoError || bytes.size() > kMaxStateBytes)
    return std::nullopt;
  return bytes;
}
} // namespace

QVariantMap manageGatewayClient(const QString &action, const QString &client,
                                const QString &command,
                                const QStringList &arguments) {
  const auto target = binmcp::setupClientNamed(client.toStdString());
  if (target != SetupClient::Codex && target != SetupClient::ClaudeCode)
    return {{"error", "Unsupported gateway client."}};
  QString path;
  auto result = [&](const QString &status) {
    return QVariantMap{{"registration", status}, {"path", path}};
  };
  try {
    path = userConfig(*target);
    if (!QDir::isAbsolutePath(path) || isRemotePath(path))
      return result("invalid");
    QLockFile lock(path + ".neverd.lock");
    if (action == "connect" && !QDir().mkpath(QFileInfo(path).absolutePath()))
      return result("unavailable");
    if (action == "disconnect" && !QFileInfo(path).dir().exists())
      return result("missing");
    if (action != "status" && !lock.tryLock())
      return result("unavailable");
    const auto original = readConfig(path);
    if (!original)
      return result("invalid");
    Registration entry;
    entry.Action = action;
    entry.Command = command.toStdString();
    for (const auto &arg : arguments)
      entry.Arguments.push_back(arg.toStdString());
    const auto identity = QStringList{client, path, command} + arguments;
    entry.Label =
        "v1-" + QCryptographicHash::hash(identity.join(QChar::Null).toUtf8(),
                                         QCryptographicHash::Sha256)
                    .toHex()
                    .toStdString();
    const auto state = *target == SetupClient::Codex
                           ? entry.codex(original->toStdString())
                           : entry.claude(original->toStdString());
    if (state == "invalid")
      return result(state);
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
        (!QFileInfo::exists(path) &&
         !file.setPermissions(QFileDevice::ReadOwner |
                              QFileDevice::WriteOwner)) ||
        file.write(updated.data(), size) != size ||
        readConfig(path) != original || !file.commit())
      return result("unavailable");
    return result(action == "disconnect" ? "removed" : "added");
  } catch (const std::exception &) {
    // Neither parser diagnostics nor client settings belong on the wire.
    return result("invalid");
  }
}
} // namespace neverd::harness
