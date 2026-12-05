//===- WorkerThreadCount.h - Pipeline worker count policy --------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The process worker limit and its programmatic and environment overrides.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_WORKERTHREADCOUNT_H
#define NEVERD_SUPPORT_WORKERTHREADCOUNT_H

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <sched.h>
#endif

namespace neverd {

/// Preferred default worker-thread count for a fresh process.
///
/// On a homogeneous machine this is the available logical-core count, which
/// lets the parallel IR phases scale all the way up on a many-core server (the
/// historical hard cap of 12 left those cores idle).  On a heterogeneous Apple
/// Silicon host the efficiency cores run the same work perhaps 2-3x slower, so
/// on the short latency-bound phases their stragglers cost more wall time than
/// the throughput they add; there the performance-core count
/// (hw.perflevel0.logicalcpu) is the better default. Linux workers inherit
/// the calling thread's affinity, including cpuset and taskset restrictions.
/// The value is only a default — NEVERD_THREADS or setWorkerThreadCount() can
/// push it higher (e.g. to also use the efficiency cores) or lower.
inline unsigned defaultWorkerThreadCount() {
#if defined(__linux__) && defined(CPU_COUNT)
  cpu_set_t Allowed;
  if (sched_getaffinity(0, sizeof(Allowed), &Allowed) == 0) {
    const int Count = CPU_COUNT(&Allowed);
    if (Count > 0)
      return static_cast<unsigned>(Count);
  }
#endif
  const unsigned Hw = std::max(1u, std::thread::hardware_concurrency());
#if defined(__APPLE__)
  int32_t PerfCores = 0;
  size_t Sz = sizeof(PerfCores);
  if (sysctlbyname("hw.perflevel0.logicalcpu", &PerfCores, &Sz, nullptr, 0) ==
          0 &&
      PerfCores > 0 && static_cast<unsigned>(PerfCores) <= Hw)
    return static_cast<unsigned>(PerfCores);
#endif
  return Hw;
}

/// Programmatic override for the IR-phase worker-thread count.  0 = auto
/// (use the environment variable, else the hardware concurrency).  Shared
/// across translation units via the inline definition.
inline std::atomic<unsigned> &workerThreadOverride() {
  static std::atomic<unsigned> Override{0};
  return Override;
}

/// Set the number of worker threads used by the parallel IR phases.
/// Pass 0 to restore automatic selection.
inline void setWorkerThreadCount(unsigned N) {
  workerThreadOverride().store(N, std::memory_order_relaxed);
}

/// Number of worker threads for the parallel IR phases (function decode,
/// Low->Med, Med->High).  Resolution order:
///   1. an explicit setWorkerThreadCount() override, else
///   2. the NEVERD_THREADS environment variable (parsed once), else
///   3. the available host CPUs from defaultWorkerThreadCount().
///
/// Historically this was capped at 12, which idled cores on hosts with more
/// than twelve of them — the LLVM emission phase already spawns one thread per
/// core and deliberately bypassed that cap.  The IR phases write only to
/// per-index result slots (no shared-state contention), so they scale with the
/// core count just as well; the cap is gone and the default is every core.
inline unsigned workerThreadCount() {
  if (unsigned O = workerThreadOverride().load(std::memory_order_relaxed))
    return O;

  static const unsigned EnvThreads = [] {
    if (const char *E = std::getenv("NEVERD_THREADS")) {
      unsigned V = 0;
      const char *End = E + std::strlen(E);
      auto Result = std::from_chars(E, End, V, 10);
      if (Result.ec == std::errc() && Result.ptr == End && V > 0)
        return V;
    }
    return 0u;
  }();
  if (EnvThreads)
    return EnvThreads;

  return defaultWorkerThreadCount();
}

} // namespace neverd

#endif // NEVERD_SUPPORT_WORKERTHREADCOUNT_H
