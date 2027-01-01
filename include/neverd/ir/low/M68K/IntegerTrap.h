//===- IntegerTrap.h - 68000 LowIR exception guards ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate a conditional 68000 exception before interpreting its predicate.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_M68K_INTEGERTRAP_H
#define NEVERD_IR_LOW_M68K_INTEGERTRAP_H

#include "neverd/ir/intrinsics/M68K/IntegerTrap.h"
#include "neverd/ir/low/LowIR.h"

namespace neverd::m68k {

inline bool validTrap(const LowOp &Op, Arch Target) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs != 2 ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.Inputs[0].Offset >= uint64_t(Intrinsic::_Count))
    return false;
  const auto &P = Op.Inputs[1];
  if (isAddressProvenance(Op.Inputs[0].Provenance) ||
      (P.isConst() && isAddressProvenance(P.Provenance)))
    return false;
  if (!P.isConst() && !P.isReg() && !P.isTemp())
    return false;
  return validTrap(Target, static_cast<Intrinsic>(Op.Inputs[0].Offset),
                   Op.Output.Size, P.Size,
                   Op.MemoryOrdering == NdMemoryOrdering::None &&
                       Op.MemoryAddressSpace == NdMemoryAddressSpace::Default,
                   P.isConst() ? std::optional<uint64_t>(P.Offset)
                               : std::nullopt);
}

} // namespace neverd::m68k

#endif // NEVERD_IR_LOW_M68K_INTEGERTRAP_H
