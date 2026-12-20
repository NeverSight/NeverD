//===- MedAlignmentPrecondition.h - Explicit alignment checks --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Operand shape of a required-alignment check, independent of whether
/// the particular address satisfies it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_PASS_MEDALIGNMENTPRECONDITION_H
#define NEVERD_IR_MED_PASS_MEDALIGNMENTPRECONDITION_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedIR.h"

#include <cstdint>

namespace neverd::detail {
inline bool alignmentPrecondition(const MedOp &Op, Arch Architecture) {
  if ((Architecture != Arch::X64 && Architecture != Arch::M68K) ||
      Op.Opcode != NdOp::INTRINSIC ||
      (Op.NumInputs != 3 && Op.NumInputs != 4) || Op.Output.Size ||
      Op.NumInputs > Op.Inputs.size() || !Op.Inputs[0].isConst() ||
      Op.Inputs[0].Size != 2 ||
      Op.Inputs[0].ConstVal != uint64_t(Intrinsic::RequireAligned) ||
      Op.Inputs[1].Size != 8 || !Op.Inputs[2].isConst() ||
      Op.Inputs[2].Size != 8 || (Op.NumInputs == 4 && Op.Inputs[3].Size != 1))
    return false;
  const uint64_t Alignment = Op.Inputs[2].ConstVal;
  return Alignment && (Alignment & (Alignment - 1)) == 0;
}
} // namespace neverd::detail

#endif // NEVERD_IR_MED_PASS_MEDALIGNMENTPRECONDITION_H
