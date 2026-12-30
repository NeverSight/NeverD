//===- LinuxFutexABI.cpp - Classic and futex2 argument import -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Follow kernel/futex/syscalls.c. The timeout and each LP64 waitv record
/// have independent import and validation order. No waiter or address-space
/// object is retained here.

#include "LinuxFutex.h"
#include "LinuxKernelAvailability.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"

namespace neverd::emulation::linux_model {
namespace {
using namespace llvm::support::endian;
using Status = std::optional<uint64_t>;

Status unsupported(ProcessResult &Result, std::string Message) {
  Result.Stop = ProcessStopReason::UnsupportedService;
  Result.Diagnostic = std::move(Message);
  return std::nullopt;
}

llvm::Expected<bool> readObject(ExecutionBackend &CPU,
                                const MemoryLayout &Layout, uint64_t Address,
                                llvm::MutableArrayRef<uint8_t> Bytes) {
  if (!Layout.containsUserRange(Address, Bytes.size()))
    return false;
  auto Readable = CPU.canAccess(Address, Bytes.size(), Read | UserAccessible);
  if (!Readable || !*Readable)
    return Readable;
  if (auto E = CPU.read(Address, Bytes))
    return std::move(E);
  return true;
}

llvm::Expected<uint64_t> copyTimeout(ExecutionBackend &CPU,
                                     const MemoryLayout &Layout,
                                     uint64_t Address, FutexRequest &Request) {
  if (!Address)
    return 0;
  if (Request.AbsoluteClock && *Request.AbsoluteClock != ClockRealtime &&
      *Request.AbsoluteClock != ClockMonotonic)
    return InvalidArgument;
  uint8_t Bytes[FutexTimeoutBytes];
  auto Readable = readObject(CPU, Layout, Address, Bytes);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return BadAddress;
  Request.Timeout =
      LinuxTimespec{int64_t(read64le(Bytes)), int64_t(read64le(Bytes + 8))};
  return Request.Timeout->Seconds < 0 || !isNormalizedTimespec(*Request.Timeout)
             ? InvalidArgument
             : 0;
}

llvm::Expected<Status> classic(ExecutionBackend &CPU,
                               const MemoryLayout &Layout,
                               const ProcessServiceEvent &Event,
                               FutexRequest &R, ProcessResult &Result) {
  const auto &[Address, Raw, Value, Arg4, Address2, Value3] = Event.Arguments;
  const auto Op = uint32_t(Raw);
  const bool Private = Op & FutexPrivate;
  const auto Command = Op & ~uint32_t(FutexPrivate | FutexClockRealtime);
  // For timed commands the syscall copies the interval before do_futex
  // checks whether the requested clock is legal.
  if (Arg4 && (Command == FutexWait || Command == FutexWaitBitset ||
               Command == FutexLockPI || Command == FutexLockPI2 ||
               Command == FutexWaitRequeuePI)) {
    auto Error = copyTimeout(CPU, Layout, Arg4, R);
    if (!Error)
      return Error.takeError();
    if (*Error)
      return Status(*Error);
  }
  if ((Op & FutexClockRealtime) && Command != FutexWaitBitset &&
      Command != FutexWaitRequeuePI && Command != FutexLockPI2)
    return Status(ServiceNotImplemented);
  R.Words.push_back({Address, uint32_t(Value), Private});
  R.Command = Command;
  R.WakeCount = int32_t(Value);
  switch (Command) {
  case FutexWait:
  case FutexWake:
    break;
  case FutexWaitBitset:
    R.AbsoluteClock = Op & FutexClockRealtime ? ClockRealtime : ClockMonotonic;
    R.Command = FutexWait;
    R.Mask = uint32_t(Value3);
    break;
  case FutexWakeBitset:
    R.Command = FutexWake;
    R.Mask = uint32_t(Value3);
    break;
  case FutexRequeue:
  case FutexCompareRequeue:
  case FutexWakeOp:
    R.Words.front().Value = uint32_t(Value3);
    R.Words.push_back({Address2, 0, Private});
    R.SecondCount = int32_t(Arg4);
    R.AtomicOp = uint32_t(Value3);
    break;
  default:
    if (Command > FutexLockPI2)
      return Status(ServiceNotImplemented);
    return unsupported(Result, llvm::formatv(FutexCommand, Command).str());
  }
  return Status(0);
}

Status validateFlags(uint32_t Flags, std::optional<FutexABI> ABI,
                     ProcessResult &Result) {
  const auto Extra = Flags & ~uint32_t(FutexPrivate | Futex32);
  if (!(Flags & Futex32) || (Extra & ~uint32_t(FutexPlacement)))
    return InvalidArgument;
  if (Extra) {
    if (ABI && *ABI != FutexABI::Futex2Placement)
      return InvalidArgument;
    return unsupported(Result, FutexPlacementUnsupported);
  }
  return 0;
}
} // namespace

llvm::Expected<std::optional<uint64_t>>
importFutex(ExecutionBackend &CPU, const MemoryLayout &Layout,
            const std::optional<LinuxKernelOptions> &Kernel, ServiceKind Kind,
            const ProcessServiceEvent &Event, FutexRequest &R,
            ProcessResult &Result) {
  if (Kind == ServiceKind::Futex)
    return classic(CPU, Layout, Event, R, Result);
  std::optional<FutexABI> ABI;
  if (Kernel && Kernel->GKI)
    ABI = gkiRules(*Kernel->GKI)->Futex;
  const bool Vector = Kind == ServiceKind::FutexWaitV;
  if (ABI == FutexABI::Classic || (ABI == FutexABI::WaitV && !Vector))
    return Status(ServiceNotImplemented);
  const auto &[Address, B, C, D, E, F] = Event.Arguments;
  R.RestartTimedWait = true;
  if (Kind == ServiceKind::FutexWake || Kind == ServiceKind::FutexWait) {
    const bool Wake = Kind == ServiceKind::FutexWake;
    const auto Flags = uint32_t(D);
    if (auto Error = validateFlags(Flags, ABI, Result); Error != Status(0))
      return Error;
    if (B > UINT32_MAX || (!Wake && C > UINT32_MAX))
      return Status(InvalidArgument);
    R.Words.push_back({Address, uint32_t(B), bool(Flags & FutexPrivate)});
    if (Wake) {
      R.Command = FutexWake;
      R.Mask = uint32_t(B);
      R.WakeCount = int32_t(C);
      R.StrictWake = true;
      return Status(0);
    }
    R.Mask = uint32_t(C);
    R.AbsoluteClock = int32_t(F);
    auto Error = copyTimeout(CPU, Layout, E, R);
    if (!Error)
      return Error.takeError();
    return Status(*Error);
  }
  // futex_requeue consumes exactly two waitv records. Its second value
  // is validated on import even though only the first value is compared.
  const uint32_t Count = Vector ? uint32_t(B) : 2;
  if (!Address || !Count || Count > FutexVectorMax || uint32_t(Vector ? C : B))
    return Status(InvalidArgument);
  if (Vector) {
    R.AbsoluteClock = int32_t(E);
    auto Error = copyTimeout(CPU, Layout, D, R);
    if (!Error)
      return Error.takeError();
    if (*Error)
      return Status(*Error);
  } else {
    R.Command = FutexCompareRequeue;
    R.WakeCount = int32_t(C);
    R.SecondCount = int32_t(D);
  }
  for (unsigned I = 0; I < Count; ++I) {
    uint8_t Bytes[FutexVectorBytes];
    auto Readable =
        readObject(CPU, Layout, Address + I * FutexVectorBytes, Bytes);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return Status(BadAddress);
    const auto Value = read64le(Bytes);
    const auto Flags = read32le(Bytes + 16);
    if (read32le(Bytes + 20))
      return Status(InvalidArgument);
    if (auto Error = validateFlags(Flags, ABI, Result); Error != Status(0))
      return Error;
    // Early waitv kernels compare the low word. The subsequent futex2
    // parser validates the width of every supplied value first.
    if (Value > UINT32_MAX && ABI != FutexABI::WaitV) {
      if (Vector && !ABI)
        return unsupported(Result, FutexVectorWidth);
      return Status(InvalidArgument);
    }
    R.Words.push_back(
        {read64le(Bytes + 8), uint32_t(Value), bool(Flags & FutexPrivate)});
  }
  if (!Vector && R.Words[0].Private != R.Words[1].Private)
    return Status(InvalidArgument);
  return Status(0);
}
} // namespace neverd::emulation::linux_model
