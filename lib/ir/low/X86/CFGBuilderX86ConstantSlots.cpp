//===- CFGBuilderX86ConstantSlots.cpp - Calls through constant slots ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x86 lifts `call [slot]` as an indirect call of the slot's address.  A slot
/// that always holds one of the image's own functions
/// (BinaryImage::ConstantCodeSlots: MinGW's `__imp_` variables, an ELF GOT
/// slot that relocation-read-only protection keeps) makes it the direct call
/// it is, before anything reads the call: the no-return proof, the register
/// summaries of its function and the conversion to MedIR then all see the
/// callee.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CFGBuilder.h"

namespace neverd {

void CFGBuilder::rewriteConstantCodeSlotCall(const BinaryImage &Img,
                                             InsnRecord &Rec) {
  if ((Img.Arch != Arch::X64 && Img.Arch != Arch::X86) ||
      Img.ConstantCodeSlots.empty())
    return;
  for (LowOp &Op : Rec.Ops) {
    if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs < 1 ||
        !Op.Inputs[0].isConst())
      continue;
    const auto Slot = Img.ConstantCodeSlots.find(Op.Inputs[0].Offset);
    if (Slot == Img.ConstantCodeSlots.end())
      continue;
    Op.Opcode = NdOp::CALL;
    Op.Inputs[0] = NdVar::cst(Slot->second, Op.Inputs[0].Size);
  }
}

} // namespace neverd
