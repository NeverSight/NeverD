//===- LinuxFutex.cpp - Futexes of a Linux process's only task ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// futex(2) while the caller is its process's only task, following
/// kernel/futex: a wake finds no waiter once its key checks pass, and a wait
/// fails its checks or would sleep with no task left to wake it, which stops.
/// Commands that move waiters between words or lend priority need another
/// task and stop as well.
///
//===----------------------------------------------------------------------===//

#include "LinuxServices.h"
#include "LinuxTime.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"

namespace neverd::emulation::linux_model {
namespace {
using Reply = std::optional<uint64_t>;

Reply failure(uint64_t Errno) { return Reply(uint64_t(0) - Errno); }

Reply stop(ProcessResult &Result, std::string Diagnostic) {
  Result.Stop = ProcessStopReason::UnsupportedService;
  Result.Diagnostic = std::move(Diagnostic);
  return Reply();
}
} // namespace

llvm::Expected<std::optional<uint64_t>>
LinuxServices::futex(const ProcessServiceEvent &Event, ProcessResult &Result) {
  const auto &[Address, Raw, Value, Timeout, Address2, Value3] =
      Event.Arguments;
  // With other tasks, waits and wakes belong to their thread model.
  if (Tasks && Tasks().size() > 1)
    return stop(Result, FutexTasks);
  // The operation is an int whose flags leave the command.
  const uint32_t Operation = uint32_t(Raw);
  const uint32_t Command =
      Operation & ~uint32_t(FutexPrivate | FutexClockRealtime);
  const bool Waits = Command == FutexWait || Command == FutexWaitBitset;
  // The entry copies and validates a timeout before decoding the command,
  // for the commands that take one.
  if (Timeout && (Waits || Command == FutexLockPI || Command == FutexLockPI2 ||
                  Command == FutexWaitRequeuePI)) {
    uint8_t Bytes[FutexTimeoutBytes];
    if (!Layout.containsUserRange(Timeout, sizeof(Bytes)))
      return failure(BadAddress);
    auto Readable =
        CPU.canAccess(Timeout, sizeof(Bytes), Read | UserAccessible);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return failure(BadAddress);
    if (auto E = CPU.read(Timeout, Bytes))
      return std::move(E);
    const LinuxTimespec Limit{
        int64_t(llvm::support::endian::read64le(Bytes)),
        int64_t(llvm::support::endian::read64le(Bytes + 8))};
    if (Limit.Seconds < 0 || !isNormalizedTimespec(Limit))
      return failure(InvalidArgument);
  }
  // do_futex: only these commands measure a timeout on the realtime clock.
  if ((Operation & FutexClockRealtime) && Command != FutexWaitBitset &&
      Command != FutexWaitRequeuePI && Command != FutexLockPI2)
    return failure(ServiceNotImplemented);
  if (Command > FutexLockPI2)
    return failure(ServiceNotImplemented);
  if (!Waits && Command != FutexWake && Command != FutexWakeBitset)
    return stop(Result, llvm::formatv(FutexCommand, Command).str());
  const uint32_t Bitset = Command == FutexWait || Command == FutexWake
                              ? uint32_t(FutexBitsetAny)
                              : uint32_t(Value3);
  if (!Bitset)
    return failure(InvalidArgument);
  // get_futex_key: a naturally aligned word in the user range. A private key
  // is the address alone; a shared one needs its page present.
  if (Address % FutexWordBytes)
    return failure(InvalidArgument);
  if (!Layout.containsUserRange(Address, FutexWordBytes))
    return failure(BadAddress);
  auto Readable = CPU.canAccess(Address, FutexWordBytes, Read | UserAccessible);
  if (!Readable)
    return Readable.takeError();
  if (!Waits) {
    if (!(Operation & FutexPrivate) && !*Readable)
      return failure(BadAddress);
    // The caller is the only task, so no waiter is queued on any word.
    return Reply(0);
  }
  if (!*Readable)
    return failure(BadAddress);
  uint8_t Word[FutexWordBytes];
  if (auto E = CPU.read(Address, Word))
    return std::move(E);
  if (llvm::support::endian::read32le(Word) != uint32_t(Value))
    return failure(TryAgain);
  // The word still holds the value: the caller would sleep until a wake no
  // task can send, or until its timeout.
  return stop(Result, Timeout ? FutexTimedSleep : FutexSleep);
}
} // namespace neverd::emulation::linux_model
