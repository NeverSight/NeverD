//===- SPUFrame.h - Cell SPU frame access rules --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Conditions for treating a straight-line SPU leaf as independent of
/// its caller's local-store frame in source projections.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_SPU_SPUFRAME_H
#define NEVERD_LIFT_SPU_SPUFRAME_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/SPU/SPURegisters.h"

namespace neverd::spu {

constexpr bool localFrameOperation(NdOp Code) {
  switch (Code) {
  case NdOp::NOP:
  case NdOp::COPY:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::CONCAT:
  case NdOp::SUBBYTES:
    return true;
  default:
    return false;
  }
}

inline bool usesStackRegister(const NdVar &V) {
  return V.isReg() && V.Offset >= word(kStackRegister) &&
         V.Offset < word(kStackRegister + 1);
}

inline bool independentOfCallerFrame(const LowOp &Op) {
  if ((Op.Opcode != NdOp::RETURN && !localFrameOperation(Op.Opcode)) ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      usesStackRegister(Op.Output) ||
      (Op.Output.isReg() && Op.Output.Offset == word(kLinkRegister)))
    return false;
  for (unsigned I = 0; I < Op.NumInputs; ++I)
    if (usesStackRegister(Op.Inputs[I]))
      return false;
  return true;
}

} // namespace neverd::spu

#endif // NEVERD_LIFT_SPU_SPUFRAME_H
