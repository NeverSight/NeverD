//===- ChatRecovery.cpp - Request retries and interrupted replies --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep retry accounting, journaling and terminal failure paths together.
//===----------------------------------------------------------------------===//
#include "HarnessLoop.h"

#include <QDateTime>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace neverd::harness {
bool HarnessLoop::startRetry() {
  if (Retry.isEmpty())
    return true;
  Budget->Turn.Phases.RetryWaitMs += RetryClock.elapsed();
  RetryClock.invalidate();
  // Journal before posting. A crash between this write and the actual POST
  // is indistinguishable from a lost response: never replay it on startup.
  Retry["state"] = "started";
  return audit({{"kind", "retry_started"}, {"retry", Retry}});
}
bool HarnessLoop::endRetry(const QString &outcome) {
  if (Retry.isEmpty())
    return true;
  if (RetryClock.isValid()) {
    Budget->Turn.Phases.RetryWaitMs += RetryClock.elapsed();
    RetryClock.invalidate();
  }
  auto record = std::exchange(Retry, QJsonObject{});
  record["state"] = "ended";
  record["outcome"] = outcome;
  return audit({{"kind", "retry_ended"}, {"retry", record}});
}
int HarnessLoop::transientRetryLimit() const {
  return PlainChat ? model_limits::kTransientRetries
                   : model_limits::kResearchTransientRetries;
}
void HarnessLoop::scheduleRetry(const ModelTurn &turn) {
  // A disconnected analysis or summary must not roll back completed reads.
  // The failed reply and any partial summary are not part of Current.
  if (PendingToolSave == ToolSave::OnRetry && !saveToolProgress())
    return;
  const bool summary = Usage.Compacting;
  auto &attempt = summary ? SummaryRetries : TransientRetries;
  QJsonObject event{
      {"kind", summary ? "context_summary_retry" : "model_retry"}};
  if (summary)
    event["offset"] = CompactOffset;
  else
    event["error"] = turn.Error;
  if (turn.UnsupportedProtocol || !turn.AlternateChatField.isEmpty()) {
    // The gateway rejected a parameter name, not service capacity.
    if (turn.UnsupportedProtocol)
      event["protocol"] = Profile.protocolName();
    else
      event["outputField"] = turn.AlternateChatField;
    waitForRetry(event, 0, ++attempt, 0);
    return;
  }
  // Only our exponential backoff is capped, not the provider's minimum.
  const int backoff =
      std::min<qint64>(model_limits::kTransientRetryMaxDelayMs,
                       qint64(TransientRetryDelayMs) << attempt);
  const int delay = std::max(backoff, turn.RetryAfterSeconds * 1000);
  ++attempt;
  const int limit = transientRetryLimit();
  Activity =
      delay > backoff ? tr("Service busy. Retrying in %1 s (%2 of %3)")
                            .arg(turn.RetryAfterSeconds)
                            .arg(attempt)
                            .arg(limit)
      : turn.BrokenOff
          ? tr("The model service broke off its reply. Retrying (%1 of %2)")
                .arg(attempt)
                .arg(limit)
          : tr("No answer from the model service. Retrying (%1 of %2)")
                .arg(attempt)
                .arg(limit);
  if (turn.Interrupted == ModelTurn::Interruption::Resources) {
    event["providerStop"] = turn.ProviderStop;
    event["mayBeBilled"] = true;
  }
  waitForRetry(event, delay, attempt, turn.RetryAfterSeconds * 1000);
}
void HarnessLoop::waitForRetry(QJsonObject event, int delay, int attempt,
                               int serverWaitMs) {
  const bool summary = Usage.Compacting;
  event["attempt"] = attempt;
  event["delayMs"] = delay;
  if (PlainChat) {
    if (Retry.isEmpty()) {
      Retry["id"] = QUuid::createUuid().toString(QUuid::WithoutBraces);
      RetryClock.start();
    }
    Retry["state"] = "scheduled";
    Retry["summary"] = summary;
    Retry["attempt"] = attempt;
    // A shared cooldown can extend a wait without consuming another retry.
    // Snapshot the actual counters before a successful reply resets them.
    RecoveryDetail[summary ? "summaryRetriesLeft" : "answerRetriesLeft"] =
        transientRetryLimit() - (summary ? SummaryRetries : TransientRetries);
    if (serverWaitMs > 0)
      RecoveryDetail["serverWaitMs"] = serverWaitMs;
    Retry["recoveryDetail"] = RecoveryDetail;
    Retry["dueMs"] = QDateTime::currentMSecsSinceEpoch() + delay;
    event["retry"] = Retry;
  }
  if (!audit(event))
    return;
  emit changed();
  // Keep the server due time in the journal even when only the shorter
  // preflight deadline can fire. Do not leave a second callback behind.
  if (summary && PreflightTimer.isActive() &&
      delay >= PreflightTimer.remainingTime())
    return;
  QTimer::singleShot(delay, Qt::PreciseTimer, this,
                     summary ? &HarnessLoop::compactNext : &HarnessLoop::next);
}

void HarnessLoop::finishChatTimeout(bool unfinishedText) {
  StopReason = "timeout";
  complete(
      {},
      tr("This reply reached its time limit. You can continue in this chat."),
      true,
      unfinishedText && !Usage.Compacting ? visibleDraft()
                                          : ContinuationPrefix);
}

void HarnessLoop::finishModelFailure(const QString &text, const QString &error,
                                     bool outputLimited) {
  if (Candidate.Receipt.isEmpty() || Cancelling || !PendingSteers.isEmpty()) {
    if (outputLimited && !OutputSchema && !Cancelling) {
      finishOutputLimit(text, false);
      return;
    }
    complete(outputLimited ? QString{} : text, error);
    return;
  }
  // New observations can coexist with the snapshot. Withdrawing or replacing
  // its supporting notes invalidates it, as does loss of a cited source.
  const auto findings = Notes.snapshot()["findings"].toArray();
  for (const auto &prior : Candidate.Findings)
    if (!findings.contains(prior)) {
      complete({}, error + "\nA saved finding changed during review.");
      return;
    }
  for (const auto &id : Candidate.EvidenceIds)
    if (ReadResultEvidence(id).isEmpty()) {
      complete({}, error + "\nSaved evidence is unavailable: " + id);
      return;
    }
  SubmittedResult = std::move(Candidate.Receipt);
  SubmittedResult["stop_reason"] = "review_interrupted";
  SubmittedResult["review_error"] = error;
  SubmittedAnswer = std::move(Candidate.Answer);
  if (!OutputSchema)
    SubmittedAnswer += "\n\n" +
                       tr("Review interrupted. Partial results saved.") + "\n" +
                       error;
  deliverSubmission();
}

} // namespace neverd::harness
