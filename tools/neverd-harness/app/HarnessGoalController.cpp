//===- HarnessGoalController.cpp - Persistent objective execution ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Run explicit goals in bounded rounds; completion requires a progress report.
//===----------------------------------------------------------------------===//
#include "Config.h"
#include "HarnessController.h"
#include "HarnessWorkbenchController.h"

#include <QDateTime>
#include <QDir>
#include <QUuid>

namespace neverd::harness {
static bool validGoal(const QString &objective, qint64 tokenBudget,
                      int roundLimit) {
  return !objective.trimmed().isEmpty() && tokenBudget >= 0 &&
         tokenBudget <= kMaxGoalCounter && roundLimit > 0;
}

static QVariantMap goalView(const GoalState &current, bool reviewing) {
  auto result = current.toJson().toVariantMap();
  result["reviewing"] = reviewing;
  result["stalledRounds"] = current.StalledRounds;
  result["stallLimit"] = kGoalStallRounds;
  result["reviewLimit"] = kGoalReviewLimit;
  result["reviewLimitReached"] = current.Status != "active" &&
                                 current.Status != "completed" &&
                                 current.ReviewCount >= kGoalReviewLimit;
  result["defaultTokenBudget"] = kDefaultGoalTokens;
  result["defaultRoundLimit"] = kDefaultGoalRounds;
  return result;
}

QVariantMap HarnessController::goal() const {
  const auto current = Goals.value(activeSession());
  auto *runtime = Runtimes.value(activeSession());
  return goalView(current, current.Status == "active" && runtime &&
                               runtime->reviewingGoal());
}

QJsonObject
HarnessController::workbenchGoal(const WorkbenchConversation *preview,
                                 QString &error) const {
  GoalState current;
  if (!ActiveId.isEmpty())
    current = Goals.value(activeSession());
  else if (preview->Snapshot && !GoalState::load(*preview->Snapshot, current,
                                                 error, preview->Index.Active,
                                                 GoalState::Recovery::Preview))
    return {};
  // Compare the user's actual choices after preparing the writer, not
  // the timestamp produced when committing an interrupted round's recovery.
  auto view = QJsonObject::fromVariantMap(goalView(current, false));
  view.remove("updatedAt");
  return view;
}

void HarnessController::addWorkbenchGoalStatus(QJsonObject &state) const {
  const auto it = Goals.constFind(activeSession());
  if (it == Goals.cend() || it->Id.isEmpty())
    return;
  state["goalStatus"] = it->Status;
  state["goalRounds"] = it->Rounds;
  state["goalLimit"] = it->RoundLimit;
}

bool HarnessController::startGoal(const QString &objective, qint64 tokenBudget,
                                int roundLimit) {
  const auto *project = findProject(ActiveId);
  if (!project || running())
    return false;
  if (Access == ToolAccess::ChatOnly) {
    emit operationError(
        tr("Goals require tools. Choose Read only or Full access first."));
    return false;
  }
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
  if (next.ReviewCount >= kGoalReviewLimit) {
    emit operationError(
        tr("Review limit reached. Start a new goal to continue."));
    return false;
  }
  if (next.Objective != objective.trimmed()) {
    next.Summary.clear();
    next.Evidence.clear();
    next.NextStep.clear();
    next.ReviewNote.clear();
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
  if (Access == ToolAccess::ChatOnly) {
    emit operationError(
        tr("Goals require tools. Choose Read only or Full access first."));
    return false;
  }
  if (goal.ReviewCount >= kGoalReviewLimit) {
    emit operationError(
        tr("Review limit reached. Start a new goal to continue."));
    return false;
  }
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
  goal.SeenEvidence.clear();
  goal.recordEvidence();
  goal.StalledRounds = 0;
  goal.LastGap.clear();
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
    goal.Error = tr("Unable to start a goal round. Check the model settings.");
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
  const auto *runtime = Runtimes.value(session);
  const int reviews = runtime && runtime->reviewingGoal()
                          ? runtime->goalReport()["reviewCount"].toInt()
                          : goal.ReviewCount;
  if (goal.ReviewCount == reviews && goal.UsedTokens == budget->Tokens &&
      goal.PendingTokens == budget->Reserved &&
      goal.Estimated == budget->Estimated)
    return;
  if (reviews != goal.ReviewCount) {
    goal.ReviewCount = reviews;
    goal.ReviewNote.clear();
  }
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
static QString reviewFailure(const QJsonObject &report) {
  if (report.contains("reviewError"))
    return report["reviewError"].toString();
  const auto issue = report["reviewIssue"].toString();
  if (issue == "unmatched_quote")
    return HarnessController::tr(
        "A review citation does not match the recorded evidence.");
  if (issue == "missing_item")
    return HarnessController::tr(
        "The review did not cover every goal requirement.");
  if (issue == "invalid_verdict")
    return HarnessController::tr("The review did not return a valid verdict.");
  if (issue == "output_limit")
    return HarnessController::tr(
        "The review reached its output limit before returning a verdict.");
  if (issue == "request_failed")
    return HarnessController::tr("The completion review request failed.");
  return HarnessController::tr("Completion could not be verified. Check the "
                               "evidence before resuming.");
}
// Only a successful work round reaches this decision. A completion claim
// never bypasses an unresolved submission or a failed independent review.
static void applyProgress(GoalState &goal, const QJsonObject &report,
                          bool partial) {
  if (report.isEmpty() || report["status"] == "blocked") {
    goal.Status = "blocked";
    // A fresh blocker belongs to the worker, not an earlier review.
    goal.ReviewNote.clear();
    if (report.isEmpty())
      goal.Error = HarnessController::tr("The model did not report progress. "
                                         "Check the result before resuming.");
    return;
  }

  const bool progress = goal.recordEvidence();
  if (progress)
    goal.LastGap.clear();
  if (report["status"] == "completed") {
    const auto verdict = report["verdict"].toString();
    goal.ReviewNote = report["reviewNote"].toString();
    if (partial) {
      goal.Status = "blocked";
      goal.Error =
          HarnessController::tr("The final submission still has unresolved "
                                "work. The goal was not completed.");
      return;
    }
    if (verdict == "pass") {
      goal.Status = "completed";
      goal.NextStep.clear();
      return;
    }
    if (verdict != "continue") {
      goal.Status = "blocked";
      if (verdict != "blocked")
        goal.Error = reviewFailure(report);
      return;
    }
    goal.NextStep = goal.ReviewNote;
    const auto gap = goal.ReviewNote.simplified().toCaseFolded();
    if (gap == goal.LastGap) {
      goal.Status = "blocked";
      goal.Error = HarnessController::tr(
          "The same gap was reported twice without new evidence.");
      return;
    }
    goal.LastGap = gap;
  }

  goal.StalledRounds = progress ? 0 : goal.StalledRounds + 1;
  if (goal.ReviewCount >= kGoalReviewLimit) {
    goal.Status = "blocked";
    goal.Error = HarnessController::tr(
        "Review limit reached. Start a new goal to continue.");
  } else if (goal.StalledRounds >= kGoalStallRounds) {
    goal.Status = "blocked";
    goal.Error = HarnessController::tr("No new evidence for %1 rounds. Check "
                                       "the remaining work before resuming.")
                     .arg(goal.StalledRounds);
  } else if (goal.Rounds >= goal.RoundLimit) {
    goal.Status = "round_limit";
  }
}

void HarnessController::goalRunFinished(const SessionKey &session,
                                        const QString &goalId,
                                        const QString &error, bool cancelled) {
  auto &goal = Goals[session];
  if (goal.Id != goalId)
    return;
  goalRunChanged(session, goalId);
  const auto budget = GoalBudgets.value(session);
  const auto *runtime = Runtimes.value(session);
  const auto report = runtime->goalReport();
  if (!report.isEmpty()) {
    goal.Summary = report["summary"].toString();
    goal.NextStep = report["nextStep"].toString();
    goal.Evidence = report["evidence"].toString();
  }
  if (goal.Status == "active") {
    if (cancelled)
      goal.Status = "paused";
    // Finishing exactly at the cap permits acceptance, never another turn.
    else if (budget->LimitReached && (report["verdict"] != "pass" ||
                                      budget->Tokens > budget->TokenLimit))
      goal.Status = "budget_exhausted";
    else if (runtime->resultStatus() == "interrupted")
      goal.Status = "interrupted";
    else if (!error.isEmpty())
      goal.Status = "failed";
    else
      applyProgress(goal, report, runtime->resultStatus() == "partial");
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
    QTimer::singleShot(0, this, [this, session, goalId, round = goal.Rounds] {
      const auto current = Goals.value(session);
      if (current.Id == goalId && current.Rounds == round &&
          current.Status == "active")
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
