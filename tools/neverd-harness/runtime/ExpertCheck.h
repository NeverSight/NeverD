//===- ExpertCheck.h - Explicit, single-delivery file check -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A local user's one-shot checkout of a text target and a trusted checker.
/// Neither model arguments nor saved job receipts can construct this grant.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTCHECK_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTCHECK_H

#include "BuiltinTools.h"
#include "project/ProjectStore.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <memory>

namespace neverd::harness {
class ExpertBatch;

struct ExpertScript {
  QString Path;
  QByteArray Hash;
  QJsonArray Command;
  bool bind(const QString &file, QString &error);
  bool unchanged(QString &error) const;
};

struct ExpertLimits {
  int Attempts = 0, TimeoutMs = 0;
  qint64 TokenBudget = 0;
  bool read(const QJsonObject &settings, QString &error);
};

class ExpertCheck {
public:
  static std::shared_ptr<ExpertCheck>
  approve(const Project &project, const QJsonObject &settings, QString &error);
  const QString &id() const { return Id; }
  bool unchanged(QString &error) const;
  bool batch() const { return !BatchId.isEmpty(); }
  bool series() const { return Series; }
  const QString &batchScope() const { return BatchScope; }
  int attempts() const { return Limits.Attempts; }
  qint64 tokenBudget() const { return Limits.TokenBudget; }
  qint64 repairReserve() const { return RepairReserve; }
  QJsonObject description() const;
  QJsonObject readCandidate();
  bool readPreviousRepair() const { return PreviousRead; }
  const QJsonObject &checking() const { return Checking; }
  bool restartAfterCutoff();
  QJsonObject writeCandidate(const QString &text);
  builtin::Cancel run(QObject *owner, const QString &runId, builtin::Done done);
  // Recheck the exact bytes and original target after the asynchronous script.
  // The caller records an intent before the atomic replace.
  bool publish(QString &error);

private:
  bool verifyStage(QString &error) const;
  friend class ExpertBatch;
  QString Id, Directory, Target, Stage, BatchId, BatchScope;
  ExpertScript Script;
  ExpertLimits Limits;
  QPointer<ExpertBatch> Batch;
  QJsonObject InitialFailure, ProposalGuide, PreviousRepair;
  QJsonObject Checking;
  qint64 RepairReserve = 0;
  qsizetype Item = 0;
  QByteArray Original, Candidate;
  bool Existed = false, Submitted = false, PreviousRead = false;
  bool Series = false;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTCHECK_H
