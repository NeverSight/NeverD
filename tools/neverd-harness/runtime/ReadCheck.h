//===- ReadCheck.h - Exact facts from ordered file receipts ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_READCHECK_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_READCHECK_H

#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <memory>

namespace neverd::harness {
/// One unambiguous projection requested by the user. This class cannot
/// access the filesystem, choose a tool or supply a model answer.
class ReadCheck {
public:
  enum class Verdict { Unknown, Match, Conflict };
  struct Comparison {
    Verdict Status;
    const char *Form;
    qsizetype Clauses = 0;
  };
  static std::unique_ptr<ReadCheck> parse(QStringView prompt);
  static std::unique_ptr<ReadCheck> parseRelation(QStringView prompt,
                                                  const QString &previous);
  // Private corroboration only. The reader sees every clause but neither
  // the local nomination nor the expected value.
  struct Witness {
    QStringList Clauses;
    QString Label;
    Verdict Status = Verdict::Unknown;
  };
  Witness witness(const QString &answer) const;
  /// Retain directed bindings while observing the trial's ordered reads.
  void trackDiscourse() { Discourse = true; }
  // False invalidates the whole proof, never just the current file.
  bool observe(const QString &id, const QString &path, const QString &text);
  bool ready() const { return !Expected.isEmpty(); }
  Verdict check(const QString &answer) const;
  /// Compare an unambiguous conclusion, without rewriting the reply.
  Comparison conclusion(const QString &answer) const;
  static QString previousValue(const QString &answer);

private:
  enum class Operation {
    Sum,
    Count,
    Minimum,
    Maximum,
    Median,
    Key,
    Previous,
    Lookup,
    Rank,
    Order
  };
  enum class Test { All, Divisible, Remainder, Below, Above };
  Operation Op = Operation::Sum;
  Test Filter = Test::All;
  int Threshold = 0;
  qint64 Offset = 0;
  bool Subtract = false;
  QString Column, By, Where, Equal, Parameter, Binding;
  bool Ascending = true, Duration = false;
  int Position = 1;
  QString Next, Key, Expected;
  bool Follow = false;
  QSet<QString> Calls, Paths, Alternatives;
  bool Discourse = false;
  QHash<QString, QString> Bindings;
  QList<int> Values;
  Comparison compareValue(QString &value, const QString &original,
                          bool labelled, bool bound) const;
  bool listsSelection(QString value) const;
  Comparison discourse(const QString &text, QString *claim = nullptr) const;
  static bool integer(const QString &text, int &value);
  static bool operand(const QString &text, int &value);
  static bool token(const QString &text);
  bool observeTable(const QString &text);
  bool matches(int value) const;
  bool readObject(const QString &text);
  bool aggregate();
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_READCHECK_H
