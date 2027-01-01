//===- Parallel.h - Lightweight parallel helpers ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Work-stealing parallel loop utilities used across pipeline phases.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_PARALLEL_H
#define NEVERD_SUPPORT_PARALLEL_H

#include "neverd/Limits.h"
#include "neverd/support/WorkerThreadCount.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

/// Synchronous task scheduler. The callback owns/drains its work
/// queue, just as in runWithLargeStackThreads.
#if defined(_WIN32) && defined(NEVERD_TASK_SCHEDULER_EXPORTS)
__declspec(dllexport)
#elif defined(__GNUC__)
__attribute__((visibility("default")))
#endif
void runTaskWorkers(unsigned Count, void (*Body)(void *), void *Context);

/// Runs \p Body on a new stack of \p Bytes on the calling thread, and says
/// whether it did: where the platform has no way to, Body has not run and the
/// caller needs a thread for it (runWithLargeStack). What Body runs lends the
/// new stack to the scheduler as it would a thread's own. A program's first
/// thread keeps the core it has warmed up this way, where a thread started in
/// its place wakes another.
bool runOnNewStack(size_t Bytes, void (*Body)(void *), void *Context);

/// Run a synchronous request once on the calling thread. When possible,
/// give a small caller one stack to lend to successive pipeline batches.
/// Every batch still checks its own headroom and handles nested work.
void runWithPipelineStack(void (*Body)(void *), void *Context);

/// Keep the result of a value-returning request on the original stack.
template <typename Fn> auto runWithPipelineStack(Fn Query) {
  std::optional<decltype(Query())> Result;
  auto Run = [&] { Result.emplace(Query()); };
  runWithPipelineStack([](void *P) { (*static_cast<decltype(Run) *>(P))(); },
                       &Run);
  return std::move(*Result);
}

template <typename Fn> void runPipelineWorkers(unsigned Count, Fn &Worker) {
  runTaskWorkers(Count, [](void *P) { (*static_cast<Fn *>(P))(); }, &Worker);
}

/// Parallel work-stealing loop.  Spawns \c workerThreadCount() threads,
/// each invoking \p ThreadBody(Claim, Total).  \c Claim() returns the next
/// unprocessed index; indices >= \p Total signal exhaustion.
template <typename Fn> void parallelForEach(size_t Total, Fn ThreadBody) {
  if (Total == 0)
    return;
  // Small batches or a one-worker limit need no atomic claim, but still
  // require the scheduler stack contract for an SDK caller with a small stack.
  const unsigned NumThreads =
      Total < limits::kMinParallelIRWorkItems
          ? 1
          : static_cast<unsigned>(std::min<size_t>(workerThreadCount(), Total));
  if (NumThreads == 1) {
    size_t Claimed = 0;
    auto Claim = [&]() -> size_t {
      return Claimed < Total ? Claimed++ : Total;
    };
    auto Worker = [&] { ThreadBody(Claim, Total); };
    runPipelineWorkers(1, Worker);
    return;
  }
  std::atomic<size_t> NextIdx{0};
  auto Claim = [&]() -> size_t {
    return NextIdx.fetch_add(1, std::memory_order_relaxed);
  };
  auto Worker = [&] { ThreadBody(Claim, Total); };
  runPipelineWorkers(NumThreads, Worker);
}

/// Parallel work-stealing loop that hands out indices heaviest-first.
///
/// Behaves exactly like \c parallelForEach — \p ThreadBody receives the same
/// \c (Claim, Total) pair and \c Claim() returns the next real element index —
/// except indices are dispatched in order of descending \p Weight rather than
/// 0,1,2,...  Dynamic atomic claiming already balances most of the work, but a
/// single very large element claimed last serializes the tail while every other
/// thread idles.  Processing the heaviest elements first (longest-processing-
/// time scheduling) keeps the tail short; \p Weight must have exactly \p Total
/// entries (a cheap per-element cost proxy such as an op count).
/// Expensive small batches may lower MinWorkItems and cap MaxThreads to bound
/// their temporary working sets. The process-wide thread limit still applies.
template <typename Fn>
void parallelForEachWeighted(
    const std::vector<uint64_t> &Weight, Fn ThreadBody,
    size_t MinWorkItems = limits::kMinParallelIRWorkItems,
    unsigned MaxThreads = std::numeric_limits<unsigned>::max()) {
  const size_t Total = Weight.size();
  if (Total == 0)
    return;
  std::vector<size_t> Order(Total);
  for (size_t I = 0; I < Total; ++I)
    Order[I] = I;
  // Equal or already descending weights are already in dispatch order.
  if (!std::is_sorted(Weight.begin(), Weight.end(),
                      [](uint64_t A, uint64_t B) { return A > B; }))
    std::sort(Order.begin(), Order.end(), [&](size_t A, size_t B) {
      return Weight[A] != Weight[B] ? Weight[A] > Weight[B] : A < B;
    });
  const unsigned NumThreads =
      Total < MinWorkItems || MaxThreads <= 1
          ? 1
          : static_cast<unsigned>(std::min<size_t>(
                std::min(workerThreadCount(), MaxThreads), Total));
  if (NumThreads == 1) {
    size_t Pos = 0;
    auto Claim = [&]() -> size_t { return Pos < Total ? Order[Pos++] : Total; };
    auto Worker = [&] { ThreadBody(Claim, Total); };
    runPipelineWorkers(1, Worker);
    return;
  }

  std::atomic<size_t> NextPos{0};
  // Claim returns the next real element index (mapped through the heaviest-
  // first order), or a value >= Total once the work is exhausted — matching the
  // contract the existing thread bodies already rely on.
  auto Claim = [&]() -> size_t {
    size_t P = NextPos.fetch_add(1, std::memory_order_relaxed);
    return P < Total ? Order[P] : Total;
  };
  auto Worker = [&] { ThreadBody(Claim, Total); };
  runPipelineWorkers(NumThreads, Worker);
}

} // namespace neverd

#endif // NEVERD_SUPPORT_PARALLEL_H
