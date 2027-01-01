//===- StackClashProbeLoopX86.cpp - Stack clash probe loops ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Gives the stack pointer after a GCC stack clash probe loop the value its
/// exit condition proves.

#include "../PrologueStackAllocation.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <map>
#include <optional>

namespace neverd {

namespace {

/// Whether \p Op writes a byte of the register \p Reg.
bool writesRegister(const LowOp &Op, const NdVar &Reg) {
  const NdVar &Out = Op.Output;
  return Out.isReg() && Out.Size && Out.Offset < Reg.Offset + Reg.Size &&
         Reg.Offset < Out.Offset + Out.Size;
}

/// The last operation before \p End in \p Block that writes \p Value
/// exactly, or none.
std::optional<size_t> lastDefinition(const LowBlock &Block, size_t End,
                                     const NdVar &Value) {
  for (size_t I = End; I-- > 0;)
    if (Block.Ops[I].Output == Value)
      return I;
  return std::nullopt;
}

} // namespace

/// The register a probe loop \p Loop leaves the stack pointer \p SP equal to
/// when it falls out: its last operation branches back to its start unless
/// SP minus that register is zero, and nothing after the comparison writes
/// either.  GCC's -fstack-clash-protection allocates a large frame so:
/// `lea -SIZE(%rsp), %r11; L: sub $PAGE, %rsp; orq $0, (%rsp); cmp %r11,
/// %rsp; jne L`.
std::optional<NdVar> stackProbeExitRegister(const LowBlock &Loop,
                                            const NdVar &SP) {
  if (Loop.Ops.empty())
    return std::nullopt;
  const size_t BranchAt = Loop.Ops.size() - 1;
  const LowOp &Branch = Loop.Ops[BranchAt];
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
      !Branch.Inputs[0].isConst() || Branch.Inputs[0].Offset != Loop.StartAddr)
    return std::nullopt;
  const auto NotAt = lastDefinition(Loop, BranchAt, Branch.Inputs[1]);
  if (!NotAt || Loop.Ops[*NotAt].Opcode != NdOp::BOOL_NOT ||
      Loop.Ops[*NotAt].NumInputs != 1)
    return std::nullopt;
  const NdVar ZF = NdVar::reg(x86reg::ZF, 1);
  if (Loop.Ops[*NotAt].Inputs[0] != ZF)
    return std::nullopt;
  const auto ZeroAt = lastDefinition(Loop, *NotAt, ZF);
  if (!ZeroAt)
    return std::nullopt;
  const LowOp &Zero = Loop.Ops[*ZeroAt];
  if (Zero.Opcode != NdOp::INT_EQUAL || Zero.NumInputs != 2 ||
      !Zero.Inputs[1].isConst() || Zero.Inputs[1].Offset != 0 ||
      Zero.Inputs[0].isConst())
    return std::nullopt;
  const auto DifferenceAt = lastDefinition(Loop, *ZeroAt, Zero.Inputs[0]);
  if (!DifferenceAt)
    return std::nullopt;
  const LowOp &Difference = Loop.Ops[*DifferenceAt];
  if (Difference.Opcode != NdOp::INT_SUB || Difference.NumInputs != 2)
    return std::nullopt;
  const NdVar &Left = Difference.Inputs[0], &Right = Difference.Inputs[1];
  const NdVar &Other = Left == SP ? Right : Left;
  if ((Left != SP && Right != SP) || Other == SP || !Other.isReg() ||
      Other.Size != SP.Size)
    return std::nullopt;
  for (size_t I = *DifferenceAt + 1; I < BranchAt; ++I)
    if (writesRegister(Loop.Ops[I], SP) || writesRegister(Loop.Ops[I], Other))
      return std::nullopt;
  return Other;
}

void canonicalizeStackClashProbeLoops(const BinaryImage &Image,
                                      LowFunc &Function) {
  if (Image.Arch != Arch::X64 && Image.Arch != Arch::X86)
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(Image.Arch);
  const NdVar SP = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
  std::map<int, size_t> ById;
  for (size_t I = 0; I < Function.Blocks.size(); ++I)
    ById.emplace(Function.Blocks[I].Id, I);
  for (const LowBlock &Loop : Function.Blocks) {
    if (Loop.Succs.size() != 2 || !Loop.hasSucc(Loop.Id))
      continue;
    const std::optional<NdVar> Equal = stackProbeExitRegister(Loop, SP);
    if (!Equal)
      continue;
    const int ExitId = Loop.Succs[0] == Loop.Id ? Loop.Succs[1] : Loop.Succs[0];
    const auto Found = ById.find(ExitId);
    if (Found == ById.end())
      continue;
    LowBlock &Exit = Function.Blocks[Found->second];
    if (Exit.Preds.size() != 1 || Exit.Preds.front() != Loop.Id ||
        !Exit.ExceptionalPreds.empty())
      continue;
    // The loop falls out only where the stack pointer equals the register,
    // so the exit reads the register for it until either changes.  The
    // register's value is the stack offset the loop allocated to.
    for (LowOp &Op : Exit.Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC)
        break;
      for (uint8_t K = 0; K < Op.NumInputs; ++K)
        if (Op.Inputs[K] == SP)
          Op.Inputs[K] = *Equal;
      if (writesRegister(Op, SP) || writesRegister(Op, *Equal))
        break;
    }
  }
}

} // namespace neverd
