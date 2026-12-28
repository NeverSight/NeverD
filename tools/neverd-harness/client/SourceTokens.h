//===- SourceTokens.h - Shared source language tokens    -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Classify source without a GUI, a palette or changes to the input text.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_CLIENT_SOURCETOKENS_H
#define NEVERD_TOOLS_HARNESS_CLIENT_SOURCETOKENS_H

#include <QString>
#include <QStringView>
#include <QVariantList>
#include <functional>

namespace neverd::harness::syntax {

QVariantList languages();
QString detect(const QString &fileName, const QString &source);
QString fence(const QString &label);
QString documentLanguage(const QString &language, const QString &dialect,
                         const QString &view, int function);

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

/// Report ordered, non-overlapping ranges in UTF-16 units on this line.
/// Keep one state per document or fenced block, across logical lines.
using Paint =
    std::function<void(qsizetype start, qsizetype length, const QString &role)>;
void tokenize(QStringView line, const QString &language, State &state,
              const Paint &apply);

} // namespace neverd::harness::syntax

#endif // NEVERD_TOOLS_HARNESS_CLIENT_SOURCETOKENS_H
