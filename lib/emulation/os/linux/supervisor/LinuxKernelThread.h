//===- LinuxKernelThread.h - Single guest worker -----------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELTHREAD_H
#define NEVERD_EMULATION_LINUXKERNELTHREAD_H

#include "LinuxKernelImports.h"

#include "neverd/emulation/CPU.h"

namespace neverd::emulation::linux_supervisor {

// Only the published gate entry can open a program. Its prologue and
// return sequence are separate so no instruction crosses the service
// boundary, and a pause cannot replay the guest memory operation.
struct KernelActiveGate {
  const KernelGate *Entry;
  uint64_t Start, End;
  bool Serviced = false;
  uint64_t boundary() const { return Start + Entry->Code.ServiceOffset; }
  bool admits(uint64_t Address, uint32_t Size) const {
    const uint64_t Begin = Serviced ? boundary() : Start;
    const uint64_t Limit = Serviced ? End : boundary();
    return Address >= Begin && Address < Limit && Size <= Limit - Address;
  }
};

/// One cooperative worker in the same execution session as its caller.
/// Every switch suspends a serviced gate. Its return instruction remains
/// chargeable on the next slice. Only registers and task identity switch.
class KernelThread {
public:
  static constexpr uint64_t Stack = 0x74000000;
  static constexpr uint64_t Shadow = Stack + StackBytes + PageSize;
  static constexpr uint64_t Handle = Shadow + 2 * PageSize;
  static constexpr uint64_t Return = ReturnPC + 64;
  static llvm::Expected<KernelThread>
  decode(const llvm::json::Value &, const KernelImports &, GuestArchitecture,
         uint64_t PerCPUBase, uint64_t ParentTaskBytes);
  llvm::Error bind(const modules::ModuleImage &, const KernelLayout &);
  llvm::ArrayRef<uint8_t> task() const { return Task; }
  uint64_t reserved(bool SCS) const {
    return Error ? 0 : StackBytes + Task.size() + (SCS ? PageSize : 0);
  }
  bool active() const { return Status == Running || Status == Stopping; }
  bool needsWakeQueue() const { return !WakeSymbol.empty(); }
  bool waitingForWake() const { return Status == Ready; }
  static bool handles(llvm::StringRef Name);
  enum Action { Continue, Start, Switch, Complete };
  llvm::Expected<Action> enter(ExecutionBackend &, const IntegerABI &,
                               KernelServices &, llvm::StringRef Name);
  bool wake(uint64_t Queue);
  llvm::Error dispatch(ExecutionBackend &, const IntegerABI &, KernelServices &,
                       Action, uint64_t &PC,
                       std::optional<KernelActiveGate> &Gate, uint64_t *EL0,
                       bool SCS);
  llvm::json::Object report() const;

private:
  enum Phase {
    Configured,
    Failed,
    Created,
    Ready,
    Running,
    Paused,
    Stopping,
    Exited,
    Stopped
  };
  Phase Status = Configured;
  std::string Function, Name, DataSymbol, WakeSymbol;
  uint64_t Entry = 0, Data = 0, QueueAddress = 0;
  uint64_t StopCheck = 0, Checks = 0, Wakes = 0;
  int32_t Node = -1;
  unsigned Error = 0;
  std::optional<int32_t> Result;

  std::vector<uint8_t> Task;
  uint64_t CurrentSlot = 0, ParentTask = 0;
  uint64_t ReturnSP = 0;
  std::unique_ptr<BackendContext> Saved;
  std::optional<KernelActiveGate> Suspended;
  std::string NameFormat;
  bool BindCPU0 = false, Bound = false, SetNice = false;
  std::optional<int32_t> Nice;
  llvm::Error switchTask(ExecutionBackend &, KernelServices &, uint64_t *EL0,
                         bool ToWorker, bool First);
};
} // namespace neverd::emulation::linux_supervisor

#endif
