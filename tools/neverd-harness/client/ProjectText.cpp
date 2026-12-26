//===- ProjectText.cpp - Local project text storage -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve exact UTF-8, line endings and the selected project's file boundary.

#include "ProjectText.h"

#include "Config.h"
#include "platform/AppPaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <utility>

namespace neverd::harness {
namespace {
QByteArray encode(QString text, bool bom, bool crlf) {
  if (crlf)
    text.replace("\n", "\r\n");
  auto bytes = text.toUtf8();
  if (bom)
    bytes.prepend("\xef\xbb\xbf");
  return bytes;
}

bool privateComponent(const QString &part) {
  return part.compare(".git", Qt::CaseInsensitive) == 0 ||
         part.endsWith(".neverd", Qt::CaseInsensitive) ||
         isHarnessStatePath(part);
}

} // namespace

bool isProjectFile(const QString &root, const QString &relative,
                   const QStringList &objects, bool deletion) {
  if (root.isEmpty() || !QDir::isAbsolutePath(root) || isRemotePath(root) ||
      !isContainedRelativePath(relative) || relative.contains(QChar::Null))
    return false;
  QDir dir(root);
  const auto parts = relative.split('/');
  for (const auto &part : parts) {
    if (part.isEmpty() || part == "." || privateComponent(part))
      return false;
    const QFileInfo step(dir, part);
    if (step.isSymLink() || step.isJunction())
      return false;
    dir.setPath(step.absoluteFilePath());
  }
  const QFileInfo file(dir.path());
  if (file.exists() && !file.isFile())
    return false;
  const auto base = QFileInfo(root).canonicalFilePath();
  QFileInfo ancestor(file.absolutePath());
  // Git still needs to show the deleted path when a whole directory
  // disappeared. The component walk above rejects any linked prefix.
  if (deletion && !file.exists()) {
    while (!ancestor.exists() && !ancestor.isRoot())
      ancestor.setFile(ancestor.absolutePath());
  }
  const auto parent = ancestor.canonicalFilePath();
  if (base.isEmpty() || parent.isEmpty() ||
      (base != parent &&
       !isContainedRelativePath(QDir(base).relativeFilePath(parent))))
    return false;
  for (const auto &object : objects) {
    if (!object.isEmpty() &&
        (QFileInfo(object) == file ||
         QDir::cleanPath(object) == file.absoluteFilePath()))
      return false;
  }
  return true;
}

QString ProjectText::path() const {
  return Relative.isEmpty() ? QString{} : QDir(Root).filePath(Relative);
}

QString ProjectText::encoding() const {
  return QString(Bom ? "UTF-8 BOM" : "UTF-8") +
         (CrLf ? "  ·  CRLF" : "  ·  LF");
}
bool ProjectText::fail(const QString &message, bool conflict) {
  Problem = message;
  Conflict = conflict;
  return false;
}

bool ProjectText::open(const QString &root, const QString &path,
                       const QStringList &objects, bool create,
                       QString &content) {
  if (isRemotePath(root) || isRemotePath(path))
    return fail(
        QCoreApplication::translate("neverd::harness::ProjectDocument",
                                    "Choose a local file in this project."));
  const auto relative =
      QDir(root).relativeFilePath(QDir::fromNativeSeparators(path));
  if (!isProjectFile(root, relative, objects))
    return fail(QCoreApplication::translate(
        "neverd::harness::ProjectDocument",
        "Choose a project text file, not a link, private data or an "
        "analysis object."));

  QFile file(QDir(root).filePath(relative));
  QByteArray bytes;
  if (create) {
    if (file.exists())
      return fail(
          QCoreApplication::translate("neverd::harness::ProjectDocument",
                                      "A file already exists at this path."));
  } else {
    if (!file.open(QIODevice::ReadOnly))
      return fail(file.errorString());
    bytes = file.read(kMaxEditorBytes + 1);
    if (file.error() != QFileDevice::NoError)
      return fail(file.errorString());
    if (bytes.size() > kMaxEditorBytes)
      return fail(QCoreApplication::translate(
                      "neverd::harness::ProjectDocument",
                      "The editor supports UTF-8 files up to %1 KiB.")
                      .arg(kMaxEditorBytes / 1024));
  }
  // QTextDocument normalizes paragraph separators. Never use toPlainText()
  // on save: it also silently turns non-breaking spaces into normal spaces.
  auto text = QString::fromUtf8(bytes);
  const bool bom = bytes.startsWith("\xef\xbb\xbf");
  const bool crlf = text.contains("\r\n");
  if (crlf)
    text.replace("\r\n", "\n");
  if (text.contains(QChar::Null) || text.contains(QChar::ParagraphSeparator) ||
      text.contains('\r') || !bytes.isValidUtf8() ||
      encode(text, bom, crlf) != bytes)
    return fail(QCoreApplication::translate(
        "neverd::harness::ProjectDocument",
        "Use UTF-8 text with consistent LF or CRLF line endings."));

  Root = root;
  CanonicalRoot = QFileInfo(root).canonicalFilePath();
  Relative = relative;
  Bom = bom;
  CrLf = crlf;
  NewFile = create;
  Original = std::move(bytes);
  content = std::move(text);
  Problem.clear();
  Conflict = false;
  return true;
}

bool ProjectText::unchanged(const QStringList &objects) const {
  if (QFileInfo(Root).canonicalFilePath() != CanonicalRoot ||
      !isProjectFile(Root, Relative, objects))
    return false;
  QFile current(path());
  if (NewFile)
    return !current.exists();
  return current.open(QIODevice::ReadOnly) &&
         current.size() == Original.size() &&
         current.read(Original.size() + 1) == Original &&
         current.error() == QFileDevice::NoError;
}

bool ProjectText::save(const QStringList &objects, const QString &text) {
  if (Relative.isEmpty())
    return false;
  const auto changed = QCoreApplication::translate(
      "neverd::harness::ProjectDocument",
      "The file changed on disk. Reload or copy your edits before continuing.");
  if (!unchanged(objects))
    return fail(changed, true);
  if (!text.isValidUtf16() || text.contains(QChar::Null) || text.contains('\r'))
    return fail(QCoreApplication::translate(
        "neverd::harness::ProjectDocument",
        "Use UTF-8 text with consistent LF or CRLF line endings."));
  auto bytes = encode(text, Bom, CrLf);
  if (bytes.size() > kMaxEditorBytes)
    return fail(QCoreApplication::translate(
                    "neverd::harness::ProjectDocument",
                    "The editor supports UTF-8 files up to %1 KiB.")
                    .arg(kMaxEditorBytes / 1024));
  if (NewFile) {
    // NewOnly prevents replacing an independently created file, including a
    // name chosen after the editor tab was opened but before its first save.
    QFile file(path());
    if (!file.open(QIODevice::NewOnly | QIODevice::WriteOnly))
      return fail(file.errorString());
    if (file.write(bytes) != bytes.size() || !file.flush()) {
      const auto error = file.errorString();
      file.remove();
      return fail(error);
    }
  } else if (bytes != Original) {
    QSaveFile file(path());
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
      return fail(file.errorString());
    if (!unchanged(objects))
      return fail(changed, true);
    if (!file.commit())
      return fail(file.errorString());
  }
  Original = std::move(bytes);
  NewFile = false;
  Problem.clear();
  Conflict = false;
  return true;
}
} // namespace neverd::harness
