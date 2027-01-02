//===- LinuxServices.h - Per-workload Linux service state -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_LINUXSERVICES_H
#define NEVERD_EMULATION_OS_LINUX_LINUXSERVICES_H

#include "LinuxFiles.h"
#include "LinuxMemory.h"
#include "LinuxPriority.h"
#include "LinuxRandom.h"
#include "LinuxSignals.h"
#include "LinuxTaskState.h"
#include "LinuxTime.h"

namespace neverd::emulation::linux_model {

struct FutexWaiter;

/// One workload's kernel state, shared by raw traps and libc wrappers.
/// Thread identity is supplied separately at each service boundary.
class LinuxServices {
public:
  /// RandomSeed is the model entropy for getrandom; without one getrandom
  /// stops as unsupported.
  LinuxServices(ExecutionBackend &CPU, const MemoryLayout &Layout,
                uint64_t InitialBreak, const ProcessOptions &Options,
                ProcessResult &Result,
                std::optional<LinuxRandom::Seed> RandomSeed = std::nullopt)
      : CPU(CPU), Layout(Layout), Options(Options), Result(Result),
        Memory(*CPU.addressSpace(), Layout, InitialBreak, Options),
        Clock(Options.LinuxTime), Signals(Options.LinuxSignals),
        Files(CPU, Layout, Options.LinuxFiles, TaskState, &Memory, &Clock,
              &Signals),
        Priority(Options.LinuxPriority), Random(RandomSeed) {
    Result.IoctlTraceEnabled =
        Options.LinuxFiles && Options.LinuxFiles->IoctlTrace;
  }

  llvm::Expected<std::optional<uint64_t>>
  handle(const ProcessServiceEvent &Event, ThreadContext *Thread = nullptr);
  llvm::Expected<std::optional<uint64_t>>
  handle(ServiceKind Kind, const ProcessServiceEvent &Event,
         ThreadContext *Thread = nullptr);
  /// A libc model has already constructed these writev buffers. Descriptor
  /// identity, captured output, errno and unsupported providers stay shared.
  llvm::Expected<std::optional<uint64_t>>
  writeBuffers(uint32_t FD, llvm::ArrayRef<llvm::StringRef> Buffers,
               ThreadContext *Thread = nullptr);
  llvm::Error initializeProc() { return Memory.initializeProc(); }
  void setTaskProvider(std::function<std::vector<ProcTask>()> Provider,
                       LocalTaskLookup Lookup = {}) {
    Tasks = Provider;
    Signals.setTaskProvider(Provider);
    Files.setTaskProvider(std::move(Provider), std::move(Lookup));
  }
  void inheritTaskState(uint64_t Parent, uint64_t Child) {
    TaskState.inherit(Parent, Child);
  }
  void reapTask(uint64_t Task) { TaskState.reap(Task); }
  std::optional<uint32_t> currentCPU(uint64_t Task) const;
  LinuxSignals &signals() { return Signals; }
  llvm::Expected<bool> deliverSignals(uint64_t TID = ThreadID) {
    if (Options.LinuxKernel && Options.LinuxKernel->Rseq) {
      auto Ready = TaskState.resumeRseq(CPU, Layout, TID, *Options.LinuxKernel,
                                        Signals.ready(TID), Result);
      if (!Ready || !*Ready)
        return Ready;
    }
    return Signals.deliver(CPU, Layout, Memory, TID, Result);
  }
  /// rt_sigreturn restores a continuation; it has no ordinary call result.
  bool takeSignalRestore() { return std::exchange(SignalRestored, false); }
  std::optional<uint64_t> chmodProcLink(uint32_t FD, uint32_t Mode) {
    return Files.chmodDescriptor(FD, Mode, Result,
                                 LinuxFiles::ChmodTarget::ProcLink);
  }
  auto descriptorStatus(uint32_t FD) const {
    return Files.descriptorStatus(FD, Result);
  }
  auto binderConnection(uint32_t FD) const {
    return Files.binderConnection(FD, Result);
  }
  auto binderBuffer(const LinuxDeviceState &Device, uint64_t Address,
                    uint64_t Size) const {
    return Files.binderBuffer(Device, Address, Size);
  }
  LinuxClock &clock() { return Clock; }
  /// Libc's ppoll copies the timespec; the raw syscall updates guest memory.
  llvm::Expected<std::optional<uint64_t>> poll(ServiceKind Kind,
                                               const ProcessServiceEvent &Event,
                                               ThreadContext *Thread,
                                               bool PreserveTimeout) {
    Files.setCurrentTask(Thread ? Thread->ID : ThreadID);
    if (auto E = synchronizeDevices())
      return std::move(E);
    return Files.poll(Kind, Event, Result, Thread, PreserveTimeout);
  }
  LinuxPriority &priority() { return Priority; }
  /// Run while the physical owner is stopped, after idle scheduling and before
  /// guest execution or another service observes device memory.
  llvm::Error synchronizeDevices() {
    return Memory.synchronizeDevices(Clock.elapsed(), Options.LinuxFiles);
  }

  std::optional<SignalActionResult>
  signalAction(int32_t Signal, const LinuxSignalAction *NewAction,
               bool ReadOld) {
    return Signals.action(Signal, NewAction, ReadOld, Result);
  }

private:
  llvm::Expected<std::optional<uint64_t>>
  futex(ServiceKind Kind, const ProcessServiceEvent &Event,
        ThreadContext *Thread, ProcessResult &Result);
  /// newuname with the declared identity.
  llvm::Expected<std::optional<uint64_t>>
  uname(const ProcessServiceEvent &Event, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  systemQuery(ServiceKind Kind, const ProcessServiceEvent &Event,
              ThreadContext *Thread);
  llvm::Expected<std::optional<uint64_t>>
  affinity(ServiceKind Kind, const ProcessServiceEvent &Event,
           uint32_t Current);
  llvm::Expected<std::optional<uint64_t>>
  write(ServiceKind Kind, const ProcessServiceEvent &Event,
        ThreadContext *Thread,
        std::optional<llvm::ArrayRef<llvm::StringRef>> Buffers = std::nullopt);
  ExecutionBackend &CPU;
  const MemoryLayout &Layout;
  const ProcessOptions &Options;
  ProcessResult &Result;
  LinuxMemory Memory;
  LinuxClock Clock;
  LinuxSignals Signals;
  LinuxTaskState TaskState;
  LinuxFiles Files;
  LinuxPriority Priority;
  LinuxRandom Random;
  /// A suspended thread owns its place. Dropping its wait cancels the key.
  std::vector<std::weak_ptr<FutexWaiter>> FutexQueue;
  // The workload's live tasks; without a provider, only the leader exists.
  std::function<std::vector<ProcTask>()> Tasks;
  bool SignalRestored = false;
};

} // namespace neverd::emulation::linux_model

#endif
