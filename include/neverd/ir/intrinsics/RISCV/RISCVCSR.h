//===- RISCVCSR.h - Machine CSR access --------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H
#define NEVERD_IR_INTRINSICS_RISCV_RISCVCSR_H

#include "neverd/Common.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.h"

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

/// A masked update of the hart's 64-bit counter. The provider performs the
/// update atomically with respect to other observations of the same counter.
struct MachineCounterWrite {
  Counter Kind;
  uint64_t Mask;
  uint64_t Bits;
  bool ReadOld;

  uint64_t apply(uint64_t Old) const { return (Old & ~Mask) | Bits; }
};

enum class CSRWidth { XLen, Word, RV32Only };

struct MachineCounter {
  Counter Kind;
  bool HighHalf;
  const char *Name;
};

inline const MachineCounter *machineCounter(uint64_t CSR, Arch A) {
  switch (CSR) {
#define NEVERD_RISCV_MACHINE_COUNTER(Value, Name, Size, Kind)                  \
  case Value: {                                                                \
    static constexpr MachineCounter C{                                         \
        Counter::Kind, CSRWidth::Size == CSRWidth::RV32Only, #Name};           \
    return isRISCV32(A) || (!C.HighHalf && isRISCV64(A)) ? &C : nullptr;       \
  }
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
  default:
    return nullptr;
  }
}

constexpr bool isMachineCounterUpdate(Intrinsic Id) {
  switch (Id) {
#define NEVERD_RISCV_COUNTER_UPDATE(Name, ...) case Intrinsic::Name:
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
    return true;
  default:
    return false;
  }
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
  switch (CSR) {
#define NEVERD_RISCV_MACHINE_CSR(Value, Name, Size, Read)                      \
  case Value: {                                                                \
    if constexpr (Expected != Intrinsic::None && Expected != Intrinsic::Read)  \
      return nullptr;                                                          \
    if (CSRWidth::Size == CSRWidth::RV32Only && !isRISCV32(A))                 \
      return nullptr;                                                          \
    static constexpr MachineCSRRead ID{                                        \
        {#Name, CSRWidth::Size != CSRWidth::XLen}, Intrinsic::Read};           \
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
