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
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QTextTable>
#include <algorithm>
#include <cmath>

namespace neverd::harness {
namespace {
constexpr int kCodeFrameProperty = QTextFormat::UserProperty;
constexpr int kCodeSpacerProperty = QTextFormat::UserProperty + 1;
constexpr int kCodeLanguageProperty = QTextFormat::UserProperty + 2;
constexpr qreal kInlinePadding = 4;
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
                              QColor codeText, QColor link, QColor emphasis,
                              const QFont &font, qreal codePointSize) {
  Document.setDefaultFont(font);
  Source = source;
  CodeBlocks.clear();
  QuotePositions.clear();
  InlineCode.clear();
  TableStarts.clear();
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
    const bool compact = heading > 0 || table;
    format.setLineHeight(fenced    ? 118
                         : compact ? 115
                                   : 120,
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
      const bool inlined = markdown && !fenced && character.fontFixedPitch();
      const bool strong =
          heading || tableHeader || character.fontWeight() >= QFont::Bold;
      character.setForeground(character.isAnchor() ? link
                              : strong || inlined  ? emphasis
                              : fenced             ? codeText
                                                   : text);
      if (!markdown || fenced || character.fontFixedPitch()) {
        character.setFontFamilies({mono});
        character.setFontFixedPitch(true);
        if (codePointSize > 0)
          character.setFontPointSize(codePointSize);
        else if (font.pointSizeF() > 0)
          character.setFontPointSize(font.pointSizeF() * 0.94);
        character.setFontWeight(
            std::max(character.fontWeight(),
                     int(inlined ? QFont::Bold : QFont::Medium)));
        character.clearBackground();
        if (inlined)
          InlineCode.append({fragment.position(), fragment.length()});
      } else {
        character.setFontFamilies(font.families());
        if (strong)
          character.setFontWeight(QFont::Bold);
        else if (character.isAnchor())
          character.setFontWeight(QFont::DemiBold);
        else if (character.fontWeight() == QFont::Normal)
          character.setFontWeight(QFont::Medium);
        // Preserve the parsed heading level for selection and accessibility.
        if (heading && font.pointSizeF() > 0) {
          character.clearProperty(QTextFormat::FontSizeAdjustment);
          const qreal scale = heading == 1 ? 1.4 : heading == 2 ? 1.22 : 1.09;
          character.setFontPointSize(font.pointSizeF() * scale);
        }
      }
      cursor.setPosition(fragment.position());
      cursor.setPosition(fragment.position() + fragment.length(),
                         QTextCursor::KeepAnchor);
      cursor.setCharFormat(character);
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
        format.setTopMargin(10);
        format.setBottomMargin(6);
        format.setBorder(0);
        format.setCellPadding(7);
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

// Qt Quick omits individual QTextTableCell borders. Locate each divider from
// the following row, so cells with wrapped content stay aligned.
QVariantList MarkdownDocument::tableRules() const {
  QVariantList result;
  const auto *layout = Document.documentLayout();
  for (int position : TableStarts) {
    auto *table = QTextCursor(Document.findBlock(position)).currentTable();
    const auto bounds = layout->frameBoundingRect(table);
    for (int row = 1; row < table->rows(); ++row) {
      const auto block = table->cellAt(row, 0).firstCursorPosition().block();
      const auto y = layout->blockBoundingRect(block).top() -
                     table->format().cellPadding();
      result.append(QRectF(bounds.left(), y, bounds.width(), 1));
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
