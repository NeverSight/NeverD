//===- LinuxPIDFD.cpp - Workload-owned process descriptors ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxKernelAvailability.h"
#include "LinuxSignals.h"

#include <cassert>

namespace neverd::emulation::linux_model {
LocalTaskState LinuxFiles::localTask(uint32_t PID) const {
  if (LookupTask)
    return LookupTask(PID);
  return PID == ProcessID ? LocalTaskState::Live : LocalTaskState::Unknown;
}

std::optional<uint64_t>
LinuxFiles::openProcessDescriptor(uint32_t PID, uint32_t Flags,
                                  const LinuxKernelOptions &Kernel,
                                  ProcessResult &Result) {
  assert(Kernel.GKI && "released kernel validated before execution");
  const auto *Rules = gkiRules(*Kernel.GKI);
  assert(Rules && "released kernel validated before execution");
  // Kernel int arguments consume their low 32 bits. Flags are checked before
  // PID lookup, descriptor reservation or any possible output.
  if ((Flags & ~Rules->PidFDFlags) || PID == 0 || PID > INT32_MAX)
    return uint64_t(0) - InvalidArgument;
  const auto Local = localTask(PID);
  if (Local == LocalTaskState::Reaped)
    return uint64_t(0) - NoSuchProcess;
  bool Leader = PID == ProcessID;
  if (Local == LocalTaskState::Unknown) {
    if (!Kernel.Tasks)
      return unsupported(Result, PidFDTargetMissing);
    const auto Task = Kernel.Tasks->find(PID);
    if (Task == Kernel.Tasks->end())
      return uint64_t(0) - NoSuchProcess;
    Leader = Task->second.GroupLeader;
  }
  if (!Leader && !(Flags & PidFDThread))
    return uint64_t(0) - Rules->PidFDNonLeaderError;
  if (!Options)
    return unsupported(Result, FileInputsMissing);
  const uint32_t FD = nextDescriptor();
  if (FD == Options->DescriptorLimit)
    return uint64_t(0) - TooManyFiles;
  Descriptors.emplace(FD, std::make_shared<Descriptor>(ProcessDescriptor{
                              PID, Flags | uint32_t(OpenCloseOnExec)}));
  opened(FD, OpenCloseOnExec);
  return FD;
}

std::optional<uint64_t> LinuxFiles::processDescriptorCall(
    ServiceKind Kind, const ProcessServiceEvent &Event,
    const LinuxKernelOptions &Kernel, ProcessResult &Result) {
  const auto &A = Event.Arguments;
  if (Kind == ServiceKind::PidFDOpen)
    return openProcessDescriptor(A[0], A[1], Kernel, Result);
  const bool Signal = Kind == ServiceKind::PidFDSendSignal;
  const auto SelfGroup = gkiRules(*Kernel.GKI)->PidFDSelfGroup;
  const uint32_t Flags = A[Signal ? 3 : 2];
  if (Flags &&
      (!Signal || !SelfGroup ||
       (Flags != PidFDSignalThread && Flags != PidFDSignalThreadGroup &&
        Flags != PidFDSignalProcessGroup)))
    return uint64_t(0) - InvalidArgument;

  // Only the signal syscall admits the pseudo descriptors and a proc
  // process directory. pidfd_getfd requires an actual pidfd.
  const int32_t FD = int32_t(uint32_t(A[0]));
  uint32_t PID = ProcessID;
  bool Thread = false;
  if (Signal && SelfGroup && FD == -10000) {
    PID = CurrentTask;
    Thread = true;
  } else if (!(Signal && SelfGroup && FD == SelfGroup)) {
    if (!Options)
      return unsupported(Result, FileInputsMissing);
    auto I = Descriptors.find(uint32_t(FD));
    if (I == Descriptors.end())
      return uint64_t(0) - BadDescriptor;
    if (const auto *D = std::get_if<ProcessDescriptor>(I->second.get())) {
      PID = D->PID;
      Thread = D->Flags & PidFDThread;
    } else {
      const auto *Dir = std::get_if<OpenDirectory>(I->second.get());
      if (!Signal || !Dir || !Options->DynamicProc ||
          procPath(Dir->Path) != procProcessPath())
        return uint64_t(0) - BadDescriptor;
    }
  }
  if (Signal && A[2])
    return unsupported(Result,
                       "pidfd_send_signal with guest siginfo is unmodeled");
  if (Flags == PidFDSignalProcessGroup)
    return unsupported(Result, "pidfd process-group signaling is unmodeled");
  const auto State = localTask(PID);
  if (State == LocalTaskState::Reaped)
    return uint64_t(0) - NoSuchProcess;
  if (State == LocalTaskState::Unknown)
    return unsupported(Result, "pidfd operation requires a local guest task");
  if (Flags)
    Thread = Flags == PidFDSignalThread;
  if (State == LocalTaskState::ExitedLeader && (!Signal || Thread))
    return unsupported(Result,
                       "pidfd operation on an exited leader is unmodeled");
  if (Signal) {
    if (!Signals)
      return unsupported(Result, SignalInputMissing);
    const int32_t Number = int32_t(uint32_t(A[1]));
    return Thread ? Signals->sendThread(Number, PID, Result)
                  : Signals->send(ProcessID, Number, CurrentTask, Result);
  }

  // Local threads share this descriptor table. As in receive_fd(), validate
  // the source before reserving a number and mark the new descriptor CLOEXEC.
  const uint32_t Old = A[1];
  if (!Descriptors.contains(Old))
    return uint64_t(0) - BadDescriptor;
  const uint32_t New = nextDescriptor();
  if (New == Options->DescriptorLimit)
    return uint64_t(0) - TooManyFiles;
  return duplicate(ServiceKind::Dup3, Old, New, OpenCloseOnExec, Result);
}
} // namespace neverd::emulation::linux_model
