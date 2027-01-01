//===- LinuxTimerFD.cpp - Workload-owned timer file descriptors -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxTime.h"
#include "LinuxUserMemory.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_model {
namespace {
using Reply = std::optional<uint64_t>;
constexpr uint64_t Billion = 1000000000;
constexpr uint32_t Absolute = 1, CancelOnSet = 2;

LinuxTimespec decode(const uint8_t *Bytes) {
  return {int64_t(llvm::support::endian::read64le(Bytes)),
          int64_t(llvm::support::endian::read64le(Bytes + 8))};
}

std::optional<int64_t> nanoseconds(LinuxTimespec Value) {
  if (Value.Seconds < 0 ||
      uint64_t(Value.Seconds) >
          (uint64_t(INT64_MAX) - Value.Nanoseconds) / Billion)
    return std::nullopt;
  return Value.Seconds * Billion + Value.Nanoseconds;
}

void encode(uint8_t *Bytes, uint64_t NS) {
  llvm::support::endian::write64le(Bytes, NS / Billion);
  llvm::support::endian::write64le(Bytes + 8, NS % Billion);
}
} // namespace

// Compute missed periods in constant time. Observations never consume ticks,
// even when gettime reports the next period after an unread expiration.
LinuxFiles::TimerCounter::Snapshot
LinuxFiles::TimerCounter::observe(uint64_t Now) const {
  if (!Deadline)
    return {0, 0};
  if (*Deadline > int64_t(Now))
    return {0, uint64_t(*Deadline) - Now};
  if (!Interval)
    return {1, 0};
  // The difference can exceed INT64_MAX for an absolute timer in the past.
  const uint64_t Late = Now - uint64_t(*Deadline);
  return {1 + Late / Interval, Interval - Late % Interval};
}

llvm::Expected<Reply> LinuxFiles::timerFD(ServiceKind Kind,
                                          const ProcessServiceEvent &Event,
                                          ProcessResult &Result) {
  const auto &[A0, A1, A2, A3, A4, A5] = Event.Arguments;
  const uint32_t Flags = A1;
  if (Kind == ServiceKind::TimerFDCreate) {
    const int32_t ID = int32_t(A0);
    if (Flags & ~(OpenNonBlock | OpenCloseOnExec))
      return Reply(uint64_t(0) - InvalidArgument);
    if (ID == ClockRealtimeAlarm || ID == ClockBootTimeAlarm)
      return unsupported(
          Result, "timerfd alarm clocks require CAP_WAKE_ALARM observations");
    if (ID != ClockRealtime && ID != ClockMonotonic && ID != ClockBootTime)
      return Reply(uint64_t(0) - InvalidArgument);
    if (!Clock)
      return unsupported(Result, "timerfd requires the workload clock");
    const uint32_t FD = nextDescriptor();
    if (FD == Options->DescriptorLimit)
      return Reply(uint64_t(0) - TooManyFiles);
    Descriptors.emplace(FD, std::make_shared<Descriptor>(TimerCounter{
                                ID, Flags & uint32_t(OpenNonBlock)}));
    opened(FD, Flags);
    return Reply(FD);
  }

  const bool Set = Kind == ServiceKind::TimerFDSetTime;
  uint8_t Bytes[32]; // struct __kernel_itimerspec on both LP64 ABIs
  LinuxTimespec Interval{}, Value{};
  if (Set) {
    // Linux imports and validates the complete new value before fd lookup.
    if (!Layout.containsUserRange(A2, sizeof(Bytes)))
      return Reply(uint64_t(0) - BadAddress);
    auto Access = CPU.canAccess(A2, sizeof(Bytes), Read | UserAccessible);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return Reply(uint64_t(0) - BadAddress);
    if (auto E = CPU.read(A2, Bytes))
      return std::move(E);
    Interval = decode(Bytes);
    Value = decode(Bytes + 16);
    if ((Flags & ~(Absolute | CancelOnSet)) || Interval.Seconds < 0 ||
        Value.Seconds < 0 || !isNormalizedTimespec(Interval) ||
        !isNormalizedTimespec(Value))
      return Reply(uint64_t(0) - InvalidArgument);
  }
  const auto I = Descriptors.find(uint32_t(A0));
  if (I == Descriptors.end())
    return Reply(uint64_t(0) - BadDescriptor);
  auto *Timer = std::get_if<TimerCounter>(I->second.get());
  if (!Timer)
    return Reply(uint64_t(0) - InvalidArgument);

  const auto Now = Clock->elapsed();
  const auto Old = Timer->observe(Now);
  encode(Bytes, Timer->Interval);
  encode(Bytes + 16, Old.Remaining);
  if (Set) {
    const auto Period = nanoseconds(Interval);
    const auto Initial = nanoseconds(Value);
    if (!Period || !Initial)
      return unsupported(Result, TimerRange);
    std::optional<int64_t> Deadline;
    if (*Initial) {
      int64_t Delay = *Initial;
      // Relative timers need elapsed time only. Absolute ones must know the
      // selected clock's epoch. The workload clock has no discontinuous sets.
      if ((Flags & Absolute) || !Clock->advances()) {
        auto Current = Clock->read(Timer->ClockID, Result);
        if (!Current)
          return Reply();
        if (Flags & Absolute) {
          auto Origin = nanoseconds(*Current);
          if (!Origin)
            return unsupported(Result, TimerRange);
          Delay -= *Origin;
        }
      }
      if (Delay > INT64_MAX - int64_t(Now))
        return unsupported(Result, TimerRange);
      Deadline = int64_t(Now) + Delay;
    }
    Timer->Deadline = Deadline;
    Timer->Interval = *Period;
    // A fault returning the old setting does not roll back the new timer.
    if (!A3)
      return Reply(0);
  }
  auto Stored = writeUserMemory(CPU, Layout, Set ? A3 : A1, Bytes);
  if (!Stored)
    return Stored.takeError();
  if (*Stored == UserWriteResult::MixedAccess)
    return unsupported(Result, TimerPartialOutput);
  return Reply(*Stored == UserWriteResult::BadAddress ? uint64_t(0) - BadAddress
                                                      : 0);
}
} // namespace neverd::emulation::linux_model
