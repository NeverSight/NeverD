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
#include <utility>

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
    const char *CitationIssue = nullptr;
  };
  static std::unique_ptr<ReadCheck> parse(QStringView prompt);
  static std::unique_ptr<ReadCheck> parseRelation(QStringView prompt,
                                                  const QString &previous);
  // Every reader sees the entire draft, never the evidence or verdict.
  static QStringList statements(const QString &text);
  struct Witness {
    QStringList Clauses;
    QString Label;
    Verdict Status = Verdict::Unknown;
  };
  Witness witness(QStringList parts) const;
  /// Authenticate a private extract against the draft and ordered evidence.
  Comparison verifyCandidate(QStringList parts, const QString &selection) const;
  /// Only query field names, never row contents, are visible to the locator.
  std::pair<QString, QString> lookupFields() const {
    if (Op == Operation::Lookup)
      return {Where, Column};
    return {};
  }
  Comparison verifyLocation(QStringList parts, const QString &selection) const;
  /// A request-local menu of whole, evidence-backed assertions. Only
  /// the identifiers and clause references may leave the verifier.
  struct Choice {
    qsizetype Source, Target;
    QString Id;
  };
  struct Choices {
    QList<Choice> Entries;
    Verdict Status = Verdict::Unknown;
    const char *Reason = "unbound";
  };
  Choices choices(QStringList parts) const;
  /// Retain directed bindings while observing the trial's ordered reads.
  void trackDiscourse(bool collectGraph = false) {
    Discourse = true;
    GraphTrial = collectGraph && Op == Operation::Lookup;
  }
  // All edges belong to the terminal receipt of one ordered file chain.
  // Row and column numbers are one-based, including the header record.
  struct EvidenceGraph {
    struct Receipt {
      QString Call, Path;
    };
    struct Field {
      QString Name;
      qsizetype Column = 0;
    };
    struct Edge {
      QString Target;
      qsizetype Record = 0; // No unique witness for a duplicate source.
    };
    QList<Receipt> Chain;
    Field From, To;
    qsizetype Rows = 0;
    bool SharedRoles = false;
    QHash<QString, Edge> Outgoing;
  };
  const EvidenceGraph *graph() const {
    return GraphTrial && ready() ? &Graph : nullptr;
  }
  // False invalidates the whole proof, never just the current file.
  bool observe(const QString &id, const QString &path, const QString &text);
  bool ready() const { return !Expected.isEmpty(); }
  Verdict check(const QString &answer) const;
  /// Compare an unambiguous conclusion, without rewriting the reply.
  Comparison conclusion(const QString &answer, bool bind = false) const;
  /// Only an explicit single-key lookup can identify a receipt without
  /// trusting a reference supplied by the model.
  bool canCite() const { return ExplicitKey && graph(); }
  /// Formatting reminders for a completely parsed operation, not a result.
  QString answerGuidance() const;
  /// Only query terms and table structure, not a selected row or value.
  /// Optionally distinguish shared IDs by physical column.
  enum class Anchor { Query, Roles, Lean, OnePass };
  QString citationAnchor(Anchor style = Anchor::Query) const;
  /// All source keys in receipt order or nothing. Untrusted file data;
  /// never include a target column or identify the selected record.
  QString recordIndex(qsizetype characters) const;
  Comparison citedConclusion(const QString &answer,
                             const QString &citation) const;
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
  bool GraphTrial = false;
  bool ExplicitKey = false;
  Comparison bindAnswer(const QString &text, const QString &cited = {}) const;
  EvidenceGraph Graph;
  bool bindGraphRows(QStringList &parts) const;
  QList<int> Values;
  Comparison compareValue(QString &value, const QString &original,
                          bool labelled, bool bound) const;
  bool listsSelection(QString value) const;
  Comparison discourse(const QString &text, QString *claim = nullptr,
                       bool *support = nullptr, bool located = false) const;
  QString candidateLabel(qsizetype line, const QString &value) const;
  QString locatedValue(const QStringList &parts, qsizetype source,
                       qsizetype target) const;
  Witness selectionWitness(QStringList parts, qsizetype index,
                           const QString &value) const;
  Comparison proveSelection(QStringList parts, qsizetype index,
                            const QString &value) const;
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
