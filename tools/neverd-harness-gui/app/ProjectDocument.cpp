//===- ProjectDocument.cpp - Local text editor buffers --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ProjectDocument.h"

#include "Config.h"
#include "platform/AppPaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextCursor>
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

// Choose what Tab inserts once, on open. Do not convert existing whitespace.
QString indentFor(QStringView language, QStringView text) {
  if (language == u"make")
    return "\t";
  static const QRegularExpression indent(QStringLiteral(R"(^(\t| {2}| {4})\S)"),
                                         QRegularExpression::MultilineOption);
  const auto match =
      indent.matchView(text.left(kSourceLanguageProbeCharacters));
  if (match.hasMatch())
    return match.captured(1);
  if (language == u"go")
    return "\t";
  return language == u"yaml" ? "  " : "    ";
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

QString ProjectDocument::path() const {
  return Relative.isEmpty() ? QString{} : QDir(Root).filePath(Relative);
}

QString ProjectDocument::relativePath() const { return Relative; }
QString ProjectDocument::language() const { return Language; }
QString ProjectDocument::indentation() const { return Indent; }
QString ProjectDocument::encoding() const {
  return QString(Bom ? "UTF-8 BOM" : "UTF-8") +
         (CrLf ? "  ·  CRLF" : "  ·  LF");
}
bool ProjectDocument::modified() const {
  return NewFile || (Document && Document->isModified());
}
bool ProjectDocument::conflict() const { return Conflict; }
QString ProjectDocument::problem() const { return Problem; }

void ProjectDocument::attach(QQuickTextDocument *document) {
  attachText(document->textDocument());
}

void ProjectDocument::attachText(QTextDocument *document) {
  Document = document;
  Highlighter = new syntax::EditorHighlighter(Document.data());
  connect(Document, &QTextDocument::modificationChanged, this,
          &ProjectDocument::modifiedChanged);
}

bool ProjectDocument::fail(const QString &message, bool conflict) {
  Problem = message;
  Conflict = conflict;
  emit problemChanged();
  return false;
}

bool ProjectDocument::open(const QString &root, const QString &path,
                           const QStringList &objects, bool create) {
  if (isRemotePath(root) || isRemotePath(path))
    return fail(tr("Choose a local file in this project."));
  const auto relative =
      QDir(root).relativeFilePath(QDir::fromNativeSeparators(path));
  if (!isProjectFile(root, relative, objects))
    return fail(tr("Choose a project text file, not a link, private data or an "
                   "analysis object."));

  QFile file(QDir(root).filePath(relative));
  QByteArray bytes;
  if (create) {
    if (file.exists())
      return fail(tr("A file already exists at this path."));
  } else {
    if (!file.open(QIODevice::ReadOnly))
      return fail(file.errorString());
    bytes = file.read(kMaxEditorBytes + 1);
    if (file.error() != QFileDevice::NoError)
      return fail(file.errorString());
    if (bytes.size() > kMaxEditorBytes)
      return fail(tr("The editor supports UTF-8 files up to %1 KiB.")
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
    return fail(tr("Use UTF-8 text with consistent LF or CRLF line endings."));

  Root = root;
  CanonicalRoot = QFileInfo(root).canonicalFilePath();
  Relative = relative;
  Language = syntax::detect(relative, text);
  Indent = indentFor(Language, text);
  Bom = bom;
  CrLf = crlf;
  NewFile = create;
  Original = std::move(bytes);
  Document->setPlainText(text);
  Document->setModified(false);
  Problem.clear();
  Conflict = false;
  emit opened();
  emit modifiedChanged();
  emit problemChanged();
  return true;
}

bool ProjectDocument::reload(const QStringList &objects) {
  return open(Root, path(), objects, false);
}

bool ProjectDocument::unchanged(const QStringList &objects) const {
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

bool ProjectDocument::save(const QStringList &objects) {
  if (!Document || Relative.isEmpty())
    return false;
  const auto changed = tr(
      "The file changed on disk. Reload or copy your edits before continuing.");
  if (!unchanged(objects))
    return fail(changed, true);
  QString text = Document->toRawText();
  text.replace(QChar::ParagraphSeparator, '\n');
  if (!text.isValidUtf16() || text.contains(QChar::Null) || text.contains('\r'))
    return fail(tr("Use UTF-8 text with consistent LF or CRLF line endings."));
  auto bytes = encode(text, Bom, CrLf);
  if (bytes.size() > kMaxEditorBytes)
    return fail(tr("The editor supports UTF-8 files up to %1 KiB.")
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
  Document->setModified(false);
  Problem.clear();
  Conflict = false;
  emit modifiedChanged();
  emit problemChanged();
  return true;
}

void ProjectDocument::style(const QString &language,
                            const QVariantMap &palette) {
  if (Highlighter)
    Highlighter->setStyle(language, palette);
}

int ProjectDocument::lineStart(int number) const {
  if (!Document || number < 1 || number > Document->blockCount())
    return -1;
  return Document->findBlockByNumber(number - 1).position();
}

int ProjectDocument::lineAt(int position) const {
  return Document ? Document->findBlock(position).blockNumber() + 1 : 0;
}

QVariantList ProjectDocument::visibleLines(int first, int last) const {
  return Document ? syntax::lineOffsets(*Document, first, last)
                  : QVariantList{};
}

int ProjectDocument::findText(const QString &term, int start, bool backward,
                              bool matchCase) const {
  if (term.isEmpty() || !Document)
    return -1;
  QTextDocument::FindFlags flags;
  if (backward)
    flags |= QTextDocument::FindBackward;
  if (matchCase)
    flags |= QTextDocument::FindCaseSensitively;
  auto cursor = Document->find(term, start, flags);
  if (cursor.isNull())
    cursor = Document->find(term, backward ? Document->characterCount() - 1 : 0,
                            flags);
  return cursor.isNull() ? -1 : cursor.selectionStart();
}

int ProjectDocument::replace(int start, int end, const QString &replacement) {
  QTextCursor cursor(Document);
  cursor.setPosition(start);
  cursor.setPosition(end, QTextCursor::KeepAnchor);
  cursor.insertText(replacement);
  return cursor.position();
}

int ProjectDocument::replaceAll(const QString &term, const QString &replacement,
                                bool matchCase) {
  if (term.isEmpty())
    return 0;
  const auto flags = matchCase ? QTextDocument::FindCaseSensitively
                               : QTextDocument::FindFlags{};
  QTextCursor group(Document);
  group.beginEditBlock();
  int count = 0;
  auto cursor = Document->find(term, 0, flags);
  while (!cursor.isNull()) {
    cursor.insertText(replacement);
    ++count;
    cursor = Document->find(term, cursor.position(), flags);
  }
  group.endEditBlock();
  return count;
}

} // namespace neverd::harness
