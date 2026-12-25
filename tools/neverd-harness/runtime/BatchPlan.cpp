//===- BatchPlan.cpp - Pin trusted scripts, inputs and the active release -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A batch describes work, not shell commands. Resolve paths once against
/// the project root and validate the publication pointer before following it.
//===----------------------------------------------------------------------===//
#include "BatchPlan.h"

#include "Config.h"
#include "models/ModelProfile.h"
#include "platform/AppPaths.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <QUuid>

namespace neverd::harness {
namespace {
bool fail(QString &error, const QString &issue) {
  error = issue;
  return false;
}

bool projectPath(const QString &root, const QString &name, QString &out,
                 QString &error, bool allowNew = false) {
  if (name == "." || !isContainedRelativePath(name) ||
      isHarnessStatePath(name) || name != QDir::cleanPath(name) ||
      name.contains('\\') || name.contains(':') || name.contains(QChar::Null) ||
      name.split('/').contains(".git", Qt::CaseInsensitive))
    return fail(error, "Expected a project-relative path: " + name);
  const QFileInfo info(QDir(root), name);
  if (info.isSymLink() || info.isJunction() ||
      info.dir().canonicalPath() != info.absolutePath() ||
      (!allowNew && !info.exists()) ||
      (info.exists() && info.canonicalFilePath() != info.absoluteFilePath()))
    return fail(error, "Expected a project path without links: " + name);
  out = info.absoluteFilePath();
  return true;
}

bool under(const QString &file, const QString &dir) {
  return file == dir || file.startsWith(dir + '/');
}

bool allowedKeys(const QJsonObject &object, const QStringList &keys,
                 QString &error) {
  for (auto it = object.begin(); it != object.end(); ++it)
    if (!keys.contains(it.key()))
      return fail(error, "Unknown batch field: " + it.key());
  return true;
}

bool pointer(const BatchPlan &plan, QJsonObject &active, QByteArray &hash,
             QString &error) {
  const QFileInfo file(plan.Current);
  if (file.isSymLink() || file.isJunction() ||
      (file.exists() &&
       (!file.isFile() || file.canonicalFilePath() != file.absoluteFilePath())))
    return fail(error, "Invalid batch release pointer.");
  return ProjectStore::readJson(plan.Current, active, error, true, &hash);
}

bool releaseMatches(const BatchPlan &plan, const QJsonObject &metadata,
                    QString &error) {
  const auto id = metadata["release"].toString();
  const auto prefix = "releases/" + id + "/";
  const auto index = QDir(plan.Publish).filePath(prefix + "release.json");
  QJsonObject release;
  if (metadata["version"] != 1 || metadata["name"] != plan.Name ||
      QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id ||
      !metadata["previous"].isString() || metadata["previous"] == id ||
      metadata["toolchain"] != prefix + "toolchain" ||
      metadata["outputs"] != prefix + "outputs" ||
      !ProjectStore::validHash(metadata["toolchain_sha256"]) ||
      !ProjectStore::validHash(metadata["outputs_sha256"]) ||
      QFileInfo(index).canonicalFilePath() != index ||
      !ProjectStore::readJson(index, release, error) || release != metadata)
    return fail(error, "The batch release does not match this pipeline.");
  return true;
}

bool visit(const QString &path, const QString &copy, QCryptographicHash &hash,
           BatchTree &result) {
  const QFileInfo source(path);
  if (source.isSymLink() || source.isJunction() || !source.isReadable())
    return fail(result.Error, "Expected readable data without links: " + path);
  if (source.isDir()) {
    if (!copy.isEmpty() && !createBatchDirectory(copy, result.Error))
      return false;
    const auto entries = QDir(path).entryInfoList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
        QDir::Name);
    hash.addData("[");
    for (const auto &entry : entries) {
      hash.addData(entry.fileName().toUtf8());
      hash.addData(QByteArrayView("\0", 1));
      if (!visit(entry.filePath(),
                 copy.isEmpty() ? QString{}
                                : QDir(copy).filePath(entry.fileName()),
                 hash, result))
        return false;
    }
    hash.addData("]");
    return true;
  }
  QFile data(path);
  QCryptographicHash content(QCryptographicHash::Sha256);
  if (!source.isFile() || !data.open(QIODevice::ReadOnly) ||
      !content.addData(&data) || data.error() != QFile::NoError)
    return fail(result.Error, "Cannot read batch file: " + path);
  data.close();
  if (!copy.isEmpty() && !data.copy(copy))
    return fail(result.Error, "Cannot copy batch file: " + path);
  hash.addData(content.result());
  ++result.Files;
  return true;
}
} // namespace

bool createBatchDirectory(const QString &path, QString &error) {
  QDir dir(path);
  if (!dir.mkpath(".") || dir.canonicalPath() != dir.absolutePath())
    return fail(error, "Cannot create a local batch directory: " + path);
  return true;
}

bool createFreshBatchDirectory(const QString &path, QString &error) {
  // Incremental converters can skip existing files. A replay is evidence
  // only when this invocation created its own empty destination.
  const QFileInfo target(path);
  if (!createBatchDirectory(target.absolutePath(), error))
    return false;
  if (!target.dir().mkdir(target.fileName()))
    return fail(error, "Expected a fresh batch output directory: " + path);
  return true;
}

BatchTree batchTree(const QString &path, const QString &copy) {
  BatchTree result;
  const QFileInfo file(path);
  if (file.canonicalFilePath() != file.absoluteFilePath()) {
    result.Error = "Missing or redirected batch path: " + path;
    return result;
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (visit(path, copy, hash, result))
    result.Digest = QString::fromLatin1(hash.result().toHex());
  return result;
}

bool BatchPlan::load(const Project &project, const QString &file,
                     QString &error) {
  ProjectRoot = QDir(project.Directory).canonicalPath();
  // A project may have been opened through a system alias such as
  // /var -> /private/var on macOS. Compare canonical roots for absolute
  // client paths, but never follow a link in place of the manifest itself.
  auto relative = file;
  if (QDir::isAbsolutePath(file)) {
    const QFileInfo info(file);
    if (info.isSymLink() || info.isJunction() || !info.isFile())
      return fail(error, "Choose a regular project batch manifest.");
    relative = QDir(ProjectRoot).relativeFilePath(info.canonicalFilePath());
  }
  if (ProjectRoot.isEmpty() ||
      !projectPath(ProjectRoot, relative, File, error) ||
      !QFileInfo(File).isFile())
    return fail(error, "Choose a batch manifest file in this project.");
  QJsonObject root;
  if (!ProjectStore::readJson(File, root, error, false, &ManifestDigest))
    return false;
  const bool series = root["version"] == 2;
  const auto list = series ? "batches" : "items";
  if (!allowedKeys(root,
                   {"version", "name", "runner", "checker", "updater", "seed",
                    "publish", "task", list},
                   error))
    return false;
  Name = root["name"].toString();
  Task = root["task"].toString().trimmed();
  if ((!series && root["version"] != 1) ||
      !ProjectStore::validSubagentName(Name) || Task.isEmpty() ||
      Task.size() > model_limits::kMaxToolTextCharacters ||
      root[list].toArray().isEmpty())
    return fail(
        error,
        "Use a valid name, task and version 1 items or version 2 batches.");
  const auto program = [&](const char *key, ExpertScript &script) {
    QString path;
    if (!projectPath(ProjectRoot, root[key].toString(), path, error))
      return false;
    for (const auto &object : project.Objects)
      if (QFileInfo(object.Path) == QFileInfo(path))
        return fail(error, "An analysis input cannot be a batch program.");
    return script.bind(path, error);
  };
  if (!program("runner", Runner) || !program("checker", Checker) ||
      !program("updater", Updater) ||
      !projectPath(ProjectRoot, root["publish"].toString(), Publish, error,
                   true) ||
      !projectPath(ProjectRoot, root["seed"].toString(), Seed, error))
    return false;
  if (!QFileInfo(Seed).isDir() ||
      (QFileInfo::exists(Publish) && !QFileInfo(Publish).isDir()) ||
      under(Seed, Publish) || under(Publish, Seed) || under(File, Publish) ||
      under(Runner.Path, Publish) || under(Checker.Path, Publish) ||
      under(Updater.Path, Publish))
    return fail(error, "Choose separate seed and publication directories.");
  QMap<QString, QString> owners, scopes;
  const auto add = [&](const QJsonArray &entries, const QString &batch) {
    QSet<QString> ids;
    for (const auto entry : entries) {
      const auto item = entry.toObject();
      if (!allowedKeys(item,
                       {"id", "input", "expert", "checks", "replay_checks",
                        "proposal_guide"},
                       error))
        return false;
      const auto id = item["id"].toString();
      const auto name =
          item.contains("expert") ? item["expert"].toString() : Name + "-" + id;
      if (!ProjectStore::validSubagentName(id) ||
          !ProjectStore::validSubagentName(name) || ids.contains(id))
        return fail(error,
                    "Item IDs and expert names must be valid and unique.");
      if (owners.value(id, name) != name || scopes.value(name, id) != id)
        return fail(error,
                    "Keep the same item and expert together across batches.");
      ids.insert(id);
      owners.insert(id, name);
      scopes.insert(name, id);
      QString input;
      if (!projectPath(ProjectRoot, item["input"].toString(), input, error))
        return false;
      if (under(input, Publish) || under(Publish, input))
        return fail(error,
                    "A batch input cannot overlap the release directory.");
      if (series && !item.contains("checks"))
        return fail(error,
                    "Every item in a series requires exact check counts.");
      for (const auto *key : {"checks", "replay_checks"}) {
        if (!item.contains(key))
          continue;
        const auto counts = item[key].toObject();
        if (counts.isEmpty() || !item.contains("checks"))
          return fail(error, "Expected nonempty check counts; replay_checks "
                             "requires checks.");
        for (auto it = counts.begin(); it != counts.end(); ++it)
          if (!ProjectStore::validSubagentName(it.key()) ||
              it.value().toInt() <= 0)
            return fail(error, "Use named, positive integer check counts.");
      }
      const auto guide = item["proposal_guide"].toObject();
      if (item.contains("proposal_guide") &&
          (guide.isEmpty() || QString::fromUtf8(QJsonDocument(guide).toJson(
                                                    QJsonDocument::Compact))
                                      .size() > kExpertNoteCharacters))
        return fail(error, "Use a nonempty, bounded proposal_guide object.");
      Items.append({id, input, name, item["checks"].toObject(),
                    item["replay_checks"].toObject(), guide, batch});
    }
    return true;
  };
  if (series) {
    QSet<QString> names;
    for (const auto entry : root[list].toArray()) {
      const auto step = entry.toObject();
      const auto id = step["id"].toString();
      const auto items = step["items"].toArray();
      if (!allowedKeys(step, {"id", "items"}, error))
        return false;
      if (!ProjectStore::validSubagentName(id) || names.contains(id) ||
          items.isEmpty())
        return fail(error, "Each batch needs a unique ID and nonempty items.");
      names.insert(id);
      if (!add(items, id))
        return false;
      Batches.append({id, Items.size()});
    }
  } else if (!add(root[list].toArray(), {})) {
    return false;
  }
  Current = QDir(Publish).filePath("current.json");
  if (!pointer(*this, Previous, PointerDigest, error))
    return false;
  return PointerDigest.isEmpty() || releaseMatches(*this, Previous, error);
}

QJsonObject BatchPlan::rollback(const QString &expected, QString &error) const {
  if (expected.isEmpty() || Previous["release"] != expected) {
    error = "The requested batch release is not current.";
    return {};
  }
  const auto previous = Previous["previous"].toString();
  QJsonObject restore;
  if (!previous.isEmpty()) {
    const auto copy = Publish + "/releases/" + expected + "/previous.json";
    if (QFileInfo(copy).canonicalFilePath() != copy ||
        !ProjectStore::readJson(copy, restore, error) ||
        restore["release"] != previous ||
        !releaseMatches(*this, restore, error)) {
      error = "The previous release metadata cannot be verified.";
      return {};
    }
    for (const QString &part :
         {QStringLiteral("toolchain"), QStringLiteral("outputs")}) {
      const auto tree =
          batchTree(QDir(Publish).filePath(restore[part].toString()));
      if (!tree.Error.isEmpty() || tree.Digest != restore[part + "_sha256"]) {
        error = "The previous release changed: " + part;
        return {};
      }
    }
  }
  QLockFile lock(Publish + "/release.lock");
  if (!lock.tryLock(0)) {
    error = "Another batch is publishing here.";
    return {};
  }
  if (!unchanged(error))
    return {};
  // There was no active pointer before the first release. Withdrawing
  // it simply makes the next run start from the unchanged seed again.
  if (previous.isEmpty()) {
    if (!QFile::remove(Current)) {
      error = "Cannot withdraw the first batch release.";
      return {};
    }
  } else if (!ProjectStore::writeJson(Current, restore, error)) {
    return {};
  }
  return {{"status", "rolled_back"}, {"from", expected}, {"release", previous}};
}

QJsonArray BatchPlan::updateCommand(const QString &chain, const QString &fixes,
                                    const QString &next) const {
  auto command = Updater.Command;
  command.append(chain);
  command.append(fixes);
  command.append(next);
  return command;
}

QString BatchPlan::base() const {
  return Previous.isEmpty()
             ? Seed
             : QDir(Publish).filePath(Previous["toolchain"].toString());
}

QString BatchPlan::revision() const {
  return QString::fromLatin1(
      QCryptographicHash::hash(File.toUtf8() + ManifestDigest + Runner.Hash +
                                   Checker.Hash + Updater.Hash + PointerDigest,
                               QCryptographicHash::Sha256)
          .toHex());
}

bool BatchPlan::unchanged(QString &error) const {
  QJsonObject doc;
  QByteArray digest;
  if (QFileInfo(File).canonicalFilePath() != File ||
      !ProjectStore::readJson(File, doc, error, false, &digest) ||
      digest != ManifestDigest)
    return fail(error, "Batch manifest changed; review it again.");
  if (!Runner.unchanged(error) || !Checker.unchanged(error) ||
      !Updater.unchanged(error))
    return false;
  if (!pointer(*this, doc, digest, error) || digest != PointerDigest)
    return fail(error, "The active release changed during this batch.");
  return true;
}

bool BatchPlan::advance(const QJsonObject &published, QString &error) {
  QJsonObject active;
  QByteArray digest;
  if (!pointer(*this, active, digest, error) || active != published ||
      !releaseMatches(*this, active, error))
    return fail(error, "The last verified batch release is no longer current.");
  Previous = active;
  PointerDigest = digest;
  return true;
}

QJsonObject BatchPlan::preview() const {
  QJsonObject result{
      {"root", ProjectRoot},     {"base", base()},
      {"revision", revision()},  {"name", Name},
      {"count", Items.size()},   {"runner", Runner.Path},
      {"checker", Checker.Path}, {"updater", Updater.Path},
      {"publish", Publish},      {"previous", Previous["release"].toString()}};
  if (!Batches.isEmpty()) {
    QJsonArray names;
    for (const auto &batch : Batches)
      names.append(batch.Id);
    result["batches"] = names;
  }
  return result;
}
} // namespace neverd::harness
