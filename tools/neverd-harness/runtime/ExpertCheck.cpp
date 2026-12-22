//===- ExpertCheck.cpp - Check staged text and publish only a pass --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Run one explicitly approved checker with one literal candidate path. Leave
/// the user's previous deliverable untouched during generation and rework.
//===----------------------------------------------------------------------===//
#include "ExpertCheck.h"

#include "Config.h"
#include "platform/AppPaths.h"

#include "neverd/plugin/Config.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

namespace neverd::harness {
namespace {
QByteArray digest(const QByteArray &bytes) {
  return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

bool readLocal(const QString &path, QByteArray &bytes, QString &error) {
  const QFileInfo info(path);
  QFile file(path);
  if (!info.isFile() || info.isSymLink() || info.isJunction() ||
      !file.open(QIODevice::ReadOnly)) {
    error = "Expected a readable local file: " + path;
    return false;
  }
  bytes = file.read(kMaxPreviewBytes + 1);
  if (file.error() != QFileDevice::NoError || bytes.size() > kMaxPreviewBytes ||
      bytes.contains('\0') || !bytes.isValidUtf8()) {
    error = "Expected a bounded UTF-8 text file: " + path;
    return false;
  }
  return true;
}

// Refuse aliases, including a future file via a symlinked parent. Compare
// the parent even if the leaf does not exist yet.
bool targetFile(const QString &root, const QString &relative, QByteArray &bytes,
                bool &exists, QString &error) {
  const QFileInfo file(QDir(root), relative);
  if (file.dir().canonicalPath() != file.absolutePath() || file.isSymLink() ||
      file.isJunction()) {
    error = "Choose an existing local directory without links.";
    return false;
  }
  exists = file.exists();
  return !exists || readLocal(file.filePath(), bytes, error);
}

bool createFile(const QString &path, const QByteArray &data, QString &error) {
  QFile file(path);
  if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
      file.write(data) == data.size() && file.flush())
    return true;
  error = file.errorString();
  return false;
}
} // namespace

std::shared_ptr<ExpertCheck> ExpertCheck::approve(const Project &project,
                                                  const QJsonObject &settings,
                                                  QString &error) {
  auto grant = std::make_shared<ExpertCheck>();
  grant->Id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  grant->Directory = QDir(project.Directory).canonicalPath();
  auto target =
      QDir::fromNativeSeparators(settings["target"].toString().trimmed());
  const auto script = settings["script"].toString().trimmed();
  if (grant->Directory.isEmpty() || !isContainedRelativePath(target) ||
      target.contains('\\') || target.contains(':') ||
      target.contains(QChar::Null) || isHarnessStatePath(target) ||
      target != QDir::cleanPath(target) ||
      target.split('/').contains(".git", Qt::CaseInsensitive) ||
      script.isEmpty() || script.contains(QChar::Null) ||
      isRemotePath(script) || !QDir::isAbsolutePath(script)) {
    error =
        "Choose an absolute local script and a project-relative text output.";
    return {};
  }
  grant->Target = target;
  const auto path = QDir(grant->Directory).filePath(target);
  const QFileInfo scriptInfo(script);
  if (scriptInfo.isSymLink() || scriptInfo.isJunction() ||
      QFileInfo(path) == scriptInfo) {
    error = "The checker must be separate from the delivery file.";
    return {};
  }
  for (const auto &object : project.Objects)
    if (QFileInfo(object.Path) == QFileInfo(path) ||
        QFileInfo(object.Path) == scriptInfo) {
      error = "An analysis input cannot be the checker or the delivery file.";
      return {};
    }
  if (!targetFile(grant->Directory, target, grant->Original, grant->Existed,
                  error))
    return {};
  grant->Script = scriptInfo.canonicalFilePath();
  QByteArray source;
  if (!readLocal(grant->Script, source, error))
    return {};
  grant->ScriptHash = digest(source);
  if (scriptInfo.suffix().compare("py", Qt::CaseInsensitive) == 0) {
    auto python = QStandardPaths::findExecutable("python3");
    if (python.isEmpty())
      python = QStandardPaths::findExecutable("python");
    if (python.isEmpty()) {
      error = "Python 3 is required for a Python acceptance script.";
      return {};
    }
    grant->Command = {python, "-I", "-B", grant->Script};
  } else if (scriptInfo.isExecutable() && source.startsWith("#!")) {
    grant->Command = {grant->Script};
  } else {
    error =
        "Select a Python script or an executable text script with a shebang.";
    return {};
  }
  grant->Attempts = settings["attempts"].toInt(-1);
  grant->TimeoutMs = settings["timeoutMs"].toInt(-1);
  grant->TokenBudget = settings["tokenBudget"].toInteger(-1);
  if (grant->Attempts < 0 ||
      grant->TimeoutMs < plugin::limits::kMinActionTimeoutMs ||
      grant->TimeoutMs > plugin::limits::kMaxActionTimeoutMs ||
      grant->TokenBudget < 0 || grant->TokenBudget > kMaxGoalCounter) {
    error = "Check the attempt, timeout and token limits.";
    return {};
  }
  grant->Candidate = grant->Original;
  return grant;
}

QJsonObject ExpertCheck::description() const {
  return {{"target", Target},
          {"script_sha256", QString::fromLatin1(ScriptHash)},
          {"attempt_limit", Attempts},
          {"token_budget", TokenBudget},
          {"timeout_ms", TimeoutMs},
          {"accepted", false}};
}

QJsonObject ExpertCheck::readCandidate() const {
  return {{"target", Target},
          {"content", QString::fromUtf8(Candidate)},
          {"sha256", QString::fromLatin1(digest(Candidate))}};
}

QJsonObject ExpertCheck::writeCandidate(const QString &text) {
  if (text.contains(QChar::Null) || !text.isValidUtf16())
    return {{"error", "The candidate must be UTF-8 text without NUL."}};
  const auto bytes = text.toUtf8();
  if (bytes.size() > kMaxPreviewBytes)
    return {{"error", "The candidate exceeds the text-file limit."}};
  Candidate = bytes;
  Submitted = true;
  return {{"staged", true},
          {"bytes", bytes.size()},
          {"sha256", QString::fromLatin1(digest(bytes))}};
}

bool ExpertCheck::unchanged(QString &error) const {
  QByteArray script, current;
  bool exists = false;
  if (!readLocal(Script, script, error) ||
      !targetFile(Directory, Target, current, exists, error))
    return false;
  if (digest(script) != ScriptHash)
    error = "The approved acceptance script changed.";
  else if (exists != Existed || current != Original)
    error = "The delivery file changed outside the expert.";
  return error.isEmpty();
}

builtin::Cancel ExpertCheck::run(QObject *owner, const QString &runId,
                                 builtin::Done done) {
  QString error;
  if (!unchanged(error)) {
    done({{"error", error}});
    return {};
  }
  if (!Submitted) {
    done({{"missing_candidate", true},
          {"stderr", "No candidate submitted. Call write_candidate with the "
                     "complete text before finishing."}});
    return {};
  }
  Submitted = false;
  const QDir dir(QDir(ProjectStore::stateDirectory(Directory))
                     .filePath("runs/" + runId + "/delivery"));
  Stage = dir.filePath(QFileInfo(Target).fileName());
  if (!QDir().mkpath(dir.path()) || dir.canonicalPath() != dir.absolutePath() ||
      !createFile(Stage, Candidate, error)) {
    done({{"error", "Cannot stage the candidate: " + error}});
    return {};
  }
  auto argv = Command;
  argv.append(Stage);
  return builtin::runCommand(
      owner, Directory, argv, TimeoutMs,
      [this, done = std::move(done)](QJsonObject result) {
        result["candidate_sha256"] = QString::fromLatin1(digest(Candidate));
        // A rejection is actionable only if it concerns this candidate
        // and the approved input files are still current.
        QString error;
        if (!result.contains("error") && result.value("exit_code") != 0 &&
            !verifyStage(error))
          result["error"] = error;
        done(std::move(result));
      });
}

bool ExpertCheck::verifyStage(QString &error) const {
  QByteArray checked;
  if (!readLocal(Stage, checked, error) || !unchanged(error))
    return false;
  if (checked != Candidate) {
    error = "The checker changed the candidate.";
    return false;
  }
  return true;
}

bool ExpertCheck::publish(QString &error) {
  if (!verifyStage(error))
    return false;
  if (Existed) {
    const auto before =
        QFileInfo(Stage).dir().absoluteFilePath("../before.txt");
    if (!createFile(before, Original, error))
      return false;
  }
  QSaveFile file(QDir(Directory).filePath(Target));
  if (!file.open(QIODevice::WriteOnly) ||
      file.write(Candidate) != Candidate.size() || !file.commit()) {
    error = file.errorString();
    return false;
  }
  return true;
}
} // namespace neverd::harness
