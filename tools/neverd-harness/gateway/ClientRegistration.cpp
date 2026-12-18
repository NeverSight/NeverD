//===- ClientRegistration.cpp - Add-only gateway registration -----------===//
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
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <exception>
#include <optional>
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

// Return a status for a file that must not be written. Only an absent name
// allows adding an entry. Extra options on a matching entry belong to the user.
QString codexEntry(const std::string &original, const std::string &command,
                   const std::vector<std::string> &arguments,
                   std::string &updated) {
  const auto root = toml::parse(original);
  const auto servers = root["mcp_servers"];
  if (servers && !servers.is_table())
    return "invalid";
  if (auto existing = servers[kGatewayServerName]) {
    const auto *args = existing["args"].as_array();
    const bool same = !existing["url"] && existing["command"] == command &&
                      args && *args == arguments;
    return same ? "existing" : "conflict";
  }
  // An inline table is closed to new keys elsewhere in the document.
  if (servers && servers.as_table()->is_inline())
    return "invalid";
  auto entry = QByteArray::fromStdString(binmcp::setupEntryText(
      SetupClient::Codex, kGatewayServerName, command, arguments));
  const auto newline =
      original.find("\r\n") != std::string::npos ? "\r\n" : "\n";
  entry.replace("\n", newline);
  updated = original;
  if (!updated.empty() && updated.back() != '\n')
    updated += newline;
  updated += entry.toStdString();
  return {};
}

QString claudeEntry(const std::string &original, const std::string &command,
                    const std::vector<std::string> &arguments,
                    std::string &updated) {
  if (!original.empty()) {
    // The transport reader also rejects duplicate keys before the shared
    // ordered-JSON setup writer can collapse them.
    const auto root = transport::parseJson(original, kMaxStateBytes);
    if (!root.is_object())
      return "invalid";
    const auto servers = root.find("mcpServers");
    if (servers != root.end()) {
      if (!servers->is_object())
        return "invalid";
      const auto entry = servers->find(kGatewayServerName);
      if (entry != servers->end()) {
        const bool same = entry->is_object() && !entry->contains("url") &&
                          entry->value("type", "stdio") == "stdio" &&
                          entry->value("command", "") == command &&
                          entry->contains("args") &&
                          entry->at("args") == arguments;
        return same ? "existing" : "conflict";
      }
    }
  }
  updated = binmcp::setupConfigText(SetupClient::ClaudeCode, original,
                                    kGatewayServerName, command, arguments);
  return {};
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

QVariantMap registerGatewayClient(const QString &client, const QString &command,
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
    if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !lock.tryLock())
      return result("unavailable");
    const auto original = readConfig(path);
    if (!original)
      return result("invalid");
    std::vector<std::string> args;
    for (const auto &arg : arguments)
      args.push_back(arg.toStdString());
    std::string updated;
    const auto add = *target == SetupClient::Codex ? codexEntry : claudeEntry;
    const auto status =
        add(original->toStdString(), command.toStdString(), args, updated);
    if (!status.isEmpty())
      return result(status);

    // Other applications don't take our lock. Recheck the contents before
    // replacing the file so edits made while preparing the update win.
    QSaveFile file(path);
    const auto size = static_cast<qint64>(updated.size());
    if (size > kMaxStateBytes || !file.open(QIODevice::WriteOnly) ||
        !file.setPermissions(QFileDevice::ReadOwner |
                             QFileDevice::WriteOwner) ||
        file.write(updated.data(), size) != size ||
        readConfig(path) != original || !file.commit())
      return result("unavailable");
    return result("added");
  } catch (const std::exception &) {
    // Neither parser diagnostics nor client settings belong on the wire.
    return result("invalid");
  }
}
} // namespace neverd::harness
