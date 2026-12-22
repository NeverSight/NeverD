//===- ExpertBatch.h - Batch scheduler and release gate --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTBATCH_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTBATCH_H

#include "BatchPlan.h"
#include "models/ModelProfile.h"

#include <QElapsedTimer>
#include <QMap>

namespace neverd::harness {
class ResearchRuntime;

// A trial starts an approved converter, checks all its output files, and
// rejects any change to the files across the read-only verification step.
struct BatchTrial {
  QString Input, InputHash, Toolchain, ChainHash, Output, Proposal;
  int TimeoutMs = 0;
  builtin::Cancel run(QObject *owner, const BatchPlan &plan,
                      builtin::Done done);
};

class ExpertBatch final : public QObject {
public:
  ExpertBatch(ResearchRuntime &runtime, BatchPlan plan, const Project &project,
              const ModelProfile &profile, QString key);
  bool start(const QJsonObject &settings, QString &error);
  void cancel();
  bool current(QString &error) const;
  builtin::Cancel testRepair(QObject *owner, qsizetype item,
                             const QString &path, builtin::Done done);

private:
  struct ItemState {
    QString InputHash, OutputHash, JobId;
    QJsonObject Failure, Proposal;
    int Attempts = 0;
    qint64 Tokens = 0;
    bool Passed = false;
  };
  ResearchRuntime &Owner;
  BatchPlan Plan;
  Project ProjectValue;
  ModelProfile Profile;
  QString Key, Id, Root, BaseHash, ChainHash, RoundDir;
  QList<ItemState> Items;
  QMap<QString, qsizetype> Pending;
  QElapsedTimer Clock;
  builtin::Cancel StopCommand;
  QString StopReason, Issue;
  qsizetype Cursor = 0, Passed = 0;
  int Round = 1;
  qint64 Attempts = 0, Tokens = 0;
  ExpertLimits Limits;
  bool Settled = false;

  QString chain() const;
  BatchTrial trial(qsizetype index, const QString &output,
                   const QString &proposal = {}) const;
  void scan();
  void repair();
  void settled(const QJsonObject &job);
  void update();
  void publish();
  void stop(const QString &status, const QString &message = {});
  void finish(const QString &status, const QString &message = {});
  void progress(const QString &phase, const QString &item = {});
  QJsonObject report() const;
  bool save(const QJsonObject &state, QString &error);
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTBATCH_H
