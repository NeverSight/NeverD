//===- FieldByte.h - Conditional M68K byte access ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate the inputs before a guarded field read or write.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_M68K_FIELDBYTE_H
#define NEVERD_IR_LOW_M68K_FIELDBYTE_H

#include "neverd/ir/intrinsics/M68K/Memory.h"
#include "neverd/ir/low/LowIR.h"

namespace neverd::m68k {

inline bool validFieldByte(const LowOp &Op, Arch Target) {
  if (Op.Opcode != NdOp::INTRINSIC ||
      (Op.NumInputs != 3 && Op.NumInputs != 4) || !Op.Inputs[0].isConst() ||
      Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.Inputs[0].Offset >= uint64_t(Intrinsic::_Count) ||
      isAddressProvenance(Op.Inputs[0].Provenance) ||
      (Op.Output.Size && !Op.Output.isReg() && !Op.Output.isTemp()))
    return false;
  for (unsigned I = 1; I < Op.NumInputs; ++I) {
    const auto &V = Op.Inputs[I];
    if (!V.isConst() && !V.isReg() && !V.isTemp())
      return false;
    if (V.isConst() &&
        (I == 1 ? !validConstantAddress(
                      V.Offset, V.Provenance ==
                                    ConstantAddressProvenance::AddressFragment)
                : (isAddressProvenance(V.Provenance) || V.Offset > UINT8_MAX)))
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
                       Active.isConst() ? std::optional<uint64_t>(Active.Offset)
                                        : std::nullopt};
  return Shape.valid(Target, static_cast<Intrinsic>(Op.Inputs[0].Offset));
}

} // namespace neverd::m68k

#endif // NEVERD_IR_LOW_M68K_FIELDBYTE_H
