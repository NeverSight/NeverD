//===- MedMemoryGuard.h - Fault-only memory preconditions -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Identifies MedIR checks that preserve memory on normal continuation.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_MEDMEMORYGUARD_H
#define NEVERD_LIB_IR_MED_MEDMEMORYGUARD_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/M68K/IntegerTrap.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MedIR.h"

#include <bit>
#include <cstdint>

namespace neverd {

/// Crossing a guard on its normal continuation preserves memory. This
/// does not authorize removing the check or moving an access before it.
inline bool isMemoryPreservingGuard(const MedOp &Op, Arch Target) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.DoesNotReturn ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default || !Op.NumInputs ||
      !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(Intrinsic) ||
      !Op.IntrinsicOutputs.empty())
    return false;
  if (Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSRequireWord) ||
      Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSTrapIf))
    return mipsScalarMedShapeIsValid(Op, Target);
  if (Target == Arch::M68K &&
      Op.Inputs[0].ConstVal != uint64_t(Intrinsic::M68KInstructionException) &&
      m68k::validTrap(Op, Target))
    return true;
  return Op.Inputs[0].ConstVal == uint64_t(Intrinsic::RequireAligned) &&
         (Op.NumInputs == 3 || Op.NumInputs == 4) &&
         intrinsicMemoryAddressSpaceShapeIsValid(
             Intrinsic::RequireAligned, Op.NumInputs, Op.Output.Size,
             Op.Inputs[1].Size, Op.Inputs[2].Size,
             Op.NumInputs == 4 ? Op.Inputs[3].Size : 0) &&
         Op.Inputs[2].isConst() && std::has_single_bit(Op.Inputs[2].ConstVal);
}

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_MEDMEMORYGUARD_H
