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
struct ContextUsage {
  qint64 Input = 0, Output = 0, Cached = 0, Tokens = 0, Baseline = 0;
  qint64 Before = 0, After = 0;
  qint64 RetainedTurns = 0, RetainedExchanges = 0, PreservedRequests = 0,
         SummaryRequests = 0;
  int Compactions = 0;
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

  static qint64 estimate(const QJsonObject &request);
  void prepare(const QJsonObject &request);
  void observe(ModelProtocol protocol, const QJsonObject &usage,
               const QJsonObject &continuation, qint64 estimateInput = 0);
  void beginCacheComparison();
  qint64 uncachedReplay(qint64 firstInput) const;
  void reset(const QJsonObject &request);
  QJsonObject toJson(const ModelProfile &profile) const;
  bool restore(const QJsonObject &value);

private:
  // Adjacent live requests only. A saved context cannot establish a cache hit.
  qint64 OverlapEnd = 0;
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
