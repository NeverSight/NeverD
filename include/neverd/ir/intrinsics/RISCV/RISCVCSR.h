//===- RISCVCSR.h - Machine CSR access --------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H
#define NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H

#include "neverd/Common.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

namespace neverd::riscv {
#define NEVERD_RISCV_MISA_REGISTER(Value, Name)                                \
  inline constexpr unsigned MISARegister = Value;                              \
  inline constexpr char MISAName[] = #Name;
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"

/// A legal hart configuration. IALIGN may depend on extensions outside misa.
struct MISAValue {
  uint64_t Bits;
  bool RequiresWordAlignment;
};

constexpr bool isMISAUpdate(Intrinsic Id) {
  switch (Id) {
#define NEVERD_RISCV_MISA_UPDATE(Name, ...) case Intrinsic::Name:
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
    return true;
  default:
    return false;
  }
}

// CSR instructions are four bytes, so the following PC has the same offset.
constexpr bool validMISAOffset(uint64_t Offset) {
  return Offset == 0 || Offset == sizeof(uint16_t);
}

struct MachineID {
  const char *Name;
  bool IsWord;
};

struct MachineCSRRead : MachineID {
  Intrinsic Read;
};

constexpr bool isMachineCSRRead(Intrinsic Id) {
  switch (Id) {
#define NEVERD_RISCV_MACHINE_READ(Name, Value, Text) case Intrinsic::Name:
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
    return true;
  default:
    return false;
  }
}

template <Intrinsic Expected = Intrinsic::None>
inline const MachineCSRRead *machineCSR(uint64_t CSR, Arch A) {
  if (!isRISCV(A))
    return nullptr;
  enum class Width { XLen, Word, RV32Only };
  switch (CSR) {
#define NEVERD_RISCV_MACHINE_CSR(Value, Name, Size, Read)                      \
  case Value: {                                                                \
    if constexpr (Expected != Intrinsic::None && Expected != Intrinsic::Read)  \
      return nullptr;                                                          \
    if (Width::Size == Width::RV32Only && !isRISCV32(A))                       \
      return nullptr;                                                          \
    static constexpr MachineCSRRead ID{{#Name, Width::Size != Width::XLen},    \
                                       Intrinsic::Read};                       \
    return &ID;                                                                \
  }
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
  default:
    return nullptr;
  }
}

inline const MachineCSRRead *machineCSR(uint64_t CSR, Arch A, Intrinsic Read) {
  const auto *Info = machineCSR(CSR, A);
  return Info && Info->Read == Read ? Info : nullptr;
}

inline const MachineID *machineID(uint64_t CSR, Arch A) {
  return machineCSR<Intrinsic::RISCVMachineIDRead>(CSR, A);
}
} // namespace neverd::riscv

#endif // NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H
