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
#include "HighEntryStackOffsets.h"

#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedIntrinsicOutputs.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/MedSetjmpFrame.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86LinuxFormat.h"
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

// AAPCS64 specifies only the low bytes of a narrow argument. A compiler
// may nevertheless spill Wn whole and mask each reload. Never evaluate
// the unspecified suffix just to write such a private slot. This is not
// an ABI extension: the proof applies only to this store, not to Wn.
static bool readsOnlySpillPrefix(const MedFunc &Func, const MedOp &Store,
                                 unsigned Prefix,
                                 detail::HighEntryStackOffsets &Frame) {
  const auto &Slot = Store.Inputs[0];
  const auto Width = Store.Inputs[1].Size;
  if (Width != 4 || !Prefix || Prefix >= Width || Func.SkippedSSA ||
      !Func.CompleteLiftCoverage || Func.AnalystStackFrame ||
      !Func.UnsafeIndirectBranchAddresses.empty() ||
      medLeavesOtherRegisters(Func) ||
      !Frame.inPrivateFrame(Slot, Width, Func.FrameSize))
    return false;

  const auto escapes = [&](const MedVar &V) {
    return Frame.isFrameAddress(V) && Frame.mayOverlap(V, 1, Slot, Width);
  };
  llvm::SmallVector<const MedOp *, 4> Reloads;
  size_t Definitions = 0;
  for (const auto &Block : Func.Blocks) {
    const size_t Count = Block.Phis.size() + Block.Ops.size();
    if (!Frame.spendSpillWork(1 + Count))
      return false;
    Definitions += Count;
    for (const auto &Phi : Block.Phis)
      if (!Frame.isFrameAddress(Phi.Output) &&
          llvm::any_of(Phi.Args,
                       [&](const auto &Arm) { return escapes(Arm.second); }))
        return false;
    for (const auto &Op : Block.Ops) {
      if (Op.Dead || &Op == &Store)
        continue;
      if (Op.Output.Kind == MedVar::Reg && escapes(Op.Output))
        return false;
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
        if (Op.Opcode == NdOp::STORE && escapes(Op.Inputs[1]))
          return false;
        const auto &Address = Op.Inputs[0];
        const unsigned Bytes =
            Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
        if (!Frame.isFrameAddress(Address) ||
            !Frame.mayOverlap(Address, Bytes, Slot, Width))
          continue;
        if (Op.Opcode != NdOp::LOAD || Bytes != Width ||
            Frame.offsetFrom(Address, Slot) != 0 ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        Reloads.push_back(&Op);
        continue;
      }
      for (unsigned K = 0; K < Op.NumInputs; ++K) {
        const auto &V = Op.Inputs[K];
        if (escapes(V) ||
            (K == 0 && Op.MemoryOrdering != NdMemoryOrdering::None &&
             Frame.isFrameAddress(V) &&
             Frame.mayOverlap(V, Op.Output.Size, Slot, Width)) ||
            ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
             Frame.isFrameAddress(V) && !Frame.isFrameAddress(Op.Output)))
          return false;
      }
    }
  }
  if (Reloads.empty())
    return false;
  MedByteDemand Demand(getTargetRegInfo(Arch::AArch64), false);
  Demand.reserve(Definitions);
  for (const auto &Call : Func.CallInfos)
    for (const auto &Arg : Call.Args) {
      if (!Frame.spendSpillWork(1) || escapes(Arg))
        return false;
      Demand.need(Arg, medBytesOf(Arg));
    }
  for (const auto &Block : Func.Blocks) {
    for (const auto &Phi : Block.Phis)
      Demand.define(Phi);
    for (const auto &Op : Block.Ops)
      Demand.define(Op);
  }
  Demand.settle();
  return llvm::all_of(Reloads, [&](const MedOp *Reload) {
    return !(Demand.bytesRead(Reload->Output) >> Prefix);
  });
}

void MedToHighConverter::lowerStore(HighFunc &Func, const MedOp &CurOp) {
  HighStmt S;
  S.Kind = StmtKind::Store;
  S.Addr = CurOp.Addr;
  S.MemoryOrdering = CurOp.MemoryOrdering;
  S.MemoryAddressSpace = CurOp.MemoryAddressSpace;
  S.ObservedStore = CurOp.SourceObserved;
  if (CurOp.NumInputs >= 2) {
    S.StoreAddr =
        sourcePointerOperand(CurOp, memoryAddressExpr(CurOp.Inputs[0]));

    const auto ValKey = varKey(CurOp.Inputs[1]);
    if (ReturnProtectionAddressReads.contains(&CurOp) ||
        (Image && CurMed && publishesX86LinuxFrame(*Image, *CurMed, CurOp))) {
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
    const auto &Value = S.StoreVal;
    if (TargetArch == Arch::AArch64 && Image && Image->AArch64LinuxKernel &&
        CurMed && CurMed->SourceParametersBound && CurMed->SourceTypeHint &&
        CurOp.MemoryOrdering == NdMemoryOrdering::None &&
        CurOp.MemoryAddressSpace == NdMemoryAddressSpace::Default && Value &&
        Value->Kind == ExprKind::BinOp && Value->Op == NdOp::CONCAT &&
        Value->Operands.size() == 2 &&
        Value->Operands[0]->Kind == ExprKind::Undef &&
        Value->Operands[1]->Kind == ExprKind::Var &&
        Value->Operands[1]->Var.Kind == MedVar::Param) {
      indexMedDefinitions();
      const auto &Low = Value->Operands[1];
      if (Low->Type && Low->Type->Kind == NdTypeKind::Int &&
          readsOnlySpillPrefix(*CurMed, CurOp, Low->Type->Size,
                               *EntryStackOffsets)) {
        auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Low);
        Extended->Type = Value->Type;
        S.StoreVal = std::move(Extended);
      }
    }
  }
  Func.Body.push_back(std::move(S));
}

//===----------------------------------------------------------------------===//
// lowerCall
//===----------------------------------------------------------------------===//

/// The EstablisherFrame of the C function itself, as an integer.
static ExprPtr establisherFrameExpr(Arch TheArch) {
  std::vector<ExprPtr> Depth;
  if (TheArch == Arch::X64)
    Depth.push_back(
        HighExpr::makeConst(0, 4, ConstantAddressProvenance::Scalar));
  auto Frame = HighExpr::makeCall(establisherFrameBuiltin(TheArch).str(), 0,
                                  std::move(Depth));
  Frame->Type = NdType::makePtr(NdType::makeVoid());
  auto Value = std::make_shared<HighExpr>();
  Value->Kind = ExprKind::Cast;
  Value->Type = Value->CastTo =
      NdType::makeInt(getTargetRegInfo(TheArch).PointerSize, false);
  Value->Operands.push_back(std::move(Frame));
  return Value;
}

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
  // longjmp unwinds to the frame setjmp keeps, which is the one this C
  // function runs in, not the original's.
  const auto *Info = CurMed ? CurMed->findCall(CurBlock.Id, CallIdx) : nullptr;
  if (Image && Info && Args.size() > kSetjmpFrameArgument &&
      Info->Args.size() == Args.size() &&
      passesEstablisherFrame(*Image, *CurMed, CurOp,
                             Info->Args[kSetjmpFrameArgument]))
    Args[kSetjmpFrameArgument] = establisherFrameExpr(TargetArch);
  // An image linked at a fixed address relocates no immediate, so a string
  // argument arrives as a plain number.  A parameter the callee reads as a C
  // string makes it the address of that string.
  // A direct formatted call may take the exact-operand path without a
  // module ABI scan. Its validated format still names image data.
  // A format that also consumes stack arguments may not fit the
  // exact-register path. Its fixed prefix and result are still known.
  const auto *Logger = !CurOp.SourceCallHint && !CurOp.IntegerCallSignature &&
                               !CurOp.ScalarCallSignature
                           ? x86LinuxLogger(Image, Target)
                           : nullptr;
  // A clear pointer bit is inconclusive at a join of different formats.
  // Only a single checked, constant format proves a numeric conversion.
  const bool FixedFormat =
      Logger && CurOp.ExactArguments &&
      ((CurOp.ExactPointerInputs >> Logger->formatIndex()) & 1) &&
      CurOp.Inputs[1 + Logger->formatIndex()].isConst();
  if (Image && (Image->LoadsAtLinkAddress || Logger) && !CurOp.SourceCallHint)
    for (size_t K = 0; K < Args.size(); ++K) {
      // A variadic pointer can be a zero-extended immediate too. Only
      // use the carrier mask when all reaching formats agreed on it.
      const bool PointerTail = Logger && K >= Logger->FixedCount &&
                               CurOp.ExactArguments && K < 64 &&
                               ((CurOp.ExactPointerInputs >> K) & 1);
      ExprPtr &Arg = Args[K];
      HighExpr *Constant = Arg.get();
      // The same bits may be passed to both %s and %lx. The latter
      // prints the link-time word, not the address of a new C literal.
      if (FixedFormat && K >= Logger->FixedCount && K < 64 && !PointerTail &&
          Constant && Constant->Kind == ExprKind::Const &&
          Constant->ConstProvenance == ConstantAddressProvenance::Unknown) {
        Constant->ConstProvenance = ConstantAddressProvenance::Scalar;
        continue;
      }
      while (Constant && Constant->Operands.size() == 1 &&
             (Constant->Kind == ExprKind::Cast ||
              (Constant->Kind == ExprKind::UnaryOp &&
               Constant->Op == NdOp::INT_ZEXT)))
        Constant = Constant->Operands[0].get();
      if (!Constant || Constant->Kind != ExprKind::Const ||
          (Constant->ConstProvenance != ConstantAddressProvenance::Scalar &&
           Constant->ConstProvenance != ConstantAddressProvenance::Unknown) ||
          !(Logger
                ? K == Logger->formatIndex() || PointerTail
                : libc::isCStringParameter(Callee, static_cast<unsigned>(K))))
        continue;
      // A kernel can map its per-CPU template at VA zero. An omitted
      // format is not an address in that template, even if a different
      // function in this translation unit materializes the mapping.
      if (Logger && K == Logger->formatIndex() &&
          x86LinuxNullMessage(Logger, Constant->ConstVal)) {
        Constant->ConstProvenance = ConstantAddressProvenance::Scalar;
        continue;
      }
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
  CallExpr->IsLocalUnwind =
      Image && Target && isLowSEHLocalUnwindCallee(*Image, Target);
  CallExpr->SourceCallHint = CurOp.SourceCallHint;
  if (!CallExpr->IsIndirectCall &&
      (TargetArch == Arch::X86 || TargetArch == Arch::X64)) {
    const auto Count = CallExpr->Operands.size();
    if (TargetArch == Arch::X86) {
      CallExpr->I386Regparm = i386LinuxWordRegparm(Image, CurOp, Count, Info);
      CallExpr->I386ECXArgument = i386LinuxECXArgument(Image, CurOp, Count);
    }
    CallExpr->X86LinuxRegisterHelper =
        !Callee.empty() &&
        x86LinuxRegisterHelperName(Image, CurOp, Count, Callee) == Callee;
  }
  CallExpr->VariadicVectorCount = CurOp.VariadicVectorCount;
  if (Info) {
    CallExpr->SourceCalleeType = Info->SourceCalleeType;
    CallExpr->DenseIntegerStackArguments =
        hasDenseIntegerCallStack(*Info, CallExpr->Operands.size());
    CallExpr->IndirectResultArgument =
        Info->IndirectResultArgument &&
        CallExpr->Operands.size() == Info->Args.size();
  }
  // A selected direct caller need not have a module call summary.
  // Preserve the checked declaration and its exact carrier widths.
  if (Image && !CallExpr->SourceCalleeType && CurOp.IntegerCallSignature &&
      CallExpr->Operands.size() ==
          CurOp.IntegerCallSignature->Parameters.size() &&
      isX86LinuxBoundVoidHelper(*Image, CurOp))
    CallExpr->SourceCalleeType = x86LinuxVoidType(*CurOp.IntegerCallSignature);
  if (Logger && !CallExpr->SourceCalleeType &&
      CallExpr->Operands.size() >= Logger->FixedCount)
    CallExpr->SourceCalleeType =
        x86LinuxLoggerType(*Logger, Image->getPointerSize());
  if (auto Signature = boundFloatingCallArguments(
          CurOp, TargetArch,
          Image ? Image->abiFormat() : BinaryFormat::Unknown))
    CallExpr->FloatingCallSignature =
        std::make_shared<FloatingCallArguments>(std::move(*Signature));
  else if ((CurOp.CalleeFloatReturnBytes || CurOp.RegisterReturnFields) && Info)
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
    // A bound word result names W0, even if its C declaration is signed.
    // The machine assignment writes X0; leave a later SXTW to the caller
    // instead of sign-extending implicitly at the C assignment or return.
    if (TargetArch == Arch::AArch64 && CurOp.Output.Kind == MedVar::Reg &&
        CurOp.Output.RegOff == getTargetRegInfo(TargetArch).IntReturnReg &&
        CurOp.Output.Size == sizeof(uint64_t) && CallExpr->SourceCalleeType &&
        CallExpr->Type && CallExpr->Type->Kind == NdTypeKind::Int &&
        CallExpr->Type->Size == sizeof(uint32_t)) {
      S.Val = HighExpr::makeUnary(NdOp::INT_ZEXT, S.Val);
      S.Val->Type = NdType::makeInt(CurOp.Output.Size, false);
    }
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
                                        const MedOp &CurOp, size_t OpIdx,
                                        uint32_t DispatchBytes) {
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
  const bool WordStack = CurMed && hasMIPS32BitAddressIn64BitGPR(TargetArch);
  if (WordStack && IID == Intrinsic::MIPSRequireWord && !CurOp.DoesNotReturn &&
      mipsScalarMedShapeIsValid(CurOp, TargetArch)) {
    // The n32 entry SP and a sign-extended word adjustment already meet
    // the ADDIU precondition. An arbitrary addition to SP need not do so.
    const MedVar &V = CurOp.Inputs[1];
    indexMedDefinitions();
    if (EntryStackOffsets->wordStackOffset(V)) {
      const auto *Def = uniqueMedDefinition(V);
      if (isSyntheticEntryStackPointer(V, Func, TargetArch) ||
          (Def && Def->Opcode == NdOp::INT_SEXT && Def->NumInputs == 1 &&
           Def->Inputs[0].Size == 4))
        return;
    }
  }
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
    CoArgs.push_back(WordStack && IID == Intrinsic::RequireAligned && AI == 1
                         ? memoryAddressExpr(CurOp.Inputs[AI], false)
                         : medvarToExpr(CurOp.Inputs[AI]));
  auto CallExpr = HighExpr::makeCall(Name, 0, std::move(CoArgs));
  CallExpr->IntrinsicId = IID;
  CallExpr->AArch64DispatchBytes = DispatchBytes;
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
