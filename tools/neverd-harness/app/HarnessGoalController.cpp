//===- HarnessGoalController.cpp - Persistent objective execution ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Run explicit goals in bounded rounds; completion requires a progress report.
//===----------------------------------------------------------------------===//
#include "HarnessController.h"
#include "Config.h"

#include <QDateTime>
#include <QDir>
#include <QUuid>

namespace neverd::harness {
static bool validGoal(const QString &objective, qint64 tokenBudget,
                      int roundLimit) {
  return !objective.trimmed().isEmpty() && tokenBudget >= 0 &&
         tokenBudget <= kMaxGoalCounter && roundLimit > 0;
}

QVariantMap HarnessController::goal() const {
  auto result = Goals.value(activeSession()).toJson().toVariantMap();
  result["defaultTokenBudget"] = kDefaultGoalTokens;
  result["defaultRoundLimit"] = kDefaultGoalRounds;
  return result;
}
bool HarnessController::startGoal(const QString &objective, qint64 tokenBudget,
                                int roundLimit) {
  const auto *project = findProject(ActiveId);
  if (!project || running())
    return false;
  if (!validGoal(objective, tokenBudget, roundLimit)) {
    emit operationError(
        tr("The goal, token budget or round limit is invalid."));
    return false;
  }
  const auto old = Goals.value(activeSession());
  if (old.Status == "active")
    return false;
  QString error;
  if (!old.Id.isEmpty() &&
      !ProjectStore::writeJson(
          QDir(ProjectStore::sessionDirectory(*project, activeSession().Id))
              .filePath("goals/" + old.Id + ".json"),
          old.toJson(), error)) {
    emit operationError(error);
    return false;
  }
  GoalState next;
  next.Id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  next.Objective = objective.trimmed();
  next.TokenBudget = tokenBudget;
  next.RoundLimit = roundLimit;
  next.Status = "paused";
  next.CreatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  if (!next.save(*project, error, activeSession().Id)) {
    emit operationError(error);
    return false;
  }
  Goals[activeSession()] = next;
  emit goalChanged();
  return resumeGoal();
}
bool HarnessController::updateGoal(const QString &objective, qint64 tokenBudget,
                                 int roundLimit) {
  const auto *project = findProject(ActiveId);
  auto next = Goals.value(activeSession());
  if (!project || next.Id.isEmpty() || running() || next.Status == "active")
    return false;
  if (!validGoal(objective, tokenBudget, roundLimit)) {
    emit operationError(
        tr("The goal, token budget or round limit is invalid."));
    return false;
  }
  next.Objective = objective.trimmed();
  next.TokenBudget = tokenBudget;
  next.RoundLimit = roundLimit;
  // Keep all spent usage and completed rounds when editing/resuming a goal.
  next.Status = "paused";
  QString error;
  if (!next.save(*project, error, activeSession().Id)) {
    emit operationError(error);
    return false;
  }
  Goals[activeSession()] = next;
  emit goalChanged();
  return true;
}
bool HarnessController::resumeGoal() {
  auto &goal = Goals[activeSession()];
  const auto *project = findProject(ActiveId);
  if (!project || goal.Id.isEmpty() || running() || goal.Status == "active" ||
      goal.Status == "completed")
    return false;
  if (goal.tokenBudgetReached() || goal.Rounds >= goal.RoundLimit) {
    emit operationError(tr("The goal has reached its budget or round limit. "
                           "Adjust the goal settings first."));
    return false;
  }
  auto budget = std::make_shared<RunBudget>();
  budget->TokenLimit = goal.TokenBudget;
  budget->Tokens = goal.UsedTokens;
  budget->Estimated = goal.Estimated;
  GoalBudgets[activeSession()] = budget;
  goal.Status = "active";
  goal.Error.clear();
  QString error;
  if (!goal.save(*project, error, activeSession().Id)) {
    goal.Status = "paused";
    emit operationError(error);
    return false;
  }
  emit goalChanged();
  return runGoalRound(activeSession());
}
bool HarnessController::runGoalRound(const SessionKey &session) {
  auto &goal = Goals[session];
  const auto *project = findProject(session.ProjectId);
  if (!project || goal.Status != "active")
    return false;
  const auto *runtime = Runtimes.value(session);
  if (runtime && runtime->running())
    return false;
  if (goal.tokenBudgetReached() || goal.Rounds >= goal.RoundLimit) {
    goal.Status =
        goal.tokenBudgetReached() ? "budget_exhausted" : "round_limit";
    QString error;
    if (!goal.save(*project, error, session.Id))
      emit operationError(error);
    if (session == activeSession())
      emit goalChanged();
    return false;
  }
  const auto prompt =
      goal.Rounds == 0 ? goal.Objective
                       : QStringLiteral("Continue working toward the goal: "
                                        "%1\nResult of the previous round: "
                                        "%2\nNext step: %3\nContinue from the "
                                        "existing evidence and avoid repeating "
                                        "work.")
                             .arg(goal.Objective, goal.Summary, goal.NextStep);
  if (!beginRequest(session, prompt, {}, true)) {
    goal.Status = "failed";
    goal.Error =
        "Unable to start goal round. Check model settings and the run error.";
    QString error;
    if (!goal.save(*project, error, session.Id))
      emit operationError(error);
    if (session == activeSession())
      emit goalChanged();
    return false;
  }
  ++goal.Rounds;
  QString error;
  if (!goal.save(*project, error, session.Id)) {
    goal.Status = "paused";
    if (auto *active = Runtimes.value(session))
      active->cancel();
    emit operationError(error);
    return false;
  }
  if (session == activeSession())
    emit goalChanged();
  return true;
}
void HarnessController::goalRunChanged(const SessionKey &session,
                                       const QString &goalId) {
  auto &goal = Goals[session];
  const auto budget = GoalBudgets.value(session);
  if (goal.Id != goalId || !budget)
    return;
  if (goal.UsedTokens == budget->Tokens &&
      goal.PendingTokens == budget->Reserved &&
      goal.Estimated == budget->Estimated)
    return;
  goal.UsedTokens = budget->Tokens;
  goal.PendingTokens = budget->Reserved;
  goal.Estimated = budget->Estimated;
  QString error;
  if (const auto *project = findProject(session.ProjectId))
    if (!goal.save(*project, error, session.Id)) {
      goal.Status = "paused";
      if (auto *runtime = Runtimes.value(session))
        runtime->cancel();
      emit operationError(error);
    }
  if (session == activeSession())
    emit goalChanged();
}
void HarnessController::goalRunFinished(const SessionKey &session,
                                        const QString &goalId,
                                        const QString &error, bool cancelled) {
  auto &goal = Goals[session];
  if (goal.Id != goalId)
    return;
  goalRunChanged(session, goalId);
  const auto budget = GoalBudgets.value(session);
  const auto report = Runtimes.value(session)->goalReport();
  if (!report.isEmpty()) {
    goal.Summary = report["summary"].toString();
    goal.NextStep = report["nextStep"].toString();
    goal.Evidence = report["evidence"].toString();
  }
  if (goal.Status == "active") {
    if (cancelled)
      goal.Status = "paused";
    else if (budget->LimitReached)
      goal.Status = "budget_exhausted";
    else if (Runtimes.value(session)->resultStatus() == "interrupted")
      goal.Status = "interrupted";
    else if (!error.isEmpty())
      goal.Status = "failed";
    else if (report.isEmpty()) {
      goal.Status = "blocked";
      goal.Error = "The model finished without reporting goal progress. Review "
                   "before resuming.";
    } else {
      if (report["status"] == "completed") {
        if (Runtimes.value(session)->resultStatus() == "partial") {
          goal.Status = "blocked";
          goal.Error = "The goal was marked complete but its final submission "
                       "still has unresolved work.";
        } else {
          goal.Status = "completed";
        }
      } else if (report["status"] == "blocked")
        goal.Status = "blocked";
      else if (goal.Rounds >= goal.RoundLimit)
        goal.Status = "round_limit";
    }
  }
  if (!error.isEmpty())
    goal.Error = error;
  QString storageError;
  if (!goal.save(*findProject(session.ProjectId), storageError, session.Id)) {
    goal.Status = "paused";
    emit operationError(storageError);
  }
  if (session == activeSession())
    emit goalChanged();
  if (goal.Status == "active")
    QTimer::singleShot(0, this, [this, session, goalId] {
      if (Goals.value(session).Id == goalId &&
          Goals.value(session).Status == "active")
        runGoalRound(session);
    });
}
void HarnessController::pauseSessionGoal(const SessionKey &session) {
  auto &goal = Goals[session];
  if (goal.Status != "active")
    return;
  goal.Status = "paused";
  QString error;
  if (const auto *project = findProject(session.ProjectId))
    if (!goal.save(*project, error, session.Id))
      emit operationError(error);
  if (session == activeSession())
    emit goalChanged();
}
void HarnessController::pauseGoal() {
  pauseSessionGoal(activeSession());
  if (auto *runtime = Runtimes.value(activeSession()))
    runtime->cancel();
}
} // namespace neverd::harness
