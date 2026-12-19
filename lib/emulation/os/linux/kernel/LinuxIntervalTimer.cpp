//===- LinuxIntervalTimer.cpp - alarm and ITIMER_REAL ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// alarm, getitimer and setitimer on the workload's ITIMER_REAL, after
/// kernel/time/itimer.c. The timer counts the workload's elapsed virtual time,
/// which stands still unless linux_time advances it; time that reaches an
/// armed timer stops the workload, since SIGALRM delivery is unmodeled.
/// ITIMER_VIRTUAL and ITIMER_PROF count CPU time, which is unmodeled, and
/// stop.
///
//===----------------------------------------------------------------------===//

#include "LinuxTime.h"
#include "LinuxUserMemory.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_model {
namespace {
using Reply = std::optional<uint64_t>;
constexpr uint64_t NanosecondsPerSecond = 1000000000;
constexpr uint64_t NanosecondsPerMicrosecond = 1000;
constexpr uint64_t MicrosecondsPerSecond = 1000000;

// One struct __kernel_old_timeval of struct itimerval.
struct TimeValue {
  int64_t Seconds = 0, Microseconds = 0;
};

// timeval_valid: nonnegative seconds and microseconds below a second.
bool valid(const TimeValue &Value) {
  return Value.Seconds >= 0 &&
         uint64_t(Value.Microseconds) < MicrosecondsPerSecond;
}

uint64_t nanoseconds(const TimeValue &Value) {
  return uint64_t(Value.Seconds) * NanosecondsPerSecond +
         uint64_t(Value.Microseconds) * NanosecondsPerMicrosecond;
}

// put_itimerval truncates nanoseconds to whole microseconds.
TimeValue timeValue(uint64_t Nanoseconds) {
  return {
      int64_t(Nanoseconds / NanosecondsPerSecond),
      int64_t(Nanoseconds % NanosecondsPerSecond / NanosecondsPerMicrosecond)};
}

std::optional<uint64_t> stop(ProcessResult &Result, const char *Diagnostic) {
  Result.Stop = ProcessStopReason::UnsupportedService;
  Result.Diagnostic = Diagnostic;
  return std::nullopt;
}

// Writes ITIMER_REAL's interval and remaining time, in struct itimerval
// order, to Address.
llvm::Expected<Reply> put(ExecutionBackend &CPU, const MemoryLayout &Layout,
                          uint64_t Address, uint64_t Interval,
                          uint64_t Remaining, ProcessResult &Result) {
  uint8_t Bytes[IntervalTimerBytes];
  const TimeValue Values[] = {timeValue(Interval), timeValue(Remaining)};
  for (size_t I = 0; I < 2; ++I) {
    llvm::support::endian::write64le(Bytes + 16 * I, Values[I].Seconds);
    llvm::support::endian::write64le(Bytes + 16 * I + 8,
                                     Values[I].Microseconds);
  }
  auto Stored = writeUserMemory(CPU, Layout, Address, Bytes);
  if (!Stored)
    return Stored.takeError();
  if (*Stored == UserWriteResult::BadAddress)
    return Reply(0 - BadAddress);
  if (*Stored == UserWriteResult::MixedAccess)
    return stop(Result, TimerPartialOutput);
  return Reply(0);
}
} // namespace

llvm::Expected<std::optional<uint64_t>> intervalTimerService(
    ExecutionBackend &CPU, ServiceKind Kind, const ProcessServiceEvent &Event,
    const MemoryLayout &Layout, LinuxClock &Clock, ProcessResult &Result) {
  if (Kind == ServiceKind::Alarm) {
    // alarm_setitimer: an unsigned int of seconds with no interval. The old
    // time rounds a part second, or half a second or more, up, so a pending
    // alarm never reads zero.
    const uint64_t Left = Clock.realTimerRemaining();
    if (!Clock.setRealTimer(uint64_t(uint32_t(Event.Arguments[0])) *
                                NanosecondsPerSecond,
                            0, Result))
      return Reply();
    uint64_t Seconds = Left / NanosecondsPerSecond;
    const uint64_t Rest = Left % NanosecondsPerSecond;
    if ((!Seconds && Rest) || Rest >= NanosecondsPerSecond / 2)
      ++Seconds;
    return Reply(uint32_t(Seconds));
  }
  const auto Which = int32_t(Event.Arguments[0]);
  if (Kind == ServiceKind::GetIntervalTimer) {
    // do_getitimer selects the timer before put_itimerval writes it.
    if (Which == IntervalTimerVirtual || Which == IntervalTimerProfile)
      return stop(Result, CPUIntervalTimer);
    if (Which != IntervalTimerReal)
      return Reply(0 - InvalidArgument);
    return put(CPU, Layout, Event.Arguments[1], Clock.realTimerInterval(),
               Clock.realTimerRemaining(), Result);
  }
  assert(Kind == ServiceKind::SetIntervalTimer);
  // get_itimerval copies and validates both timevals before do_setitimer
  // selects the timer. A null new value disarms the timer, as Linux still
  // allows. The old value is written after the change, so a failed write
  // returns EFAULT with the new timer in place.
  TimeValue Interval, Value;
  if (const uint64_t Address = Event.Arguments[1]) {
    uint8_t Bytes[IntervalTimerBytes];
    if (Address > Layout.UserLimit ||
        sizeof(Bytes) > Layout.UserLimit - Address)
      return Reply(0 - BadAddress);
    auto Readable =
        CPU.canAccess(Address, sizeof(Bytes), Read | UserAccessible);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return Reply(0 - BadAddress);
    if (auto E = CPU.read(Address, Bytes))
      return std::move(E);
    Interval = {int64_t(llvm::support::endian::read64le(Bytes)),
                int64_t(llvm::support::endian::read64le(Bytes + 8))};
    Value = {int64_t(llvm::support::endian::read64le(Bytes + 16)),
             int64_t(llvm::support::endian::read64le(Bytes + 24))};
    if (!valid(Interval) || !valid(Value))
      return Reply(0 - InvalidArgument);
  }
  if (Which == IntervalTimerVirtual || Which == IntervalTimerProfile)
    return stop(Result, CPUIntervalTimer);
  if (Which != IntervalTimerReal)
    return Reply(0 - InvalidArgument);
  // Linux saturates timevals past KTIME_MAX; this finite model stops.
  constexpr uint64_t MaxSeconds = uint64_t(INT64_MAX) / NanosecondsPerSecond;
  if (uint64_t(Interval.Seconds) >= MaxSeconds ||
      uint64_t(Value.Seconds) >= MaxSeconds)
    return stop(Result, TimerRange);
  const uint64_t OldInterval = Clock.realTimerInterval();
  const uint64_t OldRemaining = Clock.realTimerRemaining();
  if (!Clock.setRealTimer(nanoseconds(Value), nanoseconds(Interval), Result))
    return Reply();
  if (const uint64_t Old = Event.Arguments[2])
    return put(CPU, Layout, Old, OldInterval, OldRemaining, Result);
  return Reply(0);
}
} // namespace neverd::emulation::linux_model
