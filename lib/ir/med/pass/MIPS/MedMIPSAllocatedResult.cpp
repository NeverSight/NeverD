//===- MedMIPSAllocatedResult.cpp - Returned allocation origins -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check the complete physical result of an allocation wrapper on each exit.
///
//===----------------------------------------------------------------------===//

#include "MedMIPSAllocatedResult.h"

#include "../../../../safety/StackSlotFlow.h"
#include "../../abi/MedABIPassDetail.h"
#include "MedMIPSGuardedCalls.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::mips {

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

  // The RETURN still names the captured link. Look up the actual last
  // definition of v0, including a write in the jump's delay slot. A call
  // with no result also kills the previous value.
  const auto Overlaps = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size &&
           V.RegOff < TRI.IntReturnReg + TRI.FullRegWidth &&
           TRI.IntReturnReg < V.RegOff + V.Size;
  };
  for (const auto &Block : Function.Blocks) {
    if (Block.Ops.size() + Block.Phis.size() > Remaining)
      return false;
    Remaining -= Block.Ops.size() + Block.Phis.size();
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
            Result->Size != TRI.FullRegWidth ||
            !FromStorage(FromStorage, *Result, 0))
          return false;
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
  return SawAllocation;
}

} // namespace neverd::mips
