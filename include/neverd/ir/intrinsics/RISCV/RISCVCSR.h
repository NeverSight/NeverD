//===- RISCVCSR.h - Machine information CSR reads ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H
#define NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H

#include "neverd/Common.h"

namespace neverd::riscv {
struct MachineID {
  const char *Name;
  bool IsWord;
};

inline const MachineID *machineID(uint64_t CSR, Arch A) {
  if (!isRISCV(A))
    return nullptr;
  switch (CSR) {
#define NEVERD_RISCV_MACHINE_CSR(Value, Name, IsWord)                          \
  case Value: {                                                                \
    static constexpr MachineID ID{#Name, IsWord};                              \
    return &ID;                                                                \
  }
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
  default:
    return nullptr;
  }
}
} // namespace neverd::riscv

#endif // NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H
