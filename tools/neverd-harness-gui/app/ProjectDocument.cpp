//===- ProjectDocument.cpp - Local text editor buffers --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ProjectDocument.h"

#include "Config.h"

#include <QRegularExpression>
#include <QTextBlock>
#include <QTextLayout>
#include <algorithm>
#include <iterator>
#include <utility>

namespace neverd::harness {
namespace {

// In source files an underscore is part of a name, not a word boundary.
bool inWord(QStringView text, qsizetype at) {
  if (at < 0 || at >= text.size())
    return false;
  char32_t c = text[at].unicode();
  if (QChar::isLowSurrogate(c) && at && text[at - 1].isHighSurrogate())
    c = QChar::surrogateToUcs4(text[at - 1], text[at]);
  else if (QChar::isHighSurrogate(c) && at + 1 < text.size() &&
           text[at + 1].isLowSurrogate())
    c = QChar::surrogateToUcs4(text[at], text[at + 1]);
  return c == '_' || QChar::isLetterOrNumber(c) || QChar::isMark(c);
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

} // namespace

QString ProjectDocument::path() const { return File.path(); }

QString ProjectDocument::relativePath() const { return File.relativePath(); }
QString ProjectDocument::language() const { return Language; }
QString ProjectDocument::indentation() const { return Indent; }
QString ProjectDocument::encoding() const { return File.encoding(); }
bool ProjectDocument::newFile() const { return File.newFile(); }
bool ProjectDocument::modified() const {
  return File.newFile() || (Document && Document->isModified());
}
bool ProjectDocument::conflict() const { return File.conflict(); }
QString ProjectDocument::problem() const { return File.problem(); }

void ProjectDocument::attach(QQuickTextDocument *document) {
  attachText(document->textDocument());
}

void ProjectDocument::attachText(QTextDocument *document) {
  clearFind();
  Document = document;
  connect(Document, &QTextDocument::contentsChanged, this,
          [this] { Search.Term.clear(); });
  Highlighter = new syntax::EditorHighlighter(Document.data());
  connect(Document, &QTextDocument::modificationChanged, this,
          &ProjectDocument::modifiedChanged);
}

bool ProjectDocument::open(const QString &root, const QString &path,
                           const QStringList &objects, bool create) {
  QString text;
  if (!File.open(root, path, objects, create, text)) {
    emit problemChanged();
    return false;
  }
  Language = syntax::detect(relativePath(), text);
  Indent = indentFor(Language, text);
  clearFind();
  Document->setPlainText(text);
  Document->setModified(false);
  emit opened();
  emit modifiedChanged();
  emit problemChanged();
  return true;
}

bool ProjectDocument::reload(const QStringList &objects) {
  return open(File.root(), path(), objects, false);
}

bool ProjectDocument::save(const QStringList &objects) {
  if (!Document || relativePath().isEmpty())
    return false;
  QString text = Document->toRawText();
  text.replace(QChar::ParagraphSeparator, '\n');
  if (!File.save(objects, text)) {
    emit problemChanged();
    return false;
  }
  Document->setModified(false);
  emit modifiedChanged();
  emit problemChanged();
  return true;
}

void ProjectDocument::style(const QString &language,
                            const QVariantMap &palette) {
  if (Highlighter)
    Highlighter->setStyle(language, palette);
}

void ProjectDocument::alignReviewRows(ProjectDocument *other) {
  auto *left = Document.data();
  auto *right = other ? other->Document.data() : nullptr;
  if (!left || !right)
    return;

  // A CJK or emoji fallback on just one side can change its line metrics.
  // Measure the actual unwrapped layouts once, not on each scroll. Add only
  // the difference below the shorter line, never spaces in the copied text.
  left->size();
  right->size();
  const auto height = [](const QTextBlock &block) {
    const auto *layout = block.layout();
    return qCeil(layout->boundingRect().height());
  };
  const auto pad = [](QTextCursor &cursor, const QTextBlock &block, int gap) {
    auto format = block.blockFormat();
    if (format.lineHeight() == gap)
      return;
    format.setLineHeight(gap, QTextBlockFormat::LineDistanceHeight);
    cursor.setPosition(block.position());
    cursor.setBlockFormat(format);
  };
  QTextCursor before(left), after(right);
  before.beginEditBlock();
  after.beginEditBlock();
  for (auto a = left->begin(), b = right->begin(); a.isValid() && b.isValid();
       a = a.next(), b = b.next()) {
    const auto delta = height(b) - height(a);
    pad(before, a, qMax(0, delta));
    pad(after, b, qMax(0, -delta));
  }
  before.endEditBlock();
  after.endEditBlock();
}

int ProjectDocument::lineStart(int number) const {
  return sourcePosition(number, 1);
}

int ProjectDocument::sourcePosition(int number, int column) const {
  if (!Document || number < 1 || number > Document->blockCount())
    return -1;
  return syntax::columnPosition(Document->findBlockByNumber(number - 1),
                                column);
}

int ProjectDocument::lineAt(int position) const {
  return Document ? Document->findBlock(position).blockNumber() + 1 : 0;
}

int ProjectDocument::restorePosition(int line, int column) const {
  if (!Document)
    return 0;
  const auto block = Document->findBlockByNumber(
      std::clamp(line, 1, Document->blockCount()) - 1);
  return syntax::columnPosition(block, std::clamp(column, 1, block.length()));
}

int ProjectDocument::navigationLimit() const {
  return kEditorNavigationLocations;
}

QTextCursor ProjectDocument::mark(int anchor, int position) const {
  if (!Document || anchor < 0 || position < 0 ||
      std::max(anchor, position) >= Document->characterCount())
    return {};
  QTextCursor cursor(Document);
  cursor.setPosition(anchor);
  cursor.setPosition(position, QTextCursor::KeepAnchor);
  return cursor;
}

QPoint ProjectDocument::resolveMark(const QTextCursor &mark) const {
  if (mark.isNull() || mark.document() != Document)
    return {-1, -1};
  return {mark.anchor(), mark.position()};
}

QVariantList ProjectDocument::visibleLines(int first, int last) const {
  return Document ? syntax::lineOffsets(*Document, first, last)
                  : QVariantList{};
}

bool ProjectDocument::limitFind(int first, int last) {
  if (!Document || first < 0 || first >= last ||
      last >= Document->characterCount())
    return false;
  FindStart = QTextCursor(Document);
  FindStart.setPosition(first);
  FindStart.setKeepPositionOnInsert(true);
  FindEnd = QTextCursor(Document);
  FindEnd.setPosition(last);
  Search.Term.clear();
  return true;
}

void ProjectDocument::clearFind() {
  FindStart = {};
  FindEnd = {};
  Search = {};
}

const QList<int> &ProjectDocument::matches(const QString &term, bool matchCase,
                                           bool wholeWord) {
  // The query, counter and both replacement actions use one list. Cursor
  // moves and repeated F3 only look up an offset, never rescan the buffer.
  if (term.isEmpty() || !Document) {
    Search = {};
    return Search.Positions;
  }
  if (Search.Term == term && Search.MatchCase == matchCase &&
      Search.WholeWord == wholeWord)
    return Search.Positions;

  Search = {term, matchCase, wholeWord, {}};
  const int start = FindStart.isNull() ? 0 : FindStart.position();
  const int end =
      FindEnd.isNull() ? Document->characterCount() - 1 : FindEnd.position();
  const auto sensitivity = matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
  // Search complete lines so a selection ending inside a name does not
  // manufacture a word boundary. Qt offsets and QML cursors both use UTF-16.
  for (auto block = Document->findBlock(start);
       block.isValid() && block.position() < end; block = block.next()) {
    const auto text = block.text();
    const int limit = qMin(end - block.position(), int(text.size()));
    const auto span = QStringView(text).first(limit);
    for (qsizetype from = qMax(0, start - block.position()); from < limit;) {
      const auto hit = span.indexOf(term, from, sensitivity);
      if (hit < 0)
        break;
      const auto after = hit + term.size();
      if (wholeWord && (inWord(text, hit - 1) || inWord(text, after))) {
        from = hit + 1;
        continue;
      }
      Search.Positions.append(block.position() + int(hit));
      from = after;
    }
  }
  return Search.Positions;
}

QPoint ProjectDocument::matchCount(const QString &term, int position,
                                   bool matchCase, bool wholeWord) {
  const auto &hits = matches(term, matchCase, wholeWord);
  const auto it = std::ranges::lower_bound(hits, position);
  return {it != hits.end() && *it == position ? int(it - hits.begin()) + 1 : 0,
          int(hits.size())};
}

int ProjectDocument::findText(const QString &term, int start, bool backward,
                              bool matchCase, bool wholeWord) {
  const auto &hits = matches(term, matchCase, wholeWord);
  if (hits.isEmpty())
    return -1;
  if (backward) {
    const auto it = std::ranges::upper_bound(hits, start - term.size());
    return it == hits.begin() ? hits.back() : *std::prev(it);
  }
  const auto it = std::ranges::lower_bound(hits, start);
  return it == hits.end() ? hits.front() : *it;
}

int ProjectDocument::replace(int start, int end, const QString &replacement) {
  QTextCursor cursor(Document);
  cursor.setPosition(start);
  cursor.setPosition(end, QTextCursor::KeepAnchor);
  cursor.insertText(replacement);
  return cursor.position();
}

int ProjectDocument::replaceAll(const QString &term, const QString &replacement,
                                bool matchCase, bool wholeWord) {
  const auto &hits = matches(term, matchCase, wholeWord);
  if (hits.isEmpty())
    return 0;
  // Apply a single edit, not one document mutation per match. Check the
  // expansion before allocating; save checks the actual encoded byte count.
  const int count = int(hits.size());
  const int first = hits.front();
  const int last = hits.back() + int(term.size());
  const auto growth = count * (replacement.size() - term.size());
  if (growth > 0 && Document->characterCount() - 1 + growth > kMaxEditorBytes)
    return -1;
  QTextCursor cursor(Document);
  cursor.setPosition(first);
  cursor.setPosition(last, QTextCursor::KeepAnchor);
  const auto original = cursor.selectedText();
  QString updated;
  updated.reserve(original.size() + growth);
  int offset = 0;
  for (const int hit : hits) {
    updated += QStringView(original).sliced(offset, hit - first - offset);
    updated += replacement;
    offset = hit - first + int(term.size());
  }
  cursor.insertText(updated);
  return count;
}

} // namespace neverd::harness
