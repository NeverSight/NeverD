//===- NdOpLowering.cpp - NdOp lowering to HighIR statements -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// NdOp-specific lowering logic: STORE, CALL, INTRINSIC, COND_BR, BRANCH,
/// and generic-assign lowering.
///
/// See also:
///   CallArgCollection.cpp    — call-argument collection and regToArgIdx
///   NdOpReturnLowering.cpp   — RETURN value recovery
///   NdOpCallIndLowering.cpp  — INDIR_CALL target resolution and lowering
///   NdOpSwitchRecovery.cpp   — INDIR_BR / jump-table switch recovery
///   CFStructurer.cpp         — control-flow structuring and PHI copy insertion
///
//===----------------------------------------------------------------------===//

#include "AnalysisCall.h"

#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedIntrinsicOutputs.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DataSymbolBinding.h"

#include "llvm/ADT/StringExtras.h"

#include <set>

namespace neverd {

//===----------------------------------------------------------------------===//
// lowerCBranch / lowerBranch / lowerGenericAssign
//===----------------------------------------------------------------------===//

void MedToHighConverter::lowerCBranch(HighFunc &Func, const MedOp &CurOp) {
  HighStmt S;
  S.Kind = StmtKind::If;
  S.Addr = CurOp.Addr;
  if (CurOp.NumInputs >= 2) {
    S.Cond = medvarToExpr(CurOp.Inputs[1]);
    if (ExpressionObserver && S.Cond && CurOp.Addr != InvalidVA &&
        CurOp.OriginSeq >= 0)
      ExpressionObserver(CurOp, S.Cond);
    HighStmt GotoStmt;
    GotoStmt.Kind = StmtKind::Goto;
    if (CurOp.Inputs[0].isConst()) {
      if (CurMed)
        aimDirectBranch(GotoStmt, *CurMed, CurOp);
      else
        GotoStmt.GotoTarget = CurOp.Inputs[0].ConstVal;
    }
    S.Body.push_back(GotoStmt);
  }
  Func.Body.push_back(std::move(S));
}

void MedToHighConverter::lowerBranch(HighFunc &Func, const MedOp &CurOp) {
  HighStmt S;
  S.Kind = StmtKind::Goto;
  S.Addr = CurOp.Addr;
  if (CurOp.NumInputs >= 1 && CurOp.Inputs[0].isConst()) {
    if (CurMed)
      aimDirectBranch(S, *CurMed, CurOp);
    else
      S.GotoTarget = CurOp.Inputs[0].ConstVal;
  }
  Func.Body.push_back(std::move(S));
}

void aimDirectBranch(HighStmt &Goto, const MedFunc &Med, const MedOp &Branch) {
  const va_t Target = Branch.Inputs[0].ConstVal;
  if (Med.TruncatedPathAddresses.count(Target)) {
    Goto.Addr = Branch.Addr;
    Goto.GotoTarget = InvalidVA;
    Goto.LeftImageAt = Target;
    return;
  }
  Goto.GotoTarget = Target;
}

void MedToHighConverter::lowerGenericAssign(HighFunc &Func, const MedOp &CurOp,
                                            const VarKeySet &PhiArgVars) {
  if (CurOp.Output.Id < 0 || CurOp.Output.Size == 0)
    return;
  auto Key = varKey(CurOp.Output);
  auto UIt = UseCount.find(Key);
  bool MultiUse = UIt != UseCount.end() && UIt->second > 1;
  bool IsCallResult = CallOutputs.count(Key) > 0;
  bool FeedsPhi = PhiArgVars.count(Key) > 0;
  bool HasMemoryEffect =
      CurOp.Opcode == NdOp::LOAD ||
      CurOp.RegistrationRoot ==
          MedOp::RegistrationRootKind::CallbackStackPointer ||
      CurOp.RegistrationRoot ==
          MedOp::RegistrationRootKind::RestoredCallbackStackPointer ||
      CurOp.MemoryOrdering != NdMemoryOrdering::None ||
      CurOp.MemoryAddressSpace != NdMemoryAddressSpace::Default;
  if (!MultiUse && !IsCallResult && !FeedsPhi && !HasMemoryEffect)
    return;
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.Addr = CurOp.Addr;
  S.Dst = HighExpr::makeVar(CurOp.Output);
  S.Val = medOpToExpr(CurOp);
  S.KeepsName = S.Val && S.Val->Kind == ExprKind::EntryRegister;
  Func.Body.push_back(std::move(S));
}

//===----------------------------------------------------------------------===//
// lowerStore
//===----------------------------------------------------------------------===//

void MedToHighConverter::lowerStore(HighFunc &Func, const MedOp &CurOp) {
  HighStmt S;
  S.Kind = StmtKind::Store;
  S.Addr = CurOp.Addr;
  S.MemoryOrdering = CurOp.MemoryOrdering;
  S.MemoryAddressSpace = CurOp.MemoryAddressSpace;
  if (CurOp.NumInputs >= 2) {
    S.StoreAddr =
        sourcePointerOperand(CurOp, memoryAddressExpr(CurOp.Inputs[0]));

    const auto ValKey = varKey(CurOp.Inputs[1]);
    if (ReturnProtectionAddressReads.contains(&CurOp)) {
      auto Frame = HighExpr::makeCall(
          "__builtin_frame_address", 0,
          {HighExpr::makeConst(0, 4, ConstantAddressProvenance::Scalar)});
      Frame->Type = NdType::makePtr(NdType::makeVoid());
      S.StoreVal = std::make_shared<HighExpr>();
      S.StoreVal->Kind = ExprKind::Cast;
      S.StoreVal->Type = S.StoreVal->CastTo =
          NdType::makeInt(CurOp.Inputs[1].Size, false);
      S.StoreVal->Operands.push_back(std::move(Frame));
    } else if (CallOutputs.count(ValKey))
      S.StoreVal = HighExpr::makeVar(CurOp.Inputs[1]);
    else
      S.StoreVal = medvarToExpr(CurOp.Inputs[1]);
  }
  Func.Body.push_back(std::move(S));
}

//===----------------------------------------------------------------------===//
// lowerCall
//===----------------------------------------------------------------------===//

void MedToHighConverter::lowerCall(HighFunc &Func, const MedBlock &CurBlock,
                                   const MedOp &CurOp) {
  if (high_detail::appendAnalysisX87Call(Func, CurOp, [&](const MedVar &Value) {
        return medvarToExpr(Value);
      }))
    return;
  va_t Target = 0;
  if (CurOp.NumInputs >= 1 && CurOp.Inputs[0].isConst())
    Target = CurOp.Inputs[0].ConstVal;
  // The stub of a symbol the image defines itself, `g@plt`, jumps through the
  // slot the loader starts at that routine: the call reaches the routine, by
  // the name the slot is bound by (__lttf2 and __letf2 may name one routine).
  std::string Callee;
  if (Image && Target)
    if (const Import *Imp = Image->findImportStubAt(Target))
      if (const std::optional<va_t> Own = ownRoutineOfImport(*Image, *Imp)) {
        Target = *Own;
        Callee = Imp->Name;
      }
  if (Callee.empty())
    Callee = calleeDisplayName(Target);

  size_t CallIdx = 0;
  for (size_t K = 0; K < CurBlock.Ops.size(); ++K) {
    if (&CurBlock.Ops[K] == &CurOp) {
      CallIdx = K;
      break;
    }
  }
  auto Args = collectCallArgs(CurBlock, CallIdx);
  if (Callee == "___error")
    Args.clear();
  // An image linked at a fixed address relocates no immediate, so a string
  // argument arrives as a plain number.  A parameter the callee reads as a C
  // string makes it the address of that string.
  if (Image && Image->LoadsAtLinkAddress && !CurOp.SourceCallHint)
    for (size_t K = 0; K < Args.size(); ++K) {
      ExprPtr &Arg = Args[K];
      HighExpr *Constant = Arg.get();
      while (Constant && Constant->Operands.size() == 1 &&
             (Constant->Kind == ExprKind::Cast ||
              (Constant->Kind == ExprKind::UnaryOp &&
               Constant->Op == NdOp::INT_ZEXT)))
        Constant = Constant->Operands[0].get();
      if (!Constant || Constant->Kind != ExprKind::Const ||
          (Constant->ConstProvenance != ConstantAddressProvenance::Scalar &&
           Constant->ConstProvenance != ConstantAddressProvenance::Unknown) ||
          !libc::isCStringParameter(Callee, static_cast<unsigned>(K)))
        continue;
      const Segment *Seg = Image->getSegmentFor(Constant->ConstVal);
      if (!Seg || Seg->isExecutable())
        continue;
      Arg = HighExpr::makeConst(Constant->ConstVal,
                                Arg->Type        ? Arg->Type->Size
                                : Constant->Type ? Constant->Type->Size
                                                 : 8,
                                ConstantAddressProvenance::DataAddress);
    }
  auto CallExpr = HighExpr::makeCall(Callee, Target, std::move(Args));
  CallExpr->CallSiteAddr = CurOp.Addr;
  CallExpr->IsTailCall = CurOp.IsTailCall;
  CallExpr->SourceCallHint = CurOp.SourceCallHint;
  CallExpr->VariadicVectorCount = CurOp.VariadicVectorCount;
  if (CurMed)
    if (const auto *Info = CurMed->findCall(CurBlock.Id, CallIdx)) {
      CallExpr->SourceCalleeType = Info->SourceCalleeType;
      CallExpr->DenseIntegerStackArguments =
          hasDenseIntegerCallStack(*Info, CallExpr->Operands.size());
      CallExpr->IndirectResultArgument =
          Info->IndirectResultArgument &&
          CallExpr->Operands.size() == Info->Args.size();
    }
  if (auto Signature = boundFloatingCallArguments(
          CurOp, TargetArch,
          Image ? Image->abiFormat() : BinaryFormat::Unknown))
    CallExpr->FloatingCallSignature =
        std::make_shared<FloatingCallArguments>(std::move(*Signature));
  else if ((CurOp.CalleeFloatReturnBytes || CurOp.RegisterReturnFields) &&
           CurMed)
    if (const auto *Info = CurMed->findCall(CurBlock.Id, CallIdx))
      if (auto Signature = recoveredFloatingCallArguments(
              CurOp, *Info, TargetArch,
              Image ? Image->abiFormat() : BinaryFormat::Unknown))
        CallExpr->FloatingCallSignature =
            std::make_shared<FloatingCallArguments>(std::move(*Signature));
  CallExpr->Win64WordPairCall = isWin64WordPairCall(
      CurOp, TargetArch, Image ? Image->abiFormat() : BinaryFormat::Unknown);
  // ARM64 uses X0:X1 for a proven two-word integer result. PDB line
  // tables can describe such a Rust call as void with no arguments.
  if (TargetArch == Arch::AArch64 && Image && Image->isCOFF() &&
      CurOp.Opcode == NdOp::CALL && CurOp.RegisterReturnFields &&
      isWholeIntegerReturnPair(*CurOp.RegisterReturnFields,
                               getTargetRegInfo(TargetArch)) &&
      CurOp.RegisterContract == CallRegisterContract::Platform &&
      !CurOp.SourceCallHint && !CurOp.ScalarCallSignature &&
      !CallExpr->SourceCalleeType && !CallExpr->IndirectResultArgument &&
      CallExpr->Operands.size() == 1 && CallExpr->Operands.front() &&
      !CallExpr->FloatingCallSignature &&
      (!CallExpr->Operands.front()->Type ||
       CallExpr->Operands.front()->Type->Kind == NdTypeKind::Ptr ||
       (CallExpr->Operands.front()->Type->Kind == NdTypeKind::Int &&
        CallExpr->Operands.front()->Type->Size <= sizeof(uint64_t))))
    CallExpr->Win64WordPairCall = true;
  CallExpr->DoesNotReturn = CurOp.DoesNotReturn;
  const bool X87Result =
      CurOp.Output.Kind == MedVar::Reg && CurOp.Output.Size == 10 &&
      getTargetRegInfo(TargetArch).isX87StackReg(CurOp.Output.RegOff);
  if (CurOp.Output.Size || CurOp.SourceCallHint || X87Result ||
      CurOp.CalleeFloatReturnBytes || CallExpr->FloatingCallSignature)
    CallExpr->Type =
        CallExpr->SourceCalleeType &&
                !(CurOp.SourceCallHint &&
                  sourceCallRetainsResultStorage(*CurOp.SourceCallHint))
            ? CallExpr->SourceCalleeType->RetType
            : sourceCallResultType(CurOp);
  if (ExpressionObserver && CurOp.Addr != InvalidVA && CurOp.OriginSeq >= 0)
    ExpressionObserver(CurOp, CallExpr);

  if (CurOp.Output.Id >= 0 && CurOp.Output.Size > 0) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = CurOp.Addr;
    const bool SourceFloat = SourceFloatCallValues.count(varKey(CurOp.Output));
    S.Dst = HighExpr::makeVar(
        CurOp.Output, SourceFloat || (CallExpr->Type && CallExpr->Type->Kind ==
                                                            NdTypeKind::Struct)
                          ? CallExpr->Type
                          : nullptr);
    // All machine consumers read the x87 carrier as eighty raw bits. Keep
    // that representation at the assignment boundary, including when a
    // later pass inlines the call into an arithmetic operand or return.
    S.Val = CallExpr;
    if (X87Result && !SourceFloat) {
      if (CallExpr->Type && CallExpr->Type->Size != CurOp.Output.Size) {
        S.Val = HighExpr::makeUnary(NdOp::FLOAT_FLOAT2FLOAT, S.Val);
        S.Val->Type = NdType::makeFloat(CurOp.Output.Size);
      }
      S.Val = HighExpr::makeBitCast(S.Val,
                                    NdType::makeInt(CurOp.Output.Size, false));
    }
    Func.Body.push_back(std::move(S));
  } else {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.Addr = CurOp.Addr;
    S.CallExpr = CallExpr;
    Func.Body.push_back(std::move(S));
  }
}

//===----------------------------------------------------------------------===//
// lowerIntrinsic
//===----------------------------------------------------------------------===//

void MedToHighConverter::lowerIntrinsic(HighFunc &Func,
                                        const MedBlock &CurBlock,
                                        const MedOp &CurOp, size_t OpIdx) {
  if (ReturnProtectionAddressReads.contains(&CurOp)) {
    MedOp Read;
    Read.Opcode = NdOp::LOAD;
    Read.Output = CurOp.Output;
    Read.ReturnAddressRead = true;
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = CurOp.Addr;
    S.Dst = HighExpr::makeVar(CurOp.Output);
    S.Val = medOpToExprImpl(Read);
    Func.Body.push_back(std::move(S));
    return;
  }
  Intrinsic IID = Intrinsic::None;
  if (CurOp.NumInputs >= 1 && CurOp.Inputs[0].isConst())
    IID = static_cast<Intrinsic>(CurOp.Inputs[0].ConstVal);
  const std::optional<uint64_t> Code =
      CurOp.NumInputs >= 2 && CurOp.Inputs[1].isConst()
          ? std::optional<uint64_t>(CurOp.Inputs[1].ConstVal)
          : std::nullopt;
  const char *CName = intrinsicCName(IID, Code);
  std::string Name = CName ? CName : intrinsicName(CurOp);
  if (Name.empty())
    Name = "unknown_intrinsic";
  std::vector<ExprPtr> CoArgs;
  for (uint8_t AI = 1; AI < CurOp.NumInputs; ++AI)
    CoArgs.push_back(medvarToExpr(CurOp.Inputs[AI]));
  auto CallExpr = HighExpr::makeCall(Name, 0, std::move(CoArgs));
  CallExpr->IntrinsicId = IID;
  CallExpr->DoesNotReturn = CurOp.DoesNotReturn;
  CallExpr->MemoryOrdering = CurOp.MemoryOrdering;
  CallExpr->MemoryAddressSpace = CurOp.MemoryAddressSpace;
  // A terminating instruction has no observable return value, even when
  // the generic intrinsic carrier contains a synthetic output temporary.
  const bool Terminates =
      CurOp.DoesNotReturn || isUnconditionalTrapIntrinsic(IID, Code);
  const bool HasResult = CurOp.Output.Size > 0 && !Terminates;
  if (HasResult)
    CallExpr->Type = NdType::makeInt(CurOp.Output.Size, false);
  else
    CallExpr->Type = NdType::makeVoid();

  uint8_t NumOut = intrinsicOutputCount(IID);
  if (NumOut > 0) {
    std::vector<MedVar> CoOutputs;
    for (const MedIntrinsicOutputBinding &Binding :
         collectMedIntrinsicOutputBindings(CurBlock, OpIdx, NumOut)) {
      CoOutputs.push_back(Binding.Source);
      // The intrinsic defines Source. Its following COPY defines another
      // value and must be lowered before ordinary source copy propagation.
    }
    CallExpr->IntrinsicOutputs = std::move(CoOutputs);
  }

  if (CurOp.Output.Id >= 0 && HasResult) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = CurOp.Addr;
    S.Dst = HighExpr::makeVar(CurOp.Output);
    S.Val = CallExpr;
    Func.Body.push_back(std::move(S));
  } else {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.Addr = CurOp.Addr;
    S.CallExpr = CallExpr;
    Func.Body.push_back(std::move(S));
  }
}

} // namespace neverd
