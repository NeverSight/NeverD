//===- MarkdownDocument.cpp - Native chat document -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Style parsed document structure rather than implementing Markdown with
/// regular expressions. Streaming reparses only the changed message.
//===----------------------------------------------------------------------===//
#include "MarkdownDocument.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextTable>
#include <algorithm>

namespace neverd::harness {
namespace {
constexpr int kCodeFrameProperty = QTextFormat::UserProperty;
constexpr int kCodeSpacerProperty = QTextFormat::UserProperty + 1;
constexpr int kCodeLanguageProperty = QTextFormat::UserProperty + 2;

// Highlight only explicit, recognized fences. Share the editor's word
// lists, not its Widgets theme or its assumptions about a whole source file.
const QSet<QString> *keywordsFor(const QString &language) {
  static const auto words = [] {
    QHash<QString, QSet<QString>> result;
#define NEVERD_TYPE_SOURCE_KEYWORD(Language, Word)                             \
  result[Language].insert(Word);
#define NEVERD_TYPE_SOURCE_BUILTIN(Language, Word)                             \
  result[Language].insert(Word);
#include "TypeSourceVocabulary.def"
#define NEVERD_C_CONTROL(Word) result["c"].insert(Word);
#define NEVERD_C_KEYWORD(Word) result["c"].insert(Word);
#define NEVERD_C_TYPE(Word) result["c"].insert(Word);
#define NEVERD_GO_CONTROL(Word) result["go"].insert(Word);
#define NEVERD_GO_KEYWORD(Word) result["go"].insert(Word);
#define NEVERD_RUST_CONTROL(Word) result["rust"].insert(Word);
#define NEVERD_RUST_KEYWORD(Word) result["rust"].insert(Word);
#include "CodeVocabulary.def"
    result["cpp"].unite(result["c"]);
    result["cpp"].unite({"auto", "namespace", "using", "template", "nullptr",
                         "public", "private", "new", "delete", "constexpr"});
    result["python"].unite({"from", "for", "while", "with", "as", "try",
                            "except", "finally", "raise", "elif", "yield",
                            "async", "await", "break", "continue"});
    result["json"] = {"true", "false", "null"};
    result["javascript"].unite(result["json"]);
    result["javascript"].unite({"for", "while", "import", "from", "export",
                                "default", "async", "await", "new"});
    result["sh"] = {"if",   "then",  "else", "fi",   "for",    "in",      "do",
                    "done", "while", "case", "esac", "export", "function"};
    return result;
  }();
  const auto it = words.constFind(language);
  return it == words.cend() ? nullptr : &it.value();
}

QString fenceLanguage(const QString &label) {
  static const QHash<QString, QString> aliases{
      {"py", "python"},     {"python3", "python"}, {"c++", "cpp"},
      {"js", "javascript"}, {"ts", "javascript"},  {"typescript", "javascript"},
      {"rs", "rust"},       {"shell", "sh"},       {"bash", "sh"},
      {"zsh", "sh"}};
  const auto name = label.section(' ', 0, 0).toLower();
  return aliases.value(name, name);
}

void colorCode(const QTextBlock &block, const QString &language,
               const QVariantMap &syntax) {
  const auto *keywords = keywordsFor(language);
  if (!keywords)
    return;
  const auto comment = language == "python" || language == "sh" ? "#"
                       : language == "lua"                      ? "--"
                                                                : "//";
  // Consume quoted strings before looking for comment markers. An
  // unfinished string at the end of a streamed line is still a string.
  static const QRegularExpression token(QStringLiteral(
      R"re("(?:[^"\\]|\\.)*+"?|'(?:[^'\\]|\\.)*+'?|//|--|#|\b(?:0[xX][0-9a-fA-F]+|\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)\b|\b[A-Za-z_]\w*)re"));
  const auto line = block.text();
  auto matches = token.globalMatch(line);
  QTextCursor cursor(block);
  while (matches.hasNext()) {
    const auto match = matches.next();
    const auto word = match.capturedView();
    const bool rest = language != "json" && word == QLatin1String(comment);
    QString role;
    if (rest)
      role = "comment";
    else if (word.startsWith('"') || word.startsWith('\''))
      role = "string";
    else if (word.front().isDigit())
      role = "number";
    else if (keywords->contains(word.toString()))
      role = "keyword";
    else
      continue;
    QTextCharFormat format;
    format.setForeground(syntax.value(role).value<QColor>());
    cursor.setPosition(block.position() + match.capturedStart());
    cursor.setPosition(block.position() +
                           (rest ? line.size() : match.capturedEnd()),
                       QTextCursor::KeepAnchor);
    cursor.mergeCharFormat(format);
    if (rest)
      break;
  }
}
} // namespace
MarkdownDocument::MarkdownDocument(QObject *parent) : QObject(parent) {
  Document.setUndoRedoEnabled(false);
  Document.setDocumentMargin(0);
  Document.setIndentWidth(24);
}
void MarkdownDocument::setDocument(QQuickTextDocument *document) {
  if (Target == document)
    return;
  Target = document;
  if (Target) {
    Document.setDefaultFont(Target->textDocument()->defaultFont());
    Target->setTextDocument(&Document);
  }
  emit documentChanged();
}
void MarkdownDocument::render(const QString &source, bool markdown, QColor text,
                              QColor code, QColor link, QColor border,
                              const QFont &font, qreal codePointSize,
                              const QVariantMap &syntax) {
  Document.setDefaultFont(font);
  Source = source;
  CodeBlocks.clear();
  QuotePositions.clear();
  if (markdown)
    Document.setMarkdown(source, QTextDocument::MarkdownFeatures(
                                     QTextDocument::MarkdownDialectGitHub) |
                                     QTextDocument::MarkdownNoHTML);
  else
    Document.setPlainText(source);
  // The document is attached to a live TextEdit. One edit block makes the
  // formatting passes below relayout once instead of once per fragment.
  QTextCursor batch(&Document);
  batch.beginEditBlock();
  // Replace images with labels. Both automatic remote loads and invisible
  // broken-image placeholders are inappropriate in a research transcript.
  QList<QPair<int, QString>> images;
  for (auto block = Document.begin(); block.isValid(); block = block.next())
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment();
      if (fragment.charFormat().isImageFormat())
        images.append(
            {fragment.position(), fragment.charFormat()
                                      .property(QTextFormat::ImageAltText)
                                      .toString()});
    }
  for (auto it = images.crbegin(); it != images.crend(); ++it) {
    QTextCursor cursor(&Document);
    cursor.setPosition(it->first);
    cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    cursor.insertText("[" + (it->second.isEmpty() ? tr("Image") : it->second) +
                      "]");
  }
  // After a fence Qt can leave a paragraph separator before the first
  // header in a Markdown table. Remove only that empty paragraph, never
  // the boundary of a genuinely empty cell.
  for (auto *frame : Document.rootFrame()->childFrames()) {
    auto *table = qobject_cast<QTextTable *>(frame);
    if (!table)
      continue;
    const auto cell = table->cellAt(0, 0);
    auto first = cell.firstCursorPosition();
    if (first.block().length() == 1 &&
        first.position() < cell.lastCursorPosition().position())
      first.deleteChar();
  }
  const auto mono =
      QFontDatabase::hasFamily("JetBrains Mono NL")
          ? QString("JetBrains Mono NL")
          : QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
  const auto isCode = [markdown](const QTextBlockFormat &format) {
    return markdown && (format.hasProperty(QTextFormat::BlockCodeFence) ||
                        format.hasProperty(QTextFormat::BlockCodeLanguage) ||
                        format.nonBreakableLines());
  };
  // Keep code selectable in the same document. QML paints a rounded panel
  // for each frame and places a copy action in its top margin.
  QList<QPair<int, int>> codeRanges;
  for (auto block = Document.begin(); block.isValid(); block = block.next()) {
    if (!isCode(block.blockFormat()))
      continue;
    const int end = block.position() + block.length() - 1;
    // Consecutive fences can be adjacent in Qt's parsed blocks even
    // when the source has a blank line between them.
    if (!codeRanges.isEmpty() &&
        codeRanges.last().second + 1 == block.position() &&
        block.previous().blockFormat().property(
            QTextFormat::BlockCodeLanguage) ==
            block.blockFormat().property(QTextFormat::BlockCodeLanguage))
      codeRanges.last().second = end;
    else
      codeRanges.append({block.position(), end});
  }
  for (auto it = codeRanges.crbegin(); it != codeRanges.crend(); ++it) {
    QTextCursor cursor(&Document);
    cursor.setPosition(it->first);
    cursor.setPosition(it->second, QTextCursor::KeepAnchor);
    QTextFrameFormat format;
    format.setProperty(kCodeFrameProperty, true);
    // Inserting the frame splits the first paragraph and can move its
    // Markdown language onto the empty outer block.
    const auto language = Document.findBlock(it->first).blockFormat().property(
        QTextFormat::BlockCodeLanguage);
    format.setProperty(kCodeLanguageProperty, language.toString());
    format.setPadding(14);
    format.setTopMargin(std::max(32, QFontMetrics(font).height() + 12));
    format.setBottomMargin(6);
    format.setWidth(QTextLength(QTextLength::PercentageLength, 100));
    auto *frame = cursor.insertFrame(format);
    // Qt inserts empty outer paragraphs to delimit a frame. They are layout
    // separators, not blank lines supplied by the author.
    for (const auto &block : {frame->firstCursorPosition().block().previous(),
                              frame->lastCursorPosition().block().next()}) {
      if (!block.isValid() || !block.text().isEmpty())
        continue;
      QTextCursor spacer(block);
      auto spacerFormat = block.blockFormat();
      spacerFormat.setProperty(kCodeSpacerProperty, true);
      spacer.setBlockFormat(spacerFormat);
    }
  }
  bool previousCode = false;
  for (auto block = Document.begin(); block.isValid(); block = block.next()) {
    auto format = block.blockFormat();
    QTextCursor cursor(block);
    const bool fenced =
        cursor.currentFrame()->frameFormat().boolProperty(kCodeFrameProperty);
    const int heading = format.headingLevel();
    const auto *table = cursor.currentTable();
    const bool tableHeader = table && table->cellAt(cursor).row() == 0;
    // Qt can leave the headings left aligned even for a right-aligned
    // numeric column. Follow the alignment parsed for its body.
    if (tableHeader && table->rows() > 1) {
      const auto body = table->cellAt(1, table->cellAt(cursor).column());
      format.setAlignment(body.firstCursorPosition().blockFormat().alignment());
    }
    const bool compact = heading > 0 || table;
    format.setLineHeight(fenced    ? 124
                         : compact ? 120
                                   : 134,
                         QTextBlockFormat::ProportionalHeight);
    if (!markdown) {
      // Plain text is code or a file: its lines follow one another as in an
      // editor, not as paragraphs.
      format.setLineHeight(120, QTextBlockFormat::ProportionalHeight);
      format.setTopMargin(0);
      format.setBottomMargin(0);
    } else if (fenced) {
      format.clearBackground();
      format.setLeftMargin(0);
      format.setRightMargin(0);
      // Long code wraps inside its bubble; no content is clipped.
      format.setNonBreakableLines(false);
      format.setTopMargin(0);
      format.setBottomMargin(0);
      if (previousCode && !CodeBlocks.isEmpty()) {
        CodeBlocks.last().End = block.position() + block.length();
        CodeBlocks.last().Text += '\n' + block.text();
      } else
        CodeBlocks.append({block.position(), block.position() + block.length(),
                           block.text()});
    } else {
      // Cell padding owns the table's rhythm, not paragraph margins.
      format.setTopMargin(table || block.blockNumber() == 0 ? 0
                          : heading                         ? 16
                          : block.textList()                ? 2
                                                            : 8);
      format.setBottomMargin(table ? 0 : block.textList() ? 2 : 4);
      if (!table && format.intProperty(QTextFormat::BlockQuoteLevel) > 0) {
        format.setLeftMargin(14);
        format.setRightMargin(14);
        format.clearBackground();
        QuotePositions.append(block.position());
      }
    }
    previousCode = fenced;
    if (format.boolProperty(kCodeSpacerProperty)) {
      format.setLineHeight(1, QTextBlockFormat::FixedHeight);
      format.setTopMargin(0);
      format.setBottomMargin(0);
    }
    cursor.setBlockFormat(format);
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment();
      if (!fragment.isValid())
        continue;
      auto character = fragment.charFormat();
      character.setForeground(character.isAnchor() ? link : text);
      // The paragraph removed after a fence can also leave the first
      // heading in the body weight. Style the row as a single unit.
      if (tableHeader)
        character.setFontWeight(QFont::DemiBold);
      if (!markdown || fenced || character.fontFixedPitch()) {
        character.setFontFamilies({mono});
        character.setFontFixedPitch(true);
        if (codePointSize > 0)
          character.setFontPointSize(codePointSize);
        else if (font.pointSizeF() > 0)
          character.setFontPointSize(font.pointSizeF() * 0.94);
        if (character.fontWeight() < QFont::Medium)
          character.setFontWeight(QFont::Medium);
        if (markdown && !fenced) {
          character.setBackground(code);
          if (!character.isAnchor() && !syntax.isEmpty())
            character.setForeground(syntax.value("inlineCode").value<QColor>());
        } else
          character.clearBackground();
      } else {
        character.setFontFamilies(font.families());
        // Keep a reply in the reading column, not at HTML's display sizes.
        // Preserve the parsed heading level for selection and accessibility.
        if (heading && font.pointSizeF() > 0) {
          character.clearProperty(QTextFormat::FontSizeAdjustment);
          const qreal scale = heading == 1 ? 1.32 : heading == 2 ? 1.18 : 1.06;
          character.setFontPointSize(font.pointSizeF() * scale);
          character.setFontWeight(QFont::DemiBold);
        }
      }
      cursor.setPosition(fragment.position());
      cursor.setPosition(fragment.position() + fragment.length(),
                         QTextCursor::KeepAnchor);
      cursor.setCharFormat(character);
    }
    // Merging foreground ranges splits fragments. Do this only after the
    // fragment walk, without changing the text, selection or copy ranges.
    if (fenced && !syntax.isEmpty())
      colorCode(
          block,
          fenceLanguage(cursor.currentFrame()->frameFormat().stringProperty(
              kCodeLanguageProperty)),
          syntax);
  }
  const auto styleTables = [&](auto &&self, QTextFrame *frame) -> void {
    for (auto *child : frame->childFrames()) {
      if (auto *table = qobject_cast<QTextTable *>(child)) {
        auto format = table->format();
        format.setTopMargin(10);
        format.setBottomMargin(6);
        format.setBorder(0.5);
        format.setBorderBrush(border);
        format.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
        format.setCellPadding(7);
        format.setHeaderRowCount(1);
        format.setCellSpacing(0);
        format.setWidth(QTextLength(QTextLength::PercentageLength, 100));
        table->setFormat(format);
        // Quick paints cell backgrounds inside the padding, leaving
        // disconnected strips. Use the header weight and one clean grid.
      }
      self(self, child);
    }
  };
  styleTables(styleTables, Document.rootFrame());
  batch.endEditBlock();
  Document.setModified(false);
}
QVariantList MarkdownDocument::codePanels() const {
  QVariantList panels;
  for (const auto &block : CodeBlocks) {
    QTextCursor cursor(Document.findBlock(block.Begin));
    auto *frame = cursor.currentFrame();
    const auto format = frame->frameFormat();
    if (!format.boolProperty(kCodeFrameProperty))
      continue;
    const auto bounds = Document.documentLayout()->frameBoundingRect(frame);
    const auto language = format.stringProperty(kCodeLanguageProperty);
    panels.append(QVariantMap{{"position", block.Begin},
                              {"language", language},
                              {"bounds", bounds},
                              {"headerHeight", format.topMargin()}});
  }
  return panels;
}

QVariantList MarkdownDocument::quoteBars() const {
  QVariantList bars;
  for (const int position : QuotePositions)
    bars.append(Document.documentLayout()->blockBoundingRect(
        Document.findBlock(position)));
  return bars;
}

void MarkdownDocument::copySource() const {
  QGuiApplication::clipboard()->setText(Source);
}
bool MarkdownDocument::hasCodeAt(int position) const {
  return std::any_of(CodeBlocks.cbegin(), CodeBlocks.cend(),
                     [position](const auto &block) {
                       return position >= block.Begin && position < block.End;
                     });
}
void MarkdownDocument::copyCodeAt(int position) const {
  for (const auto &block : CodeBlocks)
    if (position >= block.Begin && position < block.End) {
      QGuiApplication::clipboard()->setText(block.Text);
      return;
    }
}
} // namespace neverd::harness
