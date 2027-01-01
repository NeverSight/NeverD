//===- FieldByte.h - M68K field-byte operands ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the selected address, predicate and optional stored byte.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_M68K_FIELDBYTE_H
#define NEVERD_IR_MED_M68K_FIELDBYTE_H

#include "neverd/ir/intrinsics/M68K/Memory.h"
#include "neverd/ir/med/MedIR.h"

namespace neverd::m68k {

inline bool validFieldByte(const MedOp &Op, Arch Target) {
  if (Op.Opcode != NdOp::INTRINSIC ||
      (Op.NumInputs != 3 && Op.NumInputs != 4) ||
      Op.Inputs.size() < Op.NumInputs || !Op.IntrinsicOutputs.empty() ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.Inputs[0].ConstVal >= uint64_t(Intrinsic::_Count) ||
      isAddressProvenance(Op.Inputs[0].Provenance) ||
      (Op.Output.Size &&
       ((Op.Output.Kind != MedVar::Reg && Op.Output.Kind != MedVar::Temp) ||
        (Op.Output.TheArch != Arch::Unknown && Op.Output.TheArch != Target))))
    return false;
  for (unsigned I = 1; I < Op.NumInputs; ++I) {
    const auto &V = Op.Inputs[I];
    if (!V.isConst()) {
      if ((V.Kind != MedVar::Reg && V.Kind != MedVar::Temp &&
           V.Kind != MedVar::Param && V.Kind != MedVar::Stack) ||
          (V.TheArch != Arch::Unknown && V.TheArch != Target))
        return false;
      continue;
    }
    if (I == 1 ? !validConstantAddress(
                     V.ConstVal,
                     V.Provenance == ConstantAddressProvenance::AddressFragment)
               : (isAddressProvenance(V.Provenance) || V.ConstVal > UINT8_MAX))
      return false;
  }
  const auto &Active = Op.Inputs[2];
  FieldByteShape Shape{unsigned(Op.NumInputs - 1),
                       Op.Output.Size,
                       Op.Inputs[1].Size,
                       Active.Size,
                       Op.NumInputs == 4 ? unsigned(Op.Inputs[3].Size) : 0,
                       Op.MemoryOrdering,
                       Op.MemoryAddressSpace,
                       Active.isConst()
                           ? std::optional<uint64_t>(Active.ConstVal)
                           : std::nullopt};
  return Shape.valid(Target, static_cast<Intrinsic>(Op.Inputs[0].ConstVal));
}

} // namespace neverd::m68k

#endif // NEVERD_IR_MED_M68K_FIELDBYTE_H
