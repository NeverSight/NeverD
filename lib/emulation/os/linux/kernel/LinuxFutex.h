//===- LinuxFutex.h - Imported Linux futex operations ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXFUTEX_H
#define NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXFUTEX_H
#include "LinuxTime.h"

#include "llvm/ADT/SmallVector.h"

namespace neverd::emulation::linux_model {
/// Classic and futex2 calls share the same word keys and wait queues. All
/// guest metadata is copied before performing a comparison or a queue change.
struct FutexRequest {
  struct Word {
    uint64_t Address;
    uint32_t Value;
    bool Private;
  };
  llvm::SmallVector<Word, 2> Words;
  uint32_t Command = FutexWait;
  uint32_t Mask = FutexBitsetAny;
  int32_t WakeCount = 0, SecondCount = 0;
  uint32_t AtomicOp = 0;
  std::optional<LinuxTimespec> Timeout;
  std::optional<int32_t> AbsoluteClock;
  bool StrictWake = false;
  bool RestartTimedWait = false;
};

/// Zero admits the request. A positive errno or an unsupported observation
/// (empty result) stops import without publishing any waiting keys.
llvm::Expected<std::optional<uint64_t>>
importFutex(ExecutionBackend &CPU, const MemoryLayout &Layout,
            const std::optional<LinuxKernelOptions> &Kernel, ServiceKind Kind,
            const ProcessServiceEvent &Event, FutexRequest &Request,
            ProcessResult &Result);
} // namespace neverd::emulation::linux_model
#endif
