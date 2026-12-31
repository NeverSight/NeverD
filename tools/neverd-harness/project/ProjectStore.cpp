//===- ProjectStore.cpp - Harness project persistence
//-----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Own validation and atomic UTF-8 storage of application state. Binary inputs
/// remain at their original locations; no ND database is created by this layer.
//===----------------------------------------------------------------------===//

#include "ProjectStore.h"

#include "Config.h"
#include "ConversationInput.h"
#include "EvidenceStore.h"
#include "MemoryStore.h"
#include "common/DocumentKind.h"
#include "common/ScriptInput.h"
#include "platform/AppPaths.h"

#include "neverd/support/ProjectFiles.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QList>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ProjectStore)
};

QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

bool foreignAbsolutePath(const QString &path) {
#ifdef Q_OS_WIN
  return path.startsWith('/') && !path.startsWith("//");
#else
  return (path.size() >= 3 && path[0].isLetter() && path[1] == ':' &&
          (path[2] == '/' || path[2] == '\\')) ||
         path.startsWith("\\\\");
#endif
}

bool validId(const QJsonValue &value) {
  const QString text = value.toString();
  return !QUuid(text).isNull() &&
         QUuid(text).toString(QUuid::WithoutBraces) == text;
}

QJsonObject memoryDocument(const AnalysisObject &object,
                           const QJsonArray &records) {
  return {{"version", kStorageVersion},
          {"kind", "neverd-object-memory"},
          {"sha256", object.Sha256},
          {"objectName", object.Name},
          {"records", records}};
}
} // namespace

bool ProjectStore::validHash(const QJsonValue &value) {
  static const QRegularExpression pattern(
      QRegularExpression::anchoredPattern("[a-f0-9]{64}"));
  return value.isString() && pattern.match(value.toString()).hasMatch();
}

QString ProjectStore::stateDirectory(const QString &directory) {
  const QDir root(directory);
  const auto current = root.filePath(".nd-harness");
  const auto legacy = root.filePath(".nd-agent");
  return !QFileInfo::exists(current) && QFileInfo::exists(legacy) ? legacy
                                                                  : current;
}

QString ProjectStore::stateDirectory(const Project &project) {
  return stateDirectory(project.Directory);
}

bool ProjectStore::deleteState(const QString &directory) {
  const QString state = stateDirectory(Project{{}, {}, directory, {}});
  const QFileInfo info(state);
  // A link in its place is left alone: following it would delete what it
  // points at, which is not in this folder.
  if (info.isSymLink() || info.isJunction())
    return false;
  if (!info.exists())
    return true;
  return info.isDir() && QDir(state).removeRecursively();
}

QString ProjectStore::objectDirectory(const Project &project,
                                      const AnalysisObject &object) {
  return QDir(stateDirectory(project)).filePath("objects/" + object.Id);
}

QString ProjectStore::reportPath(const QString &runId,
                                 const QString &reportId) {
  return "reports/" + runId + "-" + reportId + ".md";
}

QJsonObject ProjectStore::reportReceipt(const QString &id,
                                        const QByteArray &bytes) {
  return {{"id", id},
          {"bytes", bytes.size()},
          {"sha256", QString::fromLatin1(QCryptographicHash::hash(
                                             bytes, QCryptographicHash::Sha256)
                                             .toHex())}};
}

bool ProjectStore::verifyReport(const QString &directory, const QString &runId,
                                const QJsonObject &pending,
                                QString &verifiedPath, QString &error) {
  verifiedPath.clear();
  const auto id = pending.value("id");
  const auto size = pending.value("bytes").toInteger(-1);
  if (directory.isEmpty() || !validId(runId) || !validId(id) ||
      !validHash(pending.value("sha256")) || size <= 0 ||
      size > kMaxStateBytes) {
    error = Text::tr("Invalid pending report.");
    return false;
  }
  // Never take a filesystem path from the interrupted tool or the model.
  const auto path = reportPath(runId, id.toString());
  const QFileInfo file(QDir(directory).filePath(path));
  const QFileInfo parent(file.absolutePath());
  if (parent.isSymLink() || parent.isJunction() || file.isSymLink() ||
      file.isJunction()) {
    error = Text::tr("Cannot recover a linked report: %1").arg(path);
    return false;
  }
  if (!file.exists())
    return true;
  if (!file.isFile() || file.size() != size ||
      fingerprint(file.absoluteFilePath()).Sha256 !=
          pending["sha256"].toString()) {
    error =
        Text::tr("The interrupted report does not match the saved write: %1. "
                 "Check the file before continuing.")
            .arg(path);
    return false;
  }
  verifiedPath = path;
  return true;
}

bool ProjectStore::readJson(const QString &path, QJsonObject &value,
                            QString &error, bool optional, QByteArray *digest) {
  value = {};
  if (digest)
    digest->clear();
  if (optional && !QFileInfo::exists(path))
    return true;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    error = Text::tr("Cannot read %1: %2").arg(path, file.errorString());
    return false;
  }
  if (file.size() > kMaxStateBytes) {
    error = Text::tr("State file exceeds %1 bytes: %2")
                .arg(kMaxStateBytes)
                .arg(path);
    return false;
  }
  QJsonParseError parse;
  const auto bytes = file.readAll();
  const auto document = QJsonDocument::fromJson(bytes, &parse);
  if (parse.error != QJsonParseError::NoError || !document.isObject()) {
    error = Text::tr("Invalid JSON state file %1: %2")
                .arg(path, parse.errorString());
    return false;
  }
  value = document.object();
  if (digest)
    *digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
  return true;
}

namespace {
bool writeState(const QString &path, const QByteArray &bytes, QString &error,
                QByteArray *digest = nullptr) {
  if (bytes.size() > kMaxStateBytes) {
    error = Text::tr("State exceeds %1 bytes; the existing file was not "
                     "overwritten.")
                .arg(kMaxStateBytes);
    return false;
  }
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    error = Text::tr("Cannot create directory: %1")
                .arg(QFileInfo(path).absolutePath());
    return false;
  }
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() ||
      !file.commit()) {
    error = Text::tr("Cannot save %1: %2").arg(path, file.errorString());
    return false;
  }
  if (digest)
    *digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
  return true;
}

// Conversation v2 is an atomic index plus the mutable tail. Immutable
// prefix parts are local to this chat. Older clients must reject the index
// rather than mistaking the tail for the entire conversation.
constexpr int kSegmentedVersion = 2;
// A v3 index keeps alternate continuations ahead of the live transcript on
// disk. The count table lets the same segment limits, atomic commit and
// cleanup cover every version. Never expose that flattened stream to a client.
constexpr int kReplyVersion = 3;
QJsonObject encodeReplies(QJsonObject conversation) {
  const auto groups = conversation.take("replyVersions").toObject();
  if (groups.isEmpty())
    return conversation;
  QJsonArray rows, index;
  for (auto it = groups.begin(); it != groups.end(); ++it) {
    const auto group = it.value().toObject();
    QJsonArray lengths;
    for (const auto &choice : group["versions"].toArray()) {
      const auto suffix = choice.toArray();
      lengths.append(suffix.size());
      for (const auto &row : suffix)
        rows.append(row);
    }
    index.append(QJsonObject{
        {"id", it.key()}, {"current", group["current"]}, {"lengths", lengths}});
  }
  for (const auto &row : conversation.value("messages").toArray())
    rows.append(row);
  conversation["messages"] = rows;
  conversation["replyIndex"] = index;
  conversation["version"] = kReplyVersion;
  return conversation;
}

bool decodeReplies(QJsonObject &conversation) {
  const auto index = conversation.take("replyIndex").toArray();
  const auto rows = conversation.value("messages").toArray();
  if (index.isEmpty())
    return false;
  QSet<QString> ids;
  for (const auto &row : rows) {
    const auto id = row.toObject()["id"].toString();
    if (ids.contains(id))
      return false;
    ids.insert(id);
  }
  // A later turn may itself have alternatives. Its active question can
  // live in a saved continuation until the earlier answer is selected.
  QJsonObject groups;
  qsizetype offset = 0;
  const auto extract = [&](qsizetype length, bool inactive, QJsonArray &part) {
    if (length < 2 || length > rows.size() - offset)
      return false;
    const auto end = offset + length;
    for (; offset < end; ++offset) {
      const auto row = rows.at(offset).toObject();
      if (inactive &&
          (row["status"] == "running" || row["status"] == "pending" ||
           row["status"] == "save_pending" || row["inherited"].toBool()))
        return false;
      part.append(row);
    }
    return true;
  };
  for (const auto &entry : index) {
    const auto item = entry.toObject();
    const auto id = item["id"].toString();
    const auto lengths = item["lengths"].toArray();
    const auto current = item["current"].toInt(-1);
    if (!validId(id) || groups.contains(id) || lengths.size() < 2 ||
        current < 0 || current >= lengths.size())
      return false;
    QJsonArray versions;
    for (qsizetype i = 0; i < lengths.size(); ++i) {
      const auto length = lengths[i].toInteger(-1);
      QJsonArray suffix;
      if (i == current) {
        if (length != 0)
          return false;
      } else if (!extract(length, true, suffix) ||
                 !isReplyPair(suffix.at(0).toObject(), suffix.at(1).toObject()))
        return false;
      versions.append(suffix);
    }
    groups[id] = QJsonObject{{"current", current}, {"versions", versions}};
  }
  QJsonArray live;
  if (!extract(rows.size() - offset, false, live))
    return false;
  // Validate from the live transcript outwards, not just by looking up
  // IDs in the flattened stream: an owner in its own hidden continuation
  // would silently orphan the entire group. Unique message IDs mean each
  // reachable group is visited exactly once, without recursion.
  QList<QJsonArray> pending{live};
  qsizetype found = 0;
  bool root = true;
  while (!pending.isEmpty()) {
    const auto part = pending.takeLast();
    // The first pair in a saved suffix is an alternative of its parent,
    // not the owner of a second set of versions.
    for (qsizetype i = root ? 0 : 2; i + 1 < part.size(); ++i) {
      const auto question = part.at(i).toObject();
      const auto group = groups.value(question["id"].toString());
      if (group.isUndefined())
        continue;
      if (!isReplyPair(question, part.at(i + 1).toObject(), root))
        return false;
      ++found;
      for (const auto &entry : group.toObject()["versions"].toArray())
        if (!entry.toArray().isEmpty())
          pending.append(entry.toArray());
    }
    root = false;
  }
  if (found != groups.size())
    return false;
  conversation["messages"] = live;
  conversation["replyVersions"] = groups;
  return true;
}

QString partName(const QString &hash) {
  return "conversation-" + hash + ".json";
}
QStringList conversationParts(const QDir &router) {
  static const QRegularExpression name("^conversation-[0-9a-f]{64}\\.json$");
  return router.entryList({"conversation-*.json"}, QDir::Files).filter(name);
}
bool restoreParts(const QString &path, QJsonObject &value, QString &error) {
  const auto segments = value.take("messageSegments").toArray();
  const auto invalid = [&] {
    error = Text::tr("Invalid project conversation format: %1").arg(path);
    return false;
  };
  if (segments.isEmpty() || !value.value("messages").isArray())
    return invalid();
  const auto router = QFileInfo(path).dir();
  qint64 remaining = kMaxTranscriptBytes - QFileInfo(path).size();
  QJsonArray messages;
  for (const auto &segment : segments) {
    if (!ProjectStore::validHash(segment))
      return invalid();
    const auto id = segment.toString();
    const auto file = router.filePath(partName(id));
    const QFileInfo info(file);
    remaining -= info.size();
    if (!info.isFile() || info.isSymLink() || remaining < 0)
      return invalid();
    QByteArray digest;
    QJsonObject part;
    if (!ProjectStore::readJson(file, part, error, false, &digest))
      return false;
    const auto rows = part.value("messages").toArray();
    if (digest.toHex() != id.toLatin1() || rows.isEmpty())
      return invalid();
    for (const auto &row : rows)
      messages.append(row);
  }
  for (const auto &row : value.value("messages").toArray())
    messages.append(row);
  value["messages"] = messages;
  value["version"] = kStorageVersion;
  return true;
}
} // namespace

bool ProjectStore::writeJson(const QString &path, const QJsonObject &value,
                             QString &error, QByteArray *digest) {
  return writeState(path, QJsonDocument(value).toJson(QJsonDocument::Indented),
                    error, digest);
}

std::optional<Project> ProjectStore::create(const QString &directory,
                                            const QString &name,
                                            QString &error) {
  if (name.trimmed().isEmpty() || directory.trimmed().isEmpty()) {
    error = Text::tr("Enter a project name and choose a project folder.");
    return std::nullopt;
  }
  const QString root = QFileInfo(localPath(directory)).absoluteFilePath();
  Project project{newId(), name.trimmed(), root, {}};
  const QString state = stateDirectory(project);
  if (QFileInfo::exists(state)) {
    error = Text::tr(
        "This folder already contains .nd-harness. Use Open project instead.");
    return std::nullopt;
  }
  if (!save(project, error))
    return std::nullopt;
  if (!saveConversation(project,
                        {{"version", kStorageVersion},
                         {"draft", ""},
                         {"messages", QJsonArray{}}},
                        error))
    return std::nullopt;
  return project;
}

std::optional<Project> ProjectStore::open(const QString &directory,
                                          QString &error) {
  const QString root = QFileInfo(localPath(directory)).absoluteFilePath();
  QJsonObject value;
  if (!readJson(QDir(stateDirectory(root)).filePath("project.json"), value,
                error))
    return std::nullopt;
  if (value.value("version").toInt(-1) != kStorageVersion ||
      !validId(value.value("id")) ||
      value.value("name").toString().trimmed().isEmpty() ||
      !value.value("objects").isArray()) {
    error = Text::tr("Invalid project format or version: %1").arg(root);
    return std::nullopt;
  }
  Project project{
      value.value("id").toString(), value.value("name").toString(), root, {}};
  QSet<QString> ids;
  for (const auto &entry : value.value("objects").toArray()) {
    const auto item = entry.toObject();
    if (!validId(item.value("id")) || !validHash(item.value("sha256")) ||
        item.value("name").toString().trimmed().isEmpty() ||
        item.value("path").toString().trimmed().isEmpty() ||
        ids.contains(item.value("id").toString())) {
      error = Text::tr("The project contains invalid or duplicate analysis "
                       "objects: %1")
                  .arg(root);
      return std::nullopt;
    }
    ids.insert(item.value("id").toString());
    const QString path = item.value("path").toString();
    project.Objects.append(
        {item.value("id").toString(), item.value("name").toString(),
         QDir::isAbsolutePath(path) || foreignAbsolutePath(path)
             ? path
             : QDir(root).absoluteFilePath(path),
         item.value("sha256").toString()});
  }
  return project;
}

bool ProjectStore::save(const Project &project, QString &error) {
  QJsonArray objects;
  for (const auto &object : project.Objects) {
    const QString relative =
        QDir(project.Directory).relativeFilePath(object.Path);
    const bool outside = foreignAbsolutePath(object.Path) || relative == ".." ||
                         relative.startsWith("../") ||
                         QDir::isAbsolutePath(relative);
    objects.append(QJsonObject{{"id", object.Id},
                               {"name", object.Name},
                               {"path", outside ? object.Path : relative},
                               {"sha256", object.Sha256}});
  }
  return writeJson(QDir(stateDirectory(project)).filePath("project.json"),
                   {{"version", kStorageVersion},
                    {"id", project.Id},
                    {"name", project.Name},
                    {"objects", objects}},
                   error);
}

namespace {
QString scriptHint(QFile &file, std::string_view head) {
  const auto suffix = QFileInfo(file).suffix().toLower().toStdString();
  const auto input = script::probe(
      head, suffix, file.size(),
      [&file](std::uint64_t offset, char *out, std::size_t length) {
        return file.seek(qint64(offset)) &&
               file.read(out, qint64(length)) == qint64(length);
      });
  const auto language = script::languageKey(input.Reader);
  return QString::fromLatin1(language.data(), qsizetype(language.size()));
}
} // namespace

QString ProjectStore::scriptLanguageHint(const QString &path) {
  if (foreignAbsolutePath(path) || isRemotePath(path))
    return {};
  const QFileInfo info(path);
  if (info.isSymLink() || !info.isFile())
    return {};
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
    return {};
  return scriptHint(file, file.read(script::kHeadBytes).toStdString());
}

FingerprintResult ProjectStore::fingerprint(const QString &path,
                                            bool withDisplayHint) {
  const QString absolute = QFileInfo(localPath(path)).absoluteFilePath();
  QFile file(absolute);
  const QFileInfo before(absolute);
  if (!before.isFile() || !file.open(QIODevice::ReadOnly))
    return {absolute,
            {},
            Text::tr("Cannot read the analysis object: %1").arg(absolute)};
  // Peek leaves the stream at byte zero for the identity check. Perform
  // any format-specific seeks only after the hash consumed the input.
  const auto head =
      withDisplayHint ? file.peek(script::kHeadBytes) : QByteArray{};
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&file))
    return {
        absolute,
        {},
        Text::tr("Could not compute the file fingerprint: %1").arg(absolute)};
  const auto language =
      withDisplayHint ? scriptHint(file, head.toStdString()) : QString{};
  const QFileInfo after(absolute);
  if (before.size() != after.size() ||
      before.lastModified() != after.lastModified())
    return {absolute,
            {},
            Text::tr("The file changed while it was being read. Add it "
                     "again: %1")
                .arg(absolute)};
  return {absolute, QString::fromLatin1(hash.result().toHex()), {}, language};
}

bool ProjectStore::addObject(
    Project &project, const FingerprintResult &input, QString &error,
    const std::function<bool(const AnalysisObject &, QString &)> &beforeWrite) {
  if (!input.Error.isEmpty()) {
    error = input.Error;
    return false;
  }
  for (const auto &object : project.Objects) {
    if (QFileInfo(object.Path) == QFileInfo(input.Path)) {
      error = Text::tr("This file is already in the project.");
      return false;
    }
  }
  Project next = project;
  const AnalysisObject object{newId(), QFileInfo(input.Path).fileName(),
                              input.Path, input.Sha256, input.ScriptLanguage};
  if (beforeWrite && !beforeWrite(object, error))
    return false;
  next.Objects.append(object);
  if (!writeJson(QDir(objectDirectory(next, object)).filePath("memory.json"),
                 memoryDocument(object, {}), error) ||
      !save(next, error))
    return false;
  project = next;
  return true;
}

bool ProjectStore::relocateObject(Project &project, const QString &objectId,
                                  const FingerprintResult &input,
                                  QString &error) {
  if (!input.Error.isEmpty()) {
    error = input.Error;
    return false;
  }
  Project next = project;
  for (auto &object : next.Objects) {
    if (object.Id != objectId)
      continue;
    if (object.Sha256 != input.Sha256) {
      error =
          Text::tr("The selected file's SHA-256 does not match the original "
                   "object. Add a different version as a new object.");
      return false;
    }
    for (const auto &other : next.Objects)
      if (other.Id != objectId &&
          QFileInfo(other.Path) == QFileInfo(input.Path)) {
        error = Text::tr(
            "This file is already bound to another object in this project.");
        return false;
      }
    object.Path = input.Path;
    object.ScriptLanguage = input.ScriptLanguage;
    if (!save(next, error))
      return false;
    project = std::move(next);
    return true;
  }
  error = Text::tr("The analysis object no longer exists.");
  return false;
}

bool ProjectStore::carryNeverDProject(const QString &from, const QString &to,
                                      QStringList &carried, QString &error) {
  namespace files = neverd::project_files;
  namespace fs = std::filesystem;
  const auto source = QFileInfo(from).filesystemAbsoluteFilePath();
  const auto target = QFileInfo(to).filesystemAbsoluteFilePath();
  if (source == target)
    return true;
  std::error_code status;
  // exists() answers a missing path without an error; is_directory() would
  // report one.
  const bool kept = fs::exists(files::folder(source), status) &&
                    fs::is_directory(files::folder(source), status);
  // A project folder beside the new location is that file's own.
  const bool owned = !status && fs::exists(files::folder(target), status);
  if (status) {
    error = QString::fromStdString(status.message());
    return false;
  }
  if (!kept || owned)
    return true;
  QList<const files::Description *> present;
  for (const auto &file : files::Files) {
    std::error_code absent;
    if (file.Shared &&
        fs::is_regular_file(files::path(source, file.Id), absent))
      present.append(&file);
  }
  if (present.isEmpty())
    return true;
  if (const auto prepared = files::prepare(target)) {
    error = QString::fromStdString(prepared.message());
    return false;
  }
  for (const auto *file : present) {
    const auto destination = files::path(target, file->Id);
    fs::create_directories(destination.parent_path(), status);
    if (!status)
      fs::copy_file(files::path(source, file->Id), destination,
                    fs::copy_options::none, status);
    if (status) {
      error = QString::fromUtf8(file->Path.data(), file->Path.size()) + ": " +
              QString::fromStdString(status.message());
      return false;
    }
    carried.append(QString::fromUtf8(file->Path.data(), file->Path.size()));
  }
  return true;
}

bool SessionIndex::save(const Project &project, QString &error) const {
  // An older client cannot hide archives or represent a removed first chat.
  const bool legacy = Archived.isEmpty() && Ids.contains(QString{});
  QJsonObject document{{"version", legacy ? 1 : 2},
                       {"sessions", QJsonArray::fromStringList(Ids)},
                       {"active", Active}};
  if (!legacy) {
    QJsonArray archived;
    for (const auto &id : Ids)
      if (Archived.contains(id))
        archived.append(id);
    document["archived"] = archived;
  }
  if (!Pinned.isEmpty()) {
    QJsonArray pinned;
    for (const auto &id : Ids)
      if (Pinned.contains(id))
        pinned.append(id);
    document["pinned"] = pinned;
  }
  return ProjectStore::writeJson(
      QDir(ProjectStore::stateDirectory(project)).filePath("sessions.json"),
      document, error);
}

bool SessionIndex::saveAfterDeletion(const Project &project,
                                     const QStringList &targets,
                                     QString &error) const {
  const QDir state(ProjectStore::stateDirectory(project));
  const auto local = [](const QString &path) {
    const QFileInfo info(path);
    return !info.isSymLink() && !info.isJunction();
  };
  const auto fail = [&](const QString &path) {
    error = Text::tr("Could not remove conversation data at %1.").arg(path);
    return false;
  };
  if (!local(state.path()) || !local(state.filePath("sessions")))
    return fail(state.path());

  // The original chat shares router/ with project memory. Move only files
  // owned by these chats, leaving evidence, run audits and other notes alone.
  QStringList files, directories;
  for (const auto &target : targets) {
    const auto root = ProjectStore::sessionDirectory(project, target);
    if (root.isEmpty() || !local(root))
      return fail(root);
    const QDir dir(root);
    for (const auto &child : {"router", "goals"}) {
      const auto path = dir.filePath(child);
      if (!local(path))
        return fail(path);
      directories.append(path);
    }
    if (!target.isEmpty())
      directories.append(root);
    for (const auto &name :
         {"router/conversation.json", "router/context.json", "router/goal.json",
          "router/context.json.before-request-only-v2",
          "router/preview-usage.json", "router/session-usage.json",
          "router/experts.json", "router/usage-receipts.jsonl",
          "research-plan.json", "side-chats.json"})
      files.append(dir.filePath(name));
    const QDir router(dir.filePath("router"));
    for (const auto &name : ProjectStore::subagentNames(root))
      files.append(ProjectStore::subagentPath(root, name));
    for (const auto &part : conversationParts(router))
      files.append(router.filePath(part));
    const QDir goals(dir.filePath("goals"));
    for (const auto &entry : goals.entryInfoList({"*.json"}, QDir::Files))
      if (validId(entry.completeBaseName()))
        files.append(entry.absoluteFilePath());
  }

  // Keep the old conversation readable if any move or the index write fails.
  QTemporaryDir staged(state.filePath(".remove-chat-XXXXXX"));
  if (!staged.isValid())
    return fail(state.path());
  QList<QPair<QString, QString>> moved;
  for (const auto &path : files) {
    const QFileInfo info(path);
    if (!info.exists())
      continue;
    const auto temporary = staged.filePath(QString::number(moved.size()));
    if (!info.isFile() || !local(path) || !QFile::rename(path, temporary)) {
      fail(path);
      break;
    }
    moved.append({path, temporary});
  }
  if (!error.isEmpty() || !save(project, error)) {
    for (const auto &[path, temporary] : moved)
      if (!QFile::rename(temporary, path)) {
        staged.setAutoRemove(false);
        error += "\n" + temporary;
      }
    return false;
  }
  for (const auto &path : directories)
    QDir().rmdir(path); // Only empty directories disappear.
  if (!staged.remove())
    fail(staged.path());
  return true;
}

bool SessionIndex::load(const Project &project, SessionIndex &index,
                        QString &error) {
  const auto path =
      QDir(ProjectStore::stateDirectory(project)).filePath("sessions.json");
  if (!QFileInfo::exists(path)) {
    index = {};
    return true;
  }
  QJsonObject data;
  if (!ProjectStore::readJson(path, data, error))
    return false;
  const auto invalid = [&] {
    error = Text::tr("Invalid project conversation index: %1").arg(path);
    return false;
  };
  const auto version = data["version"].toInt();
  if ((version != 1 && version != 2) || !data["sessions"].isArray() ||
      !data["active"].isString() ||
      (data.contains("pinned") && !data["pinned"].isArray()) ||
      (version == 2 ? !data["archived"].isArray() : data.contains("archived")))
    return invalid();
  QStringList ids;
  QSet<QString> seen;
  for (const auto &item : data["sessions"].toArray()) {
    const auto id = item.toString();
    if (!item.isString() || (!id.isEmpty() && !validId(item)) ||
        seen.contains(id))
      return invalid();
    seen.insert(id);
    ids.append(id);
  }
  const auto active = data["active"].toString();
  if ((version == 1 && !seen.contains(QString{})) || !seen.contains(active))
    return invalid();
  QSet<QString> archived;
  for (const auto &item : data["archived"].toArray()) {
    const auto id = item.toString();
    if (!item.isString() || !seen.contains(id) || id == active ||
        archived.contains(id))
      return invalid();
    archived.insert(id);
  }
  QSet<QString> pinned;
  for (const auto &item : data["pinned"].toArray()) {
    const auto id = item.toString();
    if (!item.isString() || !seen.contains(id) || pinned.contains(id))
      return invalid();
    pinned.insert(id);
  }
  index = {ids, active, archived, pinned};
  return true;
}

QString ProjectStore::sessionDirectory(const Project &project,
                                       const QString &sessionId) {
  if (sessionId.isEmpty())
    return stateDirectory(project);
  if (!validId(sessionId))
    return {};
  return QDir(stateDirectory(project)).filePath("sessions/" + sessionId);
}

bool ProjectStore::validSubagentName(const QString &name) {
  // A single portable spelling on case-sensitive and insensitive volumes.
  // Prefixing also keeps device names such as "con" out of the file name.
  static const QRegularExpression valid(R"(\A[a-z0-9][a-z0-9_-]*\z)");
  return name.size() <= kSubagentNameCharacters && valid.match(name).hasMatch();
}

QString ProjectStore::subagentPath(const QString &sessionDirectory,
                                   const QString &name) {
  if (sessionDirectory.isEmpty() || !validSubagentName(name))
    return {};
  return QDir(sessionDirectory).filePath("router/subagent-" + name + ".json");
}

QStringList ProjectStore::subagentNames(const QString &sessionDirectory) {
  const QDir router(QDir(sessionDirectory).filePath("router"));
  QStringList names;
  for (const auto &file :
       router.entryInfoList({"subagent-*.json"},
                            QDir::Files | QDir::CaseSensitive, QDir::Name)) {
    const auto name =
        file.completeBaseName().sliced(QStringLiteral("subagent-").size());
    if (validSubagentName(name))
      names.append(name);
  }
  return names;
}

bool ProjectStore::readConversation(const Project &project, QJsonObject &value,
                                    QString &error, const QString &sessionId) {
  const auto directory = sessionDirectory(project, sessionId);
  if (directory.isEmpty()) {
    error = Text::tr("Invalid conversation identity.");
    return false;
  }
  const QString path = QDir(directory).filePath("router/conversation.json");
  if (!QFileInfo::exists(path)) {
    value = {{"version", kStorageVersion}, {"draft", ""},
             {"context", QJsonArray{}},    {"pendingInputs", QJsonArray{}},
             {"queuePaused", false},       {"messages", QJsonArray{}}};
    return true;
  }
  if (!readJson(path, value, error))
    return false;
  const auto version = value.value("version").toInt(-1);
  const bool hasReplies = version == kReplyVersion;
  if ((version == kSegmentedVersion ||
       (hasReplies && value.contains("messageSegments"))) &&
      !restoreParts(path, value, error))
    return false;
  if (hasReplies)
    value["version"] = kStorageVersion;
  if (value.value("version").toInt(-1) != kStorageVersion ||
      !validPassageThreads(value) || value.contains("replyVersions") ||
      value.contains("replyIndex") != hasReplies ||
      value.contains("messageSegments") || !value.value("draft").isString() ||
      !value.value("messages").isArray() ||
      (value.contains("forkedAt") &&
       !QDateTime::fromString(value["forkedAt"].toString(), Qt::ISODateWithMs)
            .isValid())) {
    error = Text::tr("Invalid project conversation format: %1").arg(path);
    return false;
  }
  if (!value.contains("context"))
    value["context"] = QJsonArray{};
  if (value.contains("branchOrigin")) {
    // Provenance isn't required to recover an otherwise usable transcript.
    const auto origin = value["branchOrigin"].toObject();
    const auto kind = origin["kind"].toString();
    if (origin.size() != 4 || !origin["side"].isBool() ||
        (origin["sessionId"] != "" && !validId(origin["sessionId"])) ||
        (origin["messageId"] != "" && !validId(origin["messageId"])) ||
        (kind != "branch" && kind != "fork" && kind != "repair" &&
         kind != "rewind" && kind != "thread"))
      value.remove("branchOrigin");
  }
  if (!value.contains("pendingInputs"))
    value["pendingInputs"] = QJsonArray{};
  if (!value.contains("queuePaused"))
    value["queuePaused"] = false;
  if (!value["context"].isArray()) {
    error = Text::tr("Invalid draft context attachments.");
    return false;
  }
  for (const auto &reference : value["context"].toArray())
    if (!EvidenceStore::validateReference(reference.toObject(), error))
      return false;
  if (value.contains("recoveryDraft") && !value["recoveryDraft"].isBool()) {
    error = Text::tr("Invalid project conversation format: %1").arg(path);
    return false;
  }
  if (value.contains("stashedDraft")) {
    const auto saved = value.value("stashedDraft").toObject();
    const auto cursor = savedDraftCursor(value);
    if (!saved.value("text").isString() || !saved.value("context").isArray() ||
        (saved.contains("recoveryDraft") && !saved["recoveryDraft"].isBool()) ||
        cursor < 0 || cursor > saved.value("text").toString().size()) {
      error = Text::tr("Invalid project conversation format: %1").arg(path);
      return false;
    }
    for (const auto &reference : saved.value("context").toArray())
      if (!EvidenceStore::validateReference(reference.toObject(), error))
        return false;
  }
  if ((value.contains("pendingInputs") && !value["pendingInputs"].isArray()) ||
      (value.contains("queuePaused") && !value["queuePaused"].isBool())) {
    error = Text::tr("Invalid pending conversation input state: %1").arg(path);
    return false;
  }
  QSet<QString> pendingIds;
  for (const auto &entry : value["pendingInputs"].toArray()) {
    const auto input = ConversationInput::fromJson(entry.toObject(), error);
    if (!input || pendingIds.contains(input->Id)) {
      if (input)
        error = Text::tr("Repeated pending input identity: %1").arg(path);
      return false;
    }
    pendingIds.insert(input->Id);
  }
  for (const auto &entry : value.value("messages").toArray()) {
    const auto message = entry.toObject();
    if (!validId(message.value("id")) ||
        (message.value("role").toString() != "user" &&
         message.value("role").toString() != "assistant") ||
        !message.value("text").isString() ||
        !QStringList{"saved", "running", "succeeded", "partial", "failed",
                     "cancelled", "interrupted", "snapshot", "pending",
                     "save_pending"}
             .contains(message.value("status").toString()) ||
        (message["status"] == "save_pending" &&
         (message["role"] != "assistant" || !validId(message["runId"]))) ||
        (message["status"] == "partial" && message["role"] != "assistant") ||
        (message.contains("inherited") && !message["inherited"].isBool()) ||
        (message.contains("edited") && !message["edited"].isBool()) ||
        (message.contains("contextSkipped") &&
         !message["contextSkipped"].isBool()) ||
        !message.value("objectId").isString() ||
        !QDateTime::fromString(message.value("createdAt").toString(),
                               Qt::ISODateWithMs)
             .isValid()) {
      error =
          Text::tr("The project contains an invalid conversation record: %1")
              .arg(path);
      return false;
    }
  }
  if (hasReplies && !decodeReplies(value)) {
    error = Text::tr("Invalid project conversation format: %1").arg(path);
    return false;
  }
  // Only the interrupted run belonging to this conversation is relevant.
  // Forks, completed turns and the pending-input queue never resume a POST.
  auto messages = value["messages"].toArray();
  for (qsizetype i = messages.size(); i > 0; --i) {
    auto message = messages[i - 1].toObject();
    if (message["role"] != "assistant" || message["status"] != "running" ||
        !validId(message["runId"]))
      continue;
    const auto file =
        QDir(stateDirectory(project))
            .filePath("runs/" + message["runId"].toString() + "/retry.json");
    if (!QFileInfo::exists(file))
      break;
    // This projection isn't the conversation. A damaged or unreadable
    // record must neither hide saved messages nor restore a resend draft.
    QJsonObject retry;
    QString journalError;
    const bool loaded = readJson(file, retry, journalError);
    if (loaded &&
        (retry["state"] == "ended" ||
         (validId(retry["sessionId"]) && retry["sessionId"] != sessionId)))
      break;
    const auto due = QDateTime::fromMSecsSinceEpoch(retry["dueMs"].toInteger());
    const bool known =
        loaded && retry["sessionId"] == sessionId && validId(retry["id"]) &&
        retry["dueMs"].toInteger() > 0 && due.isValid() &&
        (retry["state"] == "scheduled" || retry["state"] == "started");
    const bool waiting = known && retry["state"] == "scheduled";
    const auto notice =
        waiting ? Text::tr("Retry scheduled for %1 was not sent. Review the "
                           "question before sending again.")
                      .arg(due.toString(Qt::ISODate))
                : Text::tr("The retry may have been sent. Its result is "
                           "unknown. Nothing was sent again.");
    auto text = message["text"].toString();
    if (!text.isEmpty())
      text += "\n\n";
    message["text"] = text + notice;
    message["retryState"] = waiting ? "paused" : "unknown";
    if (known) {
      message["retryId"] = retry["id"];
      message["retryDueMs"] = retry["dueMs"];
      // Not a new usage receipt. A scheduled delay isn't observed wall time.
      const auto detail = retry["recoveryDetail"].toObject();
      for (const auto *key :
           {"answerRetriesLeft", "summaryRetriesLeft", "serverWaitMs"})
        if (detail[key].toInt(-1) >= 0)
          message[key] = detail[key];
    }
    messages[i - 1] = message;
    value["messages"] = messages;
    if (waiting && i == messages.size() && i > 1 &&
        value["draft"].toString().isEmpty() &&
        value["context"].toArray().isEmpty() &&
        value["pendingInputs"].toArray().isEmpty()) {
      const auto prompt = messages[i - 2].toObject();
      if (prompt["role"] == "user" && prompt["status"] == "saved" &&
          prompt["objectId"].toString().isEmpty() &&
          prompt["context"].toArray().isEmpty()) {
        value["draft"] = prompt["text"];
        if (prompt["textRecovery"].toBool())
          value["recoveryDraft"] = true;
      }
    }
    break;
  }
  return true;
}

bool ProjectStore::saveConversation(const Project &project,
                                    const QJsonObject &value, QString &error,
                                    const QString &sessionId) {
  const auto directory = sessionDirectory(project, sessionId);
  if (directory.isEmpty()) {
    error = Text::tr("Invalid conversation identity.");
    return false;
  }
  const QDir router(QDir(directory).filePath("router"));
  const auto path = router.filePath("conversation.json");
  auto index = encodeReplies(value);
  const bool hasReplies = index.contains("replyIndex");
  auto bytes = QJsonDocument(index).toJson(
      hasReplies ? QJsonDocument::Compact : QJsonDocument::Indented);
  QSet<QString> live;
  if (bytes.size() > kMaxStateBytes) {
    const auto messages = index.take("messages").toArray();
    QJsonArray segments;
    qint64 remaining = kMaxTranscriptBytes;
    QJsonArray tail;
    qint64 size = 0;
    // Cut only between records. Filling from the oldest message keeps
    // existing segments stable as the current answer streams in.
    const auto seal = [&] {
      const auto data = QJsonDocument(QJsonObject{{"messages", tail}})
                            .toJson(QJsonDocument::Compact);
      const auto digest =
          QCryptographicHash::hash(data, QCryptographicHash::Sha256);
      const auto id = QString::fromLatin1(digest.toHex());
      const auto name = partName(id);
      const auto file = router.filePath(name);
      remaining -= data.size();
      if (remaining < 0) {
        error = Text::tr("State exceeds %1 bytes; the existing file was not "
                         "overwritten.")
                    .arg(kMaxTranscriptBytes);
        return false;
      }
      if (QFileInfo::exists(file)) {
        QFile old(file);
        if (QFileInfo(file).isSymLink() || !old.open(QIODevice::ReadOnly) ||
            old.size() != data.size() || old.readAll() != data) {
          error = Text::tr("Invalid project conversation format: %1").arg(file);
          return false;
        }
      } else if (!writeState(file, data, error))
        return false;
      segments.append(id);
      live.insert(name);
      tail = {};
      size = 0;
      return true;
    };
    for (const auto &message : messages) {
      const auto length = QJsonDocument(message.toObject())
                              .toJson(QJsonDocument::Compact)
                              .size() +
                          1;
      if (!tail.isEmpty() && size + length > kMaxStateBytes / 2 && !seal())
        return false;
      tail.append(message);
      size += length;
    }
    index["messages"] = tail;
    if (!segments.isEmpty()) {
      if (!hasReplies)
        index["version"] = kSegmentedVersion;
      index["messageSegments"] = segments;
    }
    bytes = QJsonDocument(index).toJson(QJsonDocument::Compact);
    if (bytes.size() > remaining) {
      error = Text::tr("State exceeds %1 bytes; the existing file was not "
                       "overwritten.")
                  .arg(kMaxTranscriptBytes);
      return false;
    }
  }
  // Only the atomic index replacement publishes a new revision. Until
  // it succeeds, every part referenced by the old index must still exist.
  if (!writeState(path, bytes, error))
    return false;
  for (const auto &name : conversationParts(router))
    if (!live.contains(name))
      QFile::remove(router.filePath(name));
  return true;
}

bool ProjectStore::readMemory(const Project &project,
                              const AnalysisObject &object, QJsonArray &records,
                              QString &error) {
  return MemoryStore::read(project, object.Id, records, error, true);
}

bool ProjectStore::appendMemory(const Project &project,
                                const AnalysisObject &object,
                                const QString &text, QString &error) {
  return MemoryStore::append(project, object.Id, text, error);
}

bool ProjectStore::exportMemory(const Project &project,
                                const AnalysisObject &object,
                                const QString &destination, QString &error) {
  return MemoryStore::exportFile(project, object.Id, destination, error);
}

bool ProjectStore::importMemory(const Project &project,
                                const AnalysisObject &object,
                                const QString &source, QString &error) {
  return MemoryStore::importFile(project, object.Id, source, error);
}
} // namespace neverd::harness
