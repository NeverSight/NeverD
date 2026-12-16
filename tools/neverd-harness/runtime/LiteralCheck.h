//===- LiteralCheck.h - Copy check for script literals ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Compare the values a script spells out with the records its task has
/// read. A value one byte away from recorded data is a copying slip, while an
/// exact copy, an address, a bit-field mask or the pattern it selects, and
/// unrelated data are none.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_LITERALCHECK_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_LITERALCHECK_H

#include <QList>
#include <QString>

namespace neverd::harness {
/// One record as the model read it, under the label the model cites.
struct LiteralRecord {
  QString Label;
  QString Text;
};

/// A value in a script that differs in one byte from a value in a record.
struct LiteralSlip {
  /// The value as the script has it: an integer as written, or spaced bytes.
  QString Typed;
  /// The same value in the same notation, as the record has it.
  QString Expected;
  QString Label;
  /// The record's own notation when it differs from Expected, else empty.
  QString Recorded;

  QString describe() const;
};

/// Slips in \p code against \p records. The first record takes precedence
/// when several hold the same value.
QList<LiteralSlip> miscopiedLiterals(const QString &code,
                                     const QList<LiteralRecord> &records);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_LITERALCHECK_H
