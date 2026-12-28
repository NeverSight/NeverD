//===- ContextUsage.h - Current context accounting -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Provider usage calibrates the estimate for the next request, independently
/// of cumulative billing. Cached input remains part of the context window.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_CONTEXTUSAGE_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_CONTEXTUSAGE_H

#include "models/ModelProfile.h"

#include <QJsonArray>
#include <QVariantMap>

namespace neverd::harness {
struct ModelTurn;
struct ContextUsage {
  qint64 Input = 0, Output = 0, Cached = 0, Tokens = 0, Baseline = 0;
  qint64 ImageEstimate = 0;
  // Billed completion tokens omitted from a tool-free DeepSeek Chat replay.
  qint64 OmittedReasoning = 0;
  qint64 Before = 0, After = 0;
  qint64 RetainedTurns = 0, RetainedExchanges = 0, PreservedRequests = 0,
         SummaryRequests = 0;
  int Compactions = 0;
  // Last completed chat turn before the most recent committed checkpoint.
  QString BeforeTurnId, SummaryThroughId;
  bool Measured = false, Estimated = true, Compacting = false;
  // A provider can report a real zero or omit cache accounting entirely.
  bool CacheReported = false;
  bool TextOnlyHistory = false;
  // Provider measurements on either side of the last committed checkpoint.
  // A missing measurement is not a zero-hit request.
  struct CacheSample {
    qint64 Hit = -1, Miss = -1;
  } BeforeCache, AfterCache;
  bool AwaitingCacheSample = false;
  qint64 EstimatedInput = 0;
  // An isolated text retry has no receipt for the assembled reply. Only
  // the original full input is known; its public suffix remains estimated.
  qint64 PrefixInput = 0;

  static qint64 estimate(const QJsonObject &request);
  // Return the local estimate as well as updating the calibrated Tokens.
  qint64 prepare(const QJsonObject &request, bool respectLocalEstimate = false);
  void observe(ModelProtocol protocol, const QJsonObject &usage,
               const QJsonObject &continuation, qint64 estimateInput = 0,
               bool publicDeepSeekChat = false);
  void beginCacheComparison();
  qint64 uncachedReplay(qint64 firstInput) const;
  void reset(const QJsonObject &request, qint64 prefixInput = 0,
             qint64 prefixEstimate = 0);
  QJsonObject toJson(const ModelProfile &profile) const;
  bool restore(const QJsonObject &value);

private:
  // Adjacent live requests only. A saved context cannot establish a cache hit.
  qint64 OverlapEnd = 0;
};

/// Disjoint request costs for one ordinary reply. Queue and body timings
/// are parts of request time, not extra costs.
struct ChatPhases {
  struct Phase {
    int Requests = 0, Counted = 0;
    qint64 Ms = 0, QueueMs = 0, BodyMs = -1;
    qint64 Input = 0, Output = 0, Cached = 0;
    bool Estimated = false, Incomplete = false, CacheMissing = false;
    void record(const ModelTurn &turn, const ContextUsage &measured,
                qint64 input, qint64 output);
    QJsonObject toJson() const;
  } Answer, Summary, Retry, Judge;
  qint64 FirstTextMs = -1, RetryWaitMs = 0, PreviewJoinMs = -1;
  QJsonObject PrefixExperiment;
  bool Prepared = false;
  QJsonObject toJson() const;
};

/// Public messages, calls and results only. Opaque reasoning/signatures are
/// not useful summary evidence; provider history remains intact elsewhere.
QString compactionTranscript(ModelProtocol protocol, const QJsonArray &history);
QString compactionInstructions();
/// Smallest valid handoff, only for estimating whether a summary can fit.
QString minimumCheckpoint();
QString checkpointGuidance(const ModelProfile &profile,
                           const QString &previous);
QString parseCheckpoint(const QString &text, QString &error);
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_CONTEXTUSAGE_H
