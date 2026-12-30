//===- LinuxFutex.cpp - Linux futex word checks and private waits ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The compare and enqueue run inside one cooperative service boundary.
/// Private keys are addresses in this workload's single memory space. Word
/// stores alone never satisfy a suspended wait. Cross-process shared keys,
/// NUMA placement and priority inheritance require separate contracts.
///
//===----------------------------------------------------------------------===//

#include "LinuxFutex.h"

#include "LinuxServices.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::emulation::linux_model {
struct FutexWaiter {
  uint64_t Address;
  uint32_t Mask;
  std::optional<uint64_t> Deadline;
  bool Woken = false;

  bool complete(const LinuxClock &Clock) const {
    return Woken || (Deadline && Clock.elapsed() >= *Deadline);
  }
};

namespace {
using Reply = std::optional<uint64_t>;
using Queue = std::vector<std::weak_ptr<FutexWaiter>>;
using Keys = llvm::SmallVector<std::shared_ptr<FutexWaiter>, 1>;

Reply failure(uint64_t Errno) { return Reply(uint64_t(0) - Errno); }

Reply stop(ProcessResult &Result, std::string Diagnostic) {
  Result.Stop = ProcessStopReason::UnsupportedService;
  Result.Diagnostic = std::move(Diagnostic);
  return Reply();
}

class PrivateWait final : public KernelWait {
public:
  PrivateWait(const LinuxClock &Clock, Keys Entries, bool RestartTimed)
      : Clock(Clock), Entries(std::move(Entries)), RestartTimed(RestartTimed) {}
  bool ready() const override {
    return llvm::any_of(Entries,
                        [&](const auto &K) { return K->complete(Clock); });
  }
  Reply nextWake() const override { return Entries.front()->Deadline; }
  llvm::Expected<Reply> resume(ProcessResult &) override {
    assert(ready());
    // As in futex_unqueue_multiple, report the last removed vector entry.
    // An ordinary wait is a one-entry vector and therefore returns zero.
    for (size_t I = Entries.size(); I; --I)
      if (Entries[I - 1]->Woken)
        return Reply(I - 1);
    return failure(TimedOut);
  }
  bool restartOnSignal(const LinuxSignalAction &Action) const override {
    // Replaying a classic timed wait would restart a relative interval.
    // The new wait operations take absolute deadlines and use ERESTARTSYS.
    return !ready() && (RestartTimed || !nextWake()) &&
           (Action.Flags & 0x10000000);
  }
  llvm::Expected<Reply> interrupt(ProcessResult &Result) override {
    if (ready())
      return resume(Result);
    return failure(InterruptedCall);
  }

private:
  const LinuxClock &Clock;
  Keys Entries;
  bool RestartTimed;
};

// FUTEX_WAIT takes a duration, FUTEX_WAIT_BITSET a time in the selected
// clock. Copy and normalize it once, before releasing the waiting thread.
Reply futexDeadline(LinuxClock &Clock, const FutexRequest &Request,
                    ProcessResult &Result) {
  auto Limit = *Request.Timeout;
  if (Request.AbsoluteClock) {
    auto Now = Clock.read(*Request.AbsoluteClock, Result);
    if (!Now)
      return Reply();
    if (Limit.Seconds < Now->Seconds || (Limit.Seconds == Now->Seconds &&
                                         Limit.Nanoseconds <= Now->Nanoseconds))
      return Clock.elapsed();
    auto Seconds = uint64_t(Limit.Seconds) - uint64_t(Now->Seconds);
    Limit.Nanoseconds -= Now->Nanoseconds;
    if (Limit.Nanoseconds < 0) {
      --Seconds;
      Limit.Nanoseconds += 1000000000;
    }
    if (Seconds > INT64_MAX)
      return stop(Result, SleepRange);
    Limit.Seconds = int64_t(Seconds);
  }
  if (!Limit.Seconds && !Limit.Nanoseconds)
    return Clock.elapsed();
  if (!Clock.advancesOnIdle())
    return stop(Result, FutexTimedSleep);
  return Clock.deadline(Limit, Result);
}

uint64_t wake(const Queue &Q, const LinuxClock &Clock, uint64_t Address,
              int32_t Count, uint32_t Mask) {
  int32_t Woken = 0;
  for (const auto &Weak : Q) {
    auto K = Weak.lock();
    if (!K || K->Address != Address || !(K->Mask & Mask) || K->complete(Clock))
      continue;
    K->Woken = true;
    // Classic wake checks its signed count after selecting the first key.
    if (++Woken >= Count)
      break;
  }
  return Woken;
}

uint64_t requeue(Queue &Q, const LinuxClock &Clock, const FutexRequest &R) {
  int32_t Woken = 0, Moved = 0;
  for (const auto &Weak : Q) {
    auto K = Weak.lock();
    if (!K || K->Address != R.Words[0].Address || K->complete(Clock))
      continue;
    if (Woken < R.WakeCount) {
      K->Woken = true;
      ++Woken;
    } else if (Moved < R.SecondCount) {
      K->Address = R.Words[1].Address;
      ++Moved;
    } else
      break;
  }
  return uint64_t(Woken) + Moved;
}

// FUTEX_WAKE_OP performs the atomic update before comparing the old signed
// value. Thus an unknown comparison still leaves the store visible. No guest
// instruction or scheduler hand-off can intervene inside this service.
llvm::Expected<Reply> wakeOp(ExecutionBackend &CPU, const LinuxClock &Clock,
                             const Queue &Q, const FutexRequest &R) {
  using namespace llvm::support::endian;
  const auto Address = R.Words[1].Address;
  const auto Op = (R.AtomicOp >> 28) & 7;
  if (Op > 4)
    return failure(ServiceNotImplemented);
  auto Allowed =
      CPU.canAccess(Address, FutexWordBytes, Read | Write | UserAccessible);
  if (!Allowed)
    return Allowed.takeError();
  if (!*Allowed)
    return failure(BadAddress);
  uint8_t Bytes[FutexWordBytes];
  if (auto E = CPU.read(Address, Bytes))
    return std::move(E);
  const auto Old = read32le(Bytes);
  uint32_t Arg = llvm::SignExtend32<12>(R.AtomicOp >> 12);
  if (R.AtomicOp & 0x80000000u)
    Arg = 1u << (Arg & 31);
  uint32_t Value = Arg;
  switch (Op) {
  case 1:
    Value = Old + Arg;
    break;
  case 2:
    Value = Old | Arg;
    break;
  case 3:
    Value = Old & ~Arg;
    break;
  case 4:
    Value = Old ^ Arg;
    break;
  }
  write32le(Bytes, Value);
  if (auto E = CPU.write(Address, Bytes))
    return std::move(E);
  const int32_t Before = int32_t(Old),
                Compare = llvm::SignExtend32<12>(R.AtomicOp);
  bool Match;
  switch ((R.AtomicOp >> 24) & 15) {
  case 0:
    Match = Before == Compare;
    break;
  case 1:
    Match = Before != Compare;
    break;
  case 2:
    Match = Before < Compare;
    break;
  case 3:
    Match = Before <= Compare;
    break;
  case 4:
    Match = Before > Compare;
    break;
  case 5:
    Match = Before >= Compare;
    break;
  default:
    return failure(ServiceNotImplemented);
  }
  uint64_t Count =
      wake(Q, Clock, R.Words[0].Address, R.WakeCount, FutexBitsetAny);
  if (Match)
    Count += wake(Q, Clock, Address, R.SecondCount, FutexBitsetAny);
  return Reply(Count);
}
} // namespace

llvm::Expected<std::optional<uint64_t>>
LinuxServices::futex(ServiceKind Kind, const ProcessServiceEvent &Event,
                     ThreadContext *Thread, ProcessResult &Result) {
  FutexRequest R;
  auto Imported =
      importFutex(CPU, Layout, Options.LinuxKernel, Kind, Event, R, Result);
  if (!Imported)
    return Imported.takeError();
  if (!*Imported)
    return Reply();
  if (**Imported)
    return failure(**Imported);
  const bool Move =
      R.Command == FutexRequeue || R.Command == FutexCompareRequeue;
  if (!R.Mask || (Move && (R.WakeCount < 0 || R.SecondCount < 0)))
    return failure(InvalidArgument);

  // Acquire all keys before comparing any user words. An aligned private
  // key needs only access_ok. A shared key also needs a backing page.
  bool Shared = false;
  for (const auto &Word : R.Words) {
    if (Word.Address % FutexWordBytes)
      return failure(InvalidArgument);
    if (!Layout.containsUserRange(Word.Address, FutexWordBytes))
      return failure(BadAddress);
    if (Word.Private)
      continue;
    Shared = true;
    const bool Store = R.Command == FutexWakeOp && &Word == &R.Words[1];
    auto Access = CPU.canAccess(Word.Address, FutexWordBytes,
                                (Store ? Write : Read) | UserAccessible);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return failure(BadAddress);
  }
  if (R.Command == FutexWait || R.Command == FutexCompareRequeue) {
    for (const auto &Word : R.Words) {
      if (Word.Private) {
        auto Access =
            CPU.canAccess(Word.Address, FutexWordBytes, Read | UserAccessible);
        if (!Access)
          return Access.takeError();
        if (!*Access)
          return failure(BadAddress);
      }
      uint8_t Bytes[FutexWordBytes];
      if (auto E = CPU.read(Word.Address, Bytes))
        return std::move(E);
      if (llvm::support::endian::read32le(Bytes) != Word.Value)
        return failure(TryAgain);
      if (R.Command == FutexCompareRequeue)
        break;
    }
  }
  if (R.StrictWake && !R.WakeCount)
    return Reply(0);
  const bool Several = Tasks && Tasks().size() > 1;
  if (Several && Shared)
    return stop(Result, FutexTasks);
  std::erase_if(FutexQueue, [](const auto &K) { return K.expired(); });
  if (R.Command == FutexWake)
    return Reply(
        wake(FutexQueue, Clock, R.Words.front().Address, R.WakeCount, R.Mask));
  if (Move)
    return Reply(requeue(FutexQueue, Clock, R));
  if (R.Command == FutexWakeOp)
    return wakeOp(CPU, Clock, FutexQueue, R);
  Reply Deadline;
  if (R.Timeout) {
    Deadline = futexDeadline(Clock, R, Result);
    if (!Deadline)
      return Reply();
    if (*Deadline == Clock.elapsed())
      return failure(TimedOut);
  }
  if (!Several || !Thread) {
    if (!Deadline)
      return stop(Result, FutexSleep);
    if (!Clock.advanceTo(*Deadline, Result))
      return Reply();
    return failure(TimedOut);
  }
  assert(!Thread->Pending && !Thread->Exit);
  Keys Entries;
  for (const auto &Word : R.Words) {
    auto Key = std::make_shared<FutexWaiter>(
        FutexWaiter{Word.Address, R.Mask, Deadline});
    FutexQueue.push_back(Key);
    Entries.push_back(std::move(Key));
  }
  Thread->Pending = std::make_unique<PrivateWait>(Clock, std::move(Entries),
                                                  R.RestartTimedWait);
  return Reply();
}
} // namespace neverd::emulation::linux_model
