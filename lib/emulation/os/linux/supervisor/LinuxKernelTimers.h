//===- LinuxKernelTimers.h - Guest module timers ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELTIMERS_H
#define NEVERD_EMULATION_LINUXKERNELTIMERS_H

#include "neverd/emulation/IntegerABI.h"

#include "llvm/Support/JSON.h"

#include <optional>
#include <string>
#include <vector>

namespace neverd::emulation::linux_supervisor {
struct KernelDriverModules;
struct KernelServices;

/// A frozen CPU 0 timer wheel. Nothing can fire or migrate during a call.
/// The guest sees real hlist pointers. They are checked against our bounded
/// object table and never followed as untrusted destinations.
class KernelTimers {
public:
  static llvm::Expected<KernelTimers> decode(const llvm::json::Value &Input,
                                             bool I386);
  bool empty() const { return Items.empty(); }
  uint64_t reservedBytes() const;
  static bool handles(llvm::StringRef Name);
  bool contains(uint64_t Address) const;
  llvm::Error bind(const KernelDriverModules &Modules, KernelServices &Services,
                   ExecutionBackend &CPU);
  void attachPerNet(uint64_t Net);
  llvm::Error detachPerNet(KernelServices &Services, ExecutionBackend &CPU);
  llvm::Expected<uint64_t> call(KernelServices &Services, ExecutionBackend &CPU,
                                llvm::StringRef Name, uint64_t Address,
                                uint64_t Arg, uint32_t Flags);
  /// A delayed work transition commits the work pending bit, target and
  /// timer links together. A zero delay queues work without arming a timer.
  struct WorkChange {
    uint64_t Timer, Work, Before, After;
    uint64_t Queue;
    uint32_t TargetCPU;
    std::optional<uint64_t> Delay;
  };
  llvm::Error changeWork(KernelServices &Services, ExecutionBackend &CPU,
                         const WorkChange &Change);
  llvm::json::Object report() const;

private:
  static constexpr uint64_t StaticEntry = 0x300;
  static constexpr uint32_t TimerIRQSafe = 0x00200000;
  static constexpr uint32_t TimerDeferrable = 0x00080000;
  struct Delayed {
    std::string Dependency;
    bool Deferrable = false;
    uint64_t Queue = 0;
    uint32_t TargetCPU = 0;
  };
  struct Node {
    uint64_t Next = 0, Prev = 0, Expires = 0, Function = 0;
    uint32_t Flags = 0;
    // Each new insertion goes at the head of its bucket. A change of
    // expiry within the same bucket preserves the previous order.
    uint64_t Sequence = 0;
    bool pending() const { return Sequence != 0; }
  };
  struct Timer {
    std::string Symbol, Function;
    std::optional<unsigned> NetOffset;
    std::optional<Delayed> Work;
    uint64_t Address = 0, Callback = 0;
    bool Static = false, Initialized = false, Shutdown = false;
    Node State;
    bool deferrable() const { return Work && Work->Deferrable; }
    uint32_t initialFlags() const {
      return Work ? TimerIRQSafe | (deferrable() ? TimerDeferrable : 0) : 0;
    }
  };
  llvm::Expected<uint64_t> inspect(KernelServices &Services,
                                   ExecutionBackend &CPU, const Timer &T) const;
  llvm::Error publish(KernelServices &Services, ExecutionBackend &CPU, Timer &T,
                      Node Updated, const WorkChange *Change = nullptr);
  std::vector<Timer> Items;
  uint64_t PoisonDelta = 0, Sequence = 0;
  unsigned Word = 0, Size = 0;
  bool HasDeferrable = false;
};
} // namespace neverd::emulation::linux_supervisor
#endif
