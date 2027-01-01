//===- LinuxCPUClock.cpp - Explicit process and thread CPU clocks ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxTime.h"

#include <cassert>

namespace neverd::emulation::linux_model {
namespace {
bool hasCPUClockContract(const ProcessOptions &Options) {
  return Options.LinuxKernel &&
         (Options.LinuxKernel->GKI || Options.LinuxKernel->Tasks);
}
} // namespace

std::optional<CPUClock> cpuClock(int32_t ID) {
  const uint32_t Bits = static_cast<uint32_t>(ID);
  if (ID >= 0 || (Bits & CPUClockKindMask) > CPUClockScheduled)
    return std::nullopt;
  return CPUClock{~Bits >> CPUClockShift, uint32_t(Bits & CPUClockKindMask),
                  bool(Bits & CPUClockThread)};
}

int32_t cpuClockID(uint32_t PID, uint32_t Kind, bool PerThread) {
  const uint32_t Flags = PerThread ? CPUClockThread : 0;
  return static_cast<int32_t>((~PID << CPUClockShift) | Flags | Kind);
}

int32_t canonicalClockID(int32_t ID) {
  auto CPU = cpuClock(ID);
  if (!CPU)
    return ID;
  const uint32_t Initial = CPU->PerThread ? ThreadID : ProcessID;
  const uint32_t PID = CPU->PID ? CPU->PID : Initial;
  if (PID == Initial && CPU->Kind == CPUClockScheduled)
    return CPU->PerThread ? ClockThreadCPU : ClockProcessCPU;
  return cpuClockID(PID, CPU->Kind, CPU->PerThread);
}

llvm::Error validateCPUClockInputs(const ProcessOptions &Options) {
  if (!Options.LinuxTime)
    return llvm::Error::success();
  for (const auto &[ID, Value] : Options.LinuxTime->Clocks) {
    const auto CPU = cpuClock(ID);
    if (!CPU)
      continue;
    if (!hasCPUClockContract(Options))
      return failure(TimeCPUObservation);
    if (CPU->PerThread) {
      // The scheduler allocates consecutive TIDs and never reuses a slot.
      // Existence is checked separately at the instant of the guest query.
      const auto Limit = Options.Android ? Options.Android->ThreadLimit : 1;
      if (CPU->PID && (CPU->PID < ThreadID || CPU->PID - ThreadID >= Limit))
        return failure(TimeCPUObservation);
      continue;
    }
    if (!CPU->PID || CPU->PID == ProcessID)
      continue;
    if (!Options.LinuxKernel->Tasks)
      return failure(TimeCPUObservation);
    const auto Task = Options.LinuxKernel->Tasks->find(CPU->PID);
    if (Task == Options.LinuxKernel->Tasks->end() || !Task->second.GroupLeader)
      return failure(TimeCPUObservation);
  }
  return llvm::Error::success();
}

std::optional<uint64_t> selectCPUClock(int32_t &ID, uint32_t CurrentTask,
                                       TaskStateReader LocalTask, bool GetTime,
                                       const ProcessOptions &Options,
                                       ProcessResult &Result) {
  auto Unsupported = [&](const char *Reason) -> std::optional<uint64_t> {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = Reason;
    return std::nullopt;
  };
  if (ID == ClockThreadCPU) {
    ID = canonicalClockID(cpuClockID(CurrentTask, CPUClockScheduled, true));
    return 0;
  }
  if (!hasCPUClockContract(Options))
    return Unsupported(TimeDynamicClock);
  const uint32_t Bits = static_cast<uint32_t>(ID);
  if ((Bits & CPUClockFDMask) == CPUClockFD)
    return Unsupported(TimeDynamicClock);
  if ((Bits & CPUClockKindMask) > CPUClockScheduled)
    return uint64_t(0) - InvalidArgument;
  const auto CPU = cpuClock(ID);
  assert(CPU);
  if (CPU->PerThread) {
    const auto TID = CPU->PID ? CPU->PID : CurrentTask;
    const auto State = LocalTask(TID);
    if (State != LocalTaskState::Live && State != LocalTaskState::ExitedLeader)
      return uint64_t(0) - InvalidArgument;
    ID = canonicalClockID(cpuClockID(TID, CPU->Kind, true));
    return 0;
  }
  // clock_gettime permits the current task's PID to identify its group even
  // when the current task is not the group leader. Other tasks require TGID.
  if (!CPU->PID || (GetTime && CPU->PID == CurrentTask) ||
      CPU->PID == ProcessID) {
    ID = canonicalClockID(cpuClockID(ProcessID, CPU->Kind, false));
    return 0;
  }
  if (LocalTask(CPU->PID) != LocalTaskState::Unknown)
    return uint64_t(0) - InvalidArgument;
  if (!Options.LinuxKernel->Tasks)
    return Unsupported(TimeCPUTargetMissing);
  const auto Task = Options.LinuxKernel->Tasks->find(CPU->PID);
  if (Task == Options.LinuxKernel->Tasks->end() || !Task->second.GroupLeader)
    return uint64_t(0) - InvalidArgument;
  return 0;
}
} // namespace neverd::emulation::linux_model
