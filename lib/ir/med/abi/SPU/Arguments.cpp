//===- Arguments.cpp - SPU register arguments ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep the complete value when a leaf observes a nonpreferred word of
/// an argument, without widening unused SIMD lanes in scalar arithmetic.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/SPU/Arguments.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedRegisterRecord.h"
#include "neverd/lift/SPU/SPURegisters.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <limits>

namespace neverd::spu {
namespace {

bool entryWord(const MedOp &Op) {
  return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
         Op.Output.Kind == MedVar::Reg && Op.Output.SSAVer == 0 &&
         Op.Output.Size == kWordBytes && Op.Inputs[0] == Op.Output &&
         Op.Inputs[0].RegOff == Op.Output.RegOff &&
         Op.Inputs[0].Size == kWordBytes;
}

// The ABI names register positions, including any unused ones between
// two arguments. Never derive the position from the order of first use.
unsigned position(uint64_t Reg) {
  if (Reg < word(kFirstArgument) || Reg >= word(kLastArgument + 1) ||
      Reg % kWordBytes)
    return kArgumentCount;
  return (Reg - word(kFirstArgument)) / kQuadwordBytes;
}

void recoverLeaf(MedFunc &Func) {
  if (Func.Blocks.size() != 1 || Func.AnalysisOnly || Func.SkippedSSA ||
      Func.Params.empty() || Func.Params.size() > kArgumentCount ||
      Func.ExactRegisterParameters || Func.StackArgumentsOnly ||
      !Func.IntegerArgumentRegisters.empty() || Func.SourceTypeHint ||
      Func.SourceParametersBound || Func.IsVariadic ||
      !Func.CallInfos.empty() || !Func.MultiReturn.empty() ||
      Func.TypedParams.size() != Func.Params.size())
    return;
  auto &Block = Func.Blocks.front();
  auto &Ops = Block.Ops;
  if (Ops.empty() || !Block.Phis.empty() || !Block.Preds.empty() ||
      !Block.Succs.empty() || !Block.ExceptionalPreds.empty() ||
      !Block.ExceptionalSuccs.empty())
    return;
  const bool Returns = Ops.back().Opcode == NdOp::RETURN;
  if (Returns ? Func.ReturnsNoValue : Ops.back().Opcode != NdOp::INTRINSIC)
    return;
  const auto End = llvm::find_if_not(Ops, entryWord);
  auto Entries = llvm::make_range(Ops.begin(), End);
  auto Nonpreferred = [&](const MedOp &Op) {
    const auto Reg = Op.Output.RegOff;
    const auto I = position(Reg);
    return I < Func.Params.size() && Reg != word(kFirstArgument + I) &&
           Func.Params[I].RegOff == word(kFirstArgument + I) &&
           Func.Params[I].Size == kWordBytes;
  };
  if (llvm::none_of(Entries, Nonpreferred))
    return;

  const auto &TRI = getTargetRegInfo(Arch::SPU);
  MedByteDemand Demand(TRI, false);
  // RETURN still carries the link here. The caller observes the preferred
  // result word. The other three computations can be dead.
  bool Result = false;
  for (const auto &Op : llvm::reverse(Ops)) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::RETURN && &Op != &Ops.back()))
      return;
    // Byte demand includes every effect operand, even for a discarded
    // result or a write before STOP. Only a stopping effect may end the leaf.
    if (Op.Opcode == NdOp::INTRINSIC) {
      if (!hasValidMedIntrinsicId(Op))
        return;
      const auto E = effect(static_cast<Intrinsic>(Op.Inputs[0].ConstVal));
      if (!E || !spuEffectMedShapeIsValid(Op, Arch::SPU, *E) ||
          E->terminates() != (&Op == &Ops.back()))
        return;
    }
    if (Returns && !Result && Op.Output.Kind == MedVar::Reg &&
        Op.Output.RegOff == TRI.IntReturnReg) {
      Demand.need(Op.Output, medBytesOf(Op.Output));
      Result = true;
    }
  }
  Demand.settle(Func, Ops.size());
  // Register discovery also sees the inputs of unused computations.
  // Drop only a trailing run of dead positions. A gap before a later
  // input still occupies an argument register, whatever its width.
  std::bitset<kArgumentCount> Packed;
  unsigned Count = 0;
  for (const auto &Op : Entries) {
    const auto I = position(Op.Output.RegOff);
    if (I >= Func.Params.size() || !Demand.reads(Op.Output))
      continue;
    Count = std::max(Count, I + 1);
    if (Nonpreferred(Op))
      Packed.set(I);
  }
  if ((!Returns || Result) && Count < Func.Params.size()) {
    for (unsigned I = Count; I < Func.Params.size(); ++I) {
      const auto &P = Func.Params[I];
      if (P.RegOff != word(kFirstArgument + I) || P.Size != kWordBytes ||
          Demand.reads(P))
        return;
    }
    Func.Params.resize(Count);
    Func.TypedParams.resize(Count);
  }
  if (Packed.none())
    return;
  auto Next = freshMedIdentities(Func).first;
  if (Next > std::numeric_limits<int>::max() - static_cast<int>(Packed.count()))
    return;
  for (unsigned I = 0; I < Func.Params.size(); ++I) {
    if (!Packed.test(I))
      continue;
    auto &Param = Func.Params[I];
    Param.Id = Next++;
    Param.Size = kQuadwordBytes;
    Func.TypedParams[I].Type =
        NdType::makeInt(kQuadwordBytes, /*Signed=*/false);
  }
  // Keep the register live-ins contiguous at the head of the block.
  // A scalar argument may first be read after a packed one.
  // Read the parameter directly. A synthetic register COPY would be
  // counted as a 128-bit result when the argument arrives in r3.
  const auto Start =
      std::stable_partition(Ops.begin(), End, [&](const MedOp &Op) {
        const auto I = position(Op.Output.RegOff);
        return I >= Func.Params.size() || !Packed.test(I);
      });
  for (auto &Op : llvm::make_range(Start, End)) {
    const auto Reg = Op.Output.RegOff;
    const auto I = position(Reg);
    const auto LaneOffset = Reg - word(kFirstArgument + I);
    Op.Opcode = NdOp::SUBBYTES;
    Op.Inputs[0] = Func.Params[I];
    Op.Inputs[0].Kind = MedVar::Param;
    Op.addInput(MedVar::makeConst(kQuadwordBytes - kWordBytes - LaneOffset,
                                  kWordBytes,
                                  ConstantAddressProvenance::Scalar));
  }
}

} // namespace

void recoverPackedArguments(llvm::MutableArrayRef<MedFunc> Functions) {
  // Calls still bind scalar words. A wider interface needs agreement
  // from every caller in this projection.
  llvm::DenseSet<va_t> Called;
  for (const auto &Func : Functions) {
    for (const auto &C : Func.CallInfos)
      if (!C.IsIndirect || C.TargetAddr)
        Called.insert(C.TargetAddr);
    for (const auto &B : Func.Blocks)
      for (const auto &Op : B.Ops)
        if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
             Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) &&
            Op.NumInputs && Op.Inputs[0].isConst())
          Called.insert(Op.Inputs[0].ConstVal);
  }
  for (auto &Func : Functions)
    if (!Called.contains(Func.Entry))
      recoverLeaf(Func);
}

} // namespace neverd::spu
