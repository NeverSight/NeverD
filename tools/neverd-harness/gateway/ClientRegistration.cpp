//===- ClientRegistration.cpp - Gateway registration lifecycle ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The desktop registers a single user-scoped server. Unlike neverd-mcp
/// --setup, it must never replace an existing endpoint or project settings.
//===----------------------------------------------------------------------===//

#include "BackupCipher.h"
#include "ClientListing.h"
#include "Config.h"
#include "ToolCommands.h"
#include "common/transport/Json.h"
#include "neverd-mcp/ClientSetup.h"
#include "platform/AppPaths.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <toml++/toml.hpp>
#include <utility>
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

const Client *clientNamed(const QString &id) {
  const auto *target =
      std::find_if(std::begin(Clients), std::end(Clients),
                   [&](const Client &item) { return id == item.Id; });
  return target == std::end(Clients) ? nullptr : target;
}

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

struct ConfigFile {
  std::string Text;
  bool Exists = false;
  bool operator==(const ConfigFile &) const = default;
};

// A user may already have registered exactly this endpoint. Only new Tool
// Center entries get the private management label (a standard stdio env
// field). Bind it to the client file and the complete gateway command.
// This is provenance for cooperative editing, not an authentication token.
struct Registration {
  QString Action;
  std::string Command;
  std::vector<std::string> Arguments;
  std::string Label;
  // The suffix records whether this particular edit introduced a group
  // or a newline. Restore must not accept a different, also valid suffix.
  std::string Marker;
  std::optional<std::string> Update;
  // A probe profile contains just the verified server, never adjacent client
  // settings, hooks, credentials or additional environment variables.
  QByteArray Standalone;

  QString edit(const ConfigFile &file, const Client &client) {
    if (client.Format == Syntax::Toml)
      return tomlEntry(file.Text);
    if (!file.Exists)
      return json("{}\n", client);
    return json(file.Text, client);
  }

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
      Marker = separator ? Label + "-nl" : Label;
      Update = original + (separator ? newline : "") + block(Marker);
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
  Marker = label;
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
    Marker = newGroup ? Label + "-group" : Label;
    entry[envKey] = {{kGatewayRegistrationVar, Marker}};
    Standalone = QByteArray::fromStdString(config.dump());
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
    Marker = label;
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

bool validClientPath(const QString &path) {
  return QDir::isAbsolutePath(path) && !isRemotePath(path) &&
         !linkedDirectory(path);
}

bool singleRegularFile(const QFileInfo &info) {
  // An atomic replacement would silently sever a shared dotfile.
  std::error_code error;
  return info.isFile() && !info.isSymLink() && !info.isJunction() &&
         std::filesystem::hard_link_count(info.filesystemFilePath(), error) ==
             1;
}

std::optional<ConfigFile> readConfig(const QString &path,
                                     qint64 limit = kMaxStateBytes) {
  const QFileInfo info(path);
  if (info.isSymLink() || info.isJunction())
    return std::nullopt;
  if (!info.exists())
    return ConfigFile{};
  QFile file(path);
  if (!singleRegularFile(info) || !file.open(QIODevice::ReadOnly))
    return std::nullopt;
  auto bytes = file.read(limit + 1);
  // A literal NUL can make a JSON reader accept only a valid prefix.
  if (file.error() != QFileDevice::NoError || bytes.size() > limit ||
      bytes.contains('\0'))
    return std::nullopt;
  return ConfigFile{bytes.toStdString(), true};
}

QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

bool validId(const QString &id) {
  const QUuid uuid(id);
  return !uuid.isNull() && uuid.toString(QUuid::WithoutBraces) == id;
}

// The v1 file holds the checksummed index and, unless explicitly deleted,
// the latest snapshot. Earlier snapshots stay immutable. Never construct a
// path from a request id or promote an old snapshot to the latest edit.
struct BackupVersion {
  QString Id, Action;
  qint64 Created = 0;
  bool Restore = false;
  std::string Digest;

  bool read(const Json &record, qint64 legacyDate = 0) {
    Id = QString::fromStdString(record.at("id").get<std::string>());
    Action = QString::fromStdString(record.at("action").get<std::string>());
    Created = record.value("created", legacyDate);
    Restore = record.value("restore", false);
    Digest = record.at("sha256").get<std::string>();
    return validId(Id) && Created > 0 &&
           (Action == "connect" || Action == "disconnect");
  }

  QVariantMap summary() const {
    return {{"id", Id},
            {"action", Action},
            {"created", Created},
            {"restore", Restore}};
  }

  Json indexEntry() const {
    return {{"id", Id.toStdString()},
            {"action", Action.toStdString()},
            {"created", Created},
            {"restore", Restore},
            {"sha256", Digest}};
  }
};

struct HistoryEdit {
  ConfigFile Next;
  QList<BackupVersion> Expired;
  qint64 ExpiredBytes = 0;
};

std::string metadataDigest(const Json &record) {
  return QCryptographicHash::hash(QByteArray::fromStdString(record.dump()),
                                  QCryptographicHash::Sha256)
      .toHex()
      .toStdString();
}

// One authenticated key reference per Harness data directory. Never turn
// an unreadable policy into permission to write plaintext or mint a new key.
struct BackupPolicy {
  QString Path;
  ConfigFile Record;
  BackupCipher Cipher;
  Json Metadata = Json::object();
  std::unique_ptr<BackupCipher> Retiring;
  bool Locked = true;

  explicit BackupPolicy(const QString &home, const QString &keyPath = {})
      : Path(QDir(home).filePath("client-backups/protection")) {
    if (linkedDirectory(Path))
      return;
#ifdef Q_OS_WIN
    if (linkedDirectory(QDir(home).filePath("client-backups/credentials/key")))
      return;
#endif
    auto raw = readConfig(Path);
    if (!raw)
      return;
    Record = std::move(*raw);
    if (!Record.Exists) {
      Locked = !keyPath.isEmpty();
      return;
    }
    if (!Record.Text.starts_with("{")) {
      // The original NDB2 marker used the same UUID for the envelope and
      // native account. Only upgrade it after explicit key enrollment.
      const auto split = Record.Text.find('\n');
      const auto id = QString::fromStdString(Record.Text.substr(0, split));
      Locked =
          !keyPath.isEmpty() || split == std::string::npos || !validId(id) ||
          !Cipher.unlock(home, id, id) ||
          Cipher.open(Record.Text.substr(split + 1), "policy") != "enabled";
      return;
    }
    try {
      Metadata = transport::parseJson(Record.Text, kMaxStateBytes);
      const auto id =
          QString::fromStdString(Metadata.at("id").get<std::string>());
      const auto account =
          QString::fromStdString(Metadata.at("account").get<std::string>());
      if (Metadata.at("version") != 3 || !validId(id) || !validId(account))
        return;
      if (!keyPath.isEmpty()) {
        BackupCipher recovery;
        if (!validClientPath(keyPath) ||
            !singleRegularFile(QFileInfo(keyPath)) ||
            !recovery.readRecoveryKey(keyPath) ||
            !Cipher.unwrap(recovery, id, "recovery",
                           Metadata.at("wrapped").get<std::string>()))
          return;
      } else if (!Cipher.unlock(home, id, account)) {
        return;
      }
      const auto proof = Metadata.at("proof").get<std::string>();
      Metadata.erase("proof");
      if (Cipher.open(proof, "policy:" + metadataDigest(Metadata)) != "enabled")
        return;
      if (Metadata.contains("retiring")) {
        const auto &previous = Metadata.at("retiring");
        auto old = std::make_unique<BackupCipher>();
        const auto oldId =
            QString::fromStdString(previous.at("id").get<std::string>());
        if (!validId(oldId) || oldId == id ||
            !old->unwrap(Cipher, oldId, "rotation",
                         previous.at("wrapped").get<std::string>()))
          return;
        Retiring = std::move(old);
      }
      Locked = false;
    } catch (const std::exception &) {
      // Malformed policy or key: never expose any material in diagnostics.
    }
  }

  static ConfigFile marker(const BackupCipher &cipher, Json metadata) {
    metadata["version"] = 3;
    metadata["id"] = cipher.id().toStdString();
    metadata["account"] = cipher.account().toStdString();
    metadata["proof"] =
        cipher.seal("enabled", "policy:" + metadataDigest(metadata));
    return {metadata.dump(), true};
  }

  bool unchanged() const {
    return !Locked && !linkedDirectory(Path) && readConfig(Path) == Record;
  }
};

struct ClientBackup {
  std::shared_ptr<BackupPolicy> Policy;
  QString Path;
  std::string Label;
  ConfigFile Previous, Before;
  QList<BackupVersion> Versions;
  int Retention = kDefaultClientBackupVersions;
  std::string Digest;
  bool HasSnapshot = false;
  bool Portable = false;
  bool OldKey = false;
  std::string ConnectedMarker;
  bool Removed = false;

  ClientBackup(const QString &home, const QString &client,
               const std::string &label,
               std::shared_ptr<BackupPolicy> policy = {})
      : Policy(std::move(policy)),
        Path(QDir(home).filePath("client-backups/" + client + "-" +
                                 QString::fromStdString(label) + ".json")),
        Label(label) {}

  bool load(bool migrating = false) {
    if (linkedDirectory(Path) || Policy->Locked ||
        (Policy->Retiring && !migrating))
      return false;
    auto raw = readConfig(Path, kMaxClientBackupBytes);
    if (!raw)
      return false;
    if (!raw->Exists)
      return true;
    try {
      const bool sealed = BackupCipher::encrypted(raw->Text);
      if (sealed != Policy->Cipher.ready() && !(migrating && !sealed))
        return false;
      auto plain = sealed ? Policy->Cipher.open(raw->Text, Label)
                          : std::optional<std::string>{};
      if (sealed && !plain && Policy->Retiring) {
        plain = Policy->Retiring->open(raw->Text, Label);
        OldKey = true;
      }
      if (sealed && !plain)
        return false;
      auto record = transport::parseJson(sealed ? *plain : raw->Text,
                                         kMaxClientBackupBytes);
      HasSnapshot = !record.value("indexOnly", false);
      Portable = record.value("portable", false);
      if (Portable && !sealed)
        return false;
      if (HasSnapshot) {
        BackupVersion latest;
        if (!latest.read(record,
                         QFileInfo(Path).lastModified().toMSecsSinceEpoch()))
          return false;
        Versions.append(latest);
      } else if (record.contains("content") || record.contains("id") ||
                 !record.contains("history") || !record.contains("retention")) {
        return false;
      }
      Digest = record.at("sha256").get<std::string>();
      record.erase("sha256");
      if (record.at("version") != kStorageVersion ||
          record.at("registration") != Label ||
          Digest != metadataDigest(record))
        return false;
      if (record.contains("retention")) {
        const auto &limit = record.at("retention");
        if (!limit.is_number_integer() || limit < 1 ||
            limit > kMaxClientBackupVersions)
          return false;
        Retention = limit.get<int>();
      }
      Removed = record.value("removed", false);
      ConnectedMarker = record.value("connectedMarker", "");
      if (HasSnapshot) {
        Before.Exists = record.at("existed").get<bool>();
        const auto bytes = QByteArray::fromBase64Encoding(
            QByteArray::fromStdString(record.at("content").get<std::string>()),
            QByteArray::AbortOnBase64DecodingErrors);
        if (!bytes || bytes.decoded.size() > kMaxStateBytes ||
            bytes.decoded.contains('\0') ||
            (!Before.Exists && (Versions.first().Action != "connect" ||
                                !bytes.decoded.isEmpty())))
          return false;
        Before.Text = bytes.decoded.toStdString();
      }
      const auto history = record.value("history", Json::array());
      if (!history.is_array() ||
          history.size() >
              static_cast<std::size_t>(Retention - Versions.size()))
        return false;
      for (const auto &item : history) {
        BackupVersion older;
        if (!older.read(item) ||
            std::any_of(Versions.begin(), Versions.end(),
                        [&](const auto &v) { return v.Id == older.Id; }))
          return false;
        Versions.append(older);
      }
      Previous = std::move(*raw);
      return true;
    } catch (const std::exception &) {
      // Never forward parser diagnostics or overwrite an unrecognized file.
      return false;
    }
  }

  QVariantList summaries() const {
    QVariantList versions;
    for (const auto &version : Versions)
      versions.append(version.summary());
    return versions;
  }

  QString archivePath(const BackupVersion &version) const {
    return Path + ".history/" + version.Id + ".json";
  }

  // Count the actual serialized index and just the archives it names.
  // Listing all clients needs only metadata for the older snapshots.
  std::optional<qint64> storageBytes() const {
    qint64 bytes = static_cast<qint64>(Previous.Text.size());
    for (qsizetype i = HasSnapshot ? 1 : 0; i < Versions.size(); ++i) {
      const auto path = archivePath(Versions[i]);
      const QFileInfo file(path);
      if (linkedDirectory(path) || !singleRegularFile(file) ||
          !file.isReadable() || file.size() <= 0 ||
          file.size() > kMaxClientBackupBytes)
        return std::nullopt;
      bytes += file.size();
    }
    return bytes;
  }

  std::optional<ClientBackup> archive(const QString &id,
                                      bool migrating = false) const {
    for (const auto &version : Versions) {
      if (version.Id != id)
        continue;
      ClientBackup archived;
      archived.Policy = Policy;
      archived.Path = archivePath(version);
      archived.Label = Label;
      if (archived.load(migrating) && archived.HasSnapshot &&
          archived.Versions.first().Id == version.Id &&
          archived.Versions.first().Digest == version.Digest)
        return archived;
    }
    return std::nullopt;
  }

  static bool openPrivate(QSaveFile &file) {
    const auto permissions = QFile::ReadOwner | QFile::WriteOwner;
    return QDir().mkpath(QFileInfo(file.fileName()).absolutePath(),
                         permissions | QFile::ExeOwner) &&
           file.open(QIODevice::WriteOnly) && file.setPermissions(permissions);
  }

  static bool write(const QString &path, const ConfigFile &record,
                    const QDateTime &modified = {}) {
    if (!record.Exists)
      return QFile::remove(path);
    QSaveFile file(path);
    const auto size = static_cast<qint64>(record.Text.size());
    return openPrivate(file) && file.write(record.Text.data(), size) == size &&
           (!modified.isValid() ||
            (file.flush() &&
             file.setFileTime(modified, QFileDevice::FileModificationTime))) &&
           file.commit();
  }

  ConfigFile encode(Json record, int retention,
                    const QList<BackupVersion> &archives,
                    std::string *digest = nullptr) const {
    Json history = Json::array();
    for (const auto &version : archives)
      history.push_back(version.indexEntry());
    record["retention"] = retention;
    record["history"] = std::move(history);
    record.erase("sha256");
    record["sha256"] = metadataDigest(record);
    if (digest)
      *digest = record.at("sha256").get<std::string>();
    return {Policy->Cipher.ready() ? Policy->Cipher.seal(record.dump(), Label)
                                   : record.dump(),
            true};
  }

  bool unchanged() const {
    return Policy->unchanged() && !linkedDirectory(Path) &&
           readConfig(Path, kMaxClientBackupBytes) == Previous;
  }

  bool migrate() const {
    // Encrypt the exact v1 bytes, including legacy checksums. An interruption
    // can leave a mixture: verify sealed files and resume only the rest.
    for (qsizetype i = HasSnapshot ? 1 : 0; i < Versions.size(); ++i) {
      const auto saved = archive(Versions[i].Id, true);
      if (!saved || !saved->sealRecord())
        return false;
    }
    return sealRecord();
  }

  bool sealRecord() const {
    if (!Previous.Exists || (!OldKey && BackupCipher::encrypted(Previous.Text)))
      return true;
    const auto plain = OldKey ? Policy->Retiring->open(Previous.Text, Label)
                              : std::optional<std::string>{};
    if (OldKey && !plain)
      return false;
    const auto envelope =
        Policy->Cipher.seal(plain ? *plain : Previous.Text, Label);
    // Original single-snapshot records use file mtime as their display date.
    return envelope.size() <= kMaxClientBackupBytes && unchanged() &&
           write(Path, {envelope, true}, QFileInfo(Path).lastModified());
  }

  bool save(const QString &id, const ConfigFile &original,
            const Registration &entry, bool restoring, bool removing) const {
    Json record{
        {"version", kStorageVersion},
        {"registration", Label},
        {"id", id.toStdString()},
        {"action", entry.Action.toStdString()},
        {"created", QDateTime::currentMSecsSinceEpoch()},
        {"restore", restoring},
        {"removed", removing},
        {"existed", original.Exists},
        {"content",
         QByteArray::fromStdString(original.Text).toBase64().toStdString()}};
    if (entry.Action == "connect")
      record["connectedMarker"] = entry.Marker;
    const auto next =
        encode(std::move(record), Retention, Versions.mid(0, Retention - 1));
    if (!unchanged())
      return false;
    if (!HasSnapshot)
      return write(Path, next);
    const auto archive = archivePath(Versions.first());
    if (linkedDirectory(archive))
      return false;
    const auto existing = readConfig(archive, kMaxClientBackupBytes);
    if (!existing ||
        (existing->Exists ? *existing != Previous : !write(archive, Previous)))
      return false;
    if (write(Path, next))
      return true;
    if (!existing->Exists)
      QFile::remove(archive);
    return false;
  }

  bool rollback() const {
    return write(Path, Previous) &&
           (!HasSnapshot || QFile::remove(archivePath(Versions.first())));
  }

  bool removeArchive(const BackupVersion &version) const {
    const auto saved = archive(version.Id);
    return saved && QFile::remove(saved->Path);
  }

  // Prune only a verified, superseded snapshot after the client commit.
  bool prune() const {
    return Versions.size() < Retention || removeArchive(Versions.last());
  }

  // Mutate only this registration's index. Deleting its newest snapshot
  // leaves a metadata-only head: the retention policy survives even when
  // empty, and older versions never acquire whole-file restore rights.
  std::optional<HistoryEdit> planHistory(const QString &action,
                                         const QString &selection) const {
    auto archives = Versions.mid(HasSnapshot ? 1 : 0);
    HistoryEdit edit;
    bool keepHead = HasSnapshot;
    int limit = Retention;
    if (action == "delete-backup") {
      if (HasSnapshot && selection == Versions.first().Id) {
        keepHead = false;
      } else {
        const auto it =
            std::find_if(archives.begin(), archives.end(),
                         [&](const auto &v) { return v.Id == selection; });
        if (it == archives.end())
          return std::nullopt;
        edit.Expired.append(*it);
        archives.erase(it);
      }
    } else {
      if (action == "set-retention") {
        limit = selection.toInt();
        if (limit < 1 || limit > kMaxClientBackupVersions ||
            selection != QString::number(limit))
          return std::nullopt;
        if (limit == Retention)
          return edit;
      } else if (action != "clear-old" || Versions.size() < 2 ||
                 selection != Versions.first().Id) {
        return std::nullopt;
      }
      const int keep =
          (action == "clear-old" ? 1 : limit) - (HasSnapshot ? 1 : 0);
      if (keep < archives.size()) {
        edit.Expired = archives.sliced(keep);
        archives.resize(keep);
      }
    }

    // Check deletion permissions before dropping references from the
    // index. On Unix an archive can be readable in a read-only directory.
    // Never enumerate the directory or delete unknown siblings.
    if (Previous.Exists &&
        (!QFileInfo(Path).isWritable() ||
         !QFileInfo(QFileInfo(Path).absolutePath()).isWritable()))
      return std::nullopt;
    if (!HasSnapshot && !archives.isEmpty() && !edit.Expired.isEmpty() &&
        !archive(archives.first().Id))
      return std::nullopt;
    for (const auto &version : edit.Expired) {
      const auto saved = archive(version.Id);
      if (!saved)
        return std::nullopt;
      const QFileInfo file(saved->Path);
      if (!file.isWritable() || !QFileInfo(file.absolutePath()).isWritable())
        return std::nullopt;
      edit.ExpiredBytes += static_cast<qint64>(saved->Previous.Text.size());
    }
    Json record;
    if (keepHead) {
      const auto &cipher = Policy->Cipher;
      const auto plain = cipher.open(Previous.Text, Label);
      if (cipher.ready() && !plain)
        return std::nullopt;
      record = transport::parseJson(plain ? *plain : Previous.Text,
                                    kMaxClientBackupBytes);
      record["created"] = Versions.first().Created;
    } else {
      record = {{"version", kStorageVersion},
                {"registration", Label},
                {"indexOnly", true},
                {"removed", Removed},
                {"connectedMarker", ConnectedMarker}};
    }
    edit.Next = encode(std::move(record), limit, archives);
    return edit;
  }

  QString applyHistory(const HistoryEdit &edit) const {
    if (!edit.Next.Exists)
      return "history-updated";
    if (!unchanged() || !write(Path, edit.Next))
      return "history-blocked";
    bool complete = true;
    for (const auto &version : edit.Expired)
      if (!removeArchive(version))
        complete = false;
    return complete ? "history-updated" : "cleanup-incomplete";
  }

private:
  ClientBackup() = default;
};

struct RestorePlan {
  QString Status = "restore-blocked";
  QString Operation, Revision;
};

bool encryptBackups(const QString &command, const QStringList &arguments,
                    const std::shared_ptr<BackupPolicy> &policy) {
  const auto &home = arguments.last();
  if (policy->Retiring || !policy->unchanged())
    return false;
  // Only migrate indexes the active registrations own. Validate all their
  // references before enabling protection. Never scan for arbitrary files.
  auto visit = [&](bool convert) {
    for (const auto &client : Clients) {
      const auto path = userConfig(client);
      if (!validClientPath(path))
        continue;
      ClientBackup backup(
          home, client.Id,
          registrationLabel(client.Id, path, command, arguments).toStdString(),
          policy);
      if (!backup.load(true))
        return false;
      if (convert) {
        if (!backup.migrate())
          return false;
      } else {
        for (qsizetype i = backup.HasSnapshot ? 1 : 0;
             i < backup.Versions.size(); ++i)
          if (!backup.archive(backup.Versions[i].Id, true))
            return false;
      }
    }
    return true;
  };
  if (!visit(false))
    return false;
  auto &cipher = policy->Cipher;
  if (!policy->Record.Exists) {
    if (!cipher.create(home))
      return false;
    const ConfigFile marker{cipher.id().toStdString() + "\n" +
                                cipher.seal("enabled", "policy"),
                            true};
    if (!policy->unchanged() || !ClientBackup::write(policy->Path, marker)) {
      cipher.discard(home);
      return false;
    }
    policy->Record = marker;
  }
  return visit(true);
}

// Keep relative client identities in the authenticated policy, never absolute
// paths or commands from the exporting machine. Each maps to a local index.
bool validLabel(const std::string &label) {
  return label.size() == 67 && label.starts_with("v1-") &&
         label.find_first_not_of("0123456789abcdef", 3) == std::string::npos;
}

Json activeProfiles(const QString &command, const QStringList &arguments) {
  Json profiles = Json::object();
  for (const auto &client : Clients) {
    const auto path = userConfig(client);
    if (validClientPath(path))
      profiles[client.Id] =
          registrationLabel(client.Id, path, command, arguments).toStdString();
  }
  return profiles;
}

bool publishPolicy(BackupPolicy &policy, const Json &metadata) {
  const auto next = BackupPolicy::marker(policy.Cipher, metadata);
  if (!policy.unchanged() || !ClientBackup::write(policy.Path, next))
    return false;
  policy.Record = next;
  policy.Metadata = metadata;
  return true;
}

// Rotation must also visit encrypted profiles no longer selected by the
// current environment. Only accept canonical NeverD indexes and the verified
// archive references they own. Never follow links or parse arbitrary siblings.
bool visitIndexes(const QString &home,
                  const std::shared_ptr<BackupPolicy> &policy, bool migrate) {
  const QDir directory(QFileInfo(policy->Path).absolutePath());
  if (!directory.isReadable() || !policy->unchanged())
    return false;
  static const QRegularExpression name(
      R"(^([a-z-]+)-(v1-[0-9a-f]{64})\.json$)");
  const auto files = directory.entryList(
      {"*-v1-*.json"}, QDir::Files | QDir::System | QDir::Hidden);
  for (const auto &file : files) {
    const auto match = name.match(file);
    if (!match.hasMatch())
      continue;
    const auto id = match.captured(1);
    if (!clientNamed(id))
      return false;
    ClientBackup head(home, id, match.captured(2).toStdString(), policy);
    if (!head.load(true) || !head.Previous.Exists)
      return false;
    // Rotation is not consent to adopt a plaintext profile. A mixed
    // history needs its original Verify encryption step to finish first.
    const bool sealed = BackupCipher::encrypted(head.Previous.Text);
    for (qsizetype i = head.HasSnapshot ? 1 : 0; i < head.Versions.size();
         ++i) {
      const auto archive = head.archive(head.Versions[i].Id, true);
      if (!archive ||
          BackupCipher::encrypted(archive->Previous.Text) != sealed ||
          (migrate && sealed && !archive->sealRecord()))
        return false;
    }
    if (migrate && sealed && !head.sealRecord())
      return false;
  }
  return true;
}

// The new system credential and recovery file both unlock the transition
// marker. It wraps the retiring key only until all indexes have been resealed.
// A restart never has to guess which key a particular NDB2 file uses.
bool completeRotation(const QString &home,
                      const std::shared_ptr<BackupPolicy> &policy) {
  if (!policy->Retiring || !visitIndexes(home, policy, true))
    return false;
  auto final = policy->Metadata;
  final.erase("retiring");
  if (!publishPolicy(*policy, final))
    return false;
  // Never delete a credential named by external input. Only an account
  // actually opened in this process can be removed after the commit.
  policy->Retiring->discard(home);
  policy->Retiring.reset();
  return true;
}

bool issueBackupKey(const QString &home, const QString &path,
                    const Json &profiles, bool rotate,
                    const std::shared_ptr<BackupPolicy> &policy) {
  const auto location = QFileInfo(path);
  const auto relative = QDir(home).relativeFilePath(path);
  if (!policy->Record.Exists || policy->Retiring || !policy->unchanged() ||
      !validClientPath(path) ||
      // A pasted Windows path uses backslashes, unlike a file picker.
      // Allow that spelling, but still reject redundant and dot segments.
      QDir::cleanPath(path) != QDir::fromNativeSeparators(path) ||
      location.suffix().compare("ndkey", Qt::CaseInsensitive) != 0 ||
      location.exists() || location.isSymLink() ||
      (!QDir::isAbsolutePath(relative) &&
       relative.section('/', 0, 0) != "..") ||
      (rotate && !visitIndexes(home, policy, false)))
    return false;

  auto fresh = std::make_unique<BackupCipher>();
  if (rotate && !fresh->create(home))
    return false;
  BackupCipher recovery;
  if (!recovery.writeRecoveryKey(path)) {
    fresh->discard(home);
    return false;
  }
  auto &next = rotate ? *fresh : policy->Cipher;
  Json metadata{{"profiles", profiles},
                {"wrapped", recovery.wrap(next, "recovery")}};
  if (rotate) {
    metadata["retiring"] = {{"id", policy->Cipher.id().toStdString()},
                            {"wrapped", next.wrap(policy->Cipher, "rotation")}};
    next.swap(policy->Cipher);
  }
  if (!publishPolicy(*policy, metadata)) {
    if (rotate)
      policy->Cipher.discard(home);
    // The file is deliberately never reused for another issuance.
    return false;
  }
  if (!rotate)
    return true;
  policy->Retiring = std::move(fresh);
  return completeRotation(home, policy);
}

// Re-enrollment leaves the data key and its authenticated ID untouched.
// Never try to create a new store or silently reset a lost key.
bool recoverBackupKey(const QString &home,
                      const std::shared_ptr<BackupPolicy> &policy) {
  if (!policy->Record.Exists || !policy->unchanged() ||
      !policy->Cipher.account().isEmpty() || !policy->Cipher.enroll(home))
    return false;
  if (publishPolicy(*policy, policy->Metadata))
    return true;
  policy->Cipher.discard(home);
  return false;
}

// Publish an encrypted transfer as a new directory, without credentials,
// live settings, restore receipts, or the independent recovery file.
bool exportBackups(const QString &home, const QString &parent,
                   const Json &profiles,
                   const std::shared_ptr<BackupPolicy> &policy) {
  if (!policy->Metadata.contains("wrapped") || policy->Retiring ||
      !policy->unchanged() || !validClientPath(parent) ||
      !QFileInfo(parent).isDir() || linkedDirectory(parent + "/client-backups"))
    return false;
  const auto dest = QDir(parent).filePath("client-backups");
  if (QFileInfo::exists(dest) || QFileInfo(dest).isSymLink())
    return false;
  QTemporaryDir staging(QDir(parent).filePath(".neverd-XXXXXX"));
  if (!staging.isValid())
    return false;
  auto metadata = policy->Metadata;
  metadata["profiles"] = profiles;
  Json inventory = Json::object();
  auto copy = [&](const ClientBackup &backup) {
    const auto relative = QDir(QFileInfo(policy->Path).absolutePath())
                              .relativeFilePath(backup.Path);
    return backup.unchanged() &&
           ClientBackup::write(staging.filePath(relative), backup.Previous,
                               QFileInfo(backup.Path).lastModified());
  };
  for (const auto &client : Clients) {
    if (!profiles.contains(client.Id))
      continue;
    ClientBackup head(home, client.Id,
                      profiles.at(client.Id).get<std::string>(), policy);
    if (!head.load())
      return false;
    if (head.Versions.isEmpty())
      continue;
    inventory[client.Id] = head.Digest;
    for (qsizetype i = head.HasSnapshot ? 1 : 0; i < head.Versions.size();
         ++i) {
      const auto archived = head.archive(head.Versions[i].Id);
      if (!archived || !copy(*archived))
        return false;
    }
    if (!copy(head))
      return false;
  }
  if (inventory.empty())
    return false;
  metadata["inventory"] = std::move(inventory);
  if (!ClientBackup::write(staging.filePath("protection"),
                           BackupPolicy::marker(policy->Cipher, metadata)) ||
      !QDir().rename(staging.path(), dest))
    return false;
  staging.setAutoRemove(false);
  return true;
}

// Imported versions are always archives, never local latest edits. Give
// each a fresh identity so no local batch receipt can adopt it. Preserve
// the authenticated original bytes privately, not in the preview or GUI.
bool importHistory(const ClientBackup &source, const ClientBackup &target) {
  std::vector<std::unique_ptr<QTemporaryFile>> staged;
  auto publish = [&](const QString &path, const ConfigFile &record) {
    const auto permissions = QFile::ReadOwner | QFile::WriteOwner;
    if (linkedDirectory(path) || !QDir().mkpath(QFileInfo(path).absolutePath(),
                                                permissions | QFile::ExeOwner))
      return false;
    auto file = std::make_unique<QTemporaryFile>(path + ".XXXXXX");
    const auto size = static_cast<qint64>(record.Text.size());
    if (!file->open() || !file->setPermissions(permissions) ||
        file->write(record.Text.data(), size) != size || !file->flush())
      return false;
    file->close();
    if (!file->rename(path))
      return false;
    staged.push_back(std::move(file));
    return true;
  };
  QList<BackupVersion> versions;
  for (auto version : source.Versions) {
    std::optional<ClientBackup> archive;
    if (!source.HasSnapshot || source.Versions.first().Id != version.Id) {
      archive = source.archive(version.Id);
      if (!archive)
        return false;
    }
    const auto &saved = archive ? *archive : source;
    version.Id = newId();
    Json record{{"version", kStorageVersion},
                {"registration", target.Label},
                {"id", version.Id.toStdString()},
                {"created", version.Created},
                {"action", version.Action.toStdString()},
                {"restore", version.Restore},
                {"portable", true},
                {"existed", saved.Before.Exists},
                {"content", QByteArray::fromStdString(saved.Before.Text)
                                .toBase64()
                                .toStdString()}};
    const auto next =
        target.encode(std::move(record), source.Retention, {}, &version.Digest);
    if (!publish(target.archivePath(version), next))
      return false;
    versions.append(version);
  }
  const auto index = target.encode({{"version", kStorageVersion},
                                    {"registration", target.Label},
                                    {"indexOnly", true}},
                                   source.Retention, versions);
  if (!source.unchanged() || !target.unchanged() ||
      !publish(target.Path, index))
    return false;
  for (auto &file : staged)
    file->setAutoRemove(false);
  return true;
}

QVariantMap transferBackups(const QStringList &request, const QString &home,
                            const Json &profiles,
                            const std::shared_ptr<BackupPolicy> &policy) {
  const QVariantMap blocked{{"registration", "key-blocked"}};
  const bool apply = request.first() == "import-backups";
  if (request.size() != (apply ? 4 : 3) || !policy->Record.Exists ||
      !policy->unchanged() || policy->Retiring || request[2].isEmpty())
    return blocked;
  const auto directory = QDir::cleanPath(request[1]);
  const QFileInfo info(directory);
  if (info.fileName() != "client-backups" || !validClientPath(directory) ||
      !info.isDir() || info.isSymLink() || info.isJunction() ||
      info.canonicalFilePath() == QFileInfo(policy->Path).canonicalPath())
    return blocked;
  const auto from = info.absolutePath();
  auto source = std::make_shared<BackupPolicy>(from, request[2]);
  if (!source->unchanged() || source->Retiring ||
      !source->Metadata.contains("profiles"))
    return blocked;
  const auto &labels = source->Metadata.at("profiles");
  const auto inventory = source->Metadata.value("inventory", Json::object());
  Json changes = Json::array();
  QVariantList rows;
  int available = 0, updated = 0;
  struct Candidate {
    QString Id;
    std::string Label, Digest;
  };
  std::vector<Candidate> candidates;
  for (const auto &client : Clients) {
    if (!labels.contains(client.Id))
      continue;
    const auto label = labels.at(client.Id).get<std::string>();
    if (!validLabel(label))
      return blocked;
    ClientBackup saved(from, client.Id, label, source);
    if (!saved.load() ||
        (!inventory.empty() &&
         inventory.value(client.Id, std::string{}) != saved.Digest))
      return blocked;
    if (saved.Versions.isEmpty())
      continue;
    for (qsizetype i = saved.HasSnapshot ? 1 : 0; i < saved.Versions.size();
         ++i)
      if (!saved.archive(saved.Versions[i].Id))
        return blocked;
    const auto dest = profiles.value(client.Id, std::string{});
    ClientBackup target(home, client.Id, dest, policy);
    const bool ready =
        !dest.empty() && target.load() && !target.Previous.Exists;
    rows.append(QVariantMap{{"title", client.Title},
                            {"count", saved.Versions.size()},
                            {"available", ready}});
    changes.push_back({client.Id, saved.Digest, dest, ready});
    if (ready) {
      ++available;
      candidates.push_back({client.Id, label, saved.Digest});
    }
  }
  const auto revision = QString::fromStdString(metadataDigest(
      Json::array({source->Record.Text, policy->Record.Text, changes})));
  if (!apply)
    return {{"registration", "import-preview"},
            {"revision", revision},
            {"rows", rows},
            {"available", available}};
  if (revision != request[3] || !available)
    return blocked;
  for (const auto &item : candidates) {
    ClientBackup saved(from, item.Id, item.Label, source);
    ClientBackup target(home, item.Id,
                        profiles.at(item.Id.toStdString()).get<std::string>(),
                        policy);
    if (!saved.load() || saved.Digest != item.Digest || !target.load() ||
        target.Previous.Exists || !importHistory(saved, target))
      return {{"registration", "import-incomplete"}, {"updated", updated}};
    ++updated;
  }
  return {{"registration", "imported"}, {"updated", updated}};
}

using BeforeWrite =
    std::function<bool(const ClientBackup &, const QString &,
                       const Registration &, const ConfigFile &, bool)>;
QVariantMap editGatewayClient(const QString &action, const QString &client,
                              const QString &command,
                              const QStringList &arguments, QByteArray *probe,
                              const QString &expectedPath,
                              const QString &selection, const QString &revision,
                              const std::shared_ptr<BackupPolicy> &policy,
                              const BeforeWrite &beforeWrite);

// Preview and confirmation share this plan. Verify the selected preimage
// by replaying its edit, then apply the inverse to the *current* file.
RestorePlan planRestore(const ClientBackup &backup, const QString &id,
                        const ConfigFile &original, const Client &client,
                        Registration &entry) {
  if (backup.Versions.isEmpty())
    return {};
  std::optional<ClientBackup> archived;
  if (!backup.HasSnapshot || id != backup.Versions.first().Id) {
    archived = backup.archive(id);
    if (!archived)
      return {};
  }
  const auto &selected = archived ? *archived : backup;
  const auto &version = selected.Versions.first();
  Registration replay = entry;
  replay.Action = version.Action;
  // Imported snapshots describe the gateway state, not a file the new
  // machine owns. Never replay a foreign command or replace local bytes.
  if (!selected.Portable &&
      ((!original.Exists && !backup.Removed) ||
       replay.edit(selected.Before, client) == "invalid" || !replay.Update))
    return {};

  entry.Action = version.Action == "connect" ? "disconnect" : "connect";
  const auto state = entry.edit(original, client);
  if ((state == "connected" && entry.Action == "connect") ||
      (state == "missing" && entry.Action == "disconnect"))
    return {"unchanged", {}, {}};
  if (state == "invalid" || !entry.Update)
    return {};
  // The live registration can have different group/newline ownership
  // than an older snapshot. Legacy single backups use the replayed marker.
  const auto &marker =
      backup.ConnectedMarker.empty() ? replay.Marker : backup.ConnectedMarker;
  if (!selected.Portable && entry.Action == "disconnect" &&
      entry.Marker != marker)
    return {};

  // Only the latest edit with its exact result still present may restore
  // bytes verbatim. Save the actual marker put back, not the one a fresh
  // insertion would use if the user's other servers now share the group.
  QString operation = entry.Action == "connect" ? "add" : "remove";
  if (!original.Exists) {
    operation = "create";
  } else if (!selected.Portable && !archived &&
             *replay.Update == original.Text) {
    entry.Update = backup.Before.Text;
    entry.Marker = replay.Marker;
    if (!backup.Before.Exists)
      operation = "delete";
  }

  // Bind confirmation to both snapshots and the entire live file,
  // including settings deliberately omitted from the visible diff.
  QCryptographicHash hash(QCryptographicHash::Sha256);
  hash.addData(QByteArray::fromStdString(backup.Digest));
  hash.addData(QByteArray::fromStdString(version.Digest));
  hash.addData(operation.toUtf8());
  hash.addData(QByteArray::fromStdString(original.Text));
  return {"preview", operation, QString::fromLatin1(hash.result().toHex())};
}

// Display the actual gateway command, not a diff of two private profiles.
// Standalone is constructed by Registration from the verified gateway only.
QString gatewayDiff(const Registration &entry, const Client &client) {
  QString text;
  if (client.Format == Syntax::Toml) {
    text = QString::fromStdString(
        binmcp::setupEntryText(SetupClient::Codex, kGatewayServerName,
                               entry.Command, entry.Arguments));
  } else {
    auto config = Json::parse(entry.Standalone.toStdString());
    config.begin()
        .value()
        .at(kGatewayServerName)
        .erase(client.Format == Syntax::OpenCode ? "environment" : "env");
    text = QString::fromStdString(config.dump(2));
  }
  const QString sign = entry.Action == "connect" ? "+ " : "- ";
  return sign + text.trimmed().replace("\n", "\n" + sign);
}

// A batch is a receipt, not another copy of client settings. Only committed
// writes have a preimage id, and it belongs to that client's existing index.
// Resolve paths from the active environment, never from a saved operation.
struct BatchClient {
  QString Id, Status, BackupId;
  qint64 Undone = 0;
};

struct RestoreBatch {
  QString Id;
  qint64 Created = 0;
  QList<BatchClient> Rows;
  bool Interrupted = false;

  QVariantMap summary() const {
    QVariantList clients;
    int updated = 0, undone = 0, skipped = 0, failed = 0, unchanged = 0;
    for (const auto &row : Rows) {
      if (!row.BackupId.isEmpty())
        ++updated;
      else if (row.Status == "unchanged")
        ++unchanged;
      else if (row.Status == "failed")
        ++failed;
      else
        ++skipped;
      if (row.Undone)
        ++undone;
      clients.append(QVariantMap{
          {"id", row.Id},
          {"title", clientNamed(row.Id)->Title},
          {"registration",
           row.BackupId.isEmpty() ? row.Status : QString("restored")},
          {"action", row.BackupId.isEmpty() ? QString{} : row.Status},
          {"undone", row.Undone}});
    }
    return {{"id", Id},
            {"interrupted", Interrupted},
            {"created", Created},
            {"clients", clients},
            {"updated", updated},
            {"undone", undone},
            {"skipped", skipped},
            {"failed", failed},
            {"unchanged", unchanged}};
  }
};

// File presence is part of the identity: an empty file is not a missing file.
std::string fingerprint(const std::string &text, bool exists) {
  if (!exists)
    return "absent";
  return QCryptographicHash::hash(QByteArrayView(text.data(), text.size()),
                                  QCryptographicHash::Sha256)
      .toHex()
      .toStdString();
}

// At most one client is between its verified preview and its commit. The
// journal contains no profile bytes, key material or caller-provided path.
struct PendingChange {
  QString Batch, ClientId, Snapshot, Prior;
  std::string Before, After, PriorDigest;
  bool Undo = false;
};

// The workspace holds agent.lock. A damaged or redirected receipt file
// disables batch writes, not individual recovery or backup management.
struct RestoreHistory {
  QString Path;
  ConfigFile Previous;
  QList<RestoreBatch> Batches;
  std::optional<PendingChange> Pending;

  explicit RestoreHistory(const QString &home)
      : Path(QDir(home).filePath("client-restore-history.json")) {}

  bool load() {
    if (linkedDirectory(Path))
      return false;
    auto raw = readConfig(Path);
    if (!raw)
      return false;
    if (!raw->Exists)
      return true;
    try {
      auto record = transport::parseJson(raw->Text, kMaxStateBytes);
      const auto digest = record.at("sha256").get<std::string>();
      record.erase("sha256");
      const auto &batches = record.at("batches");
      if (record.at("version") != kStorageVersion || !batches.is_array() ||
          batches.size() > kMaxClientRestoreBatches ||
          digest != metadataDigest(record))
        return false;
      QSet<QString> ids;
      if (record.contains("pending")) {
        const auto &p = record.at("pending");
        PendingChange change;
        change.Batch = QString::fromStdString(p.at("batch").get<std::string>());
        change.ClientId =
            QString::fromStdString(p.at("client").get<std::string>());
        change.Snapshot =
            QString::fromStdString(p.at("snapshot").get<std::string>());
        change.Prior = QString::fromStdString(p.at("prior").get<std::string>());
        change.PriorDigest = p.at("priorDigest").get<std::string>();
        change.Before = p.at("before").get<std::string>();
        change.After = p.at("after").get<std::string>();
        change.Undo = p.at("undo").get<bool>();
        if (!validId(change.Batch) || !clientNamed(change.ClientId) ||
            !validId(change.Snapshot) ||
            (!change.Prior.isEmpty() && !validId(change.Prior)) ||
            change.Before == change.After)
          return false;
        Pending = std::move(change);
      }
      for (const auto &item : batches) {
        RestoreBatch batch;
        batch.Id = QString::fromStdString(item.at("id").get<std::string>());
        batch.Created = item.at("created").get<qint64>();
        batch.Interrupted = item.value("interrupted", false);
        const auto &rows = item.at("clients");
        if (!validId(batch.Id) || ids.contains(batch.Id) ||
            batch.Created <= 0 || !rows.is_array() || rows.empty() ||
            rows.size() > std::size(Clients))
          return false;
        ids.insert(batch.Id);
        QSet<QString> seen;
        for (const auto &saved : rows) {
          BatchClient row;
          row.Id = QString::fromStdString(saved.at("id").get<std::string>());
          row.Status =
              QString::fromStdString(saved.at("status").get<std::string>());
          if (!clientNamed(row.Id) || seen.contains(row.Id))
            return false;
          seen.insert(row.Id);
          if (row.Status == "connect" || row.Status == "disconnect") {
            row.BackupId =
                QString::fromStdString(saved.at("backupId").get<std::string>());
            row.Undone = saved.value("undone", qint64{0});
            if (!validId(row.BackupId) || row.Undone < 0)
              return false;
          } else if (row.Status != "skip" && row.Status != "unchanged" &&
                     row.Status != "failed" && row.Status != "not-run" &&
                     row.Status != "uncertain") {
            return false;
          }
          batch.Rows.append(row);
        }
        Batches.append(std::move(batch));
      }
      Previous = std::move(*raw);
      return true;
    } catch (const std::exception &) {
      return false;
    }
  }

  bool save() {
    Json batches = Json::array();
    for (const auto &batch : Batches) {
      Json rows = Json::array();
      for (const auto &row : batch.Rows) {
        Json item{{"id", row.Id.toStdString()},
                  {"status", row.Status.toStdString()}};
        if (!row.BackupId.isEmpty())
          item["backupId"] = row.BackupId.toStdString();
        if (row.Undone)
          item["undone"] = row.Undone;
        rows.push_back(std::move(item));
      }
      batches.push_back({{"id", batch.Id.toStdString()},
                         {"created", batch.Created},
                         {"interrupted", batch.Interrupted},
                         {"clients", std::move(rows)}});
    }
    Json record{{"version", kStorageVersion}, {"batches", std::move(batches)}};
    if (Pending)
      record["pending"] = {{"batch", Pending->Batch.toStdString()},
                           {"client", Pending->ClientId.toStdString()},
                           {"snapshot", Pending->Snapshot.toStdString()},
                           {"prior", Pending->Prior.toStdString()},
                           {"priorDigest", Pending->PriorDigest},
                           {"before", Pending->Before},
                           {"after", Pending->After},
                           {"undo", Pending->Undo}};
    record["sha256"] = metadataDigest(record);
    ConfigFile next{record.dump(), true};
    if (linkedDirectory(Path) || readConfig(Path) != Previous ||
        !ClientBackup::write(Path, next))
      return false;
    Previous = std::move(next);
    return true;
  }
};

// Recovery repairs receipts only. Never replay a gateway edit or write a
// live configuration on startup. Rewind a staged private head only when
// the client still has the exact preimage and the prior archive verifies.
bool reconcile(RestoreHistory &history, const QString &command,
               const QStringList &arguments,
               const std::shared_ptr<BackupPolicy> &policy) {
  if (!history.Pending)
    return true;
  const auto &pending = *history.Pending;
  auto batch =
      std::find_if(history.Batches.begin(), history.Batches.end(),
                   [&](const auto &b) { return b.Id == pending.Batch; });
  if (batch == history.Batches.end() || policy->Locked)
    return false;
  auto row =
      std::find_if(batch->Rows.begin(), batch->Rows.end(),
                   [&](const auto &r) { return r.Id == pending.ClientId; });
  if (row == batch->Rows.end() || row->Undone ||
      (pending.Undo ? row->BackupId.isEmpty() : row->Status != "not-run"))
    return false;
  const auto *client = clientNamed(pending.ClientId);
  const auto path = userConfig(*client);
  const auto label =
      registrationLabel(pending.ClientId, path, command, arguments);
  ClientBackup head(arguments.last(), pending.ClientId, label.toStdString(),
                    policy);
  if (!validClientPath(path) || !head.load())
    return false;
  auto current = readConfig(path);
  if (!current)
    return false;
  const auto actual = fingerprint(current->Text, current->Exists);
  if (head.HasSnapshot && head.Versions.first().Id == pending.Snapshot &&
      head.Versions.first().Restore &&
      fingerprint(head.Before.Text, head.Before.Exists) == pending.Before) {
    if (actual == pending.After) {
      if (pending.Undo)
        row->Undone = head.Versions.first().Created;
      else {
        row->Status = head.Versions.first().Action;
        row->BackupId = pending.Snapshot;
      }
    } else if (actual == pending.Before && !pending.Prior.isEmpty()) {
      ClientBackup previous(arguments.last(), pending.ClientId,
                            label.toStdString(), policy);
      BackupVersion version;
      version.Id = pending.Prior;
      previous.Path = head.archivePath(version);
      if (!previous.load() || !previous.HasSnapshot ||
          previous.Versions.first().Id != pending.Prior ||
          previous.Digest != pending.PriorDigest ||
          readConfig(path) != current || !head.unchanged() ||
          !previous.unchanged() ||
          !ClientBackup::write(head.Path, previous.Previous))
        return false;
      if (previous.unchanged())
        QFile::remove(previous.Path);
    } else if (!pending.Undo) {
      row->Status = "uncertain";
    }
  } else if (!pending.Undo &&
             (actual != pending.Before || head.Digest != pending.PriorDigest)) {
    row->Status = "uncertain";
  }
  batch->Interrupted = true;
  history.Pending.reset();
  return history.save();
}

// Bind the reviewed decisions to the operation as well as to each other.
// The single-client revisions still validate the actual files under lock.
QString restoreRevision(const QStringList &decisions, const QString &undoId) {
  auto list = QJsonArray::fromStringList(decisions);
  if (!undoId.isEmpty())
    list.prepend(undoId);
  return QString::fromLatin1(
      QCryptographicHash::hash(
          QJsonDocument(list).toJson(QJsonDocument::Compact),
          QCryptographicHash::Sha256)
          .toHex());
}

QVariantMap restoreBackups(const QStringList &request, const QString &command,
                           const QStringList &arguments, bool apply,
                           const std::shared_ptr<BackupPolicy> &policy) {
  const QVariantMap blocked{{"registration", "batch-blocked"}};
  const bool undo = request[1] == "undo";
  const auto undoId = undo ? request.value(2) : QString{};
  const int start = (apply ? 3 : 2) + (undo ? 1 : 0);
  const int stride = apply ? 4 : 3;
  auto selection = request.mid(start);
  if (apply && (selection.isEmpty() ||
                request[start - 1] != restoreRevision(selection, undoId)))
    return blocked;

  RestoreHistory history(arguments.last());
  if (policy->Locked ||
      ((apply || undo) && (!history.load() || history.Pending)))
    return blocked;
  // Build undo from the persisted successes, not caller-supplied versions
  // or positions in a history that may have been pruned since the restore.
  QMap<QString, BatchClient *> eligible;
  if (undo) {
    const auto selected =
        apply ? QStringList{} : std::exchange(selection, QStringList{});
    auto batch = std::find_if(history.Batches.begin(), history.Batches.end(),
                              [&](const auto &b) { return b.Id == undoId; });
    if (batch == history.Batches.end())
      return blocked;
    for (auto &row : batch->Rows) {
      if (row.BackupId.isEmpty() || row.Undone)
        continue;
      eligible.insert(row.Id, &row);
      if (!apply && (selected.isEmpty() || selected.contains(row.Id)))
        selection << row.Id << userConfig(*clientNamed(row.Id)) << row.BackupId;
    }
    if (!selected.isEmpty() && selection.size() != selected.size() * stride)
      return blocked;
  }

  // Reject malformed requests before any write. A conflict with an actual
  // profile, including a path that no longer resolves, affects only its row.
  if (selection.isEmpty() || selection.size() % stride)
    return blocked;
  QSet<QString> seen;
  for (qsizetype i = 0; i < selection.size(); i += stride) {
    const auto &id = selection[i];
    if (!clientNamed(id) || seen.contains(id) || selection[i + 2].isEmpty() ||
        (!undo && !QDir::isAbsolutePath(selection[i + 1])) ||
        (undo && (!eligible.contains(id) ||
                  eligible[id]->BackupId != selection[i + 2])))
      return blocked;
    seen.insert(id);
  }

  bool journalFailed = false;
  if (apply && !undo) {
    RestoreBatch completed;
    completed.Id = newId();
    completed.Created = QDateTime::currentMSecsSinceEpoch();
    for (qsizetype i = 0; i < selection.size(); i += stride)
      completed.Rows.append(BatchClient{selection[i], "not-run", {}});
    history.Batches.prepend(std::move(completed));
    if (history.Batches.size() > kMaxClientRestoreBatches)
      history.Batches.removeLast();
  }
  QStringList decisions;
  QVariantList rows;
  int changes = 0, skipped = 0, unchanged = 0, failed = 0;
  const QString action = undo ? (apply ? "undo" : "preview-undo")
                              : (apply ? "restore" : "preview");
  for (qsizetype i = 0; i < selection.size(); i += stride) {
    const auto &id = selection[i];
    const auto &path = selection[i + 1];
    const auto &version = selection[i + 2];
    const QString decision = apply ? selection[i + 3] : QString{};
    QVariantMap row;
    if (journalFailed) {
      row.insert("registration", "not-run");
    } else if (apply && (decision == "skip" || decision == "unchanged" ||
                         decision == "superseded")) {
      // Never act on an entry that became eligible after the preview.
      row.insert("registration", decision);
    } else {
      const auto prepare = [&](const ClientBackup &backup,
                               const QString &snapshot,
                               const Registration &entry,
                               const ConfigFile &original, bool removing) {
        history.Pending = PendingChange{
            undo ? undoId : history.Batches.first().Id,
            id,
            snapshot,
            backup.HasSnapshot ? backup.Versions.first().Id : QString{},
            fingerprint(original.Text, original.Exists),
            fingerprint(*entry.Update, !removing),
            backup.Digest,
            undo};
        journalFailed = !history.save();
        return !journalFailed;
      };
      row = editGatewayClient(action, id, command, arguments, nullptr, path,
                              version, decision, policy, prepare);
    }
    const auto status = row.value("registration").toString();
    if (!apply) {
      const auto pin = status == "preview" ? row.take("revision").toString()
                       : status == "unchanged" || status == "superseded"
                           ? status
                           : QString("skip");
      decisions << id << path << version << pin;
    }
    const auto backupId = row.take("backupId").toString();
    QString outcome;
    if (status == "preview" || !backupId.isEmpty()) {
      ++changes;
      outcome = row.value("action").toString();
      if (undo && apply)
        eligible[id]->Undone = QDateTime::currentMSecsSinceEpoch();
    } else if (status == "unchanged") {
      ++unchanged;
      outcome = "unchanged";
    } else if (status == "unavailable" || status == "backup-failed") {
      ++failed;
      outcome = "failed";
    } else {
      ++skipped;
      outcome = "skip";
    }
    if (apply && !undo)
      history.Batches.first().Rows[i / stride] =
          BatchClient{id, outcome, backupId};
    row.insert("id", id);
    row.insert("versionId", version);
    row.insert("path", path);
    row.insert("title", clientNamed(id)->Title);
    rows.append(row);
  }
  QVariantMap result{{"clients", rows},    {"restore", true},
                     {"undo", undo},       {"unchanged", unchanged},
                     {"skipped", skipped}, {"failed", failed}};
  if (apply) {
    result.insert("registration", "batch-applied");
    result.insert("updated", changes);
    if (history.Pending) {
      history.Pending.reset();
      if (journalFailed || !history.save())
        result.insert("historyUnavailable", true);
      else if (changes)
        result.insert("batchId", undo ? undoId : history.Batches.first().Id);
    }
  } else {
    result.insert("registration", "batch-preview");
    result.insert("changes", changes);
    result.insert("decisions", decisions);
    result.insert("revision", restoreRevision(decisions, undoId));
  }
  return result;
}
} // namespace

void recoverGatewayBackups(const QString &home) {
  RestoreHistory history(home);
  if (history.load() && history.Pending)
    reconcile(history, QCoreApplication::applicationFilePath(),
              {"gateway", "--stdio", "--data-dir", home},
              std::make_shared<BackupPolicy>(home));
}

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
                                const QString &expectedPath,
                                const QString &selection,
                                const QString &revision) {
  return editGatewayClient(
      action, client, command, arguments, probe, expectedPath, selection,
      revision,
      action == "status" ? nullptr
                         : std::make_shared<BackupPolicy>(arguments.last()),
      {});
}

namespace {
QVariantMap editGatewayClient(const QString &action, const QString &client,
                              const QString &command,
                              const QStringList &arguments, QByteArray *probe,
                              const QString &expectedPath,
                              const QString &selection, const QString &revision,
                              const std::shared_ptr<BackupPolicy> &policy,
                              const BeforeWrite &beforeWrite) {
  const auto *target = clientNamed(client);
  if (!target)
    return {
        {"error", QCoreApplication::translate("neverd::harness::ToolCatalog",
                                              "Unsupported gateway client.")}};
  QString path;
  auto result = [&](const QString &status) {
    return QVariantMap{{"registration", status}, {"path", path}};
  };
  try {
    path = userConfig(*target);
    if (!validClientPath(path) ||
        (!expectedPath.isEmpty() && path != expectedPath))
      return result("invalid");
    const bool undo = action == "preview-undo" || action == "undo";
    const bool preview = action == "preview" || action == "preview-undo";
    const bool restoring = preview || action == "restore" || undo;
    Registration entry;
    entry.Action = action;
    entry.Command = command.toStdString();
    for (const auto &arg : arguments)
      entry.Arguments.push_back(arg.toStdString());
    entry.Label =
        registrationLabel(client, path, command, arguments).toStdString();
    ClientBackup backup(arguments.last(), client, entry.Label, policy);
    // A redirected backup directory is a storage failure, not a request
    // to unlock a key. Preserve the action's existing failure/no-op result.
    if (policy &&
        (policy->Retiring || (policy->Locked && policy->Record.Exists)))
      return result("backup-locked");
    if (action == "history") {
      if (!backup.load())
        return result("restore-blocked");
      return {{"versions", backup.summaries()},
              {"retention", backup.Retention},
              {"maxRetention", kMaxClientBackupVersions},
              {"revision", QString::fromStdString(backup.Digest)}};
    }

    // The workspace already holds agent.lock for this data directory.
    // Editing its private history needs no lock or write in the client tree.
    if (action == "set-retention" || action == "delete-backup" ||
        action == "clear-old") {
      if (!backup.load() || !backup.Previous.Exists ||
          revision != QString::fromStdString(backup.Digest))
        return result("history-blocked");
      const auto edit = backup.planHistory(action, selection);
      return result(edit ? backup.applyHistory(*edit)
                         : QString("history-blocked"));
    }

    QLockFile lock(path + ".neverd.lock");
    // Age alone cannot establish that an existing sidecar is our lock.
    lock.setStaleLockTime(0);
    if (restoring && !preview && !QFileInfo(path).dir().exists()) {
      // A new device need not have the client's parent directory yet.
      // Only create it after confirming a still-valid create preview.
      const auto review = editGatewayClient(undo ? "preview-undo" : "preview",
                                            client, command, arguments, nullptr,
                                            path, selection, {}, policy, {});
      if (review.value("operation") != "create" ||
          review.value("revision") != revision ||
          !QDir().mkpath(QFileInfo(path).absolutePath()))
        return result("restore-blocked");
    }
    if (action == "connect" && !QDir().mkpath(QFileInfo(path).absolutePath()))
      return result("unavailable");
    if (action == "disconnect" && !QFileInfo(path).dir().exists())
      return result("missing");
    if (action != "status" && !preview &&
        (QFileInfo(lock.fileName()).isSymLink() || !lock.tryLock()))
      return result("unavailable");
    const auto original = readConfig(path);
    if (!original)
      return result("invalid");

    bool removing = false;
    if (restoring) {
      if (!backup.load())
        return result("restore-blocked");
      // Only the exact preimage of the last successful gateway edit is
      // eligible for Undo. A later disconnect/reconnect can look identical.
      // History-only changes and unrelated client preferences are fine.
      if (undo && (!backup.HasSnapshot || !backup.Versions.first().Restore ||
                   backup.Versions.first().Id != selection))
        return result("superseded");
      const auto plan =
          planRestore(backup, selection, *original, *target, entry);
      if (plan.Status != "preview")
        return result(preview ? plan.Status : QString("restore-blocked"));
      if (preview)
        return {{"registration", plan.Status},
                {"operation", plan.Operation},
                {"diff", gatewayDiff(entry, *target)},
                {"revision", plan.Revision}};
      if (revision != plan.Revision)
        return result("restore-blocked");
      removing = plan.Operation == "delete";
    } else {
      const auto state = entry.edit(*original, *target);
      if (state == "invalid")
        return result(state);
      if (probe)
        *probe = entry.Standalone;
      if (!entry.Update) {
        if (action == "connect" && state != "conflict")
          return result("existing");
        return result(state);
      }
    }

    QSaveFile file(path);
    if (removing) {
      // Unlike QSaveFile, unlink only needs a writable parent on Unix.
      const QFileInfo existing(path);
      if (!existing.permission(QFile::WriteOwner) || !existing.isWritable())
        return result("unavailable");
    } else {
      const auto &updated = *entry.Update;
      const auto size = static_cast<qint64>(updated.size());
      if (size > kMaxStateBytes || !file.open(QIODevice::WriteOnly) ||
          (!original->Exists &&
           !file.setPermissions(QFileDevice::ReadOwner |
                                QFileDevice::WriteOwner)) ||
          file.write(updated.data(), size) != size)
        return result("unavailable");
    }
    const auto backupId = newId();
    if ((!restoring && !backup.load()) ||
        (beforeWrite &&
         !beforeWrite(backup, backupId, entry, *original, removing)) ||
        !backup.save(backupId, *original, entry, restoring, removing))
      return result("backup-failed");

    // Other applications don't take our lock. Recheck immediately before
    // replacing or removing anything, including after saving the backup.
    if (userConfig(*target) != path || linkedDirectory(path) ||
        readConfig(path) != original ||
        !(removing ? QFile::remove(path) : file.commit()))
      return result(backup.rollback() ? "unavailable" : "backup-failed");
    const bool pruned = backup.prune();
    if (restoring) {
      auto saved = result(pruned ? "restored" : "history-retained");
      saved.insert("backupId", backupId);
      saved.insert("action", entry.Action);
      return saved;
    }
    if (!pruned)
      return result("history-retained");
    return result(action == "disconnect" ? "removed" : "added");
  } catch (const std::exception &) {
    // Neither parser diagnostics nor client settings belong on the wire.
    return result("invalid");
  }
}

} // namespace

QVariantMap gatewayBackups(const QStringList &request, const QString &command,
                           const QStringList &arguments) {
  const auto action = request.value(0);
  const auto &home = arguments.last();
  const bool encrypt = action == "encrypt-backups";
  const bool overview = encrypt || action == "backup-overview";
  const bool apply = action == "apply-backups";
  const auto choice = request.value(1);
  const bool recover = action == "recover-backups";
  const auto policy =
      std::make_shared<BackupPolicy>(home, recover ? choice : QString{});
  if (!overview && !apply && action != "preview-backups") {
    const QVariantMap blocked{{"registration", "key-blocked"}};
    if (policy->Locked || !policy->Record.Exists)
      return blocked;
    try {
      if (recover)
        return request.size() == 2 && !choice.isEmpty() &&
                       recoverBackupKey(home, policy)
                   ? QVariantMap{{"registration", "key-recovered"}}
                   : blocked;
      if (action == "resume-rotation")
        return request.size() == 1 && completeRotation(home, policy)
                   ? QVariantMap{{"registration", "rotated"}}
                   : blocked;
      if (policy->Retiring)
        return blocked;
      const auto profiles = activeProfiles(command, arguments);
      if (action == "preview-import" || action == "import-backups")
        return transferBackups(request, home, profiles, policy);
      if (request.size() != 2)
        return blocked;
      if (action == "export-backups")
        return exportBackups(home, choice, profiles, policy)
                   ? QVariantMap{{"registration", "exported"}}
                   : blocked;
      const bool rotate = action == "rotate-backups";
      if ((rotate || action == "create-backup-key") &&
          issueBackupKey(home, choice, profiles, rotate, policy))
        return {{"registration", rotate ? "rotated" : "key-created"}};
    } catch (const std::exception &) {
      // Never include authenticated input, paths or system errors in replies.
      return blocked;
    }
    return blocked;
  }
  if (encrypt &&
      (request.size() != 1 || !encryptBackups(command, arguments, policy)))
    return {{"registration", "encryption-blocked"}};
  if (!overview && (choice == "restore" || choice == "undo"))
    return restoreBackups(request, command, arguments, apply, policy);
  const bool clear = choice == "clear-old";
  const QVariantMap blocked{{"registration", "batch-blocked"}};
  QMap<QString, QString> selected;
  if (overview) {
    if (request.size() != 1)
      return blocked;
  } else {
    // Each pair pins a displayed registration, including an empty history
    // whose path could change before the first backup.
    const auto start = apply ? 3 : 2;
    if (request.size() <= start || (request.size() - start) % 2)
      return blocked;
    for (qsizetype i = start; i < request.size(); i += 2) {
      if (selected.contains(request[i]))
        return blocked;
      selected.insert(request[i], request[i + 1]);
    }
  }

  RestoreHistory history(arguments.last());
  const bool available = overview && history.load() &&
                         reconcile(history, command, arguments, policy);
  struct Pending {
    ClientBackup Backup;
    HistoryEdit Edit;
  };
  std::vector<Pending> pending;
  QCryptographicHash revision(QCryptographicHash::Sha256);
  revision.addData(choice.toUtf8());
  QVariantList rows;
  int deleted = 0, changes = 0;
  qint64 bytes = 0, count = 0, savings = 0;
  for (const auto &client : Clients) {
    const QString id = client.Id;
    if (!overview && !selected.contains(id))
      continue;
    QVariantMap row{{"id", id}, {"title", client.Title}};
    const auto path = userConfig(client);
    const auto label = registrationLabel(id, path, command, arguments);
    ClientBackup backup(arguments.last(), id, label.toStdString(), policy);
    const auto size = validClientPath(path) && backup.load()
                          ? backup.storageBytes()
                          : std::nullopt;
    if (!size) {
      if (!overview)
        return blocked;
      row.insert("available", false);
      rows.append(row);
      continue;
    }
    const auto stamp = QCryptographicHash::hash(
                           label + QByteArray::fromStdString(backup.Digest) +
                               QByteArray::number(*size),
                           QCryptographicHash::Sha256)
                           .toHex();
    row.insert("available", true);
    row.insert("revision", QString::fromLatin1(stamp));
    row.insert("bytes", *size);
    row.insert("count", backup.Versions.size());
    row.insert("retention", backup.Retention);
    row.insert("latest",
               backup.Versions.isEmpty() ? 0 : backup.Versions.first().Created);
    count += backup.Versions.size();
    bytes += *size;
    if (overview) {
      row.insert("path", path);
      row.insert("versions", backup.summaries());
    } else {
      if (selected.take(id) != QString::fromLatin1(stamp))
        return blocked;
      revision.addData(stamp);
      std::optional<HistoryEdit> edit = HistoryEdit{};
      if (!clear || backup.Versions.size() > 1) {
        edit = backup.planHistory(clear ? "clear-old" : "set-retention",
                                  clear ? backup.Versions.first().Id : choice);
        if (!edit)
          return blocked;
      }
      const auto removed = edit->Expired.size();
      row.insert("remaining", backup.Versions.size() - removed);
      row.insert("newRetention", clear ? backup.Retention : choice.toInt());
      row.insert("changed", edit->Next.Exists);
      deleted += static_cast<int>(removed);
      if (edit->Next.Exists) {
        ++changes;
        // Include the change in the serialized index, not just the payloads.
        const auto delta = edit->ExpiredBytes +
                           static_cast<qint64>(backup.Previous.Text.size()) -
                           static_cast<qint64>(edit->Next.Text.size());
        row.insert("freedBytes", std::max<qint64>(0, delta));
        savings += delta;
        if (apply) {
          backup.Before = {};
          pending.push_back({std::move(backup), std::move(*edit)});
        }
      }
    }
    rows.append(row);
  }

  if (!selected.isEmpty())
    return blocked;
  if (overview) {
    QVariantList batches;
    if (available)
      for (const auto &batch : history.Batches)
        batches.append(batch.summary());
    QVariantMap report{{"clients", rows},
                       {"encrypted", policy->Record.Exists},
                       {"recovery", policy->Metadata.contains("wrapped")},
                       {"rotating", bool(policy->Retiring)},
                       {"locked", policy->Locked && policy->Record.Exists},
                       {"batches", batches},
                       {"historyUnavailable", !available},
                       {"count", count},
                       {"bytes", bytes},
                       {"maxRetention", kMaxClientBackupVersions},
                       {"defaultRetention", kDefaultClientBackupVersions}};
    if (encrypt)
      report.insert("registration", "encrypted");
    return report;
  }
  const auto token = QString::fromLatin1(revision.result().toHex());
  if (!apply)
    return {{"registration", "batch-preview"},
            {"clients", rows},
            {"deleted", deleted},
            {"changes", changes},
            {"freedBytes", std::max<qint64>(0, savings)},
            {"revision", token}};
  if (request[2] != token)
    return blocked;

  // All selected indexes and deletion candidates passed preflight before
  // the first write. Each replacement is atomic, not the batch as a whole.
  int updated = 0;
  for (const auto &change : pending) {
    if (change.Backup.applyHistory(change.Edit) != "history-updated")
      return {{"registration", "batch-incomplete"}, {"updated", updated}};
    ++updated;
  }
  return {{"registration", "batch-applied"}, {"updated", updated}};
}

QVariantList gatewayClients(const QString &command,
                            const QStringList &arguments) {
  QVariantList rows;
  for (const auto &client : Clients) {
    QByteArray probe;
    auto row =
        manageGatewayClient("status", client.Id, command, arguments, &probe);
    const auto path = row.value("path").toString();
    if (!path.isEmpty()) {
      ClientBackup backup(
          arguments.last(), client.Id,
          registrationLabel(client.Id, path, command, arguments).toStdString());
      row.insert("hasHistory", !linkedDirectory(backup.Path) &&
                                   QFileInfo::exists(backup.Path));
    }
    row.insert("testable", !probe.isEmpty());
    row.insert("id", client.Id);
    row.insert("title", client.Title);
    rows.append(row);
  }
  return rows;
}
} // namespace neverd::harness
