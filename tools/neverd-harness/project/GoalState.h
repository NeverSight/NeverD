//===- GoalState.h - Persisted project objective ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Goal progress is independent of a single model turn and its context usage.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_PROJECT_GOALSTATE_H
#define NEVERD_TOOLS_HARNESS_PROJECT_GOALSTATE_H
#include "ProjectStore.h"

#include <QSet>

namespace neverd::harness {
struct GoalState {
  QString Id, Objective, Status = "none", Summary, NextStep, Evidence, Error;
  QString CreatedAt, UpdatedAt;
  qint64 TokenBudget = 0, UsedTokens = 0, PendingTokens = 0;
  int Rounds = 0, RoundLimit = 0;
  int ReviewCount = 0;
  QString ReviewNote;
  // Explicit resume grants a new progress window, not a new review allowance.
  int StalledRounds = 0;
  QString LastGap;
  QSet<QByteArray> SeenEvidence;
  bool recordEvidence();
  bool Estimated = false;
  bool tokenBudgetReached() const {
    return TokenBudget > 0 && UsedTokens >= TokenBudget;
  }
  QJsonObject toJson() const;
  bool save(const Project &project, QString &error,
            const QString &sessionId = {});
  // A reader without the project's writer lock can display an interrupted
  // goal, but only the owner may commit its recovery.
  enum class Recovery { Commit, Preview };
  static bool load(const Project &project, GoalState &goal, QString &error,
                   const QString &sessionId = {},
                   Recovery recovery = Recovery::Commit);
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_PROJECT_GOALSTATE_H
