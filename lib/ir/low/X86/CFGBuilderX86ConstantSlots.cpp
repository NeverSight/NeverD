//===- CFGBuilderX86ConstantSlots.cpp - Calls through constant slots ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x86 lifts `call [slot]` as an indirect call of the slot's address.  A slot
/// that always holds one of the image's own functions
/// (constantCodeSlotTarget: MinGW's `__imp_` variables, an ELF GOT slot that
/// relocation-read-only protection keeps, a constant function pointer) makes
/// it the direct call it is, before anything reads the call: the no-return
/// proof, the register summaries of its function and the conversion to MedIR
/// then all see the callee.  The pointer a register was loaded from is known
/// only once the blocks are (callConstantSlotsDirectly).
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/ConstantCodeSlots.h"

namespace neverd {

void CFGBuilder::rewriteConstantCodeSlotCall(const BinaryImage &Img,
                                             InsnRecord &Rec) {
  if (Img.Arch != Arch::X64 && Img.Arch != Arch::X86)
    return;
  for (LowOp &Op : Rec.Ops) {
    if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1 ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].Size != Img.getPointerSize())
      continue;
    const std::optional<va_t> Target =
        constantCodeSlotTarget(Img, Op.Inputs[0].Offset);
    if (!Target)
      continue;
    Op.Opcode = NdOp::CALL;
    Op.Inputs[0] = NdVar::cst(*Target, Op.Inputs[0].Size);
  }
}

} // namespace neverd
