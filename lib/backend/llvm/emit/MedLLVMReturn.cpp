//===- MedLLVMReturn.cpp - RETURN lowering ----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// RETURN lowering: return-register recovery, 32-bit register-pair splicing,
/// and by-value struct assembly.
///
//===----------------------------------------------------------------------===//

#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/llvm/LLVMSourceSEHFilter.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"

#define DEBUG_TYPE "neverd-med-llvm-return"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/X86/X86RegistrationCallback.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"

#include <set>
#include <vector>

namespace neverd {

//===----------------------------------------------------------------------===//
// RETURN -- return-value recovery and materialization
//===----------------------------------------------------------------------===//

void MedLLVMEmitter::markCxxContinuationReturn(const MedOp &Op, int BlockId,
                                               llvm::ReturnInst &Return) {
  if (!ActiveCxxContinuationPlan ||
      *ActiveCxxContinuationPlan >= CxxContinuationPlans.size())
    return;
  CxxContinuationFunctionPlan &Plan =
      CxxContinuationPlans[*ActiveCxxContinuationPlan];
  if (!Plan.PreconditionsComplete || Op.NumInputs != 1)
    return;

  std::optional<size_t> Match;
  for (size_t I = 0; I < Plan.Bindings.size(); ++I) {
    const CxxContinuationReturnBinding &Binding = Plan.Bindings[I];
    if (Binding.BlockId != BlockId || Binding.ReturnAddr != Op.Addr ||
        Binding.ReturnSeq != Op.OriginSeq ||
        !sameCxxContinuationReturnValue(Binding.ReturnValue, Op.Inputs[0]))
      continue;
    if (Match) {
      Plan.PreconditionsComplete = false;
      Return.setMetadata(
          language_eh_md::InternalCxxContinuationReturnAttachment, nullptr);
      return;
    }
    Match = I;
  }
  if (!Match)
    return;
  if (Return.getMetadata(
          language_eh_md::InternalCxxContinuationReturnAttachment)) {
    Plan.PreconditionsComplete = false;
    Return.setMetadata(language_eh_md::InternalCxxContinuationReturnAttachment,
                       nullptr);
    return;
  }

  llvm::Metadata *Operands[] = {
      llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
          llvm::Type::getInt64Ty(*Ctx), *ActiveCxxContinuationPlan)),
      llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), *Match))};
  Return.setMetadata(language_eh_md::InternalCxxContinuationReturnAttachment,
                     llvm::MDNode::get(*Ctx, Operands));
}

void MedLLVMEmitter::emitReturnOp(const MedOp &Op, llvm::IRBuilder<> &Builder,
                                  int BlockId) {
  auto *RetTy = CurFunc->getReturnType();
  // An immutable table can share a run with unrelated arrays. Its
  // original addresses survive until a consumer proves which storage
  // they name. A return can be that consumer, even behind a copy.
  const auto ReadOnlyReturn = [&](MedVar &Returned) -> llvm::Value * {
    if (!Img || !CurMedFunc || CurMedFunc->SkippedSSA ||
        usesOriginalImageStorage() || Returned.Size != Img->getPointerSize() ||
        !(RetTy->isIntegerTy(Returned.Size * 8) || RetTy->isPointerTy()))
      return nullptr;
    using Model = ConstantProvenanceSummary::ValueModel;
    const auto Source = summarizeConstantProvenance(Returned);
    if (Source.Model != Model::Address) {
      // A runtime pointer selected against a static default has mixed
      // provenance. The runtime word can stay as it is.
      // Arithmetic on it may already carry an address bias.
      if (Source.Model != Model::Mixed || Source.SawAddressFragment)
        return nullptr;
      const auto *Choice = returnedWordSource(Returned);
      if (!Choice)
        return nullptr;
      if (lookupPhi(*Choice)) {
        // Let planReturnedDataPhi see the return load of the original
        // join. Copies used for arithmetic still read the raw integer.
        if (RetTy->isIntegerTy())
          Returned = *Choice;
        return nullptr;
      }
      const MedOp *Select = lookupDef(*Choice);
      if (!Select || Select->NumInputs != 3 ||
          !selectPreservesPointerValues(*Select) ||
          addressProvenanceVarKey(Select->Output) !=
              addressProvenanceVarKey(*Choice))
        return nullptr;
      const auto &L = Select->Inputs[1];
      const auto &R = Select->Inputs[2];
      const auto FromRuntime = [&](const MedVar &Arm) {
        const auto *Word = returnedWordSource(Arm);
        return Word && isRuntimeReturnWord(*Word);
      };
      if ((FromRuntime(L) &&
           summarizeConstantProvenance(R).Model == Model::Address) ||
          (FromRuntime(R) &&
           summarizeConstantProvenance(L).Model == Model::Address))
        return tryResolveSelectMergeTable(*Choice, /*SizeHint=*/0,
                                          /*FailClosed=*/false, Builder);
      return nullptr;
    }
    MedVar V = Returned;
    std::set<const MedOp *> Seen;
    while (!V.isConst()) {
      const auto *Def = lookupDef(V);
      if (!Def || Def->Opcode == NdOp::SELECT) {
        if (Def ? selectPreservesPointerValues(*Def) : lookupPhi(V) != nullptr)
          return tryResolveSelectMergeTable(Returned, /*SizeHint=*/0,
                                            /*FailClosed=*/false, Builder);
        return nullptr;
      }
      if (addressProvenanceVarKey(Def->Output) != addressProvenanceVarKey(V) ||
          !Seen.insert(Def).second)
        return nullptr;
      if ((Def->Opcode == NdOp::INT_ADD || Def->Opcode == NdOp::INT_SUB) &&
          Def->NumInputs == 2 && V.Size == Returned.Size) {
        // The address can be on either side of an addition. Require the
        // same deferred base as for a direct return, then let the table
        // resolver check the index and keep its sign and scale.
        const auto Deferred = [&](const MedVar &Base) {
          const auto Source = summarizeConstantProvenance(Base);
          if (Source.SawAddressFragment ||
              Source.Model != ConstantProvenanceSummary::ValueModel::Address)
            return false;
          const auto ID = pureReadOnlyBaseIdentity(Base, false);
          return ID && !ID->Symbolized && !Img->isCodeAddress(ID->VA) &&
                 addrInCodePtrMirrorRun(ID->VA);
        };
        if (Deferred(Def->Inputs[0]) ||
            (Def->Opcode == NdOp::INT_ADD && Deferred(Def->Inputs[1])))
          return tryResolveIndexedGlobalPtr(V, /*SizeHint=*/0,
                                            /*FailClosed=*/false, Builder);
        // A row address or a choice of arrays need not itself have a
        // constant identity. Audit the full expression so that every base
        // and the direction of each offset survive relocation together.
        if (Def->Inputs[0].Size != V.Size || Def->Inputs[1].Size != V.Size ||
            summarizeConstantProvenance(V).SawAddressFragment)
          return nullptr;
        return tryResolveSelectMergeTable(V, /*SizeHint=*/0,
                                          /*FailClosed=*/false, Builder);
      }
      const auto From = pointerPreservingInput(*Def);
      if (!From)
        return nullptr;
      V = *From;
    }
    if (V.Provenance != ConstantAddressProvenance::Address ||
        V.Size != Returned.Size || Img->isCodeAddress(V.ConstVal) ||
        !addrInCodePtrMirrorRun(V.ConstVal))
      return nullptr;
    return tryResolveReadOnlyDataOccurrence(Returned, V.ConstVal,
                                            /*SizeHint=*/0);
  };
  auto GetReturnValue = [&](const MedVar &V) -> llvm::Value * {
    if (llvm::Value *Code =
            tryResolveCodeAddressValue(V, /*RequireCodeRole=*/false, Builder))
      return Code;
    MedVar Returned = V;
    if (llvm::Value *Sym = ReadOnlyReturn(Returned))
      return RetTy->isPointerTy() ? Sym : Builder.CreatePtrToInt(Sym, RetTy);
    return getVar(Returned, Builder);
  };
  auto GetInput = [&](uint8_t Idx) -> llvm::Value * {
    if (Idx >= Op.NumInputs)
      return llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
    return GetReturnValue(Op.Inputs[Idx]);
  };
  // A scalar floating return carried in a vector register is the register's
  // low lane.  A scalar operation merges its result into the register it
  // found (`cvtsi2sd`, `movsd xmm, xmm`), so the bytes above the lane can be
  // the register's own value at entry, which no parameter supplies, or what a
  // call left there: unknown machine state, and no part of what the function
  // returns.  The lane is read without them and the type's widening leaves
  // them zero, as an unset register reads on the native route; reading the
  // whole register would make source output fail on a value no caller
  // observes.  Bytes the body computed stay: a caller that reads past the
  // scalar makes the function return the whole register
  // (recoverPackedScalarReturnFromCallers).
  // What a register copied whole from another holds: `movapd %xmm1, %xmm0`
  // hands back what the lane was merged into.
  auto CopiedFrom = [&](const MedVar &Value) -> const MedVar & {
    const MedVar *Whole = &Value;
    for (;;) {
      const MedOp *Def =
          Whole->isConst() || lookupPhi(*Whole) ? nullptr : lookupDef(*Whole);
      if (!Def || Def->Opcode != NdOp::COPY || Def->NumInputs != 1 ||
          Def->Inputs[0].isConst() || Def->Inputs[0] == Def->Output ||
          Def->Inputs[0].Size != Whole->Size)
        return *Whole;
      Whole = &Def->Inputs[0];
    }
  };
  // Whether the bytes of \p Value from \p From on are such unknown state on
  // some way here.  No way's own bytes there are a result then, since the
  // function would return garbage on the other.
  auto UnknownFrom = [&](const MedVar &Value, uint64_t From) {
    std::vector<const MedVar *> Work{&Value};
    std::set<const PhiNode *> Joins;
    while (!Work.empty()) {
      const MedVar &Whole = CopiedFrom(*Work.back());
      Work.pop_back();
      if (Whole.isConst() || Whole.Kind != MedVar::Reg)
        continue;
      if (const PhiNode *Join = lookupPhi(Whole)) {
        if (Joins.insert(Join).second)
          for (const auto &Argument : Join->Args)
            Work.push_back(&Argument.second);
        continue;
      }
      const MedOp *Def = lookupDef(Whole);
      const bool EntryMarker = Def && Def->Opcode == NdOp::COPY &&
                               Def->NumInputs == 1 &&
                               Def->Inputs[0] == Def->Output;
      if (!Def || EntryMarker) {
        if (const MedCallClobber *Left = lookupCallClobber(Whole)) {
          if (From >= Left->PreservedPrefixSize)
            return true;
          continue;
        }
        if (Whole.SSAVer == 0 &&
            llvm::none_of(CurMedFunc->Params, [&](const MedVar &Parameter) {
              return Parameter.RegOff == Whole.RegOff;
            }))
          return true;
        continue;
      }
      // A mask over the whole register takes each byte from its own place: a
      // sign flip of the scalar leaves the rest as unknown as it was.
      if ((Def->Opcode == NdOp::INT_XOR || Def->Opcode == NdOp::INT_AND ||
           Def->Opcode == NdOp::INT_OR) &&
          Def->NumInputs == 2 && !(Def->Inputs[0] == Def->Inputs[1])) {
        Work.push_back(&Def->Inputs[0]);
        Work.push_back(&Def->Inputs[1]);
        continue;
      }
      // A later merge keeps the bytes above its own low part.
      if (Def->Opcode != NdOp::CONCAT || Def->NumInputs != 2 ||
          From < Def->Inputs[1].Size)
        continue;
      const MedOp *High = lookupDef(Def->Inputs[0]);
      if (High && High->Opcode == NdOp::SUBBYTES && High->NumInputs == 2 &&
          High->Inputs[1].isConst() &&
          High->Inputs[1].ConstVal == Def->Inputs[1].Size &&
          High->Output.Size + Def->Inputs[1].Size == Whole.Size)
        Work.push_back(&High->Inputs[0]);
    }
    return false;
  };
  auto ReturnRegisterValue = [&](const MedVar &Register) -> llvm::Value * {
    if (!CurMedFunc || !RetTy->isVectorTy() || !CurMedFunc->ReturnType ||
        CurMedFunc->ReturnType->Kind != NdTypeKind::Float ||
        CurMedFunc->ReturnsVectorRegister || CurMedFunc->FPReturnViaX87 ||
        CurMedFunc->ReturnType->Size >= Register.Size ||
        !UnknownFrom(Register, CurMedFunc->ReturnType->Size))
      return GetReturnValue(Register);
    const uint16_t Scalar = CurMedFunc->ReturnType->Size;
    if (const MedOp *Def = lookupDef(CopiedFrom(Register));
        Def && Def->Opcode == NdOp::CONCAT && Def->NumInputs == 2 &&
        !Def->Inputs[1].isConst() && Def->Inputs[1].Size == Scalar)
      return GetReturnValue(Def->Inputs[1]);
    // A join or a mask holds the scalar in its low bytes.
    llvm::Value *Whole = GetReturnValue(Register);
    if (Whole && !Whole->getType()->isIntegerTy() &&
        Whole->getType()->getPrimitiveSizeInBits().getFixedValue())
      Whole = Builder.CreateBitCast(
          Whole,
          Builder.getIntNTy(static_cast<unsigned>(
              Whole->getType()->getPrimitiveSizeInBits().getFixedValue())));
    return Whole && Whole->getType()->isIntegerTy() &&
                   Whole->getType()->getIntegerBitWidth() > Scalar * 8u
               ? Builder.CreateTrunc(Whole, Builder.getIntNTy(Scalar * 8u))
               : Whole;
  };
  llvm::Value *FilterResult = nullptr;
  if (AnalysisRecoveryForSource && TargetArch == Arch::X86 &&
      TargetFormat == BinaryFormat::COFF && CurMedFunc &&
      (RetTy->isVoidTy() ||
       (RetTy->isIntegerTy() && !RetTy->isIntegerTy(32))) &&
      isRegistrationSEHFilterReturn(*CurMedFunc, Op)) {
    auto *Value = getVar(Op.Inputs[0], Builder);
    if (Value->getType()->isIntegerTy(32))
      FilterResult = Value;
  }
  auto KeepFilterResult = llvm::make_scope_exit([&] {
    if (!FilterResult)
      return;
    if (auto *Return = llvm::dyn_cast_or_null<llvm::ReturnInst>(
            Builder.GetInsertBlock()->getTerminator())) {
      llvm::IRBuilder<> AtReturn(Return);
      llvm::OperandBundleDef Result(LLVMSourceSEHFilterResult.str(),
                                    FilterResult);
      AtReturn.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                              Mod, llvm::Intrinsic::sideeffect),
                          {}, {Result});
    }
  });
  // A handler that ends the ordinary way resumes its parent nowhere.
  if (CurFunc->hasFnAttribute(windows_eh_md::HandlerResumesParent)) {
    Builder.CreateRet(llvm::ConstantInt::get(RetTy, 0));
    return;
  }
  if (RetTy->isVoidTy()) {
    llvm::ReturnInst *Return = Builder.CreateRetVoid();
    markCxxContinuationReturn(Op, BlockId, *Return);
    return;
  }

  if (CurMedFunc &&
      (CurMedFunc->ExplicitMIPSRecordResult ||
       (CurMedFunc->SourceParametersBound && CurMedFunc->SourceTypeHint &&
        CurMedFunc->SourceTypeHint->MIPSRecords))) {
    // The source binder captured these result operands before SSA, including
    // a value written in the return delay slot. An ordinary JR input is not
    // a return value and never enters this path.
    const auto *Record = llvm::dyn_cast<llvm::StructType>(RetTy);
    const unsigned Count = Record ? Record->getNumElements() : 1;
    if (Op.NumInputs != Count)
      throw std::invalid_argument(
          "A MIPS record entry lost its bound return pieces");
    llvm::Value *Result = Record ? llvm::PoisonValue::get(RetTy) : nullptr;
    for (unsigned I = 0; I < Count; ++I) {
      auto *Type = Record ? Record->getElementType(I) : RetTy;
      auto *Value = GetReturnValue(Op.Inputs[I]);
      const auto Bits = [&](llvm::Type *T) {
        return T->isPointerTy()
                   ? Mod->getDataLayout().getPointerSizeInBits()
                   : unsigned(T->getPrimitiveSizeInBits().getFixedValue());
      };
      if (!Value || Bits(Value->getType()) != Bits(Type))
        throw std::invalid_argument("A MIPS record result changed width");
      if (Value->getType() != Type) {
        if (Type->isPointerTy())
          Value = Builder.CreateIntToPtr(Value, Type);
        else if (Value->getType()->isPointerTy())
          Value = Builder.CreatePtrToInt(Value, Type);
        else
          Value = Builder.CreateBitCast(Value, Type);
      }
      Result = Record ? Builder.CreateInsertValue(Result, Value, {I}) : Value;
    }
    llvm_value_provenance::markExplicitSourceReturn(*Builder.CreateRet(Result));
    return;
  }

  if (CurMedFunc && CurMedFunc->SkippedSSA && MutableReturnValue) {
    auto *Value = getVar(*MutableReturnValue, Builder);
    Value = Builder.CreateZExtOrTrunc(Value, RetTy);
    llvm_value_provenance::markExplicitSourceReturn(*Builder.CreateRet(Value));
    return;
  }

  // A small struct returned by value across multiple registers: assemble the
  // LLVM aggregate from each field register's value so the backend places the
  // fields back in their return registers (the inverse of the call-site
  // flatten).  Each field register's value is found like the scalar return
  // (widest in-block write, else a phi, else a predecessor walk).
  if (RetTy->isStructTy() && CurMedFunc && !CurMedFunc->MultiReturn.empty()) {
    auto *ST = llvm::cast<llvm::StructType>(RetTy);
    const MedBlock *RetBlk = nullptr;
    for (auto &Blk : CurMedFunc->Blocks)
      for (auto &BOp : Blk.Ops)
        if (&BOp == &Op) {
          RetBlk = &Blk;
          break;
        }
    // What the last write in \p Block leaves in the \p Size bytes at
    // \p RegOff, in its widest view, or what a call after that write does.
    MedVar Unspecified;
    auto lastValueIn = [&](const MedBlock &Block, uint64_t RegOff,
                           uint16_t Size) -> const MedVar * {
      const TargetRegInfo &Registers = getTargetRegInfo(TargetArch);
      const BinaryFormat Format = Img ? Img->abiFormat() : TargetFormat;
      const MedVar *Last = nullptr;
      for (auto RIt = Block.Ops.rbegin(); RIt != Block.Ops.rend(); ++RIt) {
        if (&*RIt == &Op)
          continue;
        const bool Writes = RIt->Output.Kind == MedVar::Reg &&
                            RIt->Output.Size > 0 &&
                            RIt->Output.RegOff == RegOff;
        if (Writes && (!Last || RIt->Output.Size > Last->Size))
          Last = &RIt->Output;
        if (RIt->Opcode != NdOp::CALL && RIt->Opcode != NdOp::INDIR_CALL)
          continue;
        if (Writes)
          return Last;
        if (!callClobbersRegister(*RIt, RegOff, Size, Registers, Format))
          continue;
        if (Last)
          return Last;
        for (const MedCallClobber *Left : clobbersAtCall(RIt->CallSiteId))
          if (Left->Value.Kind == MedVar::Reg && Left->Value.RegOff == RegOff &&
              (!Last || Left->Value.Size > Last->Size))
            Last = &Left->Value;
        if (Last)
          return Last;
        Unspecified = MedVar::makeUnspecified(Size, TargetArch);
        return &Unspecified;
      }
      if (!Last)
        if (const PhiNode *Phi = aggregateReturnPhi(Block, RegOff))
          return &Phi->Output;
      return Last;
    };
    auto findRegVar = [&](uint64_t RegOff, uint16_t Size) -> const MedVar * {
      if (RetBlk)
        if (const MedVar *RV = lastValueIn(*RetBlk, RegOff, Size))
          return RV;
      // Predecessor walk (shared epilogue / value computed upstream).
      if (RetBlk) {
        std::set<int> Visited{RetBlk->Id};
        std::vector<int> Work(RetBlk->Preds.begin(), RetBlk->Preds.end());
        while (!Work.empty()) {
          int BId = Work.back();
          Work.pop_back();
          if (!Visited.insert(BId).second || BId < 0 ||
              BId >= static_cast<int>(CurMedFunc->Blocks.size()))
            continue;
          auto &B = CurMedFunc->Blocks[BId];
          if (const MedVar *RV = lastValueIn(B, RegOff, Size))
            return RV;
          for (int P : B.Preds)
            Work.push_back(P);
        }
      }
      return nullptr;
    };
    // Coerce a register's value (held as an integer / pointer / FP) to the
    // field type, narrowing through an integer of the field's bit width.
    auto coerce = [&](llvm::Value *V, llvm::Type *FT) -> llvm::Value * {
      unsigned FBits = FT->getPrimitiveSizeInBits();
      llvm::Value *Iv;
      if (V->getType()->isIntegerTy())
        Iv = V;
      else if (V->getType()->isPointerTy())
        Iv = Builder.CreatePtrToInt(V, llvm::Type::getInt64Ty(*Ctx));
      else
        Iv = Builder.CreateBitCast(
            V, llvm::Type::getIntNTy(*Ctx,
                                     V->getType()->getPrimitiveSizeInBits()));
      unsigned VBits = Iv->getType()->getIntegerBitWidth();
      if (VBits > FBits)
        Iv = Builder.CreateTrunc(Iv, llvm::Type::getIntNTy(*Ctx, FBits));
      else if (VBits < FBits)
        Iv = Builder.CreateZExt(Iv, llvm::Type::getIntNTy(*Ctx, FBits));
      return FT->isIntegerTy() ? Iv : Builder.CreateBitCast(Iv, FT);
    };
    // Whether no caller reads \p Field on this return, which leaves it as the
    // function was entered (MedFunc::UnsetRecordFieldsUnread), as the native
    // route's return lowering decides.
    const auto UnsetFieldUnread = [&](const MedReturnReg &Field) {
      return CurMedFunc->UnsetRecordFieldsUnread && RetBlk &&
             CurMedFunc->MultiReturn.size() == 2 &&
             Field.RegOff == CurMedFunc->MultiReturn[1].RegOff &&
             returnLeavesEntryValue(
                 *CurMedFunc, *RetBlk,
                 static_cast<size_t>(&Op - RetBlk->Ops.data()), Field.RegOff,
                 Field.Size, getTargetRegInfo(TargetArch),
                 Img ? Img->abiFormat() : TargetFormat);
    };
    llvm::Value *Agg = llvm::UndefValue::get(ST);
    for (unsigned I = 0;
         I < CurMedFunc->MultiReturn.size() && I < ST->getNumElements(); ++I) {
      const auto &RR = CurMedFunc->MultiReturn[I];
      const bool Forwarded =
          I == 0 &&
          hasPropagatedFirstPairWord(Op, TargetArch, CurMedFunc->MultiReturn);
      const MedVar *RV =
          Forwarded ? &Op.Inputs[0] : findRegVar(RR.RegOff, RR.Size);
      auto *FT = ST->getElementType(I);
      llvm::Value *V = nullptr;
      if (RV) {
        rejectEscapingAddressFragment(*RV, "an aggregate return field");
        // Symbolize a pointer-width integer field holding a writable-global
        // address (`return (struct){ &g[i], n }`) — the aggregate analog of
        // the scalar return symbolization, else the caller dereferences a raw
        // absolute VA.  FP fields and plain integers fall through to getVar.
        const ConstantProvenanceSummary FieldOccurrence =
            summarizeConstantProvenance(*RV);
        const bool FieldAddressRelation =
            FieldOccurrence.Model ==
            ConstantProvenanceSummary::ValueModel::Address;
        if (!RR.IsFP && FT->isIntegerTy() &&
            (!FieldOccurrence.hasExplicitProvenance() || FieldAddressRelation))
          if (llvm::Value *Sym = tryResolveWritableData(
                  *RV, RV->Size, Builder, /*IsValueOperand=*/true))
            V = Builder.CreatePtrToInt(Sym, llvm::Type::getInt64Ty(*Ctx));
        if (!V)
          V = GetReturnValue(*RV);
      } else if (UnsetFieldUnread(RR)) {
        // No caller reads what the field holds here: it may be anything.
        V = llvm::Constant::getNullValue(FT);
      } else {
        // No write reaches the field: it returns the register's incoming
        // value, the argument a caller passed there when recoverCallAbi made
        // the register a parameter.
        MedVar LiveIn;
        LiveIn.Kind = MedVar::Reg;
        LiveIn.RegOff = RR.RegOff;
        LiveIn.Size = RR.Size;
        LiveIn.SSAVer = 0;
        LiveIn.Id = -1;
        LiveIn.TheArch = TargetArch;
        V = GetReturnValue(LiveIn);
      }
      V = V ? coerce(V, FT) : llvm::Constant::getNullValue(FT);
      Agg = Builder.CreateInsertValue(Agg, V, I);
    }
    llvm::ReturnInst *Return = Builder.CreateRet(Agg);
    markCxxContinuationReturn(Op, BlockId, *Return);
    return;
  }

  // The temporary parent signature also covers the filter blocks until
  // SEH recovery splits them out. No part of EDX belongs to a filter.
  llvm::Value *RetVal = FilterResult && RetTy->isIntegerTy(64)
                            ? Builder.CreateZExt(FilterResult, RetTy)
                            : nullptr;
  // A Thumb catch returns a mode-tagged address in R0. Its source bridge
  // dispatches on the numeric continuation proved for this particular
  // return. A surviving MOVW/MOVT pair must not override that projection.
  if (TargetArch == Arch::ARM && RetTy->isIntegerTy(32) && Op.NumInputs == 1 &&
      Op.Inputs[0].isConst() && isSourceMsvcContinuation(Op.Inputs[0].ConstVal))
    RetVal = llvm::ConstantInt::get(RetTy, Op.Inputs[0].ConstVal);
  if (CurMedFunc && CurMedFunc->FPReturnViaX87 &&
      CurMedFunc->ExplicitX87ReturnValue && Op.NumInputs == 1)
    RetVal = GetInput(0);
  if ((RetTy->isIntegerTy() || RetTy->isPointerTy()) &&
      !(CurMedFunc && CurMedFunc->FPReturnViaX87) &&
      hasPropagatedIntegerReturnValue(
          Op, TargetArch,
          RetTy->isPointerTy() ? getTargetRegInfo(TargetArch).PointerSize
                               : (RetTy->getIntegerBitWidth() + 7) / 8))
    RetVal = GetInput(0);
  if (CurMedFunc && !RetVal) {
    const auto &TRI = getTargetRegInfo(TargetArch);
    // A vector return type (x86-64 models a scalar FP return as the 128-bit
    // XMM0 vector) is also carried in the FP return register, not RAX.
    bool WantFloat = RetTy->isFloatingPointTy() || RetTy->isVectorTy();
    // i386 cdecl returns scalar FP values through the x87 stack.  The physical
    // register carrying logical st0 depends on TOP at the return site (often
    // ST7 after a final `fld`), so match the newest x87-stack write instead of
    // an older XMM0 temporary.  Apple Clang commonly leaves the final value in
    // XMM0 as well, but upstream Clang is free to schedule the calculation so
    // only the x87 load materializes the ABI return.
    const bool WantX87 = WantFloat && CurMedFunc->FPReturnViaX87;
    // x86 returns FP in XMM0; on ARM/AArch64 the FP return value is modeled
    // in the integer return register here (V0/D0 are not the tracked var).
    uint64_t FloatRetOff =
        TRI.fpReturnModelReg(CurMedFunc->ReturnsVectorRegister);
    uint64_t IntRetOff = TRI.IntReturnReg;
    const unsigned WordBytes = TRI.integerReturnWordBytes();
    const bool WantPair = TRI.IntReturnReg2 &&
                          (WordBytes == 4 || isMIPS(TargetArch)) &&
                          RetTy->isIntegerTy(2 * WordBytes * 8);
    uint64_t HiRetOff = TRI.IntReturnReg2;
    const uint16_t IntegerReturnSize =
        WantPair               ? WordBytes
        : RetTy->isPointerTy() ? TRI.PointerSize
        : RetTy->isIntegerTy() ? (RetTy->getIntegerBitWidth() + 7) / 8
                               : 0;
    auto isAuthoritativeIntegerReturnView = [&](const MedVar &V) {
      if (WantFloat || V.RegOff != IntRetOff || IntegerReturnSize == 0)
        return false;
      if (V.Size >= IntegerReturnSize)
        return true;
      return TRI.writeZeroExtends(V.RegOff, V.Size) &&
             TRI.isSubRegOf(V.RegOff, V.Size, IntRetOff, IntegerReturnSize);
    };

    for (auto &Blk : CurMedFunc->Blocks) {
      bool HasThisRet = false;
      for (auto &BOp : Blk.Ops)
        if (&BOp == &Op) {
          HasThisRet = true;
          break;
        }
      if (!HasThisRet)
        continue;

      const MedVar *RetVar = nullptr;
      const MedVar *HiVar = nullptr;
      if (WantX87)
        RetVar = implicitX87LoadResult(*CurMedFunc, Blk, Op, TargetArch);
      bool SawReturnView = RetVar != nullptr;
      // A bare RV32 return also checks its link alignment. When it has just
      // one incoming edge, both words of a proven pair can have been defined
      // in that predecessor, including the successful iteration of a loop.
      const MedBlock *Writes = &Blk;
      if (WantPair && isRISCV32(TargetArch) && Blk.Preds.size() == 1 &&
          Blk.ExceptionalPreds.empty() && Blk.Phis.empty() &&
          llvm::all_of(Blk.Ops, [&](const MedOp &O) {
            return O.Addr == Op.Addr && O.Output.Kind != MedVar::Reg &&
                   O.IntrinsicOutputs.empty() && O.Opcode != NdOp::CALL &&
                   O.Opcode != NdOp::INDIR_CALL;
          })) {
        if (const auto *Blocks = uniqueBlocksById())
          if (auto Pred = Blocks->find(Blk.Preds.front());
              Pred != Blocks->end())
            Writes = Pred->second;
      }
      const bool I386Pair = WantPair && TargetArch == Arch::X86 &&
                            TargetFormat == BinaryFormat::ELF;
      // Removing a Win32 registration record can separate a pair from
      // its return. Follow the reaching words through that epilogue only
      // for the parent. A filter has its own scalar result in EAX.
      const bool ParentPair =
          WantPair && TargetArch == Arch::X86 &&
          TargetFormat == BinaryFormat::COFF && !CurMedFunc->SkippedSSA &&
          CurMedFunc->ExceptionMetadata &&
          CurMedFunc->ExceptionMetadata->Registration &&
          CurMedFunc->RegistrationStates &&
          CurMedFunc->RegistrationStates->Display &&
          !isRegistrationDisplayRuntimeReturn(*CurMedFunc, Op.Addr);
      const bool FollowPair = I386Pair || ParentPair ||
                              (WantPair && TargetArch == Arch::ARM &&
                               TargetFormat == BinaryFormat::ELF);
      bool CanInheritPair = FollowPair;
      std::set<int> Seen;
      size_t End = RetVar           ? 0
                   : Writes == &Blk ? &Op - Blk.Ops.data()
                                    : Writes->Ops.size();
      for (;;) {
        if (!End) {
          // A guard can separate either word from the epilogue. Keep
          // each newest definition and follow only an unambiguous edge
          // for the missing word. The scalar fallback loses R1 or EDX.
          if (!CanInheritPair || (RetVar && HiVar))
            break;
          if (!SawReturnView)
            if (const auto *Phi = aggregateReturnPhi(*Writes, IntRetOff)) {
              SawReturnView = true;
              if (isAuthoritativeIntegerReturnView(Phi->Output))
                RetVar = &Phi->Output;
            }
          if (!HiVar)
            if (const auto *Phi = aggregateReturnPhi(*Writes, HiRetOff))
              HiVar = &Phi->Output;
          if (I386Pair && !HiVar && Writes->Preds.size() > 1)
            if (const auto *Blocks = uniqueBlocksById())
              HiVar = commonI386HighWord(*CurMedFunc, *Writes, *Blocks, Op);
          if ((SawReturnView && HiVar) || Writes->Preds.size() != 1 ||
              !Writes->ExceptionalPreds.empty() ||
              Writes->isFunctionEntry(CurMedFunc->Entry) ||
              !Seen.insert(Writes->Id).second)
            break;
          const auto *Blocks = uniqueBlocksById();
          if (!Blocks)
            break;
          const auto Pred = Blocks->find(Writes->Preds.front());
          if (Pred == Blocks->end())
            break;
          Writes = Pred->second;
          End = Writes->Ops.size();
          continue;
        }
        const auto *RIt = &Writes->Ops[--End];
        if (RIt->Opcode == NdOp::CALL || RIt->Opcode == NdOp::INDIR_CALL ||
            !RIt->IntrinsicOutputs.empty()) {
          // A verified save/restore thunk can sit between the pair
          // definition and one of its returns. Require preservation of
          // both full registers, not just a void return type.
          if (I386Pair && !RIt->Output.Size && RIt->IntrinsicOutputs.empty() &&
              (RIt->PreservesCallerSaved ||
               (callPreservesRegisterBytes(TargetArch, RIt->CallPreservedGPRs,
                                           IntRetOff, WordBytes) &&
                callPreservesRegisterBytes(TargetArch, RIt->CallPreservedGPRs,
                                           HiRetOff, WordBytes))))
            continue;
          // A local call may itself define the result register. It cannot
          // justify reaching into an earlier block for a missing word.
          if (Writes != &Blk)
            break;
          CanInheritPair = false;
        }
        if (RIt->Output.Kind != MedVar::Reg || RIt->Output.Size == 0)
          continue;

        if (WantX87 && TRI.isX87StackReg(RIt->Output.RegOff)) {
          // Reverse iteration sees the value at the current x87 top first.
          if (!SawReturnView) {
            SawReturnView = true;
            RetVar = &RIt->Output;
          }
        } else if (WantFloat && !WantX87 && RIt->Output.RegOff == FloatRetOff) {
          // The newest physical XMM/V register view is authoritative.  Do not
          // replace it with an older wider view merely to avoid coercion.
          if (!SawReturnView) {
            SawReturnView = true;
            RetVar = &RIt->Output;
          }
        } else if (!WantFloat && RIt->Output.RegOff == IntRetOff &&
                   !SawReturnView) {
          SawReturnView = true;
          // Reading AL or testing AX after a call does not write RAX.
          // Even a read of EAX must not zero the upper half. Use the
          // enclosing value only when RETURN names that same SSA value.
          if (!WantPair && !CurMedFunc->SkippedSSA &&
              RIt->Output.Size < IntegerReturnSize && isRegisterLowView(*RIt) &&
              hasExplicitIntegerReturnValue(Op, TargetArch,
                                            IntegerReturnSize) &&
              Op.Inputs[0] == RIt->Inputs[0] && Op.Inputs[0].Id >= 0 &&
              Op.Inputs[0].RegOff == IntRetOff &&
              Op.Inputs[0].Size == RIt->Inputs[0].Size)
            RetVar = &Op.Inputs[0];
          else if (isAuthoritativeIntegerReturnView(RIt->Output))
            RetVar = &RIt->Output;
        }
        if (WantPair && RIt->Output.RegOff == HiRetOff &&
            (!FollowPair || Writes == &Blk || !HiVar)) {
          // A SUBBYTES that extracts the high PointerSize bytes (e.g. ARM
          // `vmov rLo,rHi,dN` lowers the high register to SUBBYTES(d,4)) is a
          // genuine high half; only a sub-register narrowing at another
          // offset is rejected.
          bool IsHighSubpiece =
              RIt->Opcode == NdOp::SUBBYTES && RIt->NumInputs >= 2 &&
              RIt->Inputs[1].isConst() &&
              RIt->Inputs[1].ConstVal == TRI.integerReturnWordOffset(1);
          if ((RIt->Opcode != NdOp::SUBBYTES || IsHighSubpiece) &&
              (!HiVar || RIt->Output.Size > HiVar->Size))
            HiVar = &RIt->Output;
        }
      }
      if (!RetVar && !SawReturnView) {
        // Pick the *widest* matching phi, not the first.  When a block has
        // both a narrow (EAX) and wide (RAX) phi for the return register,
        // the wide one carries the true 64-bit value (bug #157c).
        for (auto &Phi : Blk.Phis) {
          if (Phi.Output.Kind != MedVar::Reg || Phi.Output.Size == 0)
            continue;
          if (WantX87 && TRI.isX87StackReg(Phi.Output.RegOff)) {
            if (!RetVar || Phi.Output.Size > RetVar->Size)
              RetVar = &Phi.Output;
          } else if (WantFloat && !WantX87 &&
                     Phi.Output.RegOff == FloatRetOff) {
            if (!RetVar || Phi.Output.Size > RetVar->Size)
              RetVar = &Phi.Output;
          }
          if (isAuthoritativeIntegerReturnView(Phi.Output) &&
              (!RetVar || Phi.Output.Size > RetVar->Size))
            RetVar = &Phi.Output;
        }
      }
      if (WantPair && !HiVar) {
        for (auto &Phi : Blk.Phis)
          if (Phi.Output.Kind == MedVar::Reg && Phi.Output.Size > 0 &&
              Phi.Output.RegOff == HiRetOff)
            if (!HiVar || Phi.Output.Size > HiVar->Size)
              HiVar = &Phi.Output;
      }
      // A shared exit can join just EDX. EAX is then the single SSA
      // operand of RETURN, not a local write or a second PHI. Recover it
      // before combining the pair, not in the later scalar fallback.
      if ((I386Pair || ParentPair) && HiVar && !SawReturnView && !RetVar &&
          CanInheritPair && !CurMedFunc->SkippedSSA &&
          hasExplicitIntegerReturnValue(Op, TargetArch, WordBytes)) {
        const MedVar &Low = Op.Inputs[0];
        if (hasPropagatedIntegerReturnWord(Op, TargetArch) ||
            (Low.Kind == MedVar::Reg && Low.RegOff == IntRetOff &&
             Low.Size == WordBytes && Low.Id >= 0))
          RetVar = &Low;
      }
      if (RetVar) {
        rejectEscapingAddressFragment(*RetVar, "a return value");
        RetVal = ReturnRegisterValue(*RetVar);
        const ConstantProvenanceSummary ReturnOccurrence =
            summarizeConstantProvenance(*RetVar);
        const bool ReturnAddressRelation =
            ReturnOccurrence.Model ==
            ConstantProvenanceSummary::ValueModel::Address;
        if (!WantFloat && !WantPair && RetTy->isIntegerTy() && RetVal &&
            RetVal->getType()->isIntegerTy() &&
            (!ReturnOccurrence.hasExplicitProvenance() ||
             ReturnAddressRelation)) {
          llvm::Value *Sym = tryResolveWritableData(
              *RetVar, RetVar->Size, Builder, /*IsValueOperand=*/true);
          if (Sym)
            RetVal = Builder.CreatePtrToInt(Sym, RetTy);
        }
      }
      llvm::Value *SecondWord = nullptr;
      if (WantPair && RetVal && HiVar) {
        rejectEscapingAddressFragment(*HiVar,
                                      "the high half of a return value");
        SecondWord = GetReturnValue(*HiVar);
      } else if (WantPair && !HiVar && ParamRegoffMap.count(IntRetOff) &&
                 ParamRegoffMap.count(HiRetOff) &&
                 (returnsIncomingI386Pair(*CurMedFunc, Blk, Op, TRI) ||
                  (!RetVar &&
                   registerUntouchedFromEntry(*CurMedFunc, Blk, IntRetOff,
                                              WordBytes, TargetArch) &&
                   registerUntouchedFromEntry(*CurMedFunc, Blk, HiRetOff,
                                              WordBytes, TargetArch)))) {
        // A bare return can forward the entire incoming argument pair.
        MedVar Incoming;
        Incoming.Kind = MedVar::Reg;
        Incoming.TheArch = TargetArch;
        Incoming.Size = WordBytes;
        Incoming.SSAVer = -1;
        Incoming.RegOff = IntRetOff;
        RetVal = getIncomingParameter(Incoming, Builder);
        Incoming.RegOff = HiRetOff;
        SecondWord = getIncomingParameter(Incoming, Builder);
      }
      if (RetVal && SecondWord) {
        auto ToLimb = [&](llvm::Value *V) {
          return Builder.CreateZExt(
              Builder.CreateZExtOrTrunc(V, sizeToType(WordBytes)), RetTy);
        };
        llvm::Value *Lo = ToLimb(RetVal);
        llvm::Value *Hi = ToLimb(SecondWord);
        if (TRI.IntegerReturnPairHighFirst)
          std::swap(Lo, Hi);
        RetVal = Builder.CreateOr(Builder.CreateShl(Hi, WordBytes * 8), Lo,
                                  WordBytes == 4 ? "ret64" : "ret128");
      }
      break;
    }
  }

  if (!RetVal && CurMedFunc) {
    const auto &TRI = getTargetRegInfo(TargetArch);
    // An FP-returning function whose RETURN block has no FP-return-register
    // write (a shared epilogue, or an early `return arg` that passes the FP
    // argument straight through) must still walk predecessors for the FP
    // register, not fall back to the integer return register — returning RAX
    // for a `<2 x i64>` function type produces a type-mismatched `ret`.
    bool WantFloat = RetTy->isFloatingPointTy() || RetTy->isVectorTy();
    const bool WantX87 = WantFloat && CurMedFunc->FPReturnViaX87;
    uint64_t RetRegOff =
        WantFloat ? TRI.fpReturnModelReg(CurMedFunc->ReturnsVectorRegister)
                  : TRI.IntReturnReg;
    int RetBlkId = -1;
    for (auto &Blk : CurMedFunc->Blocks) {
      for (auto &BOp : Blk.Ops)
        if (&BOp == &Op) {
          RetBlkId = Blk.Id;
          break;
        }
      if (RetBlkId >= 0)
        break;
    }
    if (RetBlkId >= 0) {
      auto &RetBlk = CurMedFunc->Blocks[RetBlkId];
      std::set<int> Visited;
      Visited.insert(RetBlkId);
      std::vector<int> Worklist(RetBlk.Preds.begin(), RetBlk.Preds.end());
      while (!Worklist.empty() && !RetVal) {
        int BId = Worklist.back();
        Worklist.pop_back();
        if (!Visited.insert(BId).second)
          continue;
        if (BId < 0 || BId >= static_cast<int>(CurMedFunc->Blocks.size()))
          continue;
        auto &Blk = CurMedFunc->Blocks[BId];
        // FP/vector return registers are live at the shared epilogue as the
        // newest physical view.  Keep the legacy widest preference for integer
        // predecessor recovery, where a narrow SUBBYTES may not define the
        // canonical full-width value (bug #152 extension).
        const MedVar *RetVar = nullptr;
        for (auto BIt = Blk.Ops.rbegin(); BIt != Blk.Ops.rend(); ++BIt) {
          if (BIt->Output.Kind == MedVar::Reg && BIt->Output.Size > 0 &&
              (WantX87 ? TRI.isX87StackReg(BIt->Output.RegOff)
                       : BIt->Output.RegOff == RetRegOff)) {
            if (!RetVar || (!WantFloat && BIt->Output.Size > RetVar->Size))
              RetVar = &BIt->Output;
          }
        }
        if (RetVar) {
          rejectEscapingAddressFragment(*RetVar, "a return value");
          RetVal = ReturnRegisterValue(*RetVar);
          break;
        }
        // As in the return block, the widest phi of the integer return
        // register carries its whole value: a narrower view's phi can keep
        // what the view held before a wider write on another path.
        const MedVar *RetPhi = nullptr;
        for (auto &Phi : Blk.Phis) {
          if (Phi.Output.Kind == MedVar::Reg && Phi.Output.Size > 0 &&
              (WantX87 ? TRI.isX87StackReg(Phi.Output.RegOff)
                       : Phi.Output.RegOff == RetRegOff)) {
            if (WantFloat) {
              RetPhi = &Phi.Output;
              break;
            }
            if (!RetPhi || Phi.Output.Size > RetPhi->Size)
              RetPhi = &Phi.Output;
          }
        }
        if (RetPhi) {
          rejectEscapingAddressFragment(*RetPhi, "a return value");
          RetVal = GetReturnValue(*RetPhi);
        }
        if (!RetVal) {
          for (int P : Blk.Preds)
            Worklist.push_back(P);
        }
      }
    }

    // A bare return can hand back an argument in the integer result register.
    // Its operand on a link-register target carries the control destination.
    if (!RetVal && RetBlkId >= 0 && TRI.LinkRegister && !WantFloat &&
        !CurMedFunc->FPReturnViaX87 && ParamRegoffMap.count(RetRegOff) &&
        (RetTy->isPointerTy() || RetTy->isIntegerTy())) {
      const unsigned Bytes = RetTy->isPointerTy()
                                 ? TRI.PointerSize
                                 : (RetTy->getIntegerBitWidth() + 7) / 8;
      if (Bytes && Bytes <= TRI.FullRegWidth &&
          registerUntouchedFromEntry(*CurMedFunc, CurMedFunc->Blocks[RetBlkId],
                                     RetRegOff, Bytes, TargetArch)) {
        MedVar Incoming;
        Incoming.Kind = MedVar::Reg;
        Incoming.RegOff = RetRegOff;
        Incoming.Size = Bytes;
        Incoming.SSAVer = -1;
        Incoming.TheArch = TargetArch;
        RetVal = getIncomingParameter(Incoming, Builder);
      }
    }

    // Still nothing: the FP result is the function's incoming FP argument,
    // returned unchanged (e.g. `double f(int n,double x){ if(n<=0) return x;
    // …}` on the `n<=0` path, where the FP return register is never written).
    // Read it as the live-in value of the FP return register.
    if (!RetVal && WantFloat && !WantX87 && RetRegOff != 0) {
      MedVar FpLiveIn;
      FpLiveIn.Kind = MedVar::Reg;
      FpLiveIn.RegOff = RetRegOff;
      const uint16_t ABIWidth = TRI.FPABIRegWidth != 0
                                    ? TRI.FPABIRegWidth
                                    : static_cast<uint16_t>(TRI.VecRegStride);
      FpLiveIn.Size = ABIWidth >= 16 ? 16 : 8;
      FpLiveIn.SSAVer = 0;
      FpLiveIn.Id = -1;
      FpLiveIn.TheArch = TargetArch;
      RetVal = GetReturnValue(FpLiveIn);
    }
  }

  if (!RetVal) {
    const auto &TRI = getTargetRegInfo(TargetArch);
    // A link-register RETURN supplies the destination. With no reaching
    // result or bound argument, source must observe a missing scalar on this
    // path. Native lifting keeps its neutral residual.
    if (TRI.LinkRegister != 0 || Op.NumInputs == 0) {
      if (PreserveUnknownSourceValues &&
          (RetTy->isIntegerTy() || RetTy->isPointerTy())) {
        auto *Bits = RetTy->isPointerTy()
                         ? Builder.getIntNTy(TRI.PointerSize * 8)
                         : llvm::cast<llvm::IntegerType>(RetTy);
        RetVal = llvm_source_unknown::create(Builder, Bits);
      } else {
        RetVal = llvm::Constant::getNullValue(RetTy);
      }
    } else {
      rejectEscapingAddressFragment(Op.Inputs[0], "a return value");
      RetVal = GetInput(0);
    }
  }

  if (RetVal->getType() != RetTy) {
    if ((RetTy->isFloatTy() || RetTy->isDoubleTy()) && CurMedFunc &&
        CurMedFunc->FPReturnViaX87 &&
        (RetVal->getType()->isX86_FP80Ty() ||
         RetVal->getType()->isIntegerTy(80))) {
      // The x87 register is an 80-bit numeric value, not a wider bit container
      // whose low bits encode an IEEE float/double.  Convert its precision;
      // bitcasting and truncating the i80 representation corrupts the result.
      if (RetVal->getType()->isIntegerTy())
        RetVal = Builder.CreateBitCast(RetVal, llvm::Type::getX86_FP80Ty(*Ctx));
      RetVal = Builder.CreateFPTrunc(RetVal, RetTy);
    } else if (RetTy->isPointerTy() && RetVal->getType()->isIntegerTy()) {
      RetVal = Builder.CreateIntToPtr(RetVal, RetTy);
    } else if (RetTy->isIntegerTy() && RetVal->getType()->isPointerTy()) {
      RetVal = Builder.CreatePtrToInt(RetVal, RetTy);
    } else if (RetTy->isIntegerTy() && RetVal->getType()->isIntegerTy()) {
      if (RetVal->getType()->getIntegerBitWidth() > RetTy->getIntegerBitWidth())
        RetVal = Builder.CreateTrunc(RetVal, RetTy);
      else
        RetVal = Builder.CreateZExt(RetVal, RetTy);
    } else if (!RetVal->getType()->isPointerTy() && !RetTy->isPointerTy() &&
               RetVal->getType()->getPrimitiveSizeInBits() >
                   RetTy->getPrimitiveSizeInBits()) {
      // The selected physical return-register value may be a wider alias than
      // the recovered ABI type (for example a 32-byte YMM parent carrying the
      // 16-byte XMM0 result).  Preserve the register model for real wide
      // consumers, but project its low ABI lane at the RETURN boundary.
      unsigned WideBits = RetVal->getType()->getPrimitiveSizeInBits();
      llvm::Value *WideInt =
          Builder.CreateBitCast(RetVal, llvm::Type::getIntNTy(*Ctx, WideBits));
      llvm::Value *LoInt = Builder.CreateTrunc(
          WideInt,
          llvm::Type::getIntNTy(*Ctx, RetTy->getPrimitiveSizeInBits()));
      RetVal = Builder.CreateBitCast(LoInt, RetTy);
    } else if (RetVal->getType()->getPrimitiveSizeInBits() ==
               RetTy->getPrimitiveSizeInBits()) {
      // Same-width reinterpret: the 16-byte XMM return register is tracked as
      // an i128 but the FP/vector return type is <2 x i64> (and vice versa).
      RetVal = Builder.CreateBitCast(RetVal, RetTy);
    } else if (!RetVal->getType()->isPointerTy() && !RetTy->isPointerTy() &&
               RetVal->getType()->getPrimitiveSizeInBits() <
                   RetTy->getPrimitiveSizeInBits()) {
      // A scalar FP value occupying the low lane (e.g. an 8-byte D0 carrying
      // the FP argument passed straight through on a `return arg` path)
      // widened to the full vector return type (x86-64/AArch64 model the
      // scalar FP return as the 16-byte <2 x i64>): zero-extend through an
      // integer of the return type's width, then reinterpret, leaving the
      // high lane zero.
      unsigned NarrowBits = RetVal->getType()->getPrimitiveSizeInBits();
      unsigned WideBits = RetTy->getPrimitiveSizeInBits();
      llvm::Value *AsInt =
          RetVal->getType()->isIntegerTy()
              ? RetVal
              : Builder.CreateBitCast(RetVal,
                                      llvm::Type::getIntNTy(*Ctx, NarrowBits));
      AsInt = Builder.CreateZExt(AsInt, llvm::Type::getIntNTy(*Ctx, WideBits));
      RetVal = Builder.CreateBitCast(AsInt, RetTy);
    }
  }
  llvm::ReturnInst *Return = Builder.CreateRet(RetVal);
  markCxxContinuationReturn(Op, BlockId, *Return);
  return;
}

} // namespace neverd
