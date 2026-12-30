//===- LinuxTime.h - Shared explicit Linux clock inputs --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_LINUXTIME_H
#define NEVERD_EMULATION_OS_LINUX_LINUXTIME_H
#include "LinuxKernel.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <variant>

namespace neverd::emulation::linux_model {
#define NEVERD_LINUX_CLOCK(Name, ID) inline constexpr int32_t Name = ID;
#include "../LinuxValues.def"
#undef NEVERD_LINUX_CLOCK
bool isNormalizedTimespec(const LinuxTimespec &Value);
llvm::Error validateTimeOptions(const LinuxTimeOptions &Options);
bool isKnownClock(int32_t ID);
struct CPUClock {
  uint32_t PID, Kind;
  bool PerThread;
};
std::optional<CPUClock> cpuClock(int32_t ID);
int32_t cpuClockID(uint32_t PID, uint32_t Kind, bool PerThread);
int32_t canonicalClockID(int32_t ID);
llvm::Error validateCPUClockInputs(const ProcessOptions &Options);
using TaskStateReader = llvm::function_ref<LocalTaskState(uint32_t)>;
/// Select an observed CPU clock. Zero admits the query, an errno rejects
/// it, and an absent result preserves an unsupported observation boundary.
std::optional<uint64_t> selectCPUClock(int32_t &ID, uint32_t CurrentTask,
                                       TaskStateReader LocalTask, bool GetTime,
                                       const ProcessOptions &Options,
                                       ProcessResult &Result);

/// One workload's clock observations and elapsed virtual nanoseconds. Sleep
/// admission and idle advancement share this owner across every service ABI.
class LinuxClock {
public:
  explicit LinuxClock(const std::optional<LinuxTimeOptions> &Options)
      : Options(Options) {}
  bool advancesOnIdle() const { return Options && Options->AdvanceOnIdle; }
  bool advances() const {
    return advancesOnIdle() || (Options && Options->NanosecondsPerInstruction);
  }
  uint64_t elapsed() const { return Elapsed; }
  /// Missing input stops the workload without inventing a timestamp.
  std::optional<LinuxTimespec> read(int32_t ID, ProcessResult &Result) const;
  std::optional<LinuxTimespec> resolution(int32_t ID,
                                          ProcessResult &Result) const;
  std::optional<bool> alarmRTC() const;
  std::optional<uint64_t> deadline(const LinuxTimespec &Duration,
                                   ProcessResult &Result) const;
  /// Validate all supplied clocks before committing any elapsed time.
  bool advanceTo(uint64_t Deadline, ProcessResult &Result);
  /// A cumulative workload count, shared by every thread. Repeated counts
  /// cannot bill an instruction twice; failed advancement commits no time.
  bool accountInstructions(uint64_t Total, ProcessResult &Result);
  /// The workload's ITIMER_REAL, which its threads share: nanoseconds until it
  /// expires, zero while disarmed, and the interval it rearms with.
  uint64_t realTimerRemaining() const {
    return RealTimerDeadline ? *RealTimerDeadline - Elapsed : 0;
  }
  uint64_t realTimerInterval() const { return RealTimerInterval; }
  /// Arms ITIMER_REAL to expire Value nanoseconds from now with Interval, or
  /// for zero disarms it and clears its interval, as Linux treats
  /// it_real_incr. A deadline past the modeled time range stops and changes
  /// nothing. Time that reaches an armed deadline stops before it advances,
  /// since SIGALRM delivery is unmodeled.
  bool setRealTimer(uint64_t Value, uint64_t Interval, ProcessResult &Result);

private:
  const std::optional<LinuxTimeOptions> &Options;
  uint64_t Elapsed = 0;
  uint64_t AccountedInstructions = 0;
  std::optional<uint64_t> RealTimerDeadline;
  uint64_t RealTimerInterval = 0;
};
llvm::Expected<std::optional<uint64_t>>
timeService(ExecutionBackend &CPU, ServiceKind Kind,
            const ProcessServiceEvent &Event, const MemoryLayout &Layout,
            const ProcessOptions &Options, LinuxClock &Clock,
            ProcessResult &Result, uint32_t CurrentTask,
            TaskStateReader LocalTask);
llvm::Expected<std::optional<uint64_t>>
sleepService(ExecutionBackend &CPU, const ProcessServiceEvent &Event,
             const MemoryLayout &Layout, LinuxClock &Clock,
             ThreadContext *Thread, ProcessResult &Result);
/// clock_nanosleep: a relative sleep on realtime, monotonic, boot time or TAI
/// through the nanosleep policy, with the clock checks Linux makes first.
llvm::Expected<std::optional<uint64_t>>
clockSleepService(ExecutionBackend &CPU, const ProcessServiceEvent &Event,
                  const MemoryLayout &Layout, LinuxClock &Clock,
                  ThreadContext *Thread, ProcessResult &Result);
/// alarm, getitimer and setitimer on the workload's ITIMER_REAL.
llvm::Expected<std::optional<uint64_t>> intervalTimerService(
    ExecutionBackend &CPU, ServiceKind Kind, const ProcessServiceEvent &Event,
    const MemoryLayout &Layout, LinuxClock &Clock, ProcessResult &Result);
/// Admit a copied or scalar duration through the same virtual sleep policy.
/// A modeled libc automatic retains a value instead of inventing guest heap
/// storage. Both destinations receive the same kernel-owned remainder.
using SleepRemainder = std::variant<uint64_t, std::shared_ptr<LinuxTimespec>>;
std::optional<uint64_t> sleepRelative(ExecutionBackend &CPU,
                                      const MemoryLayout &Layout,
                                      const LinuxTimespec &Duration,
                                      LinuxClock &Clock, ThreadContext *Thread,
                                      ProcessResult &Result,
                                      SleepRemainder Remaining = uint64_t(0));
} // namespace neverd::emulation::linux_model
#endif
