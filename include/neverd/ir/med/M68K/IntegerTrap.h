//===- IntegerTrap.h - 68000 MedIR exception guards ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate a conditional 68000 exception before interpreting its predicate.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_M68K_INTEGERTRAP_H
#define NEVERD_IR_MED_M68K_INTEGERTRAP_H

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/M68K/IntegerTrap.h"
#include "neverd/ir/med/MedIR.h"

namespace neverd::m68k {

inline bool validTrap(const MedOp &Op, Arch Target) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs != 2 ||
      Op.Inputs.size() < 2 || !Op.IntrinsicOutputs.empty() ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.Inputs[0].ConstVal >= uint64_t(Intrinsic::_Count))
    return false;
  const auto &P = Op.Inputs[1];
  if (isAddressProvenance(Op.Inputs[0].Provenance) ||
      (P.isConst() && isAddressProvenance(P.Provenance)))
    return false;
  // TRAPV can consume the architectural V flag directly. LowToMed
  // distinguishes flags from ordinary registers using the same range.
  if (P.Kind == MedVar::Flag) {
    if (Target != Arch::M68K || P.TheArch != Target ||
        !getTargetRegInfo(Target).isFlag(P.RegOff, P.Size))
      return false;
  } else if (!P.isConst() &&
             ((P.Kind != MedVar::Reg && P.Kind != MedVar::Temp &&
               P.Kind != MedVar::Param) ||
              (P.TheArch != Arch::Unknown && P.TheArch != Target)))
    return false;
  return validTrap(Target, static_cast<Intrinsic>(Op.Inputs[0].ConstVal),
                   Op.Output.Size, P.Size,
                   Op.MemoryOrdering == NdMemoryOrdering::None &&
                       Op.MemoryAddressSpace == NdMemoryAddressSpace::Default,
                   P.isConst() ? std::optional<uint64_t>(P.ConstVal)
                               : std::nullopt);
}

} // namespace neverd::m68k

#endif // NEVERD_IR_MED_M68K_INTEGERTRAP_H
