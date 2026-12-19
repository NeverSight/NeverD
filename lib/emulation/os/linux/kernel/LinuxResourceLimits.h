//===- LinuxResourceLimits.h - prlimit64 queries ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resource limits the process model defines: the fixed stack mapping and the
/// declared descriptor ceiling. Other limits are unknown, and setting any
/// limit is unmodeled.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXRESOURCELIMITS_H
#define NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXRESOURCELIMITS_H

#include "LinuxKernel.h"

#include <functional>

namespace neverd::emulation::linux_model {
/// prlimit64 for a task of this workload; TaskExists answers find_task_by_vpid.
llvm::Expected<std::optional<uint64_t>>
resourceLimit(ExecutionBackend &CPU, const MemoryLayout &Layout,
              const ProcessOptions &Options, const ProcessServiceEvent &Event,
              const std::function<bool(int32_t)> &TaskExists,
              ProcessResult &Result);
} // namespace neverd::emulation::linux_model

#endif // NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXRESOURCELIMITS_H
