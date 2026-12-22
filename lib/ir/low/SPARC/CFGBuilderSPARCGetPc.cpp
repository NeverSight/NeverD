//===- CFGBuilderSPARCGetPc.cpp - SPARC get-PC helper calls ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A call of GCC's SPARC get-PC helper, whose whole body is `retl; add %o7,
/// %reg, %reg`, adds the address of the call to that register: the call
/// leaves its own address in %o7 and runs its delay slot, and the helper
/// returns past the slot with every other register as it was. CFG
/// construction lifts the call as the addition of the call's address, so
/// no calling convention takes the register, which a call otherwise keeps,
/// as preserved across it, and the sum is the address it materializes.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/loader/SPARC/SPARCGetPcThunk.h"

#include <optional>

namespace neverd {
void CFGBuilder::rewriteSPARCGetPcThunkCall(const BinaryImage &Img,
                                            InsnRecord &Rec) {
  if (!isSPARC(Img.Arch) || Rec.Ops.empty() ||
      Rec.Ops.back().Opcode != NdOp::CALL)
    return;
  const va_t Target = *Rec.Immediate;
  const std::optional<unsigned> Reg = sparcGetPcThunkRegister(Img, Target);
  if (!Reg)
    return;
  const uint16_t Width = Img.getPointerSize();
  LowOp &Call = Rec.Ops.back();
  const LowOp Template = Call;
  Call = LowOp();
  Call.Opcode = NdOp::INT_ADD;
  Call.Output = NdVar::reg(integerreg::gpr(*Reg), Width);
  // The call's own address, which it leaves in %o7, is one part of the
  // address the register's distance names, as an ADRP page is: the sum is
  // that address.
  Call.addInput(NdVar::reg(integerreg::gpr(*Reg), Width));
  Call.addInput(NdVar::addressFragment(Rec.Addr, Width));
  Call.Addr = Template.Addr;
  Call.Seq = Template.Seq;
  Rec.IsCall = false;
  Rec.Immediate.reset();
  CallTargets.erase(Target);
}
} // namespace neverd
