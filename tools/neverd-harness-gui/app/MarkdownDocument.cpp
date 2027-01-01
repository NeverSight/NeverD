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

#include "Config.h"
#include "client/Passage.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QMap>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QTextTable>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <utility>

namespace neverd::harness {
namespace {
constexpr int kCodeFrameProperty = QTextFormat::UserProperty;
constexpr int kCodeSpacerProperty = QTextFormat::UserProperty + 1;
constexpr int kCodeLanguageProperty = QTextFormat::UserProperty + 2;
constexpr qreal kInlinePadding = 4;

// Qt can present two consecutive fences as one run of blocks with
// identical formatting. Walk the source once, matching only lines Qt
// already classified as code. A new opening marker before the matching
// line separates the copy targets and resets multiline token state.
bool beginsFence(QStringView &remaining, const QTextBlock &block,
                 bool adjacent) {
  const auto format = block.blockFormat();
  const auto marker =
      format.stringProperty(QTextFormat::BlockCodeFence).repeated(3);
  if (marker.isEmpty())
    return false;
  const auto content = block.text();
  const auto expected = QStringView(content).trimmed();
  bool followsMarker = false;
  while (!remaining.isEmpty()) {
    const auto end = remaining.indexOf(u'\n');
    auto line = (end < 0 ? remaining : remaining.first(end)).trimmed();
    remaining = end < 0 ? QStringView() : remaining.sliced(end + 1);
    for (int n = format.intProperty(QTextFormat::BlockQuoteLevel);
         n > 0 && line.startsWith('>'); --n)
      line = line.sliced(1).trimmed();
    if ((adjacent || followsMarker) && line == expected)
      return followsMarker;
    adjacent = false;
    followsMarker = line.startsWith(marker);
  }
  return false;
}

// Qt Quick insets frame geometry by the first cell's padding. Derive
// both the header band and dividers from the actual laid-out rows.
qreal rowTop(const QAbstractTextDocumentLayout &layout, const QTextTable &table,
             int row) {
  const auto block = table.cellAt(row, 0).firstCursorPosition().block();
  return layout.blockBoundingRect(block).top() - table.format().cellPadding();
}
} // namespace
MarkdownDocument::MarkdownDocument(QObject *parent) : QObject(parent) {
  Document.setUndoRedoEnabled(false);
  Document.setDocumentMargin(0);
  Document.setIndentWidth(24);
}
QString MarkdownDocument::fileLanguage(const QString &name,
                                       const QString &source) const {
  return syntax::detect(name, source);
}

QString MarkdownDocument::documentLanguage(const QString &language,
                                           const QString &dialect,
                                           const QString &view, int function) {
  return syntax::documentLanguage(language, dialect, view, function);
}

QVariantList MarkdownDocument::languages() const { return syntax::languages(); }

bool MarkdownDocument::needsCharacterWrap(const QString &source) const {
  if (source.size() <= kMaxPreviewWordCharacters)
    return false;
  qsizetype length = 0;
  for (const auto ch : source) {
    if (ch.isSpace())
      length = 0;
    else if (++length > kMaxPreviewWordCharacters)
      return true;
  }
  return false;
}

// Use the same block index for the gutter and one-based file locations.
// Positions refer to the rendered UTF-16 document, not offsets in the file.
int MarkdownDocument::sourcePosition(int number, int column) const {
  if (number < 1 || number > Document.blockCount())
    return -1;
  return syntax::columnPosition(Document.findBlockByNumber(number - 1), column);
}

int MarkdownDocument::sourceLineNumber(int position) const {
  const auto block = Document.findBlock(position);
  return block.isValid() ? block.blockNumber() + 1 : 0;
}

QVariantList MarkdownDocument::sourceLines(int first, int last) const {
  return syntax::lineOffsets(Document, first, last);
}

void MarkdownDocument::render(const QString &source, bool markdown, QColor text,
                              QColor codeText, QColor link, QColor emphasis,
                              const QFont &font, qreal codePointSize,
                              const QVariantMap &syntax,
                              const QString &sourceLanguage) {
  Document.setDefaultFont(font);
  Source = source;
  CodeBlocks.clear();
  QuotePositions.clear();
  InlineCode.clear();
  TableStarts.clear();
  const auto mono =
      QFontDatabase::hasFamily("JetBrains Mono NL")
          ? QString("JetBrains Mono NL")
          : QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
  const auto codeStyle = [&](QTextCharFormat &character) {
    character.setFontFamilies(CodeFamilies.isEmpty() ? QStringList{mono}
                                                     : CodeFamilies);
    character.setFontFixedPitch(true);
    if (codePointSize > 0)
      character.setFontPointSize(codePointSize);
    else if (font.pointSizeF() > 0)
      character.setFontPointSize(font.pointSizeF() * 0.94);
    character.setFontWeight(
        std::max(character.fontWeight(), int(QFont::Medium)));
    character.clearBackground();
  };
  LastCodeLine = {};
  if (!markdown) {
    // Keep literal source out of the Markdown parser, including HTML,
    // angle brackets, tabs, and fence delimiters. Insert and color in a
    // single edit so the live TextEdit wraps only the final document.
    Document.clear();
    QTextCharFormat base;
    base.setForeground(text);
    codeStyle(base);
    auto options = Document.defaultTextOption();
    options.setTabStopDistance(
        4 * QFontMetricsF(base.font()).horizontalAdvance(' '));
    Document.setDefaultTextOption(options);
    const bool code = !sourceLanguage.isEmpty() && sourceLanguage != "plain";
    QTextBlockFormat paragraph;
    paragraph.setLineHeight(120, QTextBlockFormat::ProportionalHeight);
    if (code)
      paragraph.setLayoutDirection(Qt::LeftToRight);
    QTextCursor cursor(&Document);
    cursor.beginEditBlock();
    cursor.setBlockFormat(paragraph);
    cursor.insertText(source, base);
    if (code) {
      syntax::State state;
      for (auto block = Document.begin(); block.isValid(); block = block.next())
        syntax::highlight(block, sourceLanguage, syntax, state);
    }
    cursor.endEditBlock();
    Document.setModified(false);
    return;
  }
  Document.setMarkdown(source, QTextDocument::MarkdownFeatures(
                                   QTextDocument::MarkdownDialectGitHub) |
                                   QTextDocument::MarkdownNoHTML);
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
  // Scale the vertical rhythm with the reader's font, not the chrome.
  const qreal line = QFontMetricsF(font).height();
  const auto isCode = [](const QTextBlockFormat &format) {
    return format.hasProperty(QTextFormat::BlockCodeFence) ||
           format.hasProperty(QTextFormat::BlockCodeLanguage) ||
           format.nonBreakableLines();
  };
  // Keep code selectable in the same document. QML paints a rounded panel
  // for each frame and places a copy action in its top margin.
  QList<QPair<int, int>> codeRanges;
  QStringView remaining(source);
  for (auto block = Document.begin(); block.isValid(); block = block.next()) {
    if (!isCode(block.blockFormat()))
      continue;
    const int end = block.position() + block.length() - 1;
    const bool adjacent = !codeRanges.isEmpty() &&
                          codeRanges.last().second + 1 == block.position();
    const bool newFence = beginsFence(remaining, block, adjacent);
    if (adjacent && !newFence &&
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
    format.setPadding(std::clamp(qRound(line * 0.7), 10, 18));
    format.setTopMargin(std::max(32, QFontMetrics(font).height() + 12));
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
  QList<QTextLayout::FormatRange> formats;
  bool previousCode = false;
  syntax::State state;
  QString language;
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
    format.setLineHeight(fenced             ? 128
                         : heading || table ? 120
                         : block.textList() ? 132
                                            : 140,
                         QTextBlockFormat::ProportionalHeight);
    if (fenced) {
      if (!previousCode) {
        state = {};
        language =
            syntax::fence(cursor.currentFrame()->frameFormat().stringProperty(
                kCodeLanguageProperty));
      }
      // A fence is one source listing. Even punctuation-only lines
      // (notably a closing brace) belong at the source edge in RTL chat.
      format.setLayoutDirection(Qt::LeftToRight);
      format.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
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
      const auto previous = block.previous();
      const bool followsHeading =
          previous.isValid() && previous.blockFormat().headingLevel();
      // A heading introduces the paragraph below it. Keep list siblings
      // close, without collapsing the start of a new list into the prose.
      const bool sameList = block.textList() && previous.isValid() &&
                            previous.textList() == block.textList();
      const qreal gap = table || !previous.isValid() ? 0
                        : heading        ? (heading <= 2 ? 1.15 : 0.95)
                        : sameList       ? 0.12
                        : followsHeading ? 0.3
                                         : 0.58;
      format.setTopMargin(qRound(line * gap));
      format.setBottomMargin(0);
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
      const bool inlined = !fenced && character.fontFixedPitch();
      const bool strong =
          heading || tableHeader || character.fontWeight() >= QFont::Bold;
      character.setForeground(character.isAnchor() ? link
                              : strong || inlined  ? emphasis
                              : fenced             ? codeText
                                                   : text);
      if (fenced || character.fontFixedPitch()) {
        codeStyle(character);
        if (inlined) {
          if (!character.isAnchor() && syntax.contains("inlineCode"))
            character.setForeground(syntax.value("inlineCode").value<QColor>());
          InlineCode.append({fragment.position(), fragment.length()});
        }
      } else {
        character.setFontFamilies(font.families());
        if (strong)
          character.setFontWeight(tableHeader ? QFont::DemiBold : QFont::Bold);
        else if (character.isAnchor())
          character.setFontWeight(QFont::DemiBold);
        // Preserve the parsed heading level for selection and accessibility.
        if (heading && font.pointSizeF() > 0) {
          character.clearProperty(QTextFormat::FontSizeAdjustment);
          const qreal scale = heading == 1   ? 1.36
                              : heading == 2 ? 1.21
                              : heading == 3 ? 1.1
                                             : 1.0;
          character.setFontPointSize(font.pointSizeF() * scale);
        }
      }
      formats.append({fragment.position(), fragment.length(), character});
    }
    // Restyling a heading can merge adjacent plain and emphasized runs,
    // invalidating the block iterator. Apply by position after the walk.
    for (const auto &range : std::as_const(formats)) {
      cursor.setPosition(range.start);
      cursor.setPosition(range.start + range.length, QTextCursor::KeepAnchor);
      cursor.setCharFormat(range.format);
    }
    formats.clear();
    if (fenced && !language.isEmpty()) {
      LastCodeLine = state;
      syntax::highlight(block, language, syntax, state);
    }
  }
  // Make room for the rounded ends without inserting spaces into copied text.
  QTextCharFormat gap;
  gap.setFontLetterSpacingType(QFont::AbsoluteSpacing);
  gap.setFontLetterSpacing(kInlinePadding);
  for (const auto &[position, length] : InlineCode) {
    for (int edge : {position, position + length}) {
      QTextCursor cursor(&Document);
      cursor.setPosition(edge);
      if (!cursor.atBlockStart() &&
          cursor.movePosition(QTextCursor::PreviousCharacter,
                              QTextCursor::KeepAnchor))
        cursor.mergeCharFormat(gap);
    }
  }
  const auto styleTables = [&](auto &&self, QTextFrame *frame) -> void {
    for (auto *child : frame->childFrames()) {
      if (auto *table = qobject_cast<QTextTable *>(child)) {
        auto format = table->format();
        format.setTopMargin(qRound(line * 0.5));
        format.setBottomMargin(qRound(line * 0.3));
        format.setBorder(0);
        format.setCellPadding(std::clamp(qRound(line * 0.32), 5, 10));
        format.setHeaderRowCount(1);
        format.setCellSpacing(0);
        format.setWidth(QTextLength(QTextLength::PercentageLength, 100));
        table->setFormat(format);
        TableStarts.append(table->firstPosition());
      }
      self(self, child);
    }
  };
  styleTables(styleTables, Document.rootFrame());
  batch.endEditBlock();
  Document.setModified(false);
}

bool MarkdownDocument::extendStream(const QString &source, QColor codeText,
                                    const QVariantMap &syntax) {
  if (Source.isEmpty() || source.size() <= Source.size() ||
      !source.startsWith(Source))
    return false;
  const auto suffix = source.mid(Source.size());
  const auto last = Document.lastBlock();
  QTextCursor cursor(last);
  if (!last.blockFormat().boolProperty(kCodeSpacerProperty)) {
    // Only a literal final paragraph can grow without changing Markdown
    // structure. Let Qt handle delimiters, lists, links and line breaks.
    static const QRegularExpression prose(
        QStringLiteral(R"(^[\p{L}\p{M}\p{N} ，。！？、：；,!?;]+\z)"));
    const auto line = last.text();
    if (line.isEmpty() || !Source.endsWith(line) || cursor.currentTable() ||
        last.textList() || last.blockFormat().headingLevel() ||
        !prose.match(line + suffix).hasMatch())
      return false;
    cursor.movePosition(QTextCursor::EndOfBlock);
    cursor.insertText(suffix);
  } else {
    // Qt has already identified the fence. Only extend an exact, open
    // source tail. A delimiter (including one split across chunks), a
    // nested fence or normalized whitespace goes back to the parser.
    auto &code = CodeBlocks.last();
    const qsizetype start = Source.size() - code.Text.size();
    if (code.Text.isEmpty() || start <= 0 || Source[start - 1] != '\n' ||
        !Source.endsWith(code.Text) || suffix.contains('\r') ||
        suffix.contains(QChar::ParagraphSeparator) ||
        suffix.contains(QChar::LineSeparator))
      return false;
    const auto prefix = QStringView(Source).first(start - 1);
    const auto header = prefix.sliced(prefix.lastIndexOf('\n') + 1);
    if ((!header.startsWith(QLatin1String("```")) &&
         !header.startsWith(QLatin1String("~~~"))) ||
        suffix.contains(header.front()))
      return false;
    cursor.setPosition(code.End - 1);
    const auto line = cursor.block();
    const auto language =
        syntax::fence(cursor.currentFrame()->frameFormat().stringProperty(
            kCodeLanguageProperty));
    // A token may be split across writes ("ret" + "urn", for example).
    // Reset only the old last line and recolor it and any new lines.
    cursor.beginEditBlock();
    auto format = cursor.charFormat();
    format.setForeground(codeText);
    cursor.insertText(suffix, format);
    code.End = cursor.position() + 1;
    code.Text += suffix;
    if (!syntax.isEmpty()) {
      cursor.setPosition(line.position(), QTextCursor::KeepAnchor);
      QTextCharFormat ink;
      ink.setForeground(codeText);
      cursor.mergeCharFormat(ink);
      auto state = LastCodeLine;
      for (auto block = line; block.isValid() && block.position() < code.End;
           block = block.next()) {
        LastCodeLine = state;
        syntax::highlight(block, language, syntax, state);
      }
    }
    cursor.endEditBlock();
  }
  Source = source;
  Document.setModified(false);
  return true;
}

// Keep the original text and its selection offsets intact. Paint a separate
// background behind each visual line of an inline span, including table cells.
QVariantList MarkdownDocument::inlineCodeRects() const {
  QVariantList result;
  for (const auto &[position, length] : InlineCode) {
    const auto block = Document.findBlock(position);
    const auto origin =
        Document.documentLayout()->blockBoundingRect(block).topLeft();
    const auto *layout = block.layout();
    const int start = position - block.position();
    const int end = start + length;
    QTextCursor cursor(block);
    cursor.setPosition(position + 1);
    const QFontMetricsF metrics(cursor.charFormat().font());
    const qreal height = std::ceil(metrics.height() * 0.94);
    for (int i = layout->lineForTextPosition(start).lineNumber();
         i >= 0 && i < layout->lineCount(); ++i) {
      const auto line = layout->lineAt(i);
      if (line.textStart() >= end)
        break;
      const auto left = line.cursorToX(std::max(start, line.textStart()));
      const auto lineEnd = std::min(end, line.textStart() + line.textLength());
      const auto right = line.cursorToX(lineEnd);
      const qreal center = line.y() + line.ascent() - metrics.capHeight() / 2;
      const qreal trailing = lineEnd == end ? 0 : kInlinePadding;
      const qreal x = left <= right ? left - kInlinePadding : right - trailing;
      result.append(QRectF(origin.x() + x, origin.y() + center - height / 2,
                           std::abs(right - left) + kInlinePadding + trailing,
                           height));
    }
  }
  return result;
}

// Derive the header from actual cells, including wrapped labels. The
// frame rectangle also contains the margins separating it from prose.
QVariantList MarkdownDocument::tableHeaders() const {
  QVariantList result;
  const auto *layout = Document.documentLayout();
  for (int position : TableStarts) {
    auto *table = QTextCursor(Document.findBlock(position)).currentTable();
    const auto bounds = layout->frameBoundingRect(table);
    const auto format = table->format();
    const auto top = rowTop(*layout, *table, 0);
    const auto bottom = table->rows() > 1
                            ? rowTop(*layout, *table, 1)
                            : top + bounds.height() - format.topMargin() -
                                  format.bottomMargin();
    result.append(QRectF(bounds.left() - format.cellPadding(), top,
                         bounds.width(), bottom - top));
  }
  return result;
}

// Qt Quick omits individual QTextTableCell borders. Locate each divider from
// the following row, so cells with wrapped content stay aligned.
QVariantList MarkdownDocument::tableRules() const {
  QVariantList result;
  const auto *layout = Document.documentLayout();
  for (int position : TableStarts) {
    auto *table = QTextCursor(Document.findBlock(position)).currentTable();
    const auto bounds = layout->frameBoundingRect(table);
    for (int row = 1; row < table->rows(); ++row) {
      result.append(QRectF(bounds.left() - table->format().cellPadding(),
                           rowTop(*layout, *table, row), bounds.width(), 1));
    }
  }
  return result;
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
    const int end = block.End - 1;
    const int lines =
        Document.findBlock(end).blockNumber() - cursor.blockNumber() + 1;
    panels.append(QVariantMap{{"position", block.Begin},
                              {"end", end},
                              {"lines", lines},
                              {"language", language},
                              {"bounds", bounds},
                              {"padding", format.padding()},
                              {"headerHeight", format.topMargin()}});
  }
  return panels;
}

// Index real rendered citations, not Markdown-like text inside code. Keep
// repeated occurrences, joining only fragments of a single styled link.
QVariantList MarkdownDocument::evidenceLinks() const {
  QVariantList links;
  int next = -1;
  QString previous;
  for (auto block = Document.begin(); block.isValid(); block = block.next()) {
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment();
      const auto format = fragment.charFormat();
      if (!format.isAnchor())
        continue;
      const auto href = format.anchorHref();
      const QUrl url(href);
      if (url.scheme() != "nd-evidence" || url.host().isEmpty())
        continue;
      if (fragment.position() == next && href == previous) {
        auto entry = links.last().toMap();
        entry["title"] = entry["title"].toString() + fragment.text();
        links.last() = entry;
      } else {
        links.append(QVariantMap{{"title", fragment.text()},
                                 {"context", block.text().simplified()},
                                 {"link", href},
                                 {"start", fragment.position()}});
      }
      previous = href;
      next = fragment.position() + fragment.length();
    }
  }
  return links;
}

QVariantList MarkdownDocument::outline() const {
  // Use rendered positions, not offsets in the Markdown source. Duplicate
  // headings and heading-like text inside fences must remain unambiguous.
  QMap<int, QVariant> entries;
  for (auto block = Document.begin(); block.isValid(); block = block.next()) {
    const int level = block.blockFormat().headingLevel();
    if (level && !block.text().trimmed().isEmpty())
      entries.insert(block.position(),
                     QVariantMap{{"position", block.position()},
                                 {"level", level},
                                 {"text", block.text().trimmed()}});
  }
  const auto panels = codePanels();
  for (const auto &panel : panels)
    entries.insert(panel.toMap()["position"].toInt(), panel);
  return entries.values();
}

QVariantList MarkdownDocument::quoteBars() const {
  QVariantList bars;
  for (const int position : QuotePositions)
    bars.append(Document.documentLayout()->blockBoundingRect(
        Document.findBlock(position)));
  return bars;
}

QVariantMap MarkdownDocument::selectPassage(const QString &messageId,
                                            int version, int start,
                                            const QString &text) const {
  return passage::select(messageId, version, Document.toRawText(), start, text);
}

QVariantMap MarkdownDocument::locatePassage(const QVariantMap &anchor) const {
  return passage::locate(Document.toRawText(), anchor);
}

// Use the same block boundaries as the inline copy buttons. Never parse
// fences a second way in QML or include syntax highlighting in the copy.
QVariantList MarkdownDocument::copyParts() const {
  QMap<int, QVariant> parts;
  for (const auto &block : CodeBlocks) {
    const QTextCursor cursor(Document.findBlock(block.Begin));
    const auto language = cursor.currentFrame()->frameFormat().stringProperty(
        kCodeLanguageProperty);
    if (!block.Text.isEmpty())
      parts.insert(block.Begin, QVariantMap{{"kind", "code"},
                                            {"language", language},
                                            {"text", block.Text}});
  }
  for (const int position : QuotePositions) {
    const auto text =
        Document.findBlock(position).text().replace(QChar::LineSeparator, '\n');
    if (!text.trimmed().isEmpty())
      parts.insert(position, QVariantMap{{"kind", "quote"}, {"text", text}});
  }
  return parts.values();
}
void MarkdownDocument::copyText(const QString &text) const {
  QGuiApplication::clipboard()->setText(text);
}
void MarkdownDocument::copySource() const { copyText(Source); }
bool MarkdownDocument::hasCodeAt(int position) const {
  return std::any_of(CodeBlocks.cbegin(), CodeBlocks.cend(),
                     [position](const auto &block) {
                       return position >= block.Begin && position < block.End;
                     });
}
void MarkdownDocument::copyCodeAt(int position) const {
  for (const auto &block : CodeBlocks)
    if (position >= block.Begin && position < block.End) {
      copyText(block.Text);
      return;
    }
}
} // namespace neverd::harness
