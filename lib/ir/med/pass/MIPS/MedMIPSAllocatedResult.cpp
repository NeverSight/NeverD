//===- MedMIPSAllocatedResult.cpp - Returned allocation origins -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check the physical integer result on every exit from a leaf or wrapper.
///
//===----------------------------------------------------------------------===//

#include "MedMIPSAllocatedResult.h"

#include "../../../../safety/StackSlotFlow.h"
#include "../../MedMemoryGuard.h"
#include "../../abi/MedABIPassDetail.h"
#include "MedMIPSGuardedCalls.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::mips {

namespace {
// The RETURN still names the captured link. Look up the actual last
// definition of v0, including a write in the jump's delay slot. A call
// with no result also kills the previous value.
bool allReturnWords(
    const MedFunc &Function, Arch Target, size_t &Remaining,
    llvm::function_ref<bool(const MedVar &)> Qualify,
    llvm::function_ref<bool(const MedBlock &)> CheckBlock = nullptr) {
  const auto &TRI = getTargetRegInfo(Target);
  bool SawReturn = false;
  const auto Overlaps = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size &&
           V.RegOff < TRI.IntReturnReg + TRI.FullRegWidth &&
           TRI.IntReturnReg < V.RegOff + V.Size;
  };
  for (const auto &Block : Function.Blocks) {
    if (Block.Ops.size() + Block.Phis.size() > Remaining)
      return false;
    Remaining -= Block.Ops.size() + Block.Phis.size();
    if (CheckBlock && !CheckBlock(Block))
      return false;
    const MedVar *Result = nullptr;
    for (const auto &Phi : Block.Phis)
      if (Overlaps(Phi.Output)) {
        if (Result)
          return false;
        Result = &Phi.Output;
      }
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::RETURN) {
        if (&Op != &Block.Ops.back() || !Result ||
            Result->RegOff != TRI.IntReturnReg ||
            Result->Size != TRI.FullRegWidth || !Qualify(*Result))
          return false;
        SawReturn = true;
        break;
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        Result = nullptr;
      if (Overlaps(Op.Output))
        Result = &Op.Output;
      if (llvm::any_of(Op.IntrinsicOutputs, Overlaps))
        return false;
    }
  }
  return SawReturn;
}
} // namespace

bool isClosedLeafBlock(const MedFunc &Function, const MedBlock &B, Arch Target,
                       const safety::detail::ExactPhiGraph &Graph) {
  if (B.Ops.empty() || !B.ExceptionalPreds.empty() ||
      !B.ExceptionalSuccs.empty())
    return false;
  const auto &Last = B.Ops.back();
  if (Function.Blocks.size() == 1) {
    if (!B.Preds.empty() || !B.Succs.empty() || !B.Phis.empty() ||
        Last.Opcode != NdOp::RETURN)
      return false;
  } else {
    const bool First = &B == &Function.Blocks.front();
    if (B.Role != MedBlockRole::Machine || First != B.Preds.empty() ||
        First != (B.StartAddr == Function.Entry) ||
        !Graph.hasCompleteNormalPredecessors(B))
      return false;
    const auto Reaches = [&](va_t Address) {
      return llvm::count_if(B.Succs, [&](int Id) {
               const MedBlock *Next = Graph.blockById(Id);
               return Next && Next->StartAddr == Address;
             }) == 1;
    };
    switch (Last.Opcode) {
    case NdOp::RETURN:
      if (!B.Succs.empty())
        return false;
      break;
    case NdOp::COND_BR:
      if (Last.NumInputs != 2 || !Last.Inputs[0].isConst() ||
          Last.Inputs[1].Size != 1 || B.Succs.size() != 2 ||
          Last.Inputs[0].ConstVal == B.EndAddr ||
          !Reaches(Last.Inputs[0].ConstVal) || !Reaches(B.EndAddr))
        return false;
      break;
    case NdOp::BRANCH:
      if (Last.NumInputs != 1 || !Last.Inputs[0].isConst() ||
          B.Succs.size() != 1 || !Reaches(Last.Inputs[0].ConstVal))
        return false;
      break;
    default:
      if (B.Succs.size() != 1 || !Reaches(B.EndAddr))
        return false;
      break;
    }
  }
  for (const auto &Op : B.Ops)
    if (Op.DoesNotReturn || !Op.IntrinsicOutputs.empty() ||
        Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INDIR_BR ||
        ((Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::BRANCH ||
          Op.Opcode == NdOp::COND_BR) &&
         &Op != &Last) ||
        (Op.Opcode == NdOp::INTRINSIC && !isMemoryPreservingGuard(Op, Target)))
      return false;
  return true;
}

bool returnsLeafWord(const MedFunc &Function, Arch Target,
                     const safety::detail::ExactPhiGraph &Graph,
                     llvm::function_ref<bool(const MedVar &)> Independent,
                     size_t &Remaining) {
  // A branch can select the result just as a conditional move can.
  // A predicate reading a saved register might depend on the caller's
  // frame even when each arm returns a constant.
  const auto ClosedLeaf = [&](const MedBlock &B) {
    return isClosedLeafBlock(Function, B, Target, Graph) &&
           (B.Ops.back().Opcode != NdOp::COND_BR ||
            Independent(B.Ops.back().Inputs[1]));
  };
  return allReturnWords(Function, Target, Remaining, Independent, ClosedLeaf);
}

bool returnsAllocation(const MedFunc &Function, Arch Target,
                       MedDefSiteIndex &Definitions,
                       const safety::detail::ExactPhiGraph &Graph,
                       llvm::function_ref<bool(const MedOp &)> Allocates,
                       size_t &Remaining) {
  const auto &TRI = getTargetRegInfo(Target);
  const auto Arguments = TRI.integerArgumentLayout(BinaryFormat::ELF);
  bool SawAllocation = false;
  const auto FromStorage = [&](auto &&Self, const MedVar &V,
                               unsigned Depth) -> bool {
    if (!Remaining || Depth >= limits::ir::kMIPSReturnIdentityDepth ||
        (V.Size != TRI.FullRegWidth && V.Size != TRI.PointerSize))
      return false;
    --Remaining;
    if (V.isConst())
      return V.ConstVal == 0;
    const auto D = Definitions.find(V);
    if (D.Ambiguous)
      return false;
    if (V.Kind == MedVar::Reg && V.Size == TRI.FullRegWidth &&
        llvm::is_contained(Arguments.Registers, V.RegOff) &&
        safety::detail::isAuthenticatedEntryRegisterLiveIn(Function, V))
      return true;
    const auto Follow = [&](const MedVar &Source) {
      return Self(Self, Source, Depth + 1);
    };
    if (D.Phi)
      return D.Phi->Output.Size == V.Size &&
             Graph.hasCompleteIncoming(D.Block - Function.Blocks.data(),
                                       *D.Phi) &&
             llvm::all_of(D.Phi->Args,
                          [&](const auto &A) { return Follow(A.second); });
    if (!D.Op || D.Op->Output.Size != V.Size)
      return false;
    const auto &Op = *D.Op;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if (!Allocates(Op))
        return false;
      SawAllocation = true;
      return true;
    }
    if (const auto *Source = copiedWord(Op))
      return Follow(*Source);
    // A conditional move may select the original buffer on allocation
    // failure. Its test cannot establish the origin of either alternative.
    if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3)
      return Op.Inputs[0].Size == 1 && Op.Inputs[1].Size == V.Size &&
             Op.Inputs[2].Size == V.Size && Follow(Op.Inputs[1]) &&
             Follow(Op.Inputs[2]);
    // n32 returns a sign-extended word. SLL by zero is the ordinary
    // normalization of a word copied from a full-width incoming register.
    if (!isMIPSN32(Target))
      return false;
    if (Op.Opcode == NdOp::INT_SEXT && Op.NumInputs == 1)
      return V.Size == TRI.FullRegWidth &&
             Op.Inputs[0].Size == TRI.PointerSize && Follow(Op.Inputs[0]);
    if (Op.Opcode == NdOp::SUBBYTES && medScalarByteProjectionIsValid(Op))
      return V.Size == TRI.PointerSize && !Op.Inputs[1].ConstVal &&
             Op.Inputs[0].Size == TRI.FullRegWidth && Follow(Op.Inputs[0]);
    return Op.Opcode == NdOp::INT_LEFT && Op.NumInputs == 2 &&
           Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal &&
           V.Size == TRI.PointerSize && Op.Inputs[0].Size == V.Size &&
           Follow(Op.Inputs[0]);
  };

  return allReturnWords(Function, Target, Remaining,
                        [&](const MedVar &Result) {
                          return FromStorage(FromStorage, Result, 0);
                        }) &&
         SawAllocation;
}

} // namespace neverd::mips
