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

#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QVariantList>

namespace neverd::harness::syntax {

QVariantList languages();
QVariantList lineOffsets(const QTextDocument &document, int first, int last);
/// One-based UTF-16 column, or -1 for an invalid location. If a column
/// bisects a grapheme, land at the start of that grapheme.
int columnPosition(const QTextBlock &block, int column);
QString detect(const QString &fileName, const QString &source);
QString fence(const QString &label);

// State at the start of a logical line. A stream may extend its last
// line, so its input state must survive until the next full parse.
struct State {
  QString End;
  bool Comment = false;
  bool Raw = false;
  bool InTag = false;
  // An opening HTML tag selects its embedded mode before '>', even
  // when the attributes and the closing bracket arrive on later lines.
  QString Embedded;
  bool operator==(const State &) const = default;
};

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
