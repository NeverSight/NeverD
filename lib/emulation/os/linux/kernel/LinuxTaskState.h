//===- LinuxTaskState.h - Per-thread Linux task state ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Task names and placement are inherited by new threads. The clear_child_tid
/// word and robust futex list are registered separately by each task.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXTASKSTATE_H
#define NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXTASKSTATE_H

#include "LinuxKernel.h"

#include <array>
#include <map>
#include <vector>

namespace neverd::emulation::linux_model {
class LinuxTaskState {
public:
  /// set_tid_address records the word without validating it and returns the
  /// caller's TID.
  uint64_t setTidAddress(uint64_t Task, uint64_t Address);
  /// set_robust_list records a head of the exact ABI size; any other size is
  /// EINVAL.
  uint64_t setRobustList(uint64_t Task, uint64_t Head, uint64_t Size);
  uint64_t robustHead(uint64_t Task) const;
  /// Task names are copied on creation. An explicit empty name is distinct
  /// from a task for which no initial or observed name is available.
  std::optional<llvm::StringRef>
  name(uint64_t Task, const std::optional<LinuxFileOptions> &Files) const;
  llvm::Expected<std::optional<uint64_t>> setName(ExecutionBackend &CPU,
                                                  const MemoryLayout &Layout,
                                                  uint64_t Task,
                                                  uint64_t Address);
  struct Placement {
    uint32_t Current, Node;
    std::vector<uint8_t> Mask;
  };
  /// A null override uses the workload's initial observation.
  const Placement *placement(uint64_t Task) const;
  std::array<uint32_t, 2> cpuAndNode(uint64_t Task,
                                     const LinuxCPUObservation &Initial) const;
  /// Registration belongs to a single thread. Publish guest IDs on
  /// registration and before resuming a scheduled or migrated task.
  llvm::Expected<std::optional<uint64_t>>
  rseq(ExecutionBackend &CPU, const MemoryLayout &Layout, uint64_t Task,
       const ProcessServiceEvent &Event, const LinuxKernelOptions &Kernel,
       ProcessResult &Result);
  llvm::Expected<bool> resumeRseq(ExecutionBackend &CPU,
                                  const MemoryLayout &Layout, uint64_t Task,
                                  const LinuxKernelOptions &Kernel, bool Signal,
                                  ProcessResult &Result);
  uint64_t setAffinity(uint64_t Task, const LinuxCPUObservation &Initial,
                       llvm::ArrayRef<uint8_t> Requested);
  void inherit(uint64_t Parent, uint64_t Child);
  void reap(uint64_t Task);
  /// The effects of one task exiting while others share its memory: zero its
  /// clear_child_tid word, ignoring a fault as Linux does. A nonempty robust
  /// list stops the workload; the owner-died walk is unmodeled. Returns false
  /// after setting Result for a stop.
  llvm::Expected<bool> exit(ExecutionBackend &CPU, const MemoryLayout &Layout,
                            uint64_t Task, ProcessResult &Result);

private:
  std::map<uint64_t, uint64_t> ClearChildTid, RobustList;
  std::map<uint64_t, std::string> Names;
  std::map<uint64_t, Placement> Placements;
  struct RseqArea {
    uint64_t Address;
    uint32_t Length, Signature, CPU;
  };
  std::map<uint64_t, RseqArea> RseqAreas;
  uint64_t PreviousTask = ThreadID;
};
} // namespace neverd::emulation::linux_model

#endif // NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXTASKSTATE_H
