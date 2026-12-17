//===- ResearchPlan.h - Conversation research steps -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_PROJECT_RESEARCHPLAN_H
#define NEVERD_TOOLS_HARNESS_PROJECT_RESEARCHPLAN_H
#include "ProjectStore.h"

#include <functional>

namespace neverd::harness {
// Current investigation only. References resolve to tool receipts in the run
// log.
class InvestigationNotes {
public:
  struct Submission {
    QJsonArray Findings;
    QJsonArray Unlinked;
    QString Error;
  };

  QString addSource(const QString &callId, const QString &tool,
                    const QString &evidenceId,
                    const QJsonArray &evidenceIds = {});
  QString singleEvidenceId(const QString &source) const;
  QJsonObject evidenceRefs(const QString &source) const;
  // Each record read so far as its label and evidence ID, the latest first.
  QList<std::pair<QString, QString>> records() const;
  bool update(const QJsonObject &changes, QString &error);
  bool restore(const QJsonObject &snapshot, QString &error);
  Submission linkSubmission(QJsonArray findings) const;
  QJsonObject snapshot() const;
  bool hasSources() const { return !Sources.isEmpty(); }
  bool hasNotes() const { return Recorded; }
  static QJsonObject inputSchema();

private:
  QJsonObject Sources;
  QJsonArray Findings, Questions;
  bool Recorded = false;
};

class ResearchPlan {
public:
  static bool read(const Project &project, const QString &session,
                   QJsonObject &plan, QString &error);
  // The hook sees the validated document, including the run and timestamp,
  // before the atomic replacement. A failed checkpoint vetoes the write.
  using BeforeWrite = std::function<bool(const QJsonObject &)>;
  static bool save(const Project &project, const QString &session,
                   QJsonObject plan, const QString &runId, QString &error,
                   const BeforeWrite &beforeWrite = {});
};
} // namespace neverd::harness
#endif
