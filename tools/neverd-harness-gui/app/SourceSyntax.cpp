//===- SourceSyntax.cpp - File preview and Markdown tokens ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the workbench vocabulary without depending on its Widgets application.
//===----------------------------------------------------------------------===//
#include "SourceSyntax.h"

#include <QColor>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <utility>

namespace neverd::harness::syntax {
namespace {
template <typename Painter>
void highlightRange(Painter &apply, qsizetype offset, QStringView line,
                    const QString &id, const QVariantMap &palette,
                    State &state) {
  tokenize(line, id, state,
           [&](qsizetype start, qsizetype length, const QString &role) {
             auto color = palette.value(role).value<QColor>();
             if (!color.isValid() &&
                 (role == "control" || role == "type" || role == "constant"))
               color = palette.value("keyword").value<QColor>();
             if (color.isValid())
               apply(offset + start, length, color);
           });
}
} // namespace

int columnPosition(const QTextBlock &block, int column) {
  if (!block.isValid() || column < 1 || column > block.length())
    return -1;
  if (column == 1)
    return block.position();
  const int offset = column - 1;
  const auto *layout = block.layout();
  return block.position() + (layout->isValidCursorPosition(offset)
                                 ? offset
                                 : layout->previousCursorPosition(offset));
}

// Collect only logical lines that intersect the viewport, wrapped or not.
QVariantList lineOffsets(const QTextDocument &document, int first, int last) {
  QVariantList result;
  for (auto block = document.findBlock(first);
       block.isValid() && block.position() <= last; block = block.next())
    result.append(QVariantMap{{"number", block.blockNumber() + 1},
                              {"position", block.position()},
                              {"end", block.position() + block.length() - 1}});
  return result;
}

void highlight(const QTextBlock &block, const QString &id,
               const QVariantMap &palette, State &state) {
  if (palette.isEmpty() || id.isEmpty() || id == "plain" || id == "markdown")
    return;
  const auto text = block.text();
  QTextCursor cursor(block);
  const auto apply = [&](int start, int length, const QColor &color) {
    QTextCharFormat ink;
    ink.setForeground(color);
    cursor.setPosition(start);
    cursor.setPosition(start + length, QTextCursor::KeepAnchor);
    cursor.mergeCharFormat(ink);
  };
  highlightRange(apply, block.position(), text, id, palette, state);
}

void EditorHighlighter::setStyle(const QString &language,
                                 const QVariantMap &palette) {
  if (language == Language && Palette == palette)
    return;
  Language = language;
  Palette = palette;
  rehighlight();
}

void EditorHighlighter::highlightBlock(const QString &text) {
  struct Continuation final : QTextBlockUserData {
    State Next;
  };
  State state;
  if (auto *prev =
          dynamic_cast<Continuation *>(currentBlock().previous().userData()))
    state = prev->Next;
  const auto apply = [this](int start, int length, const QColor &color) {
    setFormat(start, length, color);
  };
  if (!Palette.isEmpty() && !Language.isEmpty() && Language != "plain")
    highlightRange(apply, 0, text, Language, Palette, state);

  // Qt carries only an integer between blocks. Preserve the actual closing
  // delimiter, embedded language etc. and propagate only a changed state.
  auto *old = dynamic_cast<Continuation *>(currentBlockUserData());
  if (state == (old ? old->Next : State{}))
    return;
  if (state == State{}) {
    setCurrentBlockUserData(nullptr);
    setCurrentBlockState(-1);
  } else {
    auto *next = new Continuation;
    next->Next = std::move(state);
    setCurrentBlockUserData(next);
    setCurrentBlockState(currentBlockState() == 1 ? 0 : 1);
  }
}

} // namespace neverd::harness::syntax
