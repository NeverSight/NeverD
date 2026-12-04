//===- PowerPCVMX.h - VMX value types ---------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_POWERPC_POWERPCVMX_H
#define NEVERD_IR_INTRINSICS_POWERPC_POWERPCVMX_H

#include "neverd/ir/NdTypes.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.h"

#include <array>
#include <cstdint>
#include <optional>

namespace neverd::ppc {
enum class VMXOperation : uint8_t {
  Add,
  Sub,
  AddCarry,
  SubCarry,
  And,
  AndComplement,
  Or,
  Xor,
  Nor,
  UMin,
  UMax,
  SMin,
  SMax,
  UAvg,
  SAvg,
  UAddSat,
  USubSat
};

struct VMXBinaryForm {
  uint8_t LaneBytes;
  VMXOperation Operation;
};

inline std::optional<VMXBinaryForm> vmxBinaryForm(Intrinsic Id) {
  constexpr unsigned First = static_cast<unsigned>(Intrinsic::PPCVaddubm);
  constexpr unsigned Last = static_cast<unsigned>(Intrinsic::PPCVsubuws);
  static constexpr auto Forms = [] {
    std::array<VMXBinaryForm, Last - First + 1> Table{};
#define NEVERD_PPC_VMX(Name, Value, Word, Text, Bytes, Operation)              \
  Table[Value - First] = {Bytes, VMXOperation::Operation};
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.def"
    return Table;
  }();
  // The intervening intrinsic IDs belong to other instruction families.
  const unsigned Slot = static_cast<unsigned>(Id) - First;
  if (Slot >= Forms.size() || !Forms[Slot].LaneBytes)
    return std::nullopt;
  return Forms[Slot];
}

inline TypeRef vmxVectorType(unsigned LaneBytes, bool Signed = false) {
  return NdType::makeVector(NdType::makeInt(LaneBytes, Signed),
                            VectorBytes / LaneBytes, VectorBytes);
}

inline TypeRef byteVectorType() { return vmxVectorType(1); }
} // namespace neverd::ppc

#endif // NEVERD_IR_INTRINSICS_POWERPC_POWERPCVMX_H
