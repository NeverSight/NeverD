//===- LoopCalls.h - Invariant M68K register calls --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A System V loop can reuse addresses loaded once in its preheader.
/// Prove the values at every iteration from the original selected bodies.
/// A calling convention alone cannot establish register preservation.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_M68K_LOOPCALLS_H
#define NEVERD_LIB_IR_MED_LOWER_M68K_LOOPCALLS_H

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/LowAlignmentGuard.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/M68K/M68KRegisters.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>

namespace neverd::m68k {

using LoopTargets = std::map<uint64_t, va_t>;

inline LoopTargets loopRegisterTargets(
    const BinaryImage &Image, const LowFunc &F, const LowBlock &Loop,
    const std::map<va_t, const LowFunc *> &Bodies, size_t &Remaining) {
  if (Image.Arch != Arch::M68K || Image.abiFormat() != BinaryFormat::ELF ||
      Image.IsRelocatable || Loop.Preds.size() != 2 || Loop.Succs.size() != 2 ||
      !Loop.hasSucc(Loop.Id) || Loop.Succs[0] == Loop.Succs[1] ||
      !Loop.ExceptionalPreds.empty() || !Loop.ExceptionalSuccs.empty() ||
      Loop.StartAddr == F.Entry || F.Blocks.empty() ||
      &Loop == &F.Blocks.front() || Loop.Ops.empty() ||
      Loop.Ops.back().Opcode != NdOp::COND_BR ||
      Loop.Ops.back().NumInputs != 2 || !Loop.Ops.back().Inputs[0].isConst() ||
      Loop.Ops.back().Inputs[0].Offset != Loop.StartAddr ||
      Loop.InstructionBoundaries.empty() ||
      Loop.InstructionBoundaries.back().Control !=
          LowInstructionControl::Branch ||
      Loop.InstructionBoundaries.back().Immediate != Loop.StartAddr ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(F)) ||
      Image.functionHasBytePatch(F.Entry))
    return {};
  int Pred = Loop.Preds.front();
  if (Pred == Loop.Id)
    Pred = Loop.Preds.back();
  else if (Loop.Preds.back() != Loop.Id)
    return {};
  if (Pred == Loop.Id || size_t(Pred) >= F.Blocks.size())
    return {};
  const auto &Head = F.Blocks[Pred];
  if (Head.Id != Pred || Head.Succs.size() != 1 ||
      Head.Succs.front() != Loop.Id || !Head.ExceptionalSuccs.empty() ||
      !Head.ExceptionalPreds.empty() || Head.EndAddr != Loop.StartAddr ||
      Head.InstructionBoundaries.empty() ||
      Head.InstructionBoundaries.back().Control != LowInstructionControl::None)
    return {};

  // The final consecutive address assignments reach the first iteration.
  // No inference from a load, a narrow write or an unrelocated number.
  LoopTargets Targets;
  const auto &Regs = getTargetRegInfo(Arch::M68K);
  for (const auto &Op : llvm::reverse(Head.Ops)) {
    if (!Remaining)
      return {};
    --Remaining;
    const auto &Out = Op.Output;
    if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 || !Out.isReg() ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Out.Offset < address(0) || Out.Offset >= SP ||
        !Regs.isGeneralReg(Out.Offset) || Out.Size != Regs.PointerSize ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].Size != Regs.PointerSize ||
        !isExactAddressProvenance(Op.Inputs[0].Provenance))
      break;
    Targets.try_emplace(Out.Offset, Op.Inputs[0].Offset);
  }
  if (Targets.empty())
    return {};

  // An opaque effect, even in a different callee, can change a later
  // call in the same iteration or the first call on the next iteration.
  const auto Preserves = [&](const LowOp &Op) {
    if (Op.Opcode == NdOp::INTRINSIC)
      return isDefaultAddressAlignmentGuard(Op);
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_BR ||
        Op.Opcode == NdOp::BRANCH)
      return false;
    const auto &Out = Op.Output;
    if (!Out.isReg() || !Out.Size)
      return true;
    if (Out.Offset > UINT64_MAX - Out.Size)
      return false;
    for (const auto &[Register, Target] : Targets)
      if (Out.Offset < Register + Regs.PointerSize &&
          Register < Out.Offset + Out.Size)
        return false;
    return true;
  };

  for (const auto &Op : Loop.Ops) {
    if (!Remaining)
      return {};
    --Remaining;
    if (!Preserves(Op) || Op.Opcode == NdOp::RETURN ||
        (Op.Opcode == NdOp::COND_BR && &Op != &Loop.Ops.back()))
      return {};
    if (Op.Opcode == NdOp::INDIR_CALL &&
        (Op.NumInputs != 1 || !Op.Inputs[0].isReg() ||
         Op.Inputs[0].Size != Regs.PointerSize ||
         !Targets.contains(Op.Inputs[0].Offset)))
      return {};
  }

  for (const auto &[Register, Target] : Targets) {
    const auto It = Bodies.find(Target);
    if (Target > UINT32_MAX || Target % Regs.MinInsnAlign ||
        It == Bodies.end() || !It->second ||
        !Image.hasExecutableCodeOwnerAt(Target) ||
        Image.functionHasBytePatch(Target))
      return {};
    const auto &Callee = *It->second;
    if (Callee.Entry != Target || Callee.AnalysisOnly ||
        Callee.Blocks.size() != 1 ||
        !lowBlocksShowEveryEntry(CallRegisterBodyView(Callee)))
      return {};
    const auto &Body = Callee.Blocks.front();
    if (Body.StartAddr != Target || !Body.Succs.empty() ||
        !Body.ExceptionalSuccs.empty() || !Body.ExceptionalPreds.empty() ||
        Body.Ops.empty() || Body.Ops.back().Opcode != NdOp::RETURN ||
        Body.InstructionBoundaries.empty() ||
        Body.InstructionBoundaries.back().Control !=
            LowInstructionControl::Return)
      return {};
    for (const auto &Op : Body.Ops) {
      if (!Remaining)
        return {};
      --Remaining;
      if (!Preserves(Op) || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::STORE ||
          (Op.Opcode == NdOp::RETURN && &Op != &Body.Ops.back()))
        return {};
    }
  }
  return Targets;
}
} // namespace neverd::m68k

#endif // NEVERD_LIB_IR_MED_LOWER_M68K_LOOPCALLS_H
