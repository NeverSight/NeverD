//===- LinuxTaskState.h - Addresses a task registers for exit ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The clear_child_tid word and robust futex list each task registers with
/// set_tid_address and set_robust_list, and their effects when it exits.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXTASKSTATE_H
#define NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXTASKSTATE_H

#include "LinuxKernel.h"

#include <map>

namespace neverd::emulation::linux_model {
class LinuxTaskState {
public:
  /// set_tid_address records the word without validating it and returns the
  /// caller's TID.
  uint64_t setTidAddress(uint64_t Task, uint64_t Address);
  /// set_robust_list records a head of the exact ABI size; any other size is
  /// EINVAL.
  uint64_t setRobustList(uint64_t Task, uint64_t Head, uint64_t Size);
  /// The effects of one task exiting while others share its memory: zero its
  /// clear_child_tid word, ignoring a fault as Linux does. A nonempty robust
  /// list stops the workload; the owner-died walk is unmodeled. Returns false
  /// after setting Result for a stop.
  llvm::Expected<bool> exit(ExecutionBackend &CPU, const MemoryLayout &Layout,
                            uint64_t Task, ProcessResult &Result);

private:
  std::map<uint64_t, uint64_t> ClearChildTid, RobustList;
};
} // namespace neverd::emulation::linux_model

#endif // NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXTASKSTATE_H
