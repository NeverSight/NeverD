//===- SourceSyntax.h - File preview and Markdown tokens -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lexical color only. Keep the selectable text, paths and links untouched.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_APP_SOURCESYNTAX_H
#define NEVERD_TOOLS_HARNESS_APP_SOURCESYNTAX_H

#include "client/SourceTokens.h"

#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QVariantList>

namespace neverd::harness::syntax {

QVariantList lineOffsets(const QTextDocument &document, int first, int last);
/// One-based UTF-16 column, or -1 for an invalid location. If a column
/// bisects a grapheme, land at the start of that grapheme.
int columnPosition(const QTextBlock &block, int column);

void highlight(const QTextBlock &block, const QString &language,
               const QVariantMap &palette, State &state);

/// Syntax for editable text lives on the layout, not in the undo stack.
class EditorHighlighter final : public QSyntaxHighlighter {
public:
  using QSyntaxHighlighter::QSyntaxHighlighter;
  void setStyle(const QString &language, const QVariantMap &palette);

private:
  void highlightBlock(const QString &text) override;
  QString Language;
  QVariantMap Palette;
};

} // namespace neverd::harness::syntax

#endif // NEVERD_TOOLS_HARNESS_APP_SOURCESYNTAX_H
