//===- BackendRegistry.h - Environment-owned supervisor state ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_RUNTIME_BACKENDREGISTRY_H
#define NEVERD_EMULATION_RUNTIME_BACKENDREGISTRY_H

#include "neverd/emulation/CPU.h"

namespace neverd::emulation {
/// A checked EL1 supervisor may publish its current task for SP_EL0 reads.
/// Its environment owns the value across context switches and CPU fallback.
llvm::Expected<BackendSelection>
createExecutionBackend(const ExecutionConfiguration &Configuration,
                       std::shared_ptr<AddressSpace> Space,
                       const std::shared_ptr<const uint64_t> &EL0StackPointer);
} // namespace neverd::emulation
#endif
