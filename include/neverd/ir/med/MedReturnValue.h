//===- MedReturnValue.h - Reaching return values ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared return-value selection for ABI proof and source/LLVM lowering.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDRETURNVALUE_H
#define NEVERD_IR_MED_MEDRETURNVALUE_H

#include "neverd/ir/FloatConversion.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"

namespace neverd {

inline bool isWholeIntegerReturnPair(llvm::ArrayRef<MedReturnReg> Fields,
                                     const TargetRegInfo &TRI) {
  const uint64_t Second = secondIntegerResultRegister(TRI);
  return Second && Fields.size() == 2 && !Fields[0].IsFP && !Fields[1].IsFP &&
         Fields[0].RegOff == TRI.IntReturnReg && Fields[1].RegOff == Second &&
         Fields[0].Size == TRI.PointerSize && Fields[1].Size == TRI.PointerSize;
}

/// The bounded callee summary places its only input word in RCX, with
/// no vector or stack inputs. Analyst, variadic and non-platform calls
/// retain their own contracts.
inline bool hasSingleWin64WordArgument(const MedOp &Call) {
  return Call.Opcode == NdOp::CALL && Call.NumInputs == 2 &&
         Call.Inputs[0].isConst() && Call.Inputs[1].Size == sizeof(uint64_t) &&
         Call.RegisterContract == CallRegisterContract::Platform &&
         !Call.SourceCallHint && !Call.ScalarCallSignature &&
         Call.CalleeRegisterArgs == 1 && Call.CalleeVectorArgs == 0 &&
         Call.CalleeStackArgs == 0 && Call.CalleeVariadicFrom < 0 &&
         Call.CalleeVariadicRegisterFrom < 0;
}

/// A native x64 Windows function called with a word in RCX, whose proven
/// result occupies RAX and RDX. Clang's swiftcall carrier for this exact
/// scalar signature uses those registers and the Win64 home area.
inline bool isWin64WordPairCall(const MedOp &Call, Arch A, BinaryFormat F) {
  return A == Arch::X64 && F == BinaryFormat::COFF &&
         hasSingleWin64WordArgument(Call) && Call.RegisterReturnFields &&
         isWholeIntegerReturnPair(*Call.RegisterReturnFields,
                                  getTargetRegInfo(A));
}

/// The whole register's join supplies an aggregate return field. Narrow
/// read views may coexist in any order, but do not replace the other bytes.
/// The caller checks the field width and incoming definitions separately.
inline const PhiNode *aggregateReturnPhi(const MedBlock &Block,
                                         uint64_t RegOff) {
  const PhiNode *Whole = nullptr;
  for (const PhiNode &Phi : Block.Phis)
    if (Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == RegOff &&
        Phi.Output.Size && (!Whole || Phi.Output.Size > Whole->Output.Size))
      Whole = &Phi;
  return Whole;
}

/// On i386 a final FLD may leave the result in any physical stack slot.
/// Some RETs still name the default integer register. Only accept an exact
/// widening into the last slot, optionally followed by a stack adjustment.
/// A later pop, call, or another write ends the proof.
inline const MedVar *implicitX87LoadResult(const MedFunc &Func,
                                           const MedBlock &Block,
                                           const MedOp &Return, Arch A) {
  const auto &TRI = getTargetRegInfo(A);
  if (!Func.FPReturnViaX87 || Func.ExplicitX87ReturnValue ||
      Func.ConsumesX87Argument || !TRI.ReturnsFPInX87 || !Func.ReturnType ||
      Func.ReturnType->Kind != NdTypeKind::Float || Block.Ops.empty() ||
      &Block.Ops.back() != &Return || Return.Opcode != NdOp::RETURN ||
      Return.NumInputs != 1 || Return.Inputs[0].Kind != MedVar::Reg ||
      Return.Inputs[0].RegOff != TRI.IntReturnReg ||
      Return.Inputs[0].Size != TRI.PointerSize)
    return nullptr;

  auto It = Block.Ops.rbegin() + 1;
  auto IsSP = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer &&
           V.Size == TRI.PointerSize;
  };
  if (It != Block.Ops.rend() && It->Opcode == NdOp::INT_ADD &&
      It->NumInputs == 2 && IsSP(It->Output) && IsSP(It->Inputs[0]) &&
      It->Inputs[1].isConst())
    ++It;
  if (It == Block.Ops.rend() || It->Opcode != NdOp::COPY ||
      It->Output.Kind != MedVar::Reg ||
      !TRI.isX87ReturnReg(It->Output.RegOff) || It->NumInputs != 1 ||
      It->Inputs[0].Kind != MedVar::Temp ||
      It->Inputs[0].Size != It->Output.Size)
    return nullptr;
  const MedOp &Write = *It++;
  if (It == Block.Ops.rend() || It->Opcode != NdOp::FLOAT_FLOAT2FLOAT ||
      It->NumInputs != 1 || It->Addr != Write.Addr ||
      It->Output != Write.Inputs[0] || It->Output.Size != Write.Output.Size ||
      It->Inputs[0].Size != Func.ReturnType->Size ||
      It->Inputs[0].Size >= It->Output.Size ||
      !isX87PrecisionConversion(A, It->Inputs[0].Size, It->Output.Size))
    return nullptr;
  return &Write.Output;
}

/// An explicit return operand covers the required register view. Its reaching
/// definition and any narrower physical-register reconstruction remain the
/// caller's responsibility.
inline bool hasExplicitIntegerReturnValue(const MedOp &Return, Arch TheArch,
                                          uint16_t ReturnSize) {
  return Return.Opcode == NdOp::RETURN && Return.NumInputs == 1 &&
         !Return.Inputs.empty() &&
         getTargetRegInfo(TheArch).ReturnOperandIsValue && ReturnSize != 0 &&
         Return.Inputs[0].Size >= ReturnSize;
}

/// Copy propagation can replace a return register with another register, a
/// parameter or constant, or assemble overlapping writes into a temporary.
/// That complete reaching value precedes physical return-register views,
/// including a later narrow read projection. A narrow value still needs ABI
/// reconstruction, as does a value still naming the physical return register.
inline bool hasPropagatedIntegerReturnValue(const MedOp &Return, Arch TheArch,
                                            uint16_t ReturnSize) {
  if (!hasExplicitIntegerReturnValue(Return, TheArch, ReturnSize))
    return false;
  const auto &Value = Return.Inputs[0];
  const auto &TRI = getTargetRegInfo(TheArch);
  return Value.isConst() ||
         (Value.Id >= 0 &&
          (Value.Kind == MedVar::Temp || Value.Kind == MedVar::Param ||
           (Value.Kind == MedVar::Reg && Value.RegOff != TRI.IntReturnReg &&
            !TRI.isReturnControlReg(Value.RegOff))));
}

inline bool hasPropagatedIntegerReturnWord(const MedOp &Return, Arch TheArch) {
  const auto Word = getTargetRegInfo(TheArch).integerReturnWordBytes();
  return hasPropagatedIntegerReturnValue(Return, TheArch, Word) &&
         Return.Inputs[0].Size == Word;
}

/// A front end can fold away the first register write of an integer
/// pair while keeping its value as the single RETURN operand. This
/// operand must cover exactly one carrier, not a subregister or a whole
/// aggregate. The other register still needs its own reaching definition.
inline bool hasPropagatedFirstPairWord(const MedOp &Return, Arch TheArch,
                                       llvm::ArrayRef<MedReturnReg> Fields) {
  return isWholeIntegerReturnPair(Fields, getTargetRegInfo(TheArch)) &&
         hasPropagatedIntegerReturnValue(Return, TheArch,
                                         Fields.front().Size) &&
         Return.Inputs[0].Size == Fields.front().Size;
}

} // namespace neverd

#endif
