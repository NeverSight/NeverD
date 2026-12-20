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

#include <QTextBlock>
#include <QVariantList>

namespace neverd::harness::syntax {

QVariantList languages();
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
};

void highlight(const QTextBlock &block, const QString &language,
               const QVariantMap &palette, State &state);

} // namespace neverd::harness::syntax

#endif // NEVERD_TOOLS_HARNESS_APP_SOURCESYNTAX_H
