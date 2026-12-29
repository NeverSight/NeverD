//===- ExpertBatch.h - Batch scheduler and release gate --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A conversation's in-flight conversions, repair queue and publication gate.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTBATCH_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTBATCH_H

#include "BatchPlan.h"
#include "BuiltinTools.h"
#include "ExpertCheck.h"
#include "models/ModelProfile.h"
#include "project/ProjectStore.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QStringList>

namespace neverd::harness {
class ResearchRuntime;
class ProjectWork;

// Only the explicit CLI supervisor supplies a live channel. No saved JSON,
// workbench request or model setting can opt a project into this mode.
class SeriesChannel {
public:
  virtual ~SeriesChannel() = default;
  virtual QJsonObject exchange(const QJsonObject &request) = 0;
};

// A trial starts an approved converter, checks all its output files, and
// rejects any change to the files across the read-only verification step.
struct BatchTrial {
  QString Input, InputHash, Toolchain, ChainHash, Output, Proposal;
  QJsonObject Checks, ReplayChecks;
  int TimeoutMs = 0;
  static BatchTrial forItem(const BatchItem &item, const QString &inputHash,
                            const QString &chain, const QString &chainHash,
                            const QString &output, const QString &proposal,
                            bool requireReplay, int timeoutMs);
  builtin::Cancel run(QObject *owner, const BatchPlan &plan,
                      builtin::Done done);
};

class ExpertBatch final : public QObject {
public:
  ExpertBatch(ResearchRuntime &runtime, BatchPlan plan, const Project &project,
              const ModelProfile &profile, QString key, ProjectWork *work);
  bool start(const QJsonObject &settings, QString &error,
             SeriesChannel *channel);
  void cancel();
  bool current(QString &error) const;
  builtin::Cancel testRepair(QObject *owner, qsizetype item,
                             const QString &path, const QByteArray &proposal,
                             builtin::Done done);

private:
  struct ItemState {
    QString InputHash, OutputHash, JobId;
    QJsonObject Failure, PreviousRepair;
    int Attempts = 0, OutputCutoffs = 0;
    qint64 Tokens = 0, BudgetUsed = 0, ReserveUsed = 0;
    bool Passed = false, UsageIncomplete = false, RequireReplay = false;
    bool ReserveReleased = false;
  };
  // One ledger and one in-flight correction for the same logical item,
  // even when several of its inputs regress in a single scan.
  struct Repair {
    qsizetype Selected = -1;
    int Attempts = 0;
    qint64 BudgetUsed = 0;
    QString JobId, StagedRun, StagedHash;
    QByteArray Proposal = "{}";
    QJsonObject Previous;
  };
  ResearchRuntime &Owner;
  ProjectWork *Work;
  BatchPlan Plan;
  Project ProjectValue;
  ModelProfile Profile;
  QString Key, Id, Root, BaseHash, ChainHash, RoundDir;
  QString SeriesId, Revision;
  QStringList Inputs;
  QJsonArray Releases;
  qsizetype Step = 0;
  QList<ItemState> Items;
  QMap<QString, Repair> Repairs;
  QQueue<qsizetype> Backlog;
  QMap<QString, qsizetype> Pending;
  QElapsedTimer Clock;
  builtin::Cancel StopCommand;
  QString StopReason, Issue;
  qsizetype Cursor = 0, Passed = 0;
  int Round = 1;
  qint64 Attempts = 0, Tokens = 0, RepairReserve = 0;
  ExpertLimits Limits;
  bool Settled = false, PauseBeforeRepair = false;
  QMap<QString, QByteArray> ResumedContexts;
  int Resumptions = 0;
  qint64 PriorElapsed = 0;
  SeriesChannel *Channel = nullptr;
  QJsonObject RecoveredJob;
  QJsonObject RecoveredResult;
  int Recoveries = 0;
  QJsonObject checkpoint(QString &error) const;
  bool restore(const QJsonObject &saved, const QString &path, QString &error);
  bool supervisedStart(QString &error);
  QJsonObject exchange(const QString &operation, qsizetype index = -1);
  void scanned(qsizetype index, const QJsonObject &result);
  void updated(const QJsonObject &result);

  QJsonObject resumeBinding() const;
  bool pinContexts(QJsonObject &hashes, QString &error) const;
  void pause();
  bool resume(const QString &expected, QString &error);
  void activate(const QJsonObject &state);

  QString chain() const;
  bool prepare(QString &error, const QJsonObject &published = {});
  void advance(const QJsonObject &release);
  BatchTrial trial(qsizetype index, const QString &output,
                   const QString &proposal = {}) const;
  void scan();
  void repair();
  void settled(const QJsonObject &job);
  void update();
  void publish();
  void stop(const QString &status, const QString &message = {});
  void finish(const QString &status, const QString &message = {},
              const QJsonObject &release = {});
  void progress(const QString &phase, const QString &item = {});
  QJsonObject report() const;
  bool save(const QJsonObject &state, QString &error);
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTBATCH_H
