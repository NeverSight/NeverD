//===- AArch64Atomic.h - Architectural LSE atomic instructions ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_AARCH64_ATOMIC_H
#define NEVERD_EMULATION_AARCH64_ATOMIC_H
#include "AArch64AtomicMemory.h"

#include "neverd/decode/AArch64/AArch64AtomicEncoding.h"

#include <capstone/capstone.h>

namespace neverd::emulation {
struct AArch64AtomicInstruction {
  using Operation = a64atomic::Operation;
  Operation Kind;
  unsigned Width, Count, Source, Target;
  uint64_t Address;
  unsigned size() const { return Width * Count; }
  bool compare() const {
    return Kind == Operation::Compare || Kind == Operation::ComparePair;
  }
};
/// Reject undefined pair encodings before callbacks, RAM or CPU mutation.
llvm::Expected<std::optional<AArch64AtomicInstruction>>
decodeAArch64Atomic(const cs_insn &, const AArch64MachineState &);
llvm::Expected<std::optional<AArch64AtomicInstruction>>
decodeAArch64Atomic(uint32_t Word, const AArch64MachineState &);
bool isAArch64Atomic(uint32_t Word);
/// The caller holds the shared physical execution lease. Acquire/release
/// ordering is provided by that lease in this cooperative execution profile.
llvm::Error executeAArch64Atomic(const AArch64AtomicInstruction &,
                                 AArch64MachineState &, MemoryProjection &,
                                 const AArch64AtomicAccess &);
} // namespace neverd::emulation
#endif
