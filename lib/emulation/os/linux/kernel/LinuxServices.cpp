//===- LinuxServices.cpp - Shared Linux kernel service semantics --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxServices.h"

#include "LinuxKernelAvailability.h"
#include "LinuxResourceLimits.h"
#include "LinuxTime.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/FormatVariadic.h"

#include <cassert>
namespace neverd::emulation::linux_model {
namespace {
std::optional<ServiceKind> serviceKind(GuestArchitecture ISA, uint64_t Number) {
  struct Binding {
    uint64_t Number;
    ServiceKind Kind;
  };
  static constexpr Binding X64[] = {
#define NEVERD_LINUX_SERVICE(Name, X64Number, ARMNumber, Count)                \
  {X64Number, ServiceKind::Name},
#define NEVERD_LINUX_X64_SERVICE(Name, Code, Count) {Code, ServiceKind::Name},
#include "../LinuxValues.def"
#undef NEVERD_LINUX_X64_SERVICE
#undef NEVERD_LINUX_SERVICE
  };
  static constexpr Binding ARM[] = {
#define NEVERD_LINUX_SERVICE(Name, X64Number, ARMNumber, Count)                \
  {ARMNumber, ServiceKind::Name},
#include "../LinuxValues.def"
#undef NEVERD_LINUX_SERVICE
  };
  llvm::ArrayRef<Binding> Bindings = ISA == GuestArchitecture::X64
                                         ? llvm::ArrayRef<Binding>(X64)
                                         : llvm::ArrayRef<Binding>(ARM);
  for (const auto &Entry : Bindings)
    if (Entry.Number == Number)
      return Entry.Kind;
  return std::nullopt;
}
} // namespace

llvm::Expected<std::optional<uint64_t>>
LinuxServices::handle(const ProcessServiceEvent &Event, ThreadContext *Thread) {
  auto Kind = serviceKind(CPU.architecture(), Event.Number);
  if (!Kind) {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = llvm::formatv(Service, Event.Number).str();
    return std::optional<uint64_t>();
  }
  return handle(*Kind, Event, Thread);
}
llvm::Expected<std::optional<uint64_t>>
LinuxServices::handle(ServiceKind Kind, const ProcessServiceEvent &Event,
                      ThreadContext *Thread) {
  Files.setCurrentTask(Thread ? Thread->ID : ThreadID);
  if (auto E = synchronizeDevices())
    return std::move(E);
  if (unavailableKernelService(Kind, Options.LinuxKernel))
    return std::optional<uint64_t>(uint64_t(0) - ServiceNotImplemented);
  switch (Kind) {
  case ServiceKind::SetSocketOption:
  case ServiceKind::GetSocketOption:
  case ServiceKind::Socket:
  case ServiceKind::Connect:
  case ServiceKind::SendTo:
  case ServiceKind::ReceiveFrom:
    return Files.network(Kind, Event, Options.LinuxNetwork, Result, Thread);
  case ServiceKind::Rseq:
    // Reached only when rseq is not declared absent: registration and the
    // critical-section aborts of a real implementation are unmodeled.
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = llvm::formatv(Service, Event.Number).str();
    return std::optional<uint64_t>();
  case ServiceKind::SetTidAddress:
    return std::optional<uint64_t>(TaskState.setTidAddress(
        Thread ? Thread->ID : ThreadID, Event.Arguments[0]));
  case ServiceKind::SetRobustList:
    return std::optional<uint64_t>(
        TaskState.setRobustList(Thread ? Thread->ID : ThreadID,
                                Event.Arguments[0], Event.Arguments[1]));
  case ServiceKind::ResourceLimit:
    return resourceLimit(
        CPU, Layout, Options, Event,
        [&](int32_t ID) {
          if (!Tasks)
            return ID == int32_t(ThreadID);
          return llvm::any_of(
              Tasks(), [&](const ProcTask &T) { return int64_t(T.ID) == ID; });
        },
        Result);
  case ServiceKind::GetRandom:
    return Random.getRandom(CPU, Layout, Event, Result);
  case ServiceKind::Futex:
    return futex(Event, Result);
  case ServiceKind::Uname:
    return uname(Event, Result);
  case ServiceKind::Ptrace:
    // ptrace_traceme: a task with no tracer gains its parent as one; a
    // traced task gets EPERM. Other requests need a tracee or a tracer.
    if (int64_t(Event.Arguments[0]) != PtraceTraceMe) {
      Result.Stop = ProcessStopReason::UnsupportedService;
      Result.Diagnostic =
          llvm::formatv(PtraceRequest, int64_t(Event.Arguments[0])).str();
      return std::optional<uint64_t>();
    }
    return std::optional<uint64_t>(Signals.trace(Thread ? Thread->ID : ThreadID)
                                       ? 0
                                       : uint64_t(0) - PermissionDenied);
  case ServiceKind::PidFDOpen:
    if (Options.LinuxKernel && Options.LinuxKernel->GKI) {
      return Files.openProcessDescriptor(Event.Arguments[0], Event.Arguments[1],
                                         *Options.LinuxKernel, Result,
                                         Thread != nullptr);
    }
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = llvm::formatv(Service, Event.Number).str();
    return std::optional<uint64_t>();
  case ServiceKind::SignalAction:
    return Signals.handle(CPU, Layout, Event, Result);
  case ServiceKind::SignalMask:
  case ServiceKind::SignalPending:
    return Signals.maskService(CPU, Layout, Kind, Event,
                               Thread ? Thread->ID : ThreadID, Result);
  case ServiceKind::SignalReturn: {
    auto Restored =
        Signals.restore(CPU, Layout, Thread ? Thread->ID : ThreadID, Result);
    if (!Restored)
      return Restored.takeError();
    if (!*Restored)
      return std::optional<uint64_t>();
    SignalRestored = true;
    return std::optional<uint64_t>(0);
  }
  case ServiceKind::Kill:
    return Signals.send(int32_t(uint32_t(Event.Arguments[0])),
                        int32_t(uint32_t(Event.Arguments[1])),
                        Thread ? Thread->ID : ThreadID, Result);
  case ServiceKind::GetXAttr:
  case ServiceKind::LGetXAttr:
  case ServiceKind::FGetXAttr:
    return Files.extendedAttribute(Kind, Event, Options.LinuxKernel, Result);
  case ServiceKind::PPoll:
  case ServiceKind::Poll:
    return Files.poll(Kind, Event, Result, Thread);
  case ServiceKind::EpollCreate:
  case ServiceKind::EpollCreate1:
  case ServiceKind::EpollCtl:
  case ServiceKind::EpollWait:
  case ServiceKind::EpollPwait:
    return Files.epoll(Kind, Event, Result, Thread);
  case ServiceKind::PSelect:
    return Files.select(Event, Result, Thread);
  case ServiceKind::Getdents64:
  case ServiceKind::Getcwd:
  case ServiceKind::Open:
  case ServiceKind::OpenAt:
  case ServiceKind::Unlink:
  case ServiceKind::UnlinkAt:
  case ServiceKind::Rename:
  case ServiceKind::RenameAt:
  case ServiceKind::Access:
  case ServiceKind::FaccessAt:
  case ServiceKind::Mkdir:
  case ServiceKind::MkdirAt:
  case ServiceKind::Read:
  case ServiceKind::PRead:
  case ServiceKind::Readlink:
  case ServiceKind::ReadlinkAt:
  case ServiceKind::Close:
  case ServiceKind::Dup:
  case ServiceKind::Dup2:
  case ServiceKind::Dup3:
  case ServiceKind::Ioctl:
  case ServiceKind::Lseek:
  case ServiceKind::Fstat:
  case ServiceKind::FstatAt:
  case ServiceKind::StatFS:
  case ServiceKind::FstatFS:
    return Files.handle(Kind, Event, Result, Thread);
  case ServiceKind::Time:
  case ServiceKind::GetTimeOfDay:
  case ServiceKind::ClockGetTime:
    return timeService(CPU, Kind, Event, Layout, Options, Clock, Result,
                       Thread ? Thread->ID : ThreadID);
  case ServiceKind::Nanosleep:
    return sleepService(CPU, Event, Layout, Clock, Thread, Result);
  case ServiceKind::ClockNanosleep:
    return clockSleepService(CPU, Event, Layout, Clock, Thread, Result);
  case ServiceKind::Alarm:
  case ServiceKind::GetIntervalTimer:
  case ServiceKind::SetIntervalTimer:
    return intervalTimerService(CPU, Kind, Event, Layout, Clock, Result);
  case ServiceKind::Exit:
    if (Thread) {
      auto Released = TaskState.exit(CPU, Layout, Thread->ID, Result);
      if (!Released)
        return Released.takeError();
      if (*Released)
        Thread->Exit = Event.Arguments[0] & ExitMask;
      return std::optional<uint64_t>();
    }
    [[fallthrough]];
  case ServiceKind::ExitGroup:
    Result.Stop = ProcessStopReason::Exited;
    Result.ExitStatus = Event.Arguments[0] & ExitMask;
    return std::optional<uint64_t>();
  case ServiceKind::GetPriority:
  case ServiceKind::SetPriority:
    return Priority.handle(Kind, Event, Thread ? Thread->ID : ThreadID, Result);
  case ServiceKind::GetPID:
    return std::optional<uint64_t>(ProcessID);
  case ServiceKind::GetTID:
    return std::optional<uint64_t>(Thread ? Thread->ID : ThreadID);
  case ServiceKind::GetUID:
  case ServiceKind::GetEUID:
    return std::optional<uint64_t>(UserID);
  case ServiceKind::GetGID:
  case ServiceKind::GetEGID:
    return std::optional<uint64_t>(GroupID);
  case ServiceKind::Mmap:
    if (Event.Arguments[3] == MapShared ||
        (!(Event.Arguments[3] & MapAnonymous) &&
         Files.isDevice(uint32_t(Event.Arguments[4])))) {
      auto Device = Files.mappingDevice(uint32_t(Event.Arguments[4]));
      if (const auto *Error = std::get_if<uint64_t>(&Device))
        return std::optional<uint64_t>(*Error);
      auto Owner = std::get<std::shared_ptr<LinuxDeviceState>>(Device);
      return Memory.mapDevice(Event, Owner ? Owner->Options : nullptr, Result,
                              Owner);
    }
    if (!(Event.Arguments[3] & MapAnonymous)) {
      // The architecture's mmap entry refuses an unaligned offset before
      // looking up the descriptor.
      if (Event.Arguments[5] % Layout.PageSize)
        return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
      auto File = Files.mappingFile(uint32_t(Event.Arguments[4]), Result);
      if (std::holds_alternative<std::monostate>(File))
        return std::optional<uint64_t>();
      if (const auto *Error = std::get_if<uint64_t>(&File))
        return std::optional<uint64_t>(*Error);
      const auto &Mapped = std::get<LinuxFiles::MappedFile>(File);
      return Memory.mapFile(Event, Mapped.Bytes, Mapped.SizeLimit,
                            Mapped.AccessError, Result);
    }
    return Memory.handle(Kind, Event, Result);
  case ServiceKind::Mprotect:
  case ServiceKind::Munmap:
  case ServiceKind::Madvise:
  case ServiceKind::Mincore:
  case ServiceKind::Brk:
  case ServiceKind::Prctl:
    return Memory.handle(Kind, Event, Result);
  case ServiceKind::ArchPrctl:
    return archPrctl(CPU, Event, Layout, Result);
  case ServiceKind::Write:
  case ServiceKind::WriteV:
    return write(Kind, Event);
  }
  llvm_unreachable("unhandled Linux service kind");
}

llvm::Expected<std::optional<uint64_t>>
LinuxServices::write(ServiceKind Kind, const ProcessServiceEvent &Event,
                     std::optional<llvm::ArrayRef<llvm::StringRef>> Buffers) {
  const uint32_t FD = Event.Arguments[0];
  if (Files.isDevice(FD) || Files.isRegularFile(FD) || Files.isSocket(FD))
    return Files.writeDescriptor(Kind, Event, Options.LinuxKernel, Result,
                                 Buffers);
  uint32_t Target = FD;
  if (Options.LinuxFiles) {
    if (auto E = Files.outputError(FD)) {
      if (!Buffers && *E == uint64_t(0) - InvalidArgument)
        return writeOutput(CPU, Kind, Event, Layout, Options, Result, E);
      return E;
    }
    Target = Files.outputTarget(FD);
  }
  if (Buffers)
    return writeOutputBuffers(CPU, Target, *Buffers, Layout, Options, Result);
  auto Adapted = Event;
  Adapted.Arguments[0] = Target;
  return writeOutput(CPU, Kind, Adapted, Layout, Options, Result);
}

llvm::Expected<std::optional<uint64_t>>
LinuxServices::writeBuffers(uint32_t FD,
                            llvm::ArrayRef<llvm::StringRef> Buffers,
                            ThreadContext *Thread) {
  Files.setCurrentTask(Thread ? Thread->ID : ThreadID);
  if (auto E = synchronizeDevices())
    return std::move(E);
  return write(ServiceKind::WriteV, {0, 0, {FD, 0, Buffers.size()}, {}},
               Buffers);
}
} // namespace neverd::emulation::linux_model
