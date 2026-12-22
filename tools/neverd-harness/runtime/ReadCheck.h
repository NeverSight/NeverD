//===- ReadCheck.h - Exact facts from ordered file receipts ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_READCHECK_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_READCHECK_H

#include <QList>
#include <QSet>
#include <QString>
#include <memory>

namespace neverd::harness {
/// One unambiguous projection requested by the user. This class cannot
/// access the filesystem, choose a tool or supply a model answer.
class ReadCheck {
public:
  enum class Verdict { Unknown, Match, Conflict };
  static std::unique_ptr<ReadCheck> parse(QStringView prompt);
  // False invalidates the whole proof, never just the current file.
  bool observe(const QString &id, const QString &path, const QString &text);
  bool ready() const { return !Expected.isEmpty(); }
  Verdict check(const QString &answer) const;

private:
  enum class Operation { Sum, Count, Minimum, Maximum, Median, Key };
  Operation Op;
  QString Next, Key, Expected;
  bool Follow = false;
  QSet<QString> Calls, Paths, Alternatives;
  QList<int> Values;
  bool readObject(const QString &text);
  bool aggregate();
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_READCHECK_H
