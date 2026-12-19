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
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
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
    const QUuid uuid(Id);
    return !uuid.isNull() && uuid.toString(QUuid::WithoutBraces) == Id &&
           Created > 0 && (Action == "connect" || Action == "disconnect");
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

struct ClientBackup {
  QString Path;
  std::string Label;
  ConfigFile Previous, Before;
  QList<BackupVersion> Versions;
  int Retention = kDefaultClientBackupVersions;
  std::string Digest;
  bool HasSnapshot = false;
  std::string ConnectedMarker;
  bool Removed = false;

  ClientBackup(const QString &home, const QString &client,
               const std::string &label)
      : Path(QDir(home).filePath("client-backups/" + client + "-" +
                                 QString::fromStdString(label) + ".json")),
        Label(label) {}

  static std::string checksum(const Json &record) {
    return QCryptographicHash::hash(QByteArray::fromStdString(record.dump()),
                                    QCryptographicHash::Sha256)
        .toHex()
        .toStdString();
  }

  bool load() {
    if (linkedDirectory(Path))
      return false;
    auto raw = readConfig(Path, kMaxClientBackupBytes);
    if (!raw)
      return false;
    if (!raw->Exists)
      return true;
    try {
      auto record = transport::parseJson(raw->Text, kMaxClientBackupBytes);
      HasSnapshot = !record.value("indexOnly", false);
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
          record.at("registration") != Label || Digest != checksum(record))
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

  std::optional<ClientBackup> archive(const QString &id) const {
    for (const auto &version : Versions) {
      if (version.Id != id)
        continue;
      ClientBackup archived;
      archived.Path = archivePath(version);
      archived.Label = Label;
      if (archived.load() && archived.HasSnapshot &&
          archived.Versions.first().Id == version.Id &&
          archived.Versions.first().Digest == version.Digest)
        return archived;
    }
    return std::nullopt;
  }

  static bool write(const QString &path, const ConfigFile &record) {
    if (!record.Exists)
      return QFile::remove(path);
    const auto permissions = QFile::ReadOwner | QFile::WriteOwner;
    QSaveFile file(path);
    const auto size = static_cast<qint64>(record.Text.size());
    return QDir().mkpath(QFileInfo(path).absolutePath(),
                         permissions | QFile::ExeOwner) &&
           file.open(QIODevice::WriteOnly) &&
           file.setPermissions(permissions) &&
           file.write(record.Text.data(), size) == size && file.commit();
  }

  static ConfigFile encode(Json record, int retention,
                           const QList<BackupVersion> &archives) {
    Json history = Json::array();
    for (const auto &version : archives)
      history.push_back(version.indexEntry());
    record["retention"] = retention;
    record["history"] = std::move(history);
    record.erase("sha256");
    record["sha256"] = checksum(record);
    return {record.dump(), true};
  }

  bool unchanged() const {
    return !linkedDirectory(Path) &&
           readConfig(Path, kMaxClientBackupBytes) == Previous;
  }

  bool save(const ConfigFile &original, const Registration &entry,
            bool restoring, bool removing) const {
    Json record{
        {"version", kStorageVersion},
        {"registration", Label},
        {"id",
         QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()},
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
      record = transport::parseJson(Previous.Text, kMaxClientBackupBytes);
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

// Preview and confirmation share this plan. Verify the selected preimage
// by replaying its edit, then apply the inverse to the *current* file.
RestorePlan planRestore(const ClientBackup &backup, const QString &id,
                        const ConfigFile &original, const Client &client,
                        Registration &entry) {
  if (backup.Versions.isEmpty() || (!original.Exists && !backup.Removed))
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
  if (replay.edit(selected.Before, client) == "invalid" || !replay.Update)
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
  if (entry.Action == "disconnect" && entry.Marker != marker)
    return {};

  // Only the latest edit with its exact result still present may restore
  // bytes verbatim. Save the actual marker put back, not the one a fresh
  // insertion would use if the user's other servers now share the group.
  QString operation = entry.Action == "connect" ? "add" : "remove";
  if (!original.Exists) {
    operation = "create";
  } else if (!archived && *replay.Update == original.Text) {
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

// Bind the exact list of reviewed decisions, including skips. The individual
// restore revisions, not this batch checksum, validate the live files.
QString restoreRevision(const QStringList &decisions) {
  const QJsonDocument document(QJsonArray::fromStringList(decisions));
  return QString::fromLatin1(
      QCryptographicHash::hash(document.toJson(QJsonDocument::Compact),
                               QCryptographicHash::Sha256)
          .toHex());
}

QVariantMap restoreBackups(const QStringList &request, const QString &command,
                           const QStringList &arguments, bool apply) {
  const QVariantMap blocked{{"registration", "batch-blocked"}};
  const int start = apply ? 3 : 2;
  const int stride = apply ? 4 : 3;
  if (request.size() <= start || (request.size() - start) % stride ||
      (apply && request[2] != restoreRevision(request.mid(start))))
    return blocked;
  // Reject a malformed selection before writing any client. A conflict
  // with a real profile, in contrast, affects only that row.
  QSet<QString> seen;
  for (qsizetype i = start; i < request.size(); i += stride) {
    if (!clientNamed(request[i]) || seen.contains(request[i]) ||
        !QDir::isAbsolutePath(request[i + 1]) || request[i + 2].isEmpty())
      return blocked;
    seen.insert(request[i]);
  }

  QStringList decisions;
  QVariantList rows;
  int changes = 0, skipped = 0, unchanged = 0, failed = 0;
  for (qsizetype i = start; i < request.size(); i += stride) {
    const auto &id = request[i];
    const auto &path = request[i + 1];
    const auto &version = request[i + 2];
    const QString decision = apply ? request[i + 3] : QString{};
    QVariantMap row;
    if (apply && (decision == "skip" || decision == "unchanged")) {
      // Never act on an entry that became eligible after the preview.
      row.insert("registration", decision);
    } else {
      row = manageGatewayClient(apply ? "restore" : "preview", id, command,
                                arguments, nullptr, path, version, decision);
    }
    const auto status = row.value("registration").toString();
    if (!apply) {
      decisions << id << path << version
                << (status == "preview"     ? row.take("revision").toString()
                    : status == "unchanged" ? "unchanged"
                                            : "skip");
    }
    if (status == "preview" || status == "restored" ||
        status == "history-retained")
      ++changes;
    else if (status == "unchanged")
      ++unchanged;
    else if (status == "unavailable" || status == "backup-failed")
      ++failed;
    else
      ++skipped;
    row.insert("id", id);
    row.insert("versionId", version);
    row.insert("path", path);
    row.insert("title", clientNamed(id)->Title);
    rows.append(row);
  }
  QVariantMap result{{"clients", rows},
                     {"restore", true},
                     {"unchanged", unchanged},
                     {"skipped", skipped},
                     {"failed", failed}};
  if (apply) {
    result.insert("registration", "batch-applied");
    result.insert("updated", changes);
  } else {
    result.insert("registration", "batch-preview");
    result.insert("changes", changes);
    result.insert("decisions", decisions);
    result.insert("revision", restoreRevision(decisions));
  }
  return result;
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
                                const QString &expectedPath,
                                const QString &selection,
                                const QString &revision) {
  const auto *target = clientNamed(client);
  if (!target)
    return {{"error", "Unsupported gateway client."}};
  QString path;
  auto result = [&](const QString &status) {
    return QVariantMap{{"registration", status}, {"path", path}};
  };
  try {
    path = userConfig(*target);
    if (!validClientPath(path) ||
        (!expectedPath.isEmpty() && path != expectedPath))
      return result("invalid");
    const bool preview = action == "preview";
    const bool restoring = preview || action == "restore";
    Registration entry;
    entry.Action = action;
    entry.Command = command.toStdString();
    for (const auto &arg : arguments)
      entry.Arguments.push_back(arg.toStdString());
    entry.Label =
        registrationLabel(client, path, command, arguments).toStdString();
    ClientBackup backup(arguments.last(), client, entry.Label);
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
    if ((!restoring && !backup.load()) ||
        !backup.save(*original, entry, restoring, removing))
      return result("backup-failed");

    // Other applications don't take our lock. Recheck immediately before
    // replacing or removing anything, including after saving the backup.
    if (userConfig(*target) != path || linkedDirectory(path) ||
        readConfig(path) != original ||
        !(removing ? QFile::remove(path) : file.commit()))
      return result(backup.rollback() ? "unavailable" : "backup-failed");
    if (!backup.prune())
      return result("history-retained");
    if (restoring)
      return result("restored");
    return result(action == "disconnect" ? "removed" : "added");
  } catch (const std::exception &) {
    // Neither parser diagnostics nor client settings belong on the wire.
    return result("invalid");
  }
}

QVariantMap gatewayBackups(const QStringList &request, const QString &command,
                           const QStringList &arguments) {
  const bool overview = request.first() == "backup-overview";
  const bool apply = request.first() == "apply-backups";
  const auto choice = request.value(1);
  if (!overview && choice == "restore")
    return restoreBackups(request, command, arguments, apply);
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
    ClientBackup backup(arguments.last(), id, label.toStdString());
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
  if (overview)
    return {{"clients", rows},
            {"count", count},
            {"bytes", bytes},
            {"maxRetention", kMaxClientBackupVersions},
            {"defaultRetention", kDefaultClientBackupVersions}};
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
