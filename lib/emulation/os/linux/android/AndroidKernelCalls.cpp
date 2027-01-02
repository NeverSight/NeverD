//===- AndroidKernelCalls.cpp - Bionic to Linux service boundary ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "AndroidInternal.h"
#include "AndroidThreads.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

#include <algorithm>

namespace neverd::emulation::android_model {
llvm::Expected<std::optional<uint64_t>>
Bionic::kernelService(linux_model::ServiceKind Kind,
                      const ProcessServiceEvent &Event) {
  return Kernel.handle(Kind, Event, Threads ? Threads->kernel() : nullptr);
}

BionicResult Bionic::kernelCall(std::optional<linux_model::ServiceKind> Kind,
                                const NativeCallEvent &Call) {
  const auto &A = Call.Arguments;
  const bool IsSyscall = !Kind;
  // API 28 Bionic rejects flags before calling the three-argument syscall.
  if (Kind == linux_model::ServiceKind::FaccessAt && uint32_t(A[3])) {
    if (auto E = setErrno(linux_model::InvalidArgument))
      return std::move(E);
    return value(UINT64_MAX);
  }
  ProcessServiceEvent Event{Call.PC, IsSyscall ? A[0] : 0, {}, std::nullopt};
  Event.ReturnAddress = Call.ReturnAddress;
  // syscall.S copies %edi into %eax on x86-64, while AArch64 moves x0.
  if (IsSyscall && CPU.architecture() == GuestArchitecture::X64)
    Event.Number = uint32_t(A[0]);
  std::copy_n(A.begin() + (IsSyscall ? 1 : 0), Event.Arguments.size(),
              Event.Arguments.begin());
  // API 28 futimens(fd, times) delegates to utimensat(fd, NULL, times, 0).
  if (Kind == linux_model::ServiceKind::UtimensAt && Call.Name == "futimens") {
    Event.Arguments[2] = A[1];
    Event.Arguments[1] = Event.Arguments[3] = 0;
  }
  if (Kind == linux_model::ServiceKind::FchmodAt && uint32_t(A[3])) {
    // API 28 implements NOFOLLOW by opening a temporary O_PATH descriptor.
    using linux_model::ServiceKind;
    if (uint32_t(A[3]) != linux_model::AtSymlinkNoFollow)
      return kernelResult(uint64_t(0) - linux_model::InvalidArgument);
    auto NoFollow = CPU.architecture() == GuestArchitecture::AArch64
                        ? linux_model::OpenNoFollowARM64
                        : linux_model::OpenNoFollowX64;
    Event.Arguments[2] =
        linux_model::OpenPathOnly | NoFollow | linux_model::OpenCloseOnExec;
    Event.Arguments[3] = 0;
    auto Opened = kernelService(ServiceKind::OpenAt, Event);
    if (!Opened)
      return Opened.takeError();
    if (!*Opened || **Opened >= uint64_t(0) - 4095)
      return kernelResult(*Opened);
    const auto FD = uint32_t(**Opened);
    auto Changed = Kernel.chmodProcLink(FD, uint32_t(A[2]));
    Event.Arguments[0] = FD;
    auto Closed = kernelService(ServiceKind::Close, Event);
    if (!Closed)
      return Closed.takeError();
    return kernelResult(Changed);
  }
  if (Kind == linux_model::ServiceKind::Mremap) {
    // API 28 Bionic rejects an oversized allocation before inspecting
    // the flags and only fetches the optional address for MREMAP_FIXED.
    if (A[2] > uint64_t(INT64_MAX) - (PageSize - 1)) {
      if (auto E = setErrno(linux_model::NoMemory))
        return std::move(E);
      return value(UINT64_MAX);
    }
    Event.Arguments[3] = uint32_t(A[3]);
    if (!(Event.Arguments[3] & linux_model::RemapFixed))
      Event.Arguments[4] = 0;
  }
  // Raw Linux service semantics are shared. Bionic alone owns errno/-1.
  auto *Thread = Threads ? Threads->kernel() : nullptr;
  auto Returned =
      Kind ? kernelService(*Kind, Event) : Kernel.handle(Event, Thread);
  if (!Returned)
    return Returned.takeError();
  // On EBADF Bionic retries on the proc FD link only for O_PATH.
  if (Kind == linux_model::ServiceKind::Fchmod && *Returned &&
      **Returned == uint64_t(0) - linux_model::BadDescriptor)
    return kernelResult(Kernel.chmodProcLink(uint32_t(A[0]), uint32_t(A[1])));
  // API 28 sched_getaffinity returns zero and clears the tail. A raw
  // syscall retains Linux's byte count and never clears the unused bytes.
  if (Kind == linux_model::ServiceKind::SchedGetAffinity && *Returned &&
      **Returned < uint64_t(0) - 4095) {
    const uint64_t Used = **Returned;
    if (Used < A[1]) {
      NativeCallEvent Clear = Call;
      Clear.Arguments = {A[2] + Used, 0, A[1] - Used};
      auto R = setMemory(Clear);
      if (!R || !*R)
        return R;
    }
    return value(0);
  }
  return kernelResult(*Returned);
}

BionicResult Bionic::kernelResult(std::optional<uint64_t> Returned,
                                  const KernelContinuation &Continuation) {
  if (!Returned && Threads && Threads->waitKernel(Continuation))
    return std::optional<BionicValue>(GuestThreadWait{});
  if (!Returned)
    return std::optional<BionicValue>();
  if (*Returned >= uint64_t(0) - 4095) {
    if (auto E = setErrno(uint64_t(0) - *Returned))
      return std::move(E);
    Returned = UINT64_MAX;
  }
  if (auto *Sleep = std::get_if<SleepContinuation>(&Continuation))
    return sleepResult(*Returned, *Sleep);
  if (std::holds_alternative<EventFDContinuation>(Continuation))
    return value(*Returned == sizeof(uint64_t) ? 0 : UINT64_MAX);
  return value(*Returned);
}

BionicResult Bionic::eventFDTransfer(const NativeCallEvent &Call) {
  const auto &A = Call.Arguments;
  if (Call.Name == symbol::EventFDRead) {
    ProcessServiceEvent Event{
        Call.PC, 0, {A[0], A[1], sizeof(uint64_t)}, Call.ReturnAddress};
    auto Read = kernelService(linux_model::ServiceKind::Read, Event);
    if (!Read)
      return Read.takeError();
    return kernelResult(*Read, EventFDContinuation{});
  }
  // Bionic passes a local copy to write(2). Keep these bytes in the model
  // and let the kernel owner capture the value before a possible wait.
  uint8_t Bytes[sizeof(uint64_t)];
  llvm::support::endian::write64le(Bytes, A[1]);
  llvm::StringRef Buffer(reinterpret_cast<const char *>(Bytes), sizeof(Bytes));
  auto Written =
      Kernel.writeBuffers(A[0], Buffer, Threads ? Threads->kernel() : nullptr);
  if (!Written)
    return Written.takeError();
  return kernelResult(*Written, EventFDContinuation{});
}

BionicResult Bionic::utsName(const NativeCallEvent &Call) {
  // Both API 28 wrappers call uname into a local temporary before looking at
  // the caller's capacity. No temporary guest memory or host UTS data.
  if (!Options.LinuxKernel || !Options.LinuxKernel->Identity) {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = linux_model::UnameIdentity;
    return std::optional<BionicValue>();
  }
  const auto &Identity = *Options.LinuxKernel->Identity;
  const bool Host = Call.Name == symbol::GetHostName;
  const auto &Text = Host ? Identity.NodeName : Identity.DomainName;
  const auto Address = Call.Arguments[0], Capacity = Call.Arguments[1];
  if (Capacity <= Text.size())
    return kernelResult(uint64_t(0) - (Host ? linux_model::NameTooLong
                                            : linux_model::InvalidArgument));
  // gethostname uses memcpy through the terminator. getdomainname uses
  // strncpy, so its successful write includes padding to the full extent.
  const uint64_t Size = Host ? Text.size() + 1 : Capacity;
  if (auto E = access(Address, Size, Write))
    return std::move(E);
  std::vector<uint8_t> Bytes(Size, 0);
  std::copy(Text.begin(), Text.end(), Bytes.begin());
  if (auto E = CPU.write(Address, Bytes))
    return std::move(E);
  return value(0);
}

BionicResult Bionic::checkedRead(const NativeCallEvent &Call) {
  const auto &A = Call.Arguments;
  if (A[2] > linux_model::MaxSignedIOSize)
    return fortifyFatal(Call,
                        "read: count " + llvm::Twine(A[2]) + " > SSIZE_MAX");
  if (A[2] > A[3])
    return fortifyBufferFailure(Call, "read", A[2], A[3]);
  // The supplied object bound is checked before descriptor lookup or user
  // access. The ordinary read owner retains cursors, waits and libc errno.
  return kernelCall(linux_model::ServiceKind::Read, Call);
}

BionicResult Bionic::usleep(const NativeCallEvent &Call) {
  // Bionic's useconds_t is unsigned 32-bit, including values >= one second.
  const uint64_t Nanoseconds = uint64_t(uint32_t(Call.Arguments[0])) * 1000;
  const LinuxTimespec Duration{int64_t(Nanoseconds / 1000000000),
                               int64_t(Nanoseconds % 1000000000)};
  return kernelResult(linux_model::sleepRelative(
      CPU, Layout, Duration, Kernel.clock(),
      Threads ? Threads->kernel() : nullptr, Result));
}

BionicResult Bionic::sleep(const NativeCallEvent &Call) {
  const uint32_t Seconds = uint32_t(Call.Arguments[0]);
  // API 28 attempts only INT_MAX seconds and returns the unattempted excess,
  // including when the inner nanosleep succeeds or is interrupted.
  const auto Attempted = std::min<uint32_t>(Seconds, INT32_MAX);
  SleepContinuation Continuation{Seconds, Seconds - Attempted,
                                 std::make_shared<LinuxTimespec>()};
  auto Returned = linux_model::sleepRelative(
      CPU, Layout, {Attempted, 0}, Kernel.clock(),
      Threads ? Threads->kernel() : nullptr, Result, Continuation.Remaining);
  return kernelResult(Returned, Continuation);
}

BionicResult Bionic::sleepResult(uint64_t Returned,
                                 const SleepContinuation &Continuation) {
  // nanosleep returns int. A mutable signal context can supply arbitrary
  // upper bits, or a non-kernel-error value whose low word is still -1.
  if (uint32_t(Returned) != UINT32_MAX)
    return value(Continuation.Excess);
  auto Error = errnoValue();
  if (!Error)
    return Error.takeError();
  if (*Error != linux_model::InterruptedCall)
    return value(Continuation.Seconds);
  const auto &Left = *Continuation.Remaining;
  return value(Continuation.Excess + Left.Seconds + (Left.Nanoseconds != 0));
}

BionicResult Bionic::getcwd(const NativeCallEvent &Call) {
  const uint64_t Original = Call.Arguments[0], Requested = Call.Arguments[1];
  if (Original && !Requested) {
    if (auto E = setErrno(linux_model::InvalidArgument))
      return std::move(E);
    return value(0);
  }
  uint64_t Buffer = Original;
  const uint64_t Size = !Original && !Requested ? PageSize : Requested;
  if (!Buffer) {
    auto Allocated = allocate(Size, Options.Android->MallocFillByte);
    if (!Allocated)
      return Allocated.takeError();
    Buffer = *Allocated;
    if (!Buffer)
      return value(0);
  }
  ProcessServiceEvent Event{Call.PC, 0, {Buffer, Size, 0, 0, 0, 0}, {}};
  Event.ReturnAddress = Call.ReturnAddress;
  auto Returned = kernelService(linux_model::ServiceKind::Getcwd, Event);
  if (!Returned)
    return Returned.takeError();
  if (!*Returned)
    return std::optional<BionicValue>();
  if (**Returned >= uint64_t(0) - 4095) {
    if (!Original)
      if (auto E = release(Buffer))
        return std::move(E);
    if (auto E = setErrno(uint64_t(0) - **Returned))
      return std::move(E);
    return value(0);
  }
  if (!Original && !Requested) {
    // API 28 allocates a page for the kernel, then duplicates the exact string
    // before releasing it. Keep both allocation lifetimes and failure paths.
    std::vector<uint8_t> Bytes(**Returned);
    if (auto E = CPU.read(Buffer, Bytes))
      return std::move(E);
    auto Exact = allocate(Bytes.size(), Options.Android->MallocFillByte);
    if (!Exact)
      return Exact.takeError();
    if (*Exact)
      if (auto E = CPU.write(*Exact, Bytes))
        return std::move(E);
    if (auto E = release(Buffer))
      return std::move(E);
    Buffer = *Exact;
  }
  return value(Buffer);
}

BionicResult Bionic::socketTransfer(const NativeCallEvent &Call) {
  auto Adapted = Call;
  Adapted.Arguments[4] = Adapted.Arguments[5] = 0;
  return kernelCall(Call.Name == symbol::Send
                        ? linux_model::ServiceKind::SendTo
                        : linux_model::ServiceKind::ReceiveFrom,
                    Adapted);
}

BionicResult Bionic::checkedSocketTransfer(const NativeCallEvent &Call) {
  const auto &A = Call.Arguments;
  const bool Send = Call.Name == symbol::SendToChk;
  if (A[2] > A[3])
    return fortifyBufferFailure(Call, Send ? "sendto" : "recvfrom", A[2], A[3],
                                Send);
  // Bionic inserts the buffer extent between the length and the flags.
  auto Adapted = Call;
  std::copy_n(A.begin() + 4, 3, Adapted.Arguments.begin() + 3);
  return kernelCall(Send ? linux_model::ServiceKind::SendTo
                         : linux_model::ServiceKind::ReceiveFrom,
                    Adapted);
}

BionicResult Bionic::syscall(const NativeCallEvent &Call) {
  return kernelCall(std::nullopt, Call);
}

BionicResult Bionic::pollCall(const NativeCallEvent &Call) {
  using linux_model::ServiceKind;
  if (Call.Name == symbol::EpollPwait || Call.Name == symbol::EpollPwait64) {
    auto Adapted = Call;
    Adapted.Arguments[5] = linux_model::SignalMaskSize;
    return kernelCall(ServiceKind::EpollPwait, Adapted);
  }
  const bool Milliseconds =
      Call.Name == symbol::Poll || Call.Name == symbol::PollChk;
  if (Call.Name == symbol::PollChk || Call.Name == symbol::PPollChk) {
    const uint32_t Count = Call.Arguments[1];
    const uint64_t Capacity =
        Call.Arguments[Milliseconds ? 3 : 4] / linux_model::PollDescriptorSize;
    if (Count > Capacity)
      return fortifyFatal(Call, llvm::Twine(Milliseconds ? "poll" : "ppoll") +
                                    ": " + llvm::Twine(Capacity) +
                                    "-element pollfd array too small for " +
                                    llvm::Twine(Count) + " fds");
  }
  ProcessServiceEvent Event{Call.PC, 0, {}, std::nullopt};
  std::copy_n(Call.Arguments.begin(), Event.Arguments.size(),
              Event.Arguments.begin());
  Event.ReturnAddress = Call.ReturnAddress;
  Event.Arguments[4] = linux_model::SignalMaskSize;
  auto R = Kernel.poll(Milliseconds ? ServiceKind::Poll : ServiceKind::PPoll,
                       Event, Threads ? Threads->kernel() : nullptr, true);
  if (!R)
    return R.takeError();
  return kernelResult(*R);
}

} // namespace neverd::emulation::android_model
