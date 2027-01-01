//===- ARMIndexedTransfer.h - A32 table index binding ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recover the unscaled selector of a checked PC-indexed A32 transfer.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_ARM_ARMINDEXEDTRANSFER_H
#define NEVERD_LIB_IR_LOW_ARM_ARMINDEXEDTRANSFER_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/MathExtras.h"

#include <cstdint>

namespace neverd::detail {

/// Identify the exact use at the shift, before any read of the table or
/// assignment to PC. The independent instruction guard skips this use.
inline const LowOp *armIndexShift(llvm::ArrayRef<LowOp> Ops) {
  if (Ops.empty() || Ops.back().Opcode != NdOp::INDIR_BR)
    return nullptr;
  const LowOp *Shift = nullptr;
  bool Guarded = false;
  for (const LowOp &Op : Ops) {
    if (Op.Opcode == NdOp::COND_BR)
      Guarded = true;
    if (Op.Opcode != NdOp::INT_LEFT)
      continue;
    if (!Guarded || Shift || Op.NumInputs != 2 || !Op.Inputs[0].isReg() ||
        Op.Inputs[0].Size != sizeof(uint32_t) || !Op.Inputs[1].isConst() ||
        Op.Inputs[1].Offset != llvm::Log2_32(sizeof(uint32_t)))
      return nullptr;
    Shift = &Op;
  }
  return Shift;
}

} // namespace neverd::detail

#endif // NEVERD_LIB_IR_LOW_ARM_ARMINDEXEDTRANSFER_H
