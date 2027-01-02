//===- LinuxKernelDelay.cpp - Observed module delay calls ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay a single caller's waits. The requested delay is an ABI argument,
/// not a measurement of the elapsed time or the phase of the tick counter.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelQueue.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
bool KernelDelay::isTimeout(llvm::StringRef Name) {
  return Name == "schedule_timeout" || Name == "schedule_timeout_idle" ||
         Name == "schedule_timeout_interruptible" ||
         Name == "schedule_timeout_killable" ||
         Name == "schedule_timeout_uninterruptible";
}

namespace {
namespace j = llvm::json;
using namespace execution_json;

constexpr size_t MaxDelays = 4096;
constexpr uint32_t TaskUninterruptible = 2;
constexpr uint32_t TaskIdle = TaskUninterruptible | 0x400;
constexpr uint64_t NSPerUS = 1000, NSPerMS = 1000000;

llvm::Error decodeDelay(const j::Object &O, KernelDelay &D, bool ExtraSleepTick,
                        uint64_t WordMax) {
  auto Name = O.getString("op").value_or("");
  D.Function = Name.str();
  auto Elapsed = number(O.get("elapsed_ns"), "elapsed_ns");
  if (!Elapsed)
    return Elapsed.takeError();
  if (*Elapsed > INT64_MAX)
    return failure("delay elapsed_ns exceeds signed ktime");
  uint64_t MinimumTicks = 0;
  const bool IsTimeout = KernelDelay::isTimeout(Name);
  if (IsTimeout) {
    if (Name == "schedule_timeout") {
      if (auto E = keys(O, {"op", "timeout", "elapsed_ns", "ticks", "state"}))
        return E;
      auto State = number(O.get("state"), "schedule_timeout.state");
      if (!State)
        return State.takeError();
      if (*State && !KernelTaskState::isSleepState(*State))
        return failure("invalid schedule_timeout state");
      D.State = uint32_t(*State);
    } else if (auto E = keys(O, {"op", "timeout", "elapsed_ns", "ticks"}))
      return E;
    if (!D.After.Jiffies)
      return failure("schedule_timeout requires jiffies");
    auto Timeout = number(O.get("timeout"), "timeout");
    if (!Timeout)
      return Timeout.takeError();
    if (*Timeout > WordMax / 2)
      return failure("schedule_timeout exceeds signed guest long");
    D.First = *Timeout;
    D.Remaining = *Timeout;
  } else if (Name == "msleep" || Name == "msleep_interruptible") {
    const bool Interruptible = Name == "msleep_interruptible";
    if (auto E =
            keys(O, {"op", "msecs", "elapsed_ns", "ticks", "remaining_ticks"}))
      return E;
    auto Msecs = number(O.get("msecs"), "msecs");
    if (!Msecs)
      return Msecs.takeError();
    if (*Msecs > INT32_MAX || (!Interruptible && *Elapsed < *Msecs * NSPerMS))
      return failure("invalid msleep duration or elapsed_ns below msecs");
    D.First = *Msecs;
    MinimumTicks =
        D.After.minimumSleepTicks(uint32_t(*Msecs), WordMax) + ExtraSleepTick;
    if (Interruptible) {
      if (!D.After.Jiffies || !D.After.TickHz)
        return failure("msleep_interruptible requires jiffies and tick_hz");
      auto Left = number(O.get("remaining_ticks"), "remaining_ticks");
      if (!Left)
        return Left.takeError();
      if (*Left > MinimumTicks)
        return failure("remaining_ticks exceeds msleep_interruptible timeout");
      // A pending signal can skip the first wait. The observed clock can
      // also include time outside the helper's individual scheduled waits.
      MinimumTicks -= *Left;
      auto Remaining = D.After.sleepMilliseconds(*Left, WordMax);
      if (!Remaining)
        return Remaining.takeError();
      D.Remaining = *Remaining;
    } else if (O.get("remaining_ticks"))
      return failure("msleep has no remaining_ticks");
  } else if (Name == "usleep_range" || Name == "usleep_range_state") {
    if (auto E =
            keys(O, {"op", "min_us", "max_us", "state", "elapsed_ns", "ticks"}))
      return E;
    auto Min = number(O.get("min_us"), "min_us");
    if (!Min)
      return Min.takeError();
    auto Max = number(O.get("max_us"), "max_us");
    if (!Max)
      return Max.takeError();
    if (*Max > WordMax)
      return failure("delay range exceeds guest word");
    if (*Min > *Max || *Max > INT64_MAX / NSPerUS || *Elapsed < *Min * NSPerUS)
      return failure("invalid delay range or elapsed_ns below min_us");
    D.First = *Min;
    D.Second = *Max;
    if (Name == "usleep_range_state") {
      auto State = number(O.get("state"), "state");
      if (!State)
        return State.takeError();
      if (*State != TaskUninterruptible && *State != TaskIdle)
        return failure("unsupported delay state");
      D.State = *State;
    } else if (O.get("state"))
      return failure("usleep_range has no state argument");
  } else {
    llvm::StringRef Key;
    if (Name == "__udelay")
      Key = "usecs";
    else if (Name == "__ndelay")
      Key = "nsecs";
    else if (Name == "__const_udelay")
      Key = "xloops";
    else
      return failure("unsupported delay operation");
    if (auto E = keys(O, {"op", Key, "elapsed_ns", "ticks"}))
      return E;
    auto Value = number(O.get(Key), Key);
    if (!Value)
      return Value.takeError();
    if (*Value > WordMax)
      return failure("delay argument exceeds guest word");
    D.First = *Value;
  }
  if (D.After.Jiffies) {
    auto Ticks = number(O.get("ticks"), "ticks");
    if (!Ticks)
      return Ticks.takeError();
    if (*Ticks < MinimumTicks)
      return failure("delay ticks below msleep timeout");
    if (IsTimeout) {
      // MAX_SCHEDULE_TIMEOUT does not arm a timer. For finite deadlines
      // use the observed tick delta, even across a guest word wrap.
      if (D.First != WordMax / 2) {
        if (*Ticks > WordMax / 2)
          return failure(
              "schedule_timeout tick delta exceeds signed guest long");
        D.Remaining = D.First > *Ticks ? D.First - *Ticks : 0;
      }
    }
    // jiffies_64 wraps at 64 bits. i386 jiffies aliases its low word.
    *D.After.Jiffies += *Ticks;
  } else if (O.get("ticks"))
    return failure("delay ticks require jiffies");
  for (auto *Clock : {&D.After.MonotonicNS, &D.After.RealtimeNS,
                      &D.After.BoottimeNS, &D.After.TAINs, &D.After.RawNS}) {
    if (!*Clock)
      continue;
    if (**Clock > INT64_MAX - *Elapsed)
      return failure("delay overflows a kernel clock");
    **Clock += *Elapsed;
  }
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::vector<KernelDelay>>
decodeDelays(const llvm::json::Value &Input, const KernelTime &Initial,
             bool ExtraSleepTick, uint64_t WordMax) {
  const auto *A = Input.getAsArray();
  if (!A || A->empty() || A->size() > MaxDelays)
    return failure("delays requires 1 to 4096 records");
  std::vector<KernelDelay> Records;
  Records.reserve(A->size());
  for (const auto &V : *A) {
    const auto *O = V.getAsObject();
    if (!O)
      return failure("expected a delay object");
    KernelDelay D;
    D.After = Records.empty() ? Initial : Records.back().After;
    if (auto E = decodeDelay(*O, D, ExtraSleepTick, WordMax))
      return std::move(E);
    Records.push_back(std::move(D));
  }
  return Records;
}

llvm::Error KernelServices::delayCall(ExecutionBackend &CPU,
                                      const IntegerABIInfo &Info,
                                      llvm::StringRef Name, uint64_t First,
                                      uint64_t Second, uint32_t State) {
  if (NextDelay == Delays.size())
    return failure("kernel delay observations exhausted");
  const auto &D = Delays[NextDelay];
  if (Name == "msleep" || Name == "msleep_interruptible")
    First = uint32_t(First);
  if (Name != D.Function || First != D.First ||
      ((Name == "usleep_range" || Name == "usleep_range_state") &&
       Second != D.Second) ||
      (Name == "usleep_range_state" && State != D.State))
    return failure("kernel delay does not match observation");
  if (Name == "schedule_timeout") {
    if (WaitEvent) {
      auto R = waitQueueCall(CPU, Name, 0, 0, D.State, &D);
      if (!R)
        return R.takeError();
    } else {
      const auto &Task = *ScheduleTask;
      if (auto E = Task.checkState(CPU, *this, D.State, Name))
        return E;
      QueueMemory Memory{CPU, *this};
      if (auto E = Memory.update({{Task.Task + Task.Offset, 0, Task.StateSize}},
                                 D.After.Jiffies))
        return E;
    }
  } else if (D.After.Jiffies) {
    if (D.Remaining && WaitEvent && WaitEvent->ActiveEntry)
      return failure("sleep wrapper cannot leave an active wait_event");
    uint8_t Bytes[8];
    if (sizeof(Bytes) >
        limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    llvm::support::endian::write64le(Bytes, *D.After.Jiffies);
    if (auto E = CPU.writeBacking(JiffiesBase, Bytes))
      return E;
    Transferred += sizeof(Bytes);
  }
  if (D.Remaining)
    if (auto E = CPU.writeRegister(Info.Result, {*D.Remaining, 0}))
      return E;
  Time = D.After;
  ++NextDelay;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
