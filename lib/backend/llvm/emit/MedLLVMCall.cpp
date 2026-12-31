//===- MedLLVMCall.cpp - CALL/INDIR_CALL lowering ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Direct/indirect CALL lowering: libc/libm signature reconstruction, argument
/// coercion, and small-struct-return flattening.
///
//===----------------------------------------------------------------------===//

#include "../../ELFLinkNames.h"
#include "../AArch64/LinuxCallDeclaration.h"
#include "../MIPS/LLVMRecordABI.h"
#include "../eh/SEHHandlerResume.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/AArch64/AArch64SourceResultCall.h"
#include "neverd/backend/llvm/AArch64/LLVMEntryABI.h"
#include "neverd/backend/llvm/AArch64/LLVMIndirectResult.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/backend/llvm/LLVMFloatingCall.h"
#include "neverd/backend/llvm/LLVMName.h"
#include "neverd/backend/llvm/LLVMSourceCallValue.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/PEImportShadow.h"
#include "neverd/backend/llvm/SafetyCallsiteMetadata.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/X86/X86X87ImportCall.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/low/X86/X87ImportCall.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/MedSetjmpFrame.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/libc/LibCFloatingArguments.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariadicArguments.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/object/SectionNames.h"
#include "neverd/safety/CountedWriteSemantics.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/IR/InlineAsm.h"

#define DEBUG_TYPE "neverd-med-llvm-call"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/Analysis/Loads.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace neverd {

namespace {
/// A fixed header signature whose floating operands already have complete
/// register summaries. SourceParameterPlacement owns the positions; this only
/// verifies that ABI recovery retained those exact operands and scalar lanes.
bool floatingHeaderCall(const FunctionSym &Function, Arch Architecture,
                        BinaryFormat Format, const MedOp &Op,
                        const MedCallInfo &Call, const BinaryImage *Image) {
  const auto Signature = libc::floatingCallArguments(
      Function, Architecture, Format, nullptr,
      Image && isMIPS(Architecture) ? Image->instructionModeAt(Call.TargetAddr)
                                          .value_or(InstructionMode::Default)
                                    : InstructionMode::Default);
  const auto &Registers = getTargetRegInfo(Architecture);
  if (Signature && (Architecture == Arch::X86 || !Signature->Scalars.empty() ||
                    Signature->ReturnElements)) {
    const auto Recovered =
        recoveredFloatingCallArguments(Op, Call, Architecture, Format);
    return Recovered && *Recovered == *Signature;
  }
  if (!Signature || Signature->ParameterBytes.size() != Call.Args.size() ||
      Op.NumInputs != Call.Args.size() + 1 || Op.Output.Kind != MedVar::Reg ||
      Op.Output.RegOff != Registers.FPReturnReg ||
      Op.Output.Size < Signature->ReturnBytes)
    return false;
  for (size_t I = 0; I < Signature->ParameterBytes.size(); ++I)
    if (Op.vectorArgumentWidth(I + 1) != Signature->ParameterBytes[I] ||
        !(Call.Args[I] == Op.Inputs[I + 1]))
      return false;
  return true;
}

// LLVM integer types have no signedness. Preserve the source spelling as well
// as the actual MIPS ABI extension on the declaration and every call site.
static llvm::AttributeList
mipsFloatingCallAttributes(llvm::LLVMContext &C, llvm::AttributeList Attrs,
                           const FloatingCallArguments &Signature, Arch A) {
  if (Signature.ReturnComplex)
    Attrs = Attrs.addFnAttribute(C, LLVMSourceComplexResult);
  if (Signature.ReturnKind == NdTypeKind::Int)
    Attrs = mips::integerResultAttributes(C, Attrs, Signature.ReturnBytes,
                                          Signature.SignedResult, A);
  for (unsigned I = 0; I != Signature.Scalars.size(); ++I) {
    const auto &P = Signature.Scalars[I];
    if (P.Floating || P.Pointer)
      continue;
    if (P.Signed)
      Attrs = Attrs.addParamAttribute(C, I, LLVMSourceSignedParameter);
    // Both signed and unsigned 32-bit arguments are sign-extended on n64.
    // At smaller widths the declared integer type selects the extension.
    if (P.Bytes <= 4)
      Attrs = Attrs.addParamAttribute(C, I,
                                      P.Signed || P.Bytes == 4
                                          ? llvm::Attribute::SExt
                                          : llvm::Attribute::ZExt);
  }
  return Attrs;
}

llvm::GlobalValue *constantCallIdentity(llvm::Value *Value,
                                        const llvm::DataLayout &Layout,
                                        unsigned PointerBits) {
  // A source indirect call can already name one rebuilt function, directly
  // or through immutable relocation storage. Reuse that function's recovered
  // signature before emitting the call. Otherwise the generic register
  // signature can survive as an opaque-pointer call with extra parameters
  // even after LLVM folds the pointer to the function itself.
  for (unsigned Depth = 0;
       Value &&
       Depth != ::neverd::limits::backend::kMaxConstantCallIdentityDepth;
       ++Depth) {
    if (auto *Global = llvm::dyn_cast<llvm::GlobalValue>(Value))
      return Global;
    if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(Value)) {
      if (Load->isAtomic())
        return nullptr;
      if (auto *Pointer =
              llvm::dyn_cast<llvm::Constant>(Load->getPointerOperand())) {
        // The emitter marks image loads volatile to retain their observation.
        // An immutable private mirror still fixes their value. Keep the load
        // itself; only its call target gains the already-proved identity.
        Value = llvm::ConstantFoldLoadFromConstPtr(Pointer, Load->getType(),
                                                   Layout);
      } else if (Load->isSimple() &&
                 llvm::isa<llvm::AllocaInst>(Load->getPointerOperand())) {
        // Before promotion, MedIR SSA values use local allocas. Use LLVM's
        // bounded store-to-load proof, not an arbitrary defining store.
        auto From = Load->getIterator();
        Value =
            llvm::FindAvailableLoadedValue(Load, Load->getParent(), From, 32);
      } else
        return nullptr;
      continue;
    }
    const auto *Cast = llvm::dyn_cast<llvm::Operator>(Value);
    if (!Cast || (Cast->getOpcode() != llvm::Instruction::PtrToInt &&
                  Cast->getOpcode() != llvm::Instruction::IntToPtr &&
                  Cast->getOpcode() != llvm::Instruction::BitCast))
      return nullptr;
    llvm::Type *Integer = Cast->getOpcode() == llvm::Instruction::PtrToInt
                              ? Cast->getType()
                              : Cast->getOperand(0)->getType();
    if (Cast->getOpcode() != llvm::Instruction::BitCast &&
        !Integer->isIntegerTy(PointerBits))
      return nullptr;
    Value = Cast->getOperand(0);
  }
  return nullptr;
}
} // namespace

std::optional<LLVMArgumentBinding> bindResolvedLLVMArguments(
    const llvm::Function &Target, llvm::ArrayRef<llvm::Value *> Values,
    unsigned Integers, unsigned Floating, llvm::IRBuilderBase &Builder,
    llvm::ArrayRef<int64_t> StackOffsets, unsigned SlotBytes) {
  const auto Banks = getLLVMArgumentBanks(Target);
  const unsigned Count = Values.size();
  const unsigned Fixed = Target.arg_size();
  if (!Banks || Target.isVarArg() || Integers > Count ||
      Floating > Count - Integers)
    return std::nullopt;
  const auto [WantedIntegers, WantedFloating] = *Banks;
  const bool TakesStackValues = WantedIntegers + WantedFloating < Fixed;
  if ((WantedIntegers > Integers && !TakesStackValues) ||
      WantedFloating > Floating)
    return std::nullopt;
  LLVMArgumentBinding Binding;
  auto Append = [&](unsigned I) {
    Binding.Values.push_back(Values[I]);
    Binding.SourceIndices.push_back(I);
  };
  for (unsigned I = 0; I < WantedIntegers; ++I) {
    if (I < Integers) {
      Append(I);
      continue;
    }
    if (!Binding.FirstUnsetInteger)
      Binding.FirstUnsetInteger = I;
    Binding.Values.push_back(llvm::Constant::getNullValue(
        Target.getFunctionType()->getParamType(I)));
    Binding.SourceIndices.push_back(-1);
  }
  for (unsigned I = 0; I < WantedFloating; ++I)
    Append(Integers + I);

  // Stack recovery records where each value was stored. Its stores need not
  // have the callee's load widths: Darwin packs two overflow floats into one
  // eight-byte incoming slot, and an int stored into an eight-byte System V
  // slot leaves the rest of the slot as padding. Bind bytes, not argument
  // counts, and never fill an unproved missing byte with zero.
  const auto &Layout = Target.getParent()->getDataLayout();
  auto Bits = [&](llvm::Type *Type) -> unsigned {
    if (!Type->isSingleValueType() || !Type->isSized())
      return 0;
    const auto Size = Layout.getTypeSizeInBits(Type);
    return Size.isScalable() ? 0 : Size.getFixedValue();
  };
  // Each stack value's bits from the first stack argument: its own, then the
  // padding it owns to the end of its last slot or to the next value. Without
  // recorded offsets the values are one contiguous run.
  struct Placed {
    unsigned Index;
    uint64_t Begin, DataEnd, End;
  };
  std::vector<Placed> Stack;
  const bool Located = !StackOffsets.empty() && SlotBytes > 0;
  for (unsigned I = Integers + Floating, Next = 0; I < Count; ++I) {
    const unsigned Size = Bits(Values[I]->getType());
    if (!Located) {
      // The run ends at a value without a size.
      if (!Size)
        break;
      Stack.push_back({I, Next, Next + Size, Next + Size});
      Next += Size;
      continue;
    }
    const unsigned K = I - Integers - Floating;
    if (K >= StackOffsets.size() || StackOffsets[K] < 0 || !Size)
      continue;
    const uint64_t Begin = static_cast<uint64_t>(StackOffsets[K]) * 8;
    const uint64_t Slot = uint64_t{SlotBytes} * 8;
    Stack.push_back(
        {I, Begin, Begin + Size, (Begin + Size + Slot - 1) / Slot * Slot});
  }
  llvm::stable_sort(Stack, [](const Placed &A, const Placed &B) {
    return A.Begin < B.Begin;
  });
  for (size_t I = 0; I + 1 < Stack.size(); ++I) {
    if (Stack[I].DataEnd > Stack[I + 1].Begin)
      return std::nullopt;
    Stack[I].End = std::min(Stack[I].End, Stack[I + 1].Begin);
  }
  struct Slice {
    unsigned Index, Offset, Bits, Shift;
  };
  std::vector<std::vector<Slice>> Slots;
  uint64_t Param = 0;
  for (unsigned I = WantedIntegers + WantedFloating; I < Fixed; ++I) {
    const unsigned Size = Bits(Target.getFunctionType()->getParamType(I));
    if (!Size)
      return std::nullopt;
    const uint64_t End = Param + Size;
    std::vector<Slice> Slices;
    uint64_t Cursor = Param;
    for (const Placed &Value : Stack) {
      if (Cursor == End)
        break;
      if (Value.End <= Cursor)
        continue;
      if (Value.Begin > Cursor)
        break;
      const uint64_t Stop = std::min(End, Value.End);
      if (const uint64_t Data = std::min(Stop, Value.DataEnd); Cursor < Data)
        Slices.push_back({Value.Index,
                          static_cast<unsigned>(Cursor - Value.Begin),
                          static_cast<unsigned>(Data - Cursor),
                          static_cast<unsigned>(Cursor - Param)});
      Cursor = Stop;
    }
    if (Cursor != End)
      return std::nullopt;
    Slots.push_back(std::move(Slices));
    Param = End;
  }
  if (!Slots.empty() && !Layout.isLittleEndian())
    return std::nullopt;
  llvm::IRBuilder<> Pack(Builder.getContext());
  Pack.restoreIP(Builder.saveIP());
  for (const auto &Slices : Slots) {
    auto *Wanted =
        Target.getFunctionType()->getParamType(Binding.Values.size());
    const bool Whole =
        Slices.size() == 1 && Slices[0].Offset == 0 && Slices[0].Shift == 0 &&
        Slices[0].Bits == Bits(Values[Slices[0].Index]->getType()) &&
        Slices[0].Bits == Bits(Wanted);
    if (Whole && Values[Slices[0].Index]->getType() == Wanted) {
      Append(Slices[0].Index);
      continue;
    }
    // Padding bits pass as zero: the callee's slot holds no value there.
    auto *Integer = Pack.getIntNTy(Bits(Wanted));
    llvm::Value *Packed = llvm::ConstantInt::get(Integer, 0);
    for (const auto &Slice : Slices) {
      auto *Value = Values[Slice.Index];
      auto *SourceInteger = Pack.getIntNTy(Bits(Value->getType()));
      if (Value->getType()->isPointerTy())
        Value = Pack.CreatePtrToInt(Value, SourceInteger);
      else if (!Value->getType()->isIntegerTy())
        Value = Pack.CreateBitCast(Value, SourceInteger);
      if (Slice.Offset)
        Value = Pack.CreateLShr(Value, Slice.Offset);
      Value = Pack.CreateZExtOrTrunc(Value, Pack.getIntNTy(Slice.Bits));
      Value = Pack.CreateZExtOrTrunc(Value, Integer);
      if (Slice.Shift)
        Value = Pack.CreateShl(Value, Slice.Shift);
      Packed = Pack.CreateOr(Packed, Value);
    }
    if (Wanted->isPointerTy())
      Packed = Pack.CreateIntToPtr(Packed, Wanted);
    else if (Packed->getType() != Wanted)
      Packed = Pack.CreateBitCast(Packed, Wanted);
    Binding.Values.push_back(Packed);
    Binding.SourceIndices.push_back(Whole ? int(Slices[0].Index) : -1);
  }
  return Binding;
}

bool normalizeResolvedLLVMCalls(llvm::Module &Module, LLVMSourceMap *Sources,
                                bool AnalystSourceProjection,
                                std::vector<ResolvedCallRefusal> *Refusals) {
  const auto &Layout = Module.getDataLayout();
  const unsigned PointerBits = Layout.getPointerSizeInBits();
  auto Compatible = [&](llvm::Type *From, llvm::Type *To) {
    if (From == To)
      return true;
    if (From->isIntegerTy() && To->isIntegerTy())
      return true;
    auto PointerInteger = [&](llvm::Type *P, llvm::Type *I) {
      return P->isPointerTy() && P->getPointerAddressSpace() == 0 &&
             I->isIntegerTy(PointerBits);
    };
    return PointerInteger(From, To) || PointerInteger(To, From);
  };
  auto Convert = [](llvm::IRBuilder<> &B, llvm::Value *V, llvm::Type *T) {
    if (V->getType() == T)
      return V;
    if (V->getType()->isPointerTy())
      return B.CreatePtrToInt(V, T);
    if (T->isPointerTy())
      return B.CreateIntToPtr(V, T);
    return B.CreateZExtOrTrunc(V, T);
  };
  std::vector<llvm::CallBase *> Calls;
  for (auto &F : Module)
    for (auto &B : F)
      for (auto &I : B)
        if (auto *Call = llvm::dyn_cast<llvm::CallBase>(&I))
          Calls.push_back(Call);
  // One call: true when it stands or is reconciled, else false with the
  // diagnostic in \p Reason.
  const auto NormalizeCall = [&](llvm::CallBase *Call,
                                 std::string &Reason) -> bool {
    if (AnalystSourceProjection &&
        Call->getMetadata("neverd.source.analyst-call"))
      return true;
    auto *Target = llvm::dyn_cast_or_null<llvm::Function>(
        constantCallIdentity(Call->getCalledOperand(), Layout, PointerBits));
    if (!Target || (Call->getFunctionType() == Target->getFunctionType() &&
                    Call->getCallingConv() == Target->getCallingConv()))
      return true;
    auto Refuse = [&](llvm::StringRef Why) {
      Reason = ("med_llvm_emitter: resolved call in " +
                Call->getFunction()->getName() + " to " + Target->getName() +
                " " + Why)
                   .str();
      syncError() << Reason << "\n";
      return false;
    };
    auto *Type = Target->getFunctionType();
    const unsigned Fixed = Type->getNumParams();
    auto *Ordinary = llvm::dyn_cast<llvm::CallInst>(Call);
    auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Call);
    if ((!Ordinary && !Invoke) || Call->isMustTailCall() ||
        Call->getCallingConv() != Target->getCallingConv())
      return Refuse("has an incompatible calling convention or control flow");
    llvm::IRBuilder<> Builder(Call);
    std::vector<int> Indices;
    std::vector<llvm::Value *> Values;
    std::optional<unsigned> FirstUnset;
    for (unsigned I = 0; I < Call->arg_size(); ++I) {
      Indices.push_back(I);
      Values.push_back(Call->getArgOperand(I));
    }
    const auto CallerBanks = getLLVMArgumentBanks(*Call);
    const auto TargetBanks = getLLVMArgumentBanks(*Target);
    if (CallerBanks && TargetBanks && !Target->isVarArg()) {
      const LLVMArgumentStackLayout Stack = getLLVMArgumentStackLayout(*Call);
      auto Bound = bindResolvedLLVMArguments(
          *Target, Values, CallerBanks->first, CallerBanks->second, Builder,
          Stack.Offsets, Stack.SlotBytes);
      if (!Bound)
        return Refuse("lacks recovered argument bank or stack values");
      Indices = std::move(Bound->SourceIndices);
      Values = std::move(Bound->Values);
      FirstUnset = Bound->FirstUnsetInteger;
    }
    if (Values.size() < Fixed)
      return Refuse("lacks recovered arguments");
    for (unsigned I = 0; I < Fixed; ++I)
      if (!Compatible(Values[I]->getType(), Type->getParamType(I)))
        return Refuse("has incompatible argument carriers");
    if (!Call->use_empty() &&
        (!Compatible(Type->getReturnType(), Call->getType()) ||
         (Invoke && Type->getReturnType() != Call->getType())))
      return Refuse("has an incompatible observed result");

    std::vector<llvm::Value *> Arguments;
    llvm::SmallVector<llvm::AttributeSet> ParameterAttrs;
    const unsigned Count = Type->isVarArg() ? Call->arg_size() : Fixed;
    for (unsigned I = 0; I < Count; ++I) {
      const int SourceIndex = Indices[I];
      auto *Value = Values[I];
      auto *Wanted = I < Fixed ? Type->getParamType(I) : Value->getType();
      ParameterAttrs.push_back(
          SourceIndex >= 0 && Value->getType() == Wanted &&
                  Value == Call->getArgOperand(SourceIndex)
              ? Call->getAttributes().getParamAttrs(SourceIndex)
              : llvm::AttributeSet{});
      Arguments.push_back(Convert(Builder, Value, Wanted));
    }
    llvm::SmallVector<llvm::OperandBundleDef> Bundles;
    Call->getOperandBundlesAsDefs(Bundles);
    llvm::CallBase *Replacement;
    if (Invoke)
      Replacement =
          Builder.CreateInvoke(Type, Target, Invoke->getNormalDest(),
                               Invoke->getUnwindDest(), Arguments, Bundles);
    else
      Replacement = Builder.CreateCall(Type, Target, Arguments, Bundles);
    Replacement->setCallingConv(Target->getCallingConv());
    auto FnAttrs = Call->getAttributes().getFnAttrs();
    if (Count != Call->arg_size())
      FnAttrs = FnAttrs.removeAttribute(Module.getContext(),
                                        llvm::Attribute::AllocSize);
    Replacement->setAttributes(
        llvm::AttributeList::get(Module.getContext(), FnAttrs,
                                 Type->getReturnType() == Call->getType()
                                     ? Call->getAttributes().getRetAttrs()
                                     : llvm::AttributeSet{},
                                 ParameterAttrs));
    Replacement->copyMetadata(*Call);
    if (CallerBanks && TargetBanks && !Target->isVarArg())
      setLLVMArgumentBanks(*Replacement, TargetBanks->first,
                           TargetBanks->second);
    if (FirstUnset)
      setLLVMFirstUnsetInteger(*Replacement, *FirstUnset);
    if (Replacement->getType() != Call->getType())
      for (unsigned Kind :
           {llvm::LLVMContext::MD_range, llvm::LLVMContext::MD_nonnull,
            llvm::LLVMContext::MD_align, llvm::LLVMContext::MD_dereferenceable,
            llvm::LLVMContext::MD_dereferenceable_or_null})
        Replacement->setMetadata(Kind, nullptr);
    Replacement->setDebugLoc(Call->getDebugLoc());
    if (!Replacement->getType()->isVoidTy())
      Replacement->takeName(Call);
    if (Ordinary && Replacement->getType() == Call->getType())
      llvm::cast<llvm::CallInst>(Replacement)
          ->setTailCallKind(Ordinary->getTailCallKind());
    if (Sources)
      for (auto &Observation : Sources->Observations)
        if (Observation.Value == Call)
          Observation.Value = Replacement;
    if (!Call->use_empty())
      Call->replaceAllUsesWith(Convert(Builder, Replacement, Call->getType()));
    Call->eraseFromParent();
    return true;
  };
  bool Normalized = true;
  std::set<const llvm::Function *> RefusedCallers;
  for (auto *Call : Calls) {
    // A refused call refuses its function, whose other calls then stand.
    if (RefusedCallers.count(Call->getFunction()))
      continue;
    std::string Reason;
    if (NormalizeCall(Call, Reason))
      continue;
    if (!Refusals)
      return false;
    Normalized = false;
    RefusedCallers.insert(Call->getFunction());
    Refusals->push_back({Call->getFunction(), std::move(Reason)});
  }
  return Normalized;
}

bool validateResolvedLLVMCallSignatures(
    llvm::Module &Module, bool AnalystSourceProjection,
    std::vector<ResolvedCallRefusal> *Refusals) {
  const auto &Layout = Module.getDataLayout();
  // Binding passed zero for integer positions the call does not set. Now that
  // the body is known, it must not read them. A callee defined in another
  // shard answers when the linked module is validated.
  auto ReadsUnsetInteger = [](const llvm::CallBase &Call,
                              const llvm::Function &Target) {
    const auto First = getLLVMFirstUnsetInteger(Call);
    const auto Banks = getLLVMArgumentBanks(Target);
    if (!First || Target.isDeclaration())
      return false;
    if (!Banks)
      return true;
    for (unsigned I = *First; I < Banks->first; ++I)
      if (!Target.getArg(I)->use_empty())
        return true;
    return false;
  };
  // Why the first call of \p Function that disagrees with its target fails,
  // or nothing.
  const auto FirstRefusal = [&](llvm::Function &Function) -> std::string {
    for (auto &Block : Function)
      for (auto &Instruction : Block)
        if (auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction))
          if (auto *Target = llvm::dyn_cast_or_null<llvm::Function>(
                  constantCallIdentity(Call->getCalledOperand(), Layout,
                                       Layout.getPointerSizeInBits()))) {
            if (ReadsUnsetInteger(*Call, *Target))
              return ("med_llvm_emitter: resolved call in " +
                      Function.getName() +
                      " does not set a register argument " + Target->getName() +
                      " reads")
                  .str();
            if (Call->getFunctionType() == Target->getFunctionType() &&
                Call->getCallingConv() == Target->getCallingConv())
              continue;
            if (AnalystSourceProjection &&
                Call->getMetadata("neverd.source.analyst-call"))
              continue;
            return ("med_llvm_emitter: resolved call in " + Function.getName() +
                    " disagrees with the ABI of " + Target->getName())
                .str();
          }
    return {};
  };
  bool Valid = true;
  for (auto &Function : Module) {
    std::string Reason = FirstRefusal(Function);
    if (Reason.empty())
      continue;
    syncError() << Reason << "\n";
    if (!Refusals)
      return false;
    Valid = false;
    Refusals->push_back({&Function, std::move(Reason)});
  }
  return Valid;
}

//===----------------------------------------------------------------------===//
// CALL / INDIR_CALL -- direct and indirect call lowering
//===----------------------------------------------------------------------===//

void MedLLVMEmitter::defineCallClobbers(const MedOp &Op,
                                        llvm::IRBuilder<> &Builder) {
  if (!CurMedFunc || Op.CallSiteId == 0 || Op.PreservesCallerSaved)
    return;

  for (const MedCallClobber *Record : clobbersAtCall(Op.CallSiteId)) {
    const MedCallClobber &Clobber = *Record;
    if (Clobber.Value.Size == 0)
      continue;
    auto *ClobberTy =
        llvm::cast<llvm::IntegerType>(sizeToType(Clobber.Value.Size));
    auto *Unknown = llvm::UndefValue::get(ClobberTy);
    // What no caller of this function reads of its record is zero.
    llvm::Value *Frozen =
        isUnreadUnsetClobber(*CurMedFunc, Clobber, getTargetRegInfo(TargetArch))
            ? llvm::ConstantInt::get(ClobberTy, 0)
        : PreserveUnknownSourceValues && Clobber.PreservedPrefixSize == 0
            ? llvm_source_unknown::create(Builder, ClobberTy)
            : Builder.CreateFreeze(Unknown, Clobber.Value.display() +
                                                "_call_clobber_unknown");
    if (Clobber.PreservedPrefixSize > 0) {
      llvm::Value *Preserved = getVar(Clobber.PreservedInput, Builder);
      if (Preserved->getType()->isPointerTy())
        Preserved = Builder.CreatePtrToInt(Preserved, ClobberTy);
      else if (Preserved->getType() != ClobberTy)
        Preserved = Builder.CreateZExtOrTrunc(Preserved, ClobberTy);

      unsigned Width = ClobberTy->getBitWidth();
      unsigned PrefixWidth = Clobber.PreservedPrefixSize * 8u;
      llvm::APInt LowMask = llvm::APInt::getLowBitsSet(Width, PrefixWidth);
      auto *LowMaskValue = llvm::ConstantInt::get(ClobberTy, LowMask);
      auto *HighMaskValue = llvm::ConstantInt::get(ClobberTy, ~LowMask);
      llvm::Value *KnownLow = Builder.CreateAnd(Preserved, LowMaskValue);
      llvm::Value *UnknownHigh = Builder.CreateAnd(Frozen, HighMaskValue);
      Frozen = Builder.CreateOr(UnknownHigh, KnownLow,
                                Clobber.Value.display() + "_call_clobber");
    }
    setVar(Clobber.Value, Frozen, Builder);
  }
}

void MedLLVMEmitter::emitCallOp(const MedOp &Op, llvm::IRBuilder<> &Builder,
                                int BlockId, int OpIdx) {
  auto GetInput = [&](uint8_t Idx) -> llvm::Value * {
    if (Idx >= Op.NumInputs)
      return llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
    return getVar(Op.Inputs[Idx], Builder);
  };
  llvm::Value *Result = nullptr;
  // Elide a Darwin stack-probe call (____chkstk_darwin).  It is invoked
  // GOT-indirect with its allocation size in a fixed register (x9) the lifter
  // does not model, so re-emitting it with the recovered argument registers
  // makes the probe walk off the stack and fault.  The probe is pure (it only
  // touches guard pages) and the dynamic allocation it guards is
  // independently lowered to a real alloca, so dropping it preserves
  // semantics.  chkstk leaves the result register untouched and clang never
  // reads it, so a defined-but-unused zero keeps any (dead) downstream use
  // well-typed.
  if (isStackProbeCall(Op)) {
    if (Op.Output.Size > 0)
      setVar(Op.Output,
             llvm::ConstantInt::get(
                 llvm::Type::getIntNTy(*Ctx, Op.Output.Size * 8u), 0),
             Builder);
    return;
  }

  // The function whose scope this handler ends goes on where its local unwind
  // says, which the C that calls the handler learns from its result.
  if (CurFunc->hasFnAttribute(windows_eh_md::HandlerResumesParent)) {
    const auto Block =
        llvm::find_if(CurMedFunc->Blocks, [&](const MedBlock &Candidate) {
          return Candidate.Id == BlockId;
        });
    if (const auto Resume = med_llvm_eh::sehHandlerResume(
            *Img, *CurMedFunc, *Block, static_cast<size_t>(OpIdx))) {
      auto *Return = med_llvm_eh::returnHandlerResume(Builder, *Resume);
      if (SourceMap && Op.OriginSeq >= 0)
        SourceMap->Observations.push_back(
            {CurMedFunc->Entry, {Op.Addr, Op.OriginSeq}, Return});
      return;
    }
  }

  const MedCallInfo *CI =
      CurMedFunc ? CurMedFunc->findCall(BlockId, OpIdx) : nullptr;
  if (Op.IntegerCallSignature &&
      (!hasBoundIntegerCallArguments(Op) || !CI ||
       CI->Args.size() + 1 != Op.NumInputs ||
       !std::equal(CI->Args.begin(), CI->Args.end(), Op.Inputs.begin() + 1))) {
    syncError() << "med_llvm_emitter: integer header call lost its bound "
                   "operands\n";
    FatalCodePointerResolution = true;
    return;
  }
  if (Op.ScalarCallSignature &&
      (!CI ||
       !recoveredFloatingCallArguments(Op, *CI, TargetArch, TargetFormat))) {
    syncError() << "med_llvm_emitter: header call lost its checked scalar "
                   "or HFA carriers\n";
    FatalCodePointerResolution = true;
    return;
  }
  if (Op.ScalarCallSignature && !Op.SourceCallHint && Dbg && Img) {
    const std::string Name = importCalleeName(*Img, CI->TargetAddr);
    if (!Name.empty())
      if (const auto Header = Dbg->resolvePrototype(Name);
          Header && !floatingHeaderCall(*Header, TargetArch, TargetFormat, Op,
                                        *CI, Img)) {
        syncError() << "med_llvm_emitter: selected header disagrees with the "
                       "bound call carriers\n";
        FatalCodePointerResolution = true;
        return;
      }
  }
  // Address fragments are legal only while an address-forming expression is
  // being completed. Audit every call escape before ABI classification: an
  // indirect target, integer-class argument, FP/vector argument, or variadic
  // tail can otherwise bypass tryResolvePointerArg and leak a stale page VA.
  if (Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs > 0)
    rejectEscapingAddressFragment(Op.Inputs[0], "an indirect call target");
  if (CI)
    for (const MedVar &Arg : CI->Args)
      rejectEscapingAddressFragment(Arg, "a call argument");

  std::vector<llvm::Value *> CookieArguments;
  auto *CookieCheck = prepareX86RegistrationCookieCall(
      Op, BlockId, OpIdx, Builder, CookieArguments);
  if (FatalCodePointerResolution)
    return;

  llvm::Value *Target = nullptr;
  const MedOp *Authentication = AArch64AuthenticatedCalls.lookup(&Op);
  llvm::SmallVector<llvm::OperandBundleDef, 1> AuthenticationBundles;
  if (Authentication) {
    const auto Integer = [&](const MedVar &Value) {
      auto *Result = getVar(Value, Builder);
      return Result->getType()->isPointerTy()
                 ? Builder.CreatePtrToInt(Result, Builder.getInt64Ty())
                 : Result;
    };
    Target = Integer(Authentication->Inputs[1]);
    llvm::SmallVector<llvm::Value *, 2> Operands{
        Builder.getInt32(Authentication->Inputs[2].ConstVal),
        Integer(Authentication->Inputs[3])};
    AuthenticationBundles.emplace_back(kAArch64PAuthCallBundle, Operands);
  } else if (Op.Opcode == NdOp::INDIR_CALL &&
             !getX86RegistrationSEHRuntimeTarget(Op)) {
    if (Op.NumInputs > 0)
      Target = tryResolveIndirectCallTarget(Op.Inputs[0], Builder);
    if (!Target)
      Target = GetInput(0);
  }
  uint64_t CallAddr = Op.Inputs[0].isConst() ? Op.Inputs[0].ConstVal : 0;
  // A source prototype changes the callable type, not the original target's
  // identity or instruction mode. Bind the same facts on both the ordinary
  // and explicit source-call paths before either publishes its declaration.
  const auto bindCalleeSourceIdentity = [&](llvm::Function &Callee) {
    if (Op.Opcode == NdOp::CALL && CallAddr > 1 && Callee.isDeclaration()) {
      auto VAOr = rewrite_source::getOriginalVA(Callee);
      if (VAOr && !*VAOr)
        rewrite_source::setOriginalVA(Callee, CallAddr);
    }
    if (Img && isMIPS(TargetArch) && hasCompressedMIPSCode(Img->Mode) && CI &&
        !CI->IsIndirect)
      if (const auto Mode = Img->instructionModeAt(CallAddr))
        mips::applyInstructionModeLLVMAttributes(Callee, *Mode);
  };
  const Section *TargetSection =
      Img && CallAddr != 0 ? Img->getSectionFor(CallAddr) : nullptr;
  const bool IsObjCMessageStub =
      TargetSection && Img->isMachO() &&
      TargetSection->Name == section_names::macho::ObjCStubs;

  auto canonicalizeObjectCallee = [&](llvm::StringRef Name) -> std::string {
    if (!Img || TargetFormat != BinaryFormat::MachO || Name.empty())
      return Name.str();

    va_t TargetAddr = CallAddr;
    if (TargetAddr == 0 && CI)
      TargetAddr = CI->TargetAddr;
    bool IsObjectName = false;
    if (TargetAddr != 0) {
      if (const Import *Imp = Img->findImportStubAt(TargetAddr))
        IsObjectName = Imp->Name == Name;
      if (!IsObjectName)
        if (auto It = EffectiveImportStorageSlots.find(TargetAddr);
            It != EffectiveImportStorageSlots.end())
          IsObjectName = It->second.Name == Name;
    }
    // A relocatable object's first function can have address zero.  Its
    // symbol still proves the object-file spelling, whereas zero by itself
    // is only an absent-address sentinel for the import lookups above.
    if (!IsObjectName)
      for (const Symbol &Sym : Img->Symbols)
        if (Sym.Addr == TargetAddr && Sym.Name == Name) {
          IsObjectName = true;
          break;
        }
    if (!IsObjectName)
      for (const Export &Exp : Img->Exports)
        if (Exp.Addr == TargetAddr && Exp.Name == Name) {
          IsObjectName = true;
          break;
        }
    if (!IsObjectName)
      for (const RelocationEntry &Rel : Img->Relocations)
        if ((Rel.Address == Op.Addr || Rel.Address == Op.Addr + 1) &&
            Rel.SymbolName == Name) {
          IsObjectName = true;
          break;
        }

    return IsObjectName ? llvm_name::fromObjectSymbol(Name, TargetFormat).str()
                        : Name.str();
  };

  // A local unwind may be in an outlined body that no active scope row
  // calls. Its second argument still names an instruction of another
  // function. Only that runtime argument may use the same parent-relative
  // spelling as a certified handler. No frame or transfer is inferred.
  auto SourceUnwindIP = [&](const MedVar &Arg) -> llvm::Value * {
    if (!AnalysisRecoveryForSource || TargetArch != Arch::AArch64 ||
        TargetFormat != BinaryFormat::COFF || !Img || Img->IsRelocatable ||
        usesOriginalImageStorage() || Op.Opcode != NdOp::CALL || !CallAddr ||
        !Arg.isConst() || Arg.Size != Img->getPointerSize() ||
        (Arg.Provenance != ConstantAddressProvenance::Address &&
         Arg.Provenance != ConstantAddressProvenance::CodeAddress))
      return nullptr;
    if (!isLowSEHLocalUnwindCallee(*Img, CallAddr))
      return nullptr;
    const va_t Target = Arg.ConstVal;
    const auto *Owner = Img->ExceptionMetadata.findFunction(Target);
    if (!Owner || Owner->Kind != RuntimeFunctionKind::Primary ||
        Owner->ParseStatus != ExceptionParseStatus::Complete || !Owner->SEH ||
        Owner->CodeRange.Begin == Target || !CurMedFunc ||
        Owner->CodeRange.Begin == CurMedFunc->Entry ||
        Target % sizeof(uint32_t) || Img->DataInCode.count(Target) ||
        Owner->CodeRange.End - Target < sizeof(uint32_t) ||
        Img->hasKnownFunctionEntryAt(Target) ||
        occurrenceHasAddressFragmentTaint(Arg) ||
        !Img->hasExecutableCodeOwnerRange(Target, sizeof(uint32_t)) ||
        ConflictingLiftedCodeBlocks.count(Target) ||
        EmittedFuncNames.count(Target))
      return nullptr;
    // The decoded block, unwind table and emitted code range must all
    // identify the same parent. A competing range cannot choose the base.
    const auto Block = LiftedCodeBlocks.find(Target);
    auto *Parent = resolveLiftedFunctionEntry(Owner->CodeRange.Begin);
    if (!Parent || Block == LiftedCodeBlocks.end() || !Block->second ||
        Block->second->getParent() != Parent)
      return nullptr;
    auto *Interior = llvm::dyn_cast_or_null<llvm::ConstantExpr>(
        resolveLiftedFunctionInterior(Target));
    if (!Interior ||
        Interior->getOpcode() != llvm::Instruction::GetElementPtr ||
        Interior->getOperand(0) != Parent)
      return nullptr;
    return Builder.CreatePtrToInt(Interior, sizeToType(Arg.Size), "unwind.ip");
  };

  // longjmp unwinds to the frame setjmp keeps, which is the one the emitted
  // function runs in, not the original's.
  auto EstablisherFrame = [&](const MedVar &Arg) -> llvm::Value * {
    if (!Img || !CurMedFunc ||
        !passesEstablisherFrame(*Img, *CurMedFunc, Op, Arg))
      return nullptr;
    auto *Frame =
        TargetArch == Arch::X64
            ? Builder.CreateIntrinsic(
                  llvm::Intrinsic::frameaddress,
                  {llvm::PointerType::getUnqual(*Ctx)},
                  {llvm::ConstantInt::get(llvm::Type::getInt32Ty(*Ctx), 0)})
            : Builder.CreateIntrinsic(llvm::Intrinsic::sponentry,
                                      {llvm::PointerType::getUnqual(*Ctx)}, {});
    return Builder.CreatePtrToInt(Frame, sizeToType(Arg.Size), "establisher");
  };

  std::vector<llvm::Value *> Args;
  // The arguments that name code or a frame of the emitted unit already.
  std::set<size_t> NamedArgs;
  if (CI) {
    for (auto &Arg : CI->Args) {
      llvm::Value *Value = nullptr;
      if (Args.size() == kSetjmpFrameArgument) {
        Value = SourceUnwindIP(Arg);
        if (!Value)
          Value = EstablisherFrame(Arg);
      }
      if (!Value)
        Value =
            tryResolveCodeAddressValue(Arg, /*RequireCodeRole=*/false, Builder);
      if (Value)
        NamedArgs.insert(Args.size());
      Args.push_back(Value ? Value : getVar(Arg, Builder));
    }
  }
  // This is a typed binary80 argument even when the caller stores its bits
  // as i80, or emits a declaration because the callee body was not selected.
  if (Op.X87ArgumentInput) {
    const unsigned Count = Op.X87ImportArguments ? Op.X87ImportArguments : 1;
    if (Args.size() < Count ||
        (Op.X87ImportArguments && Args.size() != Count) ||
        llvm::any_of(llvm::ArrayRef(Args).take_back(
                         std::min<size_t>(Count, Args.size())),
                     [](llvm::Value *Value) {
                       return !Value->getType()->isIntegerTy(80) &&
                              !Value->getType()->isX86_FP80Ty();
                     })) {
      syncError() << "med_llvm_emitter: checked x87 call has no binary80 "
                     "argument in "
                  << (CurMedFunc ? CurMedFunc->Name : "<unknown>") << "\n";
      FatalCodePointerResolution = true;
      return;
    }
    for (size_t I = Args.size() - Count; I < Args.size(); ++I)
      if (Args[I]->getType()->isIntegerTy(80))
        Args[I] =
            Builder.CreateBitCast(Args[I], llvm::Type::getX86_FP80Ty(*Ctx));
  }

  // An untyped call returns one integer carrier unless LowIR explicitly
  // models a wider result. Inventing i64 on a 32-bit target consumes a second
  // register and, on big-endian o32, makes a truncation read v1 instead of v0.
  const unsigned ReturnBytes =
      std::max<unsigned>(getTargetRegInfo(TargetArch).PointerSize,
                         std::min<unsigned>(Op.Output.Size, sizeof(uint64_t)));
  auto *RetTy = llvm::Type::getIntNTy(*Ctx, ReturnBytes * 8);
  auto *I8Ty = llvm::Type::getInt8Ty(*Ctx);
  auto *I32Ty = llvm::Type::getInt32Ty(*Ctx);
  auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
  auto *PtrTy = llvm::PointerType::getUnqual(*Ctx);

  std::vector<llvm::Type *> ArgTypes;
  for (auto *A : Args)
    ArgTypes.push_back(A->getType());

  // A multi-register return is represented in MedIR as one flat temporary
  // followed by SUBBYTES extracts into its physical return registers.  Recover
  // the corresponding LLVM aggregate type once, for both direct imports and
  // indirect calls.  Direct unknown externs previously kept the default i64
  // declaration even after call-site modeling had proven an X0:X1 result.
  auto inferAggregateReturnType = [&]() -> llvm::Type * {
    if (Op.Output.Kind != MedVar::Temp || Op.Output.Size == 0 || !CurMedFunc)
      return nullptr;
    if (Op.RegisterReturnFields) {
      std::vector<llvm::Type *> Types;
      for (const auto &Field : *Op.RegisterReturnFields)
        Types.push_back(Field.IsFP
                            ? (Field.Size == 4 ? llvm::Type::getFloatTy(*Ctx)
                                               : llvm::Type::getDoubleTy(*Ctx))
                            : llvm::Type::getIntNTy(*Ctx, Field.Size * 8));
      return llvm::StructType::get(*Ctx, Types);
    }
    const auto &TRI = getTargetRegInfo(TargetArch);
    std::map<unsigned, llvm::Type *> FieldsByOffset;
    for (const auto &Blk2 : CurMedFunc->Blocks) {
      if (Blk2.Id != BlockId)
        continue;
      for (size_t J = static_cast<size_t>(OpIdx) + 1; J < Blk2.Ops.size();
           ++J) {
        const auto &Ex = Blk2.Ops[J];
        if (Ex.Opcode != NdOp::SUBBYTES || Ex.NumInputs < 2 ||
            Ex.Inputs[0].Kind != MedVar::Temp ||
            Ex.Inputs[0].Id != Op.Output.Id ||
            Ex.Inputs[0].SSAVer != Op.Output.SSAVer ||
            !Ex.Inputs[1].isConst() || Ex.Output.Kind != MedVar::Reg)
          continue;
        unsigned Offset = static_cast<unsigned>(Ex.Inputs[1].ConstVal);
        uint16_t Size = Ex.Output.Size ? Ex.Output.Size : 8;
        if (Offset + Size > Op.Output.Size)
          continue;
        llvm::Type *FieldTy = TRI.isVectorReg(Ex.Output.RegOff)
                                  ? (Size <= 4 ? llvm::Type::getFloatTy(*Ctx)
                                               : llvm::Type::getDoubleTy(*Ctx))
                                  : llvm::Type::getIntNTy(*Ctx, Size * 8);
        FieldsByOffset.emplace(Offset, FieldTy);
      }
      break;
    }
    if (FieldsByOffset.size() < 2)
      return nullptr;
    std::vector<llvm::Type *> FieldTys;
    unsigned ExpectedOffset = 0;
    for (const auto &[Offset, FieldTy] : FieldsByOffset) {
      if (Offset != ExpectedOffset)
        return nullptr;
      FieldTys.push_back(FieldTy);
      ExpectedOffset += FieldTy->getPrimitiveSizeInBits() / 8;
    }
    if (ExpectedOffset != Op.Output.Size)
      return nullptr;
    return llvm::StructType::get(*Ctx, FieldTys);
  };
  llvm::Type *AggregateRetTy = inferAggregateReturnType();
  llvm::Type *DefaultRetTy = AggregateRetTy ? AggregateRetTy : RetTy;
  // The bound operands and the source result are independent facts. Do
  // not infer void from an unused integer call, or invent a result word
  // when the verified declaration explicitly returns none.
  const bool BoundVoid =
      Op.IntegerCallSignature && !Op.Output.Size && CI->SourceCalleeType &&
      CI->SourceCalleeType->RetType &&
      CI->SourceCalleeType->RetType->Kind == NdTypeKind::Void;
  if (BoundVoid)
    DefaultRetTy = Builder.getVoidTy();
  const bool X87Result =
      Op.Output.Kind == MedVar::Reg && Op.Output.Size == 10 &&
      getTargetRegInfo(TargetArch).isX87StackReg(Op.Output.RegOff);
  if (X87Result)
    DefaultRetTy = llvm::Type::getX86_FP80Ty(*Ctx);
  else if (Op.X87ArgumentInput && !AggregateRetTy &&
           Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
           Op.Output.RegOff == getTargetRegInfo(TargetArch).IntReturnReg)
    DefaultRetTy = llvm::Type::getIntNTy(*Ctx, Op.Output.Size * 8);

  llvm::GlobalValue *KnownTarget =
      Target && !Authentication
          ? constantCallIdentity(Target, Mod->getDataLayout(),
                                 getTargetRegInfo(TargetArch).PointerSize * 8)
          : nullptr;
  std::string IndirectImportName;
  bool PreserveHeaderTarget = Authentication != nullptr;
  std::optional<FunctionSym> VariadicHeader;
  if (Op.CalleeVariadicFrom >= 0 && Img && CI) {
    const std::string Name = importCalleeName(*Img, CI->TargetAddr);
    std::optional<FunctionSym> Header;
    if (Dbg)
      Header = Name.empty() ? Dbg->resolveCallSite(Op.Addr)
                            : Dbg->resolvePrototype(Name);
    if (!Header && !Name.empty())
      Header = libc::runtimeVariadicPrototype(Name, TargetArch, TargetFormat);
    if (Header &&
        libc::variadicCallArguments(*Header, TargetArch, TargetFormat) &&
        Header->Params.size() == static_cast<size_t>(Op.CalleeVariadicFrom) &&
        CI->VarArgFixedCount == Op.CalleeVariadicFrom &&
        Args.size() >= Header->Params.size()) {
      VariadicHeader = std::move(*Header);
      IndirectImportName = Name;
      PreserveHeaderTarget = !Name.empty() && Target && !KnownTarget;
    }
    if (!VariadicHeader) {
      syncError() << "med_llvm_emitter: variadic header call lost its checked "
                     "fixed prefix\n";
      FatalCodePointerResolution = true;
      return;
    }
  }
  if ((Op.CalleeFloatReturnBytes || Op.ScalarCallSignature) && Target && Img &&
      CI && Dbg) {
    const std::string Name = importCalleeName(*Img, CI->TargetAddr);
    if (!Name.empty())
      if (const auto Header = Dbg->resolvePrototype(Name);
          Header &&
          floatingHeaderCall(*Header, TargetArch, TargetFormat, Op, *CI, Img)) {
        IndirectImportName = Name;
        // A declaration proves the ABI of this import slot. It does not
        // replace a writable slot's current contents with the initial symbol.
        PreserveHeaderTarget = !KnownTarget;
      }
  }
  if (Op.X87ImportArguments) {
    if (!Img || !CI ||
        x87CRTImportArguments(*Img, CI->TargetAddr) != Op.X87ImportArguments) {
      syncError() << "med_llvm_emitter: CRT x87 call lost its checked import "
                     "identity\n";
      FatalCodePointerResolution = true;
      return;
    }
    // The slot proves the special ABI, but its runtime contents remain the
    // call target. A writable IAT must not become a fixed-symbol call merely
    // because the imported routine's name is known.
    IndirectImportName = importCalleeName(*Img, CI->TargetAddr);
  }
  if (KnownTarget && !llvm::isa<llvm::Function>(KnownTarget)) {
    const auto It =
        ImportedSymbolPlaceholders.find(KnownTarget->getName().str());
    const auto Header = Dbg && CI
                            ? Dbg->resolvePrototype(KnownTarget->getName())
                            : std::nullopt;
    if (It != ImportedSymbolPlaceholders.end() && It->second == KnownTarget &&
        (libc::libcArityForSymbol(It->first, TargetLibC,
                                  getTargetRegInfo(TargetArch).PointerSize) ||
         (Header && floatingHeaderCall(*Header, TargetArch, TargetFormat, Op,
                                       *CI, Img)) ||
         (Op.X87ImportArguments && isX87CRTImportName(It->first)) ||
         libc::varArgFixedCount(stripLeadingUnderscores(It->first),
                                TargetLibC)))
      IndirectImportName = It->first;
  }

  // An exact immutable import identity uses the same ABI materializer as a
  // direct call. It must not wait for some later body to promote the import's
  // data placeholder into a Function: LLVM can fold that pointer after
  // emission.
  auto calleeSymbol = [&]() -> std::string {
    if (!IndirectImportName.empty())
      return IndirectImportName;
    if (CI && !CI->TargetName.empty() &&
        !CI->TargetName.starts_with(kAutoFuncPrefix))
      return canonicalizeObjectCallee(CI->TargetName);
    if (CallAddr != 0 ||
        (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())) {
      auto FnIt = FuncNames.find(CallAddr);
      if (FnIt != FuncNames.end())
        return canonicalizeObjectCallee(FnIt->second);
    }
    return {};
  };
  std::string ResolvedCalleeName = [&]() -> std::string {
    std::string Name = calleeSymbol();
    if (IndirectImportName.empty() && Img && CallAddr > 1 &&
        Op.Opcode == NdOp::CALL) {
      // A source spelling can belong to several file-local functions.
      // Use the name reserved for this definition, not the first one
      // found by spelling. Import veneers still call through the import.
      const auto It = EmittedFuncNames.find(CallAddr);
      if (It == EmittedFuncNames.end())
        qualifyELFLinkName(ELFLinkOwners, *Img, CallAddr, Name);
      else if (hasELFLinkNames(*Img) && It->second != Name &&
               !It->second.empty() && !Img->findImportAt(CallAddr) &&
               !Img->findImportStubAt(CallAddr))
        return It->second;
    }
    if (IndirectImportName.empty() && Img && CallAddr > 1 && !Name.empty())
      if (auto Shadow =
              peImportShadowName(PEImportCNames, *Img, CallAddr, Name))
        return std::move(*Shadow);
    return Name;
  }();

  const std::optional<counted_write::Semantics> SafetyShape =
      counted_write::classify(ResolvedCalleeName, TargetFormat);
  auto AttachSafetyCallsite = [&](llvm::CallBase &Call) {
    if (!SafetyShape || !CurMedFunc || BlockId < 0 || OpIdx < 0 ||
        Op.OriginSeq < 0 || Op.CallSiteId == 0)
      return;
    safety_callsite_md::SafetyCallsiteRecord Record;
    Record.Occurrence.FuncEntry = CurMedFunc->Entry;
    Record.Occurrence.CallVA = Op.Addr;
    Record.Occurrence.BlockId = static_cast<uint32_t>(BlockId);
    Record.Occurrence.OpIdx = static_cast<uint32_t>(OpIdx);
    Record.Occurrence.OriginSeq = static_cast<uint32_t>(Op.OriginSeq);
    Record.Occurrence.CallSiteId = Op.CallSiteId;
    Record.Kind = SafetyShape->Kind;
    Record.DestinationOperandIndex = SafetyShape->DestinationOperandIndex;
    Record.LengthOperandIndex = SafetyShape->LengthOperandIndex;
    Record.ElementBytes = SafetyShape->ElementBytes;
    if (llvm::Error Error = safety_callsite_md::attach(Call, Record))
      llvm::consumeError(std::move(Error));
  };

  bool KernelDeclaration = false;
  if (PreserveUnknownSourceValues && Img && Img->AArch64LinuxKernel && CI &&
      CI->SourceCallHint) {
    const auto &ABIs = Img->AArch64LinuxKernel->RoutineABIs;
    if (Op.Opcode == NdOp::CALL) {
      // A direct BTF binding need not have a well-known routine role. Use
      // the fixed declaration bound to this occurrence and this target,
      // not an unknown external's variadic fallback when the body is absent.
      KernelDeclaration = ABIs.contains(CallAddr) ||
                          (Op.SourceCallHint == CI->SourceCallHint &&
                           aarch64LinuxDirectDeclaration(*CI, CallAddr));
    } else if (CurMedFunc) {
      const auto Entry = ABIs.find(CurMedFunc->Entry);
      KernelDeclaration =
          (Entry != ABIs.end() && aarch64LinuxGuardedCallback(Entry->second)) ||
          Img->AArch64LinuxKernel->transfersToHost(*Img, CurMedFunc->Entry,
                                                   Op.Addr);
    }
  }
  const bool NativeValueCall =
      CI && CI->SourceCallHint &&
      CI->SourceCallHint->CallKind == SourceCallTypeHint::Kind::Native &&
      (KernelDeclaration ||
       (TargetFormat == BinaryFormat::ELF && isMIPS(TargetArch) &&
        CI->SourceCallHint->Signature.MIPSRecords) ||
       (TargetFormat == BinaryFormat::MachO && TargetArch == Arch::AArch64 &&
        (Authentication ||
         sourceCallUsesMachineABI(*CI->SourceCallHint, TargetFormat, false) ||
         (Op.Opcode == NdOp::INDIR_CALL &&
          CI->SourceCallHint->Signature.HasExplicitABI &&
          CI->SourceCallHint->Signature.Convention ==
              SourceFunctionTypeHint::ConventionKind::C &&
          !hasIndirectSourceParameters(CI->SourceCallHint->Signature) &&
          CI->SourceCallHint->Signature.ReturnLocation.Kind !=
              SourceABICarrierKind::IndirectResultPointer))));
  if (CI && CI->SourceCallHint &&
      (CI->SourceCallHint->CallKind == SourceCallTypeHint::Kind::Analyst ||
       NativeValueCall)) {
    const auto &Hint = *CI->SourceCallHint;
#define LLVM_SOURCE_CALL_VALUE(Type, Name, Value) constexpr Type Name = Value;
#define LLVM_SOURCE_CALL_TEXT(Name, Text) constexpr char Name[] = Text;
#include "MedLLVMSourceCall.def"
    const bool RetainResultStorage = sourceCallRetainsResultStorage(Hint);
    const bool MachineCall =
        sourceCallUsesMachineABI(Hint, TargetFormat, Authentication);
    std::string Diagnostic;
    auto Refuse = [&](llvm::StringRef Reason) {
      syncError() << "source call contract: " << Reason << "\n";
      FatalCodePointerResolution = true;
    };
    const bool Analyst = Hint.CallKind == SourceCallTypeHint::Kind::Analyst;
    const bool ValidOccurrence =
        Analyst ? AnalystSourceProjection && Hint.AnalystSite &&
                      Hint.AnalystSite->Instruction == Op.Addr &&
                      Hint.AnalystSite->Sequence == Op.OriginSeq
                : (Target || (Op.Opcode == NdOp::CALL && CallAddr)) &&
                      Hint.Signature.Convention ==
                          SourceFunctionTypeHint::ConventionKind::C &&
                      Hint.AnalystFixedCount < 0 && !Hint.ByValueCopy &&
                      (!hasIndirectSourceParameters(Hint.Signature) ||
                       sourceCallRetainsNativeCarriers(Hint)) &&
                      (Hint.Signature.ReturnLocation.Kind !=
                           SourceABICarrierKind::IndirectResultPointer ||
                       RetainResultStorage);
    if (!ValidOccurrence || Hint.Signature.Architecture != TargetArch ||
        !validateSourceABI(Hint.Signature, Diagnostic) ||
        Args.size() != sourceABIParameters(Hint.Signature).size() +
                           unsigned(RetainResultStorage)) {
      Refuse(kSourceCallInvalidBinding);
      return;
    }
    std::vector<llvm::Type *> Types;
    std::vector<llvm::Value *> Values;
    const auto Bindings = sourceABIParameters(Hint.Signature);
    std::vector<llvm::Value *> Carriers;
    const auto Bits = [&](llvm::Type *T) -> unsigned {
      return T->isPointerTy() ? Mod->getDataLayout().getPointerSizeInBits()
                              : T->getPrimitiveSizeInBits().getFixedValue();
    };
    if (RetainResultStorage &&
        (Bits(Args.back()->getType()) !=
             Hint.Signature.ReturnLocation.ValueBytes * kSourceCallByteBits ||
         llvm::isa<llvm::UndefValue, llvm::PoisonValue>(Args.back()))) {
      Refuse(kSourceCallCarrierMissing);
      return;
    }
    if (RetainResultStorage && Hint.Signature.MIPSRecords) {
      auto *Address = Args.back();
      Types.push_back(PtrTy);
      Values.push_back(Address->getType()->isPointerTy()
                           ? Address
                           : Builder.CreateIntToPtr(Address, PtrTy));
    }
    for (unsigned I = 0; I < Bindings.size(); ++I) {
      auto *Type = mapNdtype(Bindings[I].Type);
      auto *Value = Args[I];
      if (!Type || Bits(Type) != Bits(Value->getType()) ||
          llvm::isa<llvm::UndefValue, llvm::PoisonValue>(Value)) {
        Refuse(kSourceCallCarrierMissing);
        return;
      }
      if (Type != Value->getType()) {
        if (Type->isPointerTy())
          Value = Builder.CreateIntToPtr(Value, Type);
        else if (Value->getType()->isPointerTy())
          Value = Builder.CreatePtrToInt(Value, Type);
        else
          Value = Builder.CreateBitCast(Value, Type);
      }
      Carriers.push_back(Value);
    }
    const auto IntegerBits = [&](llvm::Value *Value) -> llvm::Value * {
      if (Value->getType()->isPointerTy())
        return Builder.CreatePtrToInt(Value, I64Ty);
      if (Value->getType()->isIntegerTy())
        return Value;
      return Builder.CreateBitCast(
          Value, llvm::Type::getIntNTy(
                     *Ctx, Value->getType()->getPrimitiveSizeInBits()));
    };
    const auto Pack = [&](llvm::ArrayRef<llvm::Value *> Parts,
                          llvm::ArrayRef<SourceAggregateMember> Members,
                          unsigned Bytes) {
      auto *Integer = llvm::Type::getIntNTy(*Ctx, Bytes * kSourceCallByteBits);
      llvm::Value *Value = llvm::ConstantInt::get(Integer, 0);
      for (unsigned I = 0; I < Parts.size(); ++I) {
        auto *Part = Builder.CreateZExtOrTrunc(IntegerBits(Parts[I]), Integer);
        if (Members[I].ByteOffset)
          Part = Builder.CreateShl(Part,
                                   Members[I].ByteOffset * kSourceCallByteBits);
        Value = Builder.CreateOr(Value, Part);
      }
      return Value;
    };
    if (Hint.Signature.MIPSRecords) {
      const auto Arguments =
          llvmMIPSRecordArguments(*Ctx, Hint.Signature, Bindings);
      for (const auto &A : Arguments) {
        if (!A.PieceCount) {
          Types.push_back(A.Type);
          Values.push_back(llvm::UndefValue::get(A.Type));
          continue;
        }
        auto *Value = Carriers[A.FirstPiece];
        if (A.PieceCount == 2) {
          const auto First = A.FirstPiece;
          SourceAggregateMember Members[] = {
              {Bindings[First].Type, Bindings[First].ByteOffset},
              {Bindings[First + 1].Type, Bindings[First + 1].ByteOffset}};
          Value = Pack(llvm::ArrayRef(Carriers).slice(First, 2), Members, 8);
        }
        if (Value->getType() != A.Type)
          Value = A.Type->isIntegerTy() ? IntegerBits(Value)
                                        : Builder.CreateBitCast(Value, A.Type);
        Types.push_back(A.Type);
        Values.push_back(Value);
      }
    } else {
      size_t At = 0;
      for (const auto &Parameter : Hint.Signature.Parameters) {
        if (Parameter.Components.empty()) {
          Types.push_back(Carriers[At]->getType());
          Values.push_back(Carriers[At++]);
          continue;
        }
        const auto Members = sourceABIValueMembers(Parameter.Type);
        const llvm::ArrayRef<llvm::Value *> Parts(Carriers.data() + At,
                                                  Members.size());
        At += Members.size();
        auto *Packed = Pack(Parts, Members, Parameter.Type->Size);
        if (Parameter.Type->Kind == NdTypeKind::Int) {
          Types.push_back(Packed->getType());
          Values.push_back(Packed);
          continue;
        }
        const bool Floating = Members.front().Type->Kind == NdTypeKind::Float ||
                              isSourceAArch64VectorType(Members.front().Type);
        auto *Array = llvm::cast<llvm::ArrayType>(
            llvmSourceCallValueType(*Ctx, Parameter.Type, /*Parameter=*/true));
        const unsigned Count = Array->getNumElements();
        llvm::Value *Value = llvm::PoisonValue::get(Array);
        for (unsigned I = 0; I < Count; ++I) {
          auto *Part =
              Floating
                  ? Parts[I]
                  : Builder.CreateZExtOrTrunc(
                        Builder.CreateLShr(Packed, I * kSourceCallWordBytes *
                                                       kSourceCallByteBits),
                        I64Ty);
          if (Part->getType() != Array->getElementType())
            Part = Builder.CreateBitCast(Part, Array->getElementType());
          Value = Builder.CreateInsertValue(Value, Part, {I});
        }
        Types.push_back(Array);
        Values.push_back(Value);
      }
    }
    const unsigned Fixed =
        Hint.AnalystFixedCount < 0 ? Types.size() : Hint.AnalystFixedCount;
    if (Fixed > Types.size()) {
      Refuse("the variadic prefix exceeds the available operands");
      return;
    }
    std::vector<llvm::Type *> Prefix(Types.begin(), Types.begin() + Fixed);
    auto *ReturnType = MachineCall
                           ? llvm::Type::getVoidTy(*Ctx)
                           : llvmSourceCallResultType(*Ctx, Hint.Signature);
    const auto ReturnMembers = sourceValueMembers(Hint.Signature.ReturnType);
    auto *FT = llvm::FunctionType::get(ReturnType, Prefix,
                                       Hint.AnalystFixedCount >= 0);
    llvm::Value *Callable = Target;
    if (!Callable) {
      auto Name = ResolvedCalleeName;
      if (Name.empty() && CallAddr)
        Name = CI->TargetName.empty()
                   ? (kAutoFuncPrefix + llvm::utohexstr(CallAddr)).str()
                   : CI->TargetName;
      if (Name.empty()) {
        Refuse("the original target is unresolved");
        return;
      }
      Callable = Mod->getNamedValue(Name);
      if (!Callable) {
        auto *DeclarationType = KernelDeclaration || Hint.Signature.MIPSRecords
                                    ? FT
                                    : llvm::FunctionType::get(I64Ty, true);
        unsigned Convention = llvm::CallingConv::C;
        if (AnalystTargets)
          if (const auto It = AnalystTargets->find(Name);
              It != AnalystTargets->end()) {
            DeclarationType = It->second.first;
            Convention = It->second.second;
          }
        auto *Declaration = llvm::Function::Create(
            DeclarationType, llvm::GlobalValue::ExternalLinkage, Name, Mod);
        Declaration->setCallingConv(Convention);
        if (KernelDeclaration && !Analyst && DeclarationType == FT)
          setAArch64LinuxDeclarationTypes(*Declaration, Hint.Signature,
                                          Bindings);
        Callable = Declaration;
      }
      if (auto *Function = llvm::dyn_cast<llvm::Function>(Callable))
        bindCalleeSourceIdentity(*Function);
    }
    if (Callable->getType()->isIntegerTy())
      Callable = Builder.CreateIntToPtr(Callable, PtrTy);
    llvm::CallInst *Call;
    llvm::Value *MachineResult = nullptr;
    if (MachineCall) {
      const auto Results = sourceResultCallResults(Hint.Signature);
      auto *Function = Builder.GetInsertBlock()->getParent();
      Function->removeFnAttr(llvm::Attribute::NoUnwind);
      Function->setUWTableKind(llvm::UWTableKind::Async);
      Function->addFnAttr(kResultCallFrameAttribute, kResultCallFrameAll);
      llvm::IRBuilder<> Allocation(&Function->getEntryBlock(),
                                   Function->getEntryBlock().begin());
      const auto Layout = sourceResultCallPacketLayout(Bindings, Results);
      auto *Packet =
          Allocation.CreateAlloca(I64Ty, Allocation.getInt64(Layout.Words));
      Packet->setAlignment(llvm::Align(Layout.Alignment));
      auto *Address = Builder.CreatePtrToInt(Callable, I64Ty);
      // A named symbol is a compiler code address. An original indirect
      // operand is already machine bits and must never be stripped here.
      if (!Target)
        Address =
            Builder.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                                   Mod, llvm::Intrinsic::ptrauth_strip),
                               {Address, Builder.getInt32(kAArch64PAuthKeyIA)});
      std::optional<unsigned> Key;
      llvm::Value *Modifier = Builder.getInt64(0);
      if (Authentication) {
        Key = Authentication->Inputs[2].ConstVal;
        Modifier = IntegerBits(getVar(Authentication->Inputs[3], Builder));
      }
      std::vector<llvm::Value *> PacketValues{
          Address, Modifier,
          RetainResultStorage ? IntegerBits(Args.back()) : Builder.getInt64(0),
          Builder.getInt64(sourceResultCallStackBytes(Bindings))};
      PacketValues.insert(PacketValues.end(), Carriers.begin(), Carriers.end());
      for (unsigned I = 0; I < PacketValues.size(); ++I) {
        // Direct results have no x8 input. Pass the stack size as an assembly
        // operand, avoiding unused packet stores and synthesized memset calls.
        if (!RetainResultStorage && I >= kValueCallHeaderWords &&
            I < kResultCallHeaderWords)
          continue;
        const unsigned At = I < kResultCallHeaderWords
                                ? I
                                : Layout.Arguments[I - kResultCallHeaderWords];
        auto *Slot = Builder.CreateGEP(I64Ty, Packet, Builder.getInt64(At));
        Builder.CreateStore(PacketValues[I], Slot);
      }
      auto *Frame =
          Builder.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
                                 Mod, llvm::Intrinsic::frameaddress, {PtrTy}),
                             {Builder.getInt32(0)});
      llvm::SmallVector<llvm::Value *, 3> AssemblyArgs{Packet, Frame};
      llvm::SmallVector<llvm::Type *, 3> AssemblyTypes{PtrTy, PtrTy};
      if (!RetainResultStorage) {
        AssemblyArgs.push_back(
            Builder.getInt64(sourceResultCallStackBytes(Bindings)));
        AssemblyTypes.push_back(I64Ty);
      }
      auto *AssemblyType =
          llvm::FunctionType::get(Builder.getVoidTy(), AssemblyTypes, false);
      auto *Assembly = llvm::InlineAsm::get(
          AssemblyType,
          sourceResultCallAsm(Bindings, Key, RetainResultStorage, Results),
          RetainResultStorage ? kResultCallConstraints : kValueCallConstraints,
          /*hasSideEffects=*/true,
          /*isAlignStack=*/false, llvm::InlineAsm::AD_ATT, /*canThrow=*/true);
      Call = Builder.CreateCall(Assembly, AssemblyArgs);
      if (!Results.empty()) {
        llvm::SmallVector<llvm::Value *, 4> Parts;
        llvm::SmallVector<SourceAggregateMember, 4> Members;
        for (unsigned I = 0; I < Results.size(); ++I) {
          auto *Slot = Builder.CreateGEP(I64Ty, Packet,
                                         Builder.getInt64(Layout.Results[I]));
          Parts.push_back(Builder.CreateLoad(mapNdtype(Results[I].Type), Slot));
          Members.push_back({Results[I].Type, Results[I].ByteOffset});
        }
        MachineResult = Pack(Parts, Members, Hint.Signature.ReturnType->Size);
      }
    } else {
      Call = Builder.CreateCall(FT, Callable, Values, AuthenticationBundles);
      if (TargetArch == Arch::AArch64 && TargetFormat == BinaryFormat::MachO)
        Call->setMetadata(kAArch64SourceEntryCall, llvm::MDNode::get(*Ctx, {}));
    }
    if (!MachineCall && Hint.Signature.ReturnType->Kind == NdTypeKind::Int &&
        Hint.Signature.ReturnType->IsSigned)
      Call->addFnAttr(llvm::Attribute::get(*Ctx, LLVMSourceSignedResult));
    if (!MachineCall && Hint.Signature.ReturnLocation.ExtendTo32Bits)
      Call->addRetAttr(Hint.Signature.ReturnType->IsSigned
                           ? llvm::Attribute::SExt
                           : llvm::Attribute::ZExt);
    if (Hint.Signature.MIPSRecords) {
      Call->setAttributes(mips::recordCallAttributes(
          *Ctx, Call->getAttributes(), Hint.Signature, Bindings));
      if (auto *Callee = Call->getCalledFunction();
          !Analyst && Callee && Callee->isDeclaration()) {
        Callee->addFnAttr(LLVMMIPSRecordCall);
        if (Callee->getFunctionType() == FT)
          Callee->setAttributes(mips::recordCallAttributes(
              *Ctx, Callee->getAttributes(), Hint.Signature, Bindings));
      }
    }
    for (unsigned I = 0; !MachineCall && !Hint.Signature.MIPSRecords &&
                         I < Hint.Signature.Parameters.size();
         ++I) {
      const auto &Parameter = Hint.Signature.Parameters[I];
      if (Parameter.Type->Kind == NdTypeKind::Int && Parameter.Type->IsSigned)
        Call->addParamAttr(
            I, llvm::Attribute::get(*Ctx, LLVMSourceSignedParameter));
      // The checked ABI establishes these bits in the physical register;
      // source signedness alone would not authorize an extension attribute.
      if (Parameter.Location.ExtendTo32Bits)
        Call->addParamAttr(I, Parameter.Type->IsSigned ? llvm::Attribute::SExt
                                                       : llvm::Attribute::ZExt);
    }
    if (Hint.Signature.MIPSScalars)
      Call->setAttributes(
          mipsFloatingCallAttributes(*Ctx, Call->getAttributes(),
                                     *Hint.Signature.MIPSScalars, TargetArch));
    if (Analyst && !MachineCall) {
      // LLVMC looks up the declaration the analyst applied to the original
      // machine call. Expanding a MIPS16 stub adds LowIR operations before
      // the indirect call, changing its private Op.OriginSeq.
      const auto &Edit = Hint.MIPS16RuntimeOrigin ? *Hint.MIPS16RuntimeOrigin
                                                  : *Hint.AnalystSite;
      Call->setMetadata(
          "neverd.source.analyst-call",
          llvm::MDNode::get(
              *Ctx, {llvm::ConstantAsMetadata::get(
                         llvm::ConstantInt::get(I64Ty, Edit.Instruction)),
                     llvm::ConstantAsMetadata::get(
                         llvm::ConstantInt::get(I32Ty, Edit.Sequence))}));
    }
    if (TargetFormat == BinaryFormat::COFF && TargetArch == Arch::X64)
      Call->setCallingConv(llvm::CallingConv::Win64);
    if (SourceMap)
      SourceMap->Observations.push_back(
          {CurMedFunc->Entry, {Op.Addr, Op.OriginSeq}, Call});
    Call->setMetadata(
        language_eh_md::InternalSourceCallAttachment,
        llvm::MDNode::get(*Ctx, llvm::ConstantAsMetadata::get(
                                    llvm::ConstantInt::get(I64Ty, Op.Addr))));
    CallSiteAddrs[Call] = Op.Addr;
    if (Op.DoesNotReturn) {
      Builder.CreateUnreachable();
      return;
    }
    if (Op.Output.Size && MachineResult) {
      setVar(Op.Output, MachineResult, Builder);
    } else if (Op.Output.Size && !Call->getType()->isVoidTy()) {
      llvm::Value *Value = Call;
      if (Hint.Signature.MIPSRecords &&
          mips::isByteRecord(Hint.Signature.ReturnType)) {
        std::vector<llvm::Value *> Bytes;
        for (const auto &[I, P] :
             llvm::enumerate(Hint.Signature.ReturnComponents)) {
          auto *Word = Builder.CreateExtractValue(Call, {unsigned(I)});
          for (unsigned J = 0; J < P.ValueBytes; ++J) {
            const unsigned Lane =
                archLittleEndian(TargetArch) ? J : P.ValueBytes - J - 1;
            auto *Byte = Lane ? Builder.CreateLShr(Word, 8 * Lane) : Word;
            Bytes.push_back(
                Builder.CreateZExtOrTrunc(Byte, Builder.getInt8Ty()));
          }
        }
        Value = Pack(Bytes, ReturnMembers, Hint.Signature.ReturnType->Size);
      } else if (!ReturnMembers.empty()) {
        std::vector<llvm::Value *> Parts;
        std::vector<SourceAggregateMember> Members;
        const bool Floating =
            ReturnMembers.front().Type->Kind == NdTypeKind::Float;
        const unsigned Count =
            llvm::cast<llvm::StructType>(ReturnType)->getNumElements();
        for (unsigned I = 0; I < Count; ++I) {
          Parts.push_back(Builder.CreateExtractValue(Call, {I}));
          Members.push_back(
              (Floating || Hint.Signature.MIPSRecords)
                  ? ReturnMembers[I]
                  : SourceAggregateMember{
                        NdType::makeInt(kSourceCallWordBytes, false),
                        uint16_t(I * kSourceCallWordBytes)});
        }
        Value = Pack(Parts, Members, Hint.Signature.ReturnType->Size);
      }
      setVar(Op.Output, Value, Builder);
    }
    defineCallClobbers(Op, Builder);
    return;
  }

  if (Op.Opcode == NdOp::CALL && CI && Args.size() >= 3) {
    llvm::StringRef LibName = stripLeadingUnderscores(ResolvedCalleeName);
    // A planned Microsoft C++ invoke must keep a call with an exact
    // source address. This includes calls before the first try if the
    // language handler must check a cookie while unwinding.
    const auto Plan = CurMedFunc ? SourceMsvcPlans.find(CurMedFunc->Entry)
                                 : SourceMsvcPlans.end();
    if (libc::isMemSetName(LibName) &&
        (Plan == SourceMsvcPlans.end() || !Plan->second.Calls.count(Op.Addr))) {
      llvm::Value *Dest = Args[0];
      if (Dest->getType()->isIntegerTy()) {
        llvm::Value *Sym =
            (CI && !CI->Args.empty())
                ? tryResolvePointerArg(CI->Args[0],
                                       /*FailClosed=*/true, Builder)
                : nullptr;
        Dest = Sym ? Sym : Builder.CreateIntToPtr(Dest, PtrTy);
      }
      llvm::Value *Val = Args[1];
      if (!Val->getType()->isIntegerTy(8))
        Val = Builder.CreateTrunc(Val, I8Ty);
      llvm::Value *Len = Args[2];
      if (Len->getType()->getIntegerBitWidth() < 64)
        Len = Builder.CreateZExt(Len, I64Ty);
      llvm::CallInst *Memset =
          Builder.CreateMemSet(Dest, Val, Len, llvm::MaybeAlign(1));
      AttachSafetyCallsite(*Memset);
      if (Op.Output.Size > 0)
        setVar(Op.Output, Dest, Builder);
      defineCallClobbers(Op, Builder);
      return;
    }
  }

  llvm::Function *Callee = nullptr;
  if (Op.Opcode == NdOp::CALL || !IndirectImportName.empty()) {
    std::string CalleeName = std::move(ResolvedCalleeName);
    // An import whose prototype the user declares passes what call-ABI
    // recovery gave it, which the tables do not count.
    const bool PrototypeArguments =
        PrototypeArgumentCallees && CI &&
        PrototypeArgumentCallees->count(CI->TargetAddr);
    if (!IndirectImportName.empty() && !PrototypeArguments) {
      const auto Arity = libc::libcArityForSymbol(
          CalleeName, TargetLibC, getTargetRegInfo(TargetArch).PointerSize);
      const unsigned Required =
          Arity ? Arity->IntArgs + Arity->FpArgs
                : libc::varArgFixedCount(stripLeadingUnderscores(CalleeName),
                                         TargetLibC);
      if (Args.size() < Required) {
        syncError() << "med_llvm_emitter: resolved indirect call to "
                    << CalleeName << " lacks recovered arguments\n";
        FatalCodePointerResolution = true;
        return;
      }
    }
    if (!CalleeName.empty() && CallAddr == 0)
      CallAddr = 1; // force direct-call resolution below
    if (CallAddr != 0 ||
        (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())) {
      // A pointer-table bind can prove a symbol's external identity before a
      // call proves its ABI.  The mirror represents that unresolved identity
      // as an external i8 global.  Temporarily free the canonical name so the
      // existing call-signature recovery can create the correctly typed
      // Function; once it has, rewrite every table initializer use to the
      // Function and erase the placeholder.
      llvm::GlobalVariable *ImportedPlaceholder = nullptr;
      if (!CalleeName.empty()) {
        auto It = ImportedSymbolPlaceholders.find(CalleeName);
        if (It != ImportedSymbolPlaceholders.end() && It->second &&
            It->second->getParent() == Mod) {
          ImportedPlaceholder = It->second;
          ImportedPlaceholder->setName(CalleeName + ".import_data");
        }
      }

      if (VariadicHeader) {
        std::vector<llvm::Type *> Parameters;
        for (const auto &[Name, Type] : VariadicHeader->Params)
          Parameters.push_back(mapNdtype(Type));
        auto *FT = llvm::FunctionType::get(
            mapNdtype(VariadicHeader->ReturnType), Parameters, true);
        Callee = Mod->getFunction(CalleeName);
        if (Callee && Callee->getFunctionType() != FT) {
          syncError() << "med_llvm_emitter: conflicting variadic import ABI\n";
          FatalCodePointerResolution = true;
          return;
        }
        if (!Callee)
          Callee = llvm::Function::Create(
              FT, llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
        Callee->setCallingConv(TargetArch == Arch::X64
                                   ? llvm::CallingConv::Win64
                                   : llvm::CallingConv::C);
      }
      if (Op.X87ImportArguments) {
        Callee = Mod->getFunction(CalleeName);
        if (!Callee && !CalleeName.empty())
          Callee = llvm::Function::Create(
              llvm::FunctionType::get(llvm::Type::getX86_FP80Ty(*Ctx), false),
              llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
      }

      // A source-bound stack call already has a complete scalar signature.
      // Omitting its body from a selected export does not make its declaration
      // an unknown variadic external. Other native carriers keep their own
      // machine ABI adapters; this projection transports exact stack scalars.
      if (PreserveUnknownSourceValues && CI && CI->SourceCallHint &&
          Op.SourceCallHint == CI->SourceCallHint && !CI->IsIndirect &&
          Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
          !CalleeName.empty()) {
        const auto &Hint = *CI->SourceCallHint;
        const auto &Signature = Hint.Signature;
        const auto &Registers = getTargetRegInfo(TargetArch);
        const bool StackScalars =
            Signature.HasExplicitABI && Signature.ReturnType &&
            Signature.ReturnType->Kind == NdTypeKind::Int &&
            Signature.ReturnType->Size == Registers.PointerSize &&
            Signature.ReturnLocation.Kind ==
                SourceABICarrierKind::IntegerRegister &&
            Signature.ReturnLocation.RegisterOffset == Registers.IntReturnReg &&
            !Signature.Parameters.empty() &&
            llvm::all_of(Signature.Parameters, [&](const auto &Parameter) {
              return Parameter.Location.Kind == SourceABICarrierKind::Stack &&
                     Parameter.Type &&
                     Parameter.Location.ValueBytes == Parameter.Type->Size &&
                     (Parameter.Location.ValueBytes == Registers.PointerSize ||
                      (Parameter.Type->Kind == NdTypeKind::Int &&
                       Parameter.Location.ValueBytes <
                           Registers.PointerSize)) &&
                     Parameter.Components.empty() &&
                     !Parameter.IndirectByValue &&
                     Parameter.TheRole ==
                         SourceParameterTypeHint::Role::Ordinary;
            });
        const bool NativeSource =
            StackScalars && Hint.CallKind == SourceCallTypeHint::Kind::Native &&
            Hint.TargetAddress == Op.Inputs[0].ConstVal &&
            (Signature.Origin ==
                 SourceFunctionTypeHint::OriginKind::NativeAnalysis ||
             Signature.Origin ==
                 SourceFunctionTypeHint::OriginKind::ExplicitSource);
        if (NativeSource) {
          std::string Diagnostic;
          if (Signature.Architecture != TargetArch ||
              !validateSourceABI(Signature, Diagnostic) ||
              Signature.Convention !=
                  SourceFunctionTypeHint::ConventionKind::C ||
              Args.size() != Signature.Parameters.size() ||
              CI->VarArgFixedCount >= 0) {
            syncError() << "med_llvm_emitter: invalid native source call "
                           "declaration\n";
            FatalCodePointerResolution = true;
            return;
          }
          std::vector<llvm::Type *> Parameters;
          for (const auto &Parameter : Signature.Parameters)
            Parameters.push_back(mapNdtype(Parameter.Type));
          auto *FT = llvm::FunctionType::get(mapNdtype(Signature.ReturnType),
                                             Parameters, false);
          Callee = Mod->getFunction(CalleeName);
          if (Callee && Callee->getFunctionType() != FT) {
            syncError() << "med_llvm_emitter: conflicting native source call "
                           "declaration\n";
            FatalCodePointerResolution = true;
            return;
          }
          if (!Callee)
            Callee = llvm::Function::Create(
                FT, llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
        }
      }

      // On AArch64, variadic and non-variadic functions use different
      // calling conventions (variadic args go on the stack).  We detect
      // known variadic functions by pattern/whitelist, and for any
      // remaining unknown external function we conservatively declare
      // it as variadic (all actual args as fixed + "...") so the
      // backend never puts arguments in the wrong location.
      // A checked, fixed argument list outranks a libc spelling match
      // even when the result has no source type. Treating __warn or
      // seq_buf_vprintf as variadic moves i386 arguments out of registers.
      // Explicit variadic prefixes and differing call shapes still win.
      const bool FixedSource =
          Op.IntegerCallSignature && CI &&
          (CI->SourceCalleeType
               ? !CI->SourceCalleeType->FunctionVariadic
               : CI->ArgumentsFromPrototype && CI->VarArgFixedCount < 0 &&
                     Op.CalleeVariadicFrom < 0);
      unsigned NumFixed = 0;
      unsigned NamedNumFixed = 0;
      if (CI && CI->VarArgFixedCount >= 0) {
        NumFixed = static_cast<unsigned>(CI->VarArgFixedCount);
        // A stripped Mach-O has no local `_objc_msgSend$selector` symbol, but
        // the preserved __objc_stubs entry still has a concrete address.
        // Encode that address in the backend's resolvable code-pointer symbol
        // instead of falling through to a non-variadic anonymous stub.
        if (CalleeName.empty())
          CalleeName =
              IsObjCMessageStub
                  ? (kNdCodePtrPrefix + llvm::utohexstr(CallAddr)).str()
                  : (kAutoFuncPrefix + llvm::utohexstr(CallAddr)).str();
      } else if (!FixedSource && !CalleeName.empty()) {
        llvm::StringRef Bare = stripLeadingUnderscores(CalleeName);
        NamedNumFixed = libc::varArgFixedCount(Bare, TargetLibC);
        NumFixed = NamedNumFixed;
      }

      if (!FixedSource && !CalleeName.empty() && NamedNumFixed == 0)
        NamedNumFixed = libc::varArgFixedCount(
            stripLeadingUnderscores(CalleeName), TargetLibC);

      bool IsKnownVarArg = (NumFixed > 0);
      const bool IsStructurallyRecoveredVarArg =
          IsKnownVarArg && CI && CI->VarArgFixedCount >= 0 &&
          NamedNumFixed == 0 && !IsObjCMessageStub;

      if (IsKnownVarArg && !CalleeName.empty()) {
        Callee = Mod->getFunction(CalleeName);
        if (!Callee) {
          // A source prefix keeps its return type and fixed parameters,
          // even for an omitted local function with no import name.
          const auto *Prefix = CI && CI->SourceCalleeType &&
                                       CI->SourceCalleeType->FunctionVariadic
                                   ? CI->SourceCalleeType.get()
                                   : nullptr;
          std::vector<llvm::Type *> FixedTypes;
          for (unsigned I = 0; I < NumFixed && I < Args.size(); ++I) {
            if (Prefix) {
              FixedTypes.push_back(mapNdtype(Prefix->ParamTypes[I]));
              continue;
            }
            const auto Kind =
                libc::varArgFixedParamKind(CalleeName, I, TargetLibC);
            if (IsStructurallyRecoveredVarArg ||
                Kind == libc::VarArgFixedParamKind::Unknown) {
              FixedTypes.push_back(ArgTypes[I]);
            } else if (Kind == libc::VarArgFixedParamKind::Pointer) {
              FixedTypes.push_back(PtrTy);
            } else {
              FixedTypes.push_back(ArgTypes[I]->isIntegerTy() ? ArgTypes[I]
                                                              : I64Ty);
            }
          }
          llvm::Type *VarRetTy =
              Prefix ? mapNdtype(Prefix->RetType)
              : IsObjCMessageStub
                  ? RetTy
                  : (IsStructurallyRecoveredVarArg ? DefaultRetTy : I32Ty);
          auto *VarFT = llvm::FunctionType::get(VarRetTy, FixedTypes, true);
          Callee = llvm::Function::Create(
              VarFT, llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
          if (Prefix)
            for (auto &Arg : Callee->args())
              writeLLVMSourceScalarParameter(
                  Arg, Prefix->ParamTypes[Arg.getArgNo()]);
          Callee->setCallingConv(llvm::CallingConv::C);
        }
        for (unsigned I = 0;
             !IsStructurallyRecoveredVarArg && I < NumFixed && I < Args.size();
             ++I) {
          if (libc::varArgFixedParamKind(CalleeName, I, TargetLibC) ==
                  libc::VarArgFixedParamKind::Pointer &&
              Args[I]->getType()->isIntegerTy()) {
            llvm::Value *Sym =
                (CI && I < CI->Args.size())
                    ? tryResolvePointerArg(CI->Args[I],
                                           /*FailClosed=*/true, Builder)
                    : nullptr;
            Args[I] = Sym ? Sym : Builder.CreateIntToPtr(Args[I], PtrTy);
          }
        }
      }

      if (!Callee && !CalleeName.empty())
        Callee = Mod->getFunction(CalleeName);

      // A selected header can describe imports absent from the curated libc
      // tables. Keep their scalar FP ABI instead of declaring their vector
      // bit carriers as integer arguments and an integer result.
      if (!Callee && Dbg && CI && Img && !CalleeName.empty() &&
          (!IndirectImportName.empty() || Img->findImportAt(CI->TargetAddr) ||
           Img->findImportStubAt(CI->TargetAddr)))
        if (const auto Function = Dbg->resolvePrototype(CalleeName);
            Function && floatingHeaderCall(*Function, TargetArch, TargetFormat,
                                           Op, *CI, Img)) {
          const auto Signature = libc::floatingCallArguments(
              *Function, TargetArch, TargetFormat, nullptr,
              isMIPS(TargetArch) ? Img->instructionModeAt(CI->TargetAddr)
                                       .value_or(InstructionMode::Default)
                                 : InstructionMode::Default);
          auto *FT = floatingCallType(*Ctx, *Signature);
          Callee = llvm::Function::Create(
              FT, llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
          Callee->setCallingConv(TargetArch == Arch::X64 &&
                                         TargetFormat == BinaryFormat::COFF
                                     ? llvm::CallingConv::Win64
                                     : llvm::CallingConv::C);
        }

      // A selected caller can omit the body that established this complete
      // scalar FP signature, and an import has none. Its declaration must keep
      // that recovered ABI; machine vector operands do not make the callee
      // return an integer. A call through the import's own slot names it only
      // where the signature is bound to the call.
      if (!Callee && CI &&
          (!CI->IsIndirect ||
           (Op.ScalarCallSignature && !IndirectImportName.empty()))) {
        if (const auto Signature = recoveredFloatingCallArguments(
                Op, *CI, TargetArch, TargetFormat)) {
          const std::string Name =
              CalleeName.empty()
                  ? (kAutoFuncPrefix + llvm::utohexstr(CallAddr)).str()
                  : CalleeName;
          Callee = Mod->getFunction(Name);
          if (!Callee) {
            Callee = llvm::Function::Create(floatingCallType(*Ctx, *Signature),
                                            llvm::GlobalValue::ExternalLinkage,
                                            Name, Mod);
            Callee->setCallingConv(TargetArch == Arch::X64 &&
                                           TargetFormat == BinaryFormat::COFF
                                       ? llvm::CallingConv::Win64
                                       : llvm::CallingConv::C);
          }
        }
      }

      // A known non-variadic libc function with floating-point arguments (the
      // math.h family sqrt/pow/sin/...) must be declared with FP
      // `double`/`float` parameters and return so its arguments travel in the
      // FP registers (d0-d7 / s0-s7) and the result is read from d0/s0.  The
      // recovered arguments are the FP register bit pattern tracked as an
      // integer/vector (i128); the per-argument coercion below bridges them
      // to the FP type, and setVar bitcasts the FP result back to the
      // integer-tracked return register.  Declared only for the all-FP shape
      // (IntArgs==0 && FpArgs>0) we model; mixed int/FP forms fall to the
      // conservative variadic fallback. Without this an external `pow`/`sin`
      // is declared `(i128,...)->i64`, so the double args go in
      // integer/vector registers (pow reads garbage d0/d1) and the double
      // result is read from x0 -- patched math returns wrong values.
      // Two SUBBYTES of an i386 wide integer call are the halves of
      // EDX:EAX, not an LLVM struct. Keep the full result at every
      // declaration, even if this caller observes only the low word.
      const DirectCallShape *Shape = nullptr;
      if (CI && !CI->IsIndirect)
        if (auto It = UnitDirectCalls->find(CI->TargetAddr);
            It != UnitDirectCalls->end())
          Shape = &It->second;
      const bool IntegerPair =
          Shape && Shape->IntegerPair && !Op.RegisterReturnFields &&
          !Op.ScalarCallSignature && !Op.SourceCallHint && !Op.X87ArgumentInput;
      // Fixed integer arity constrains only the parameters. Every caller
      // must use the same return carrier, including low-word-only sites.
      auto *IntegerRetTy = IntegerPair ? I64Ty : DefaultRetTy;
      if (!Callee && !CalleeName.empty()) {
        // The user's prototype of an import is declared from its calls.
        std::optional<libc::LibCArity> Arity;
        if (!PrototypeArguments)
          Arity = libc::libcArityForSymbol(
              CalleeName, TargetLibC, getTargetRegInfo(TargetArch).PointerSize);
        // A known libc function whose RESULT is floating-point.  Three shapes
        // are modelled: (a) all-FP-args (sqrt/pow), (b) FP-first mixed int/FP
        // (ldexp/frexp), and (c) integer/pointer args with an FP return
        // (atof/strtod/difftime/nan -- FpRet).  long double is only ABI-equal
        // to double on Apple AArch64, so FpRetLongDouble (strtold) is
        // honoured only there; elsewhere it falls to the conservative
        // fallback.  (d) a
        // `_Complex` result (csqrt/cexp/cpow -- FpRetComplex): a 2-element FP
        // aggregate returned in two FP registers, declared as a `{fp,fp}`
        // struct return so the struct-return flatten below packs both result
        // registers.  A routine that takes FP arguments and returns an
        // integer or nothing (lrint, isnan, sincos -- Result) keeps the
        // call's integer return.
        bool LongDoubleAsDouble = Arity && Arity->FpRetLongDouble && Img &&
                                  Img->isMachO() && TargetArch == Arch::AArch64;
        bool UsesFp = Arity && (Arity->FpArgs > 0 || Arity->FpRet ||
                                LongDoubleAsDouble || Arity->FpRetComplex);
        bool ArgsModelled = Arity && (Arity->FpArgs == 0 ||
                                      Arity->IntArgs == 0 || Arity->FpFirst);
        bool IsPlainInteger =
            Arity && Arity->IntArgs >= 0 && Arity->FpArgs == 0 &&
            !Arity->FpRet && !Arity->FpRetLongDouble && !Arity->FpRetComplex &&
            !libc::isVaListConsumer(stripLeadingUnderscores(CalleeName));
        if (IsPlainInteger && Args.size() >= size_t(Arity->IntArgs)) {
          // Use one carrier width for this target, regardless of which call
          // site or LLVM shard first observes a narrow register alias.
          const std::vector<llvm::Type *> Parameters(
              Arity->IntArgs,
              sizeToType(getTargetRegInfo(TargetArch).PointerSize));
          auto *FT = llvm::FunctionType::get(IntegerRetTy, Parameters, false);
          Callee = llvm::Function::Create(
              FT, llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
          Callee->setCallingConv(llvm::CallingConv::C);
        } else if (UsesFp && ArgsModelled) {
          auto *FpTy = Arity->FpIsFloat ? llvm::Type::getFloatTy(*Ctx)
                                        : llvm::Type::getDoubleTy(*Ctx);
          const int NFp = Arity->FpArgs, NInt = Arity->IntArgs;
          // A `_Complex` return is two FP registers.  When the lifter
          // recovered the call as a multi-register aggregate
          // (modelCallStructReturn turned the output into a flat temp with
          // two SUBBYTES extracts), declare a
          // `{fp,fp}` struct return so the backend's HFA lowering writes both
          // result registers and the struct-return flatten below repacks
          // them. The struct-return flatten packs the two elements
          // CONTIGUOUSLY, so the element width must equal the lifter's
          // per-field slot (Output.Size/2) for the second element to land at
          // its return register's byte offset. On AArch64 a `str d0,d1` of a
          // `_Complex float` result reads full D registers, so the lifter
          // lays the fields out 8 bytes apart even though the values are
          // 32-bit floats — declaring `{double,double}` there keeps the
          // layout aligned and the float values occupy the low 32 bits, read
          // back correctly via the S0/S1 sub-register views.  If only the
          // real part was used (output stayed a single register), a scalar FP
          // return (real part in d0) is exactly right, so fall through.
          llvm::Type *RetTy2 =
              Arity->Result == libc::LibCMathResult::ByArguments ? FpTy
                                                                 : IntegerRetTy;
          if (Arity->FpRetComplex && Op.Output.Kind == MedVar::Temp &&
              Op.Output.Size >= 2) {
            unsigned Half = static_cast<unsigned>(Op.Output.Size) / 2;
            llvm::Type *ElemTy = Half >= 8 ? llvm::Type::getDoubleTy(*Ctx)
                                           : llvm::Type::getFloatTy(*Ctx);
            RetTy2 = llvm::StructType::get(*Ctx, {ElemTy, ElemTy});
          }
          Callee = Mod->getFunction(CalleeName);
          if (!Callee) {
            // FP params first, then int/pointer params (modelled as i64; the
            // callee reads the low 32 bits for an `int` arg, and an i64
            // pointer value occupies the same x-register).
            std::vector<llvm::Type *> ParamTys;
            for (int I = 0; I < NFp; ++I)
              ParamTys.push_back(FpTy);
            for (int I = 0; I < NInt; ++I)
              ParamTys.push_back(I64Ty);
            auto *FT = llvm::FunctionType::get(RetTy2, ParamTys, false);
            Callee = llvm::Function::Create(
                FT, llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
            Callee->setCallingConv(llvm::CallingConv::C);
          }
        } else if (Arity && libc::isVaListConsumer(
                                stripLeadingUnderscores(CalleeName))) {
          std::vector<llvm::Type *> ParamTys(
              static_cast<size_t>(Arity->IntArgs), PtrTy);
          auto *FT = llvm::FunctionType::get(DefaultRetTy, ParamTys, false);
          Callee = llvm::Function::Create(
              FT, llvm::GlobalValue::ExternalLinkage, CalleeName, Mod);
          Callee->setCallingConv(llvm::CallingConv::C);
        }
      }

      // A callee the module neither defines nor describes is declared from
      // this call's arguments.  Where the module's calls pass it different
      // numbers of arguments, those past the ones every call passes are
      // variadic: a declaration from this call's would cut a longer call's.
      auto undescribedCalleeType = [&](bool VarArg) {
        std::vector<llvm::Type *> Fixed = ArgTypes;
        // A bound register list describes this occurrence. When the
        // same external entry has more than one verified shape (e.g. a
        // static-call trampoline), only their common prefix is fixed.
        if (!VarArg &&
            (!Op.IntegerCallSignature || (CI && CI->ArgumentsFromPrototype)) &&
            (!AggregateRetTy || IntegerPair) && Shape &&
            Shape->Minimum != Shape->Maximum) {
          VarArg = true;
          Fixed.resize(std::min(Fixed.size(), Shape->Minimum));
        }
        return llvm::FunctionType::get(IntegerRetTy, Fixed, VarArg);
      };
      if (!Callee && !CalleeName.empty()) {
        bool UseVarArg = !Op.IntegerCallSignature &&
                         getTargetRegInfo(TargetArch).UnknownExternIsVarArg &&
                         AggregateRetTy == nullptr;
        auto *FT = undescribedCalleeType(UseVarArg);
        Callee = llvm::Function::Create(FT, llvm::GlobalValue::ExternalLinkage,
                                        CalleeName, Mod);
        Callee->setCallingConv(llvm::CallingConv::C);
      }

      if (!Callee) {
        auto StubName = (kAutoFuncPrefix + llvm::utohexstr(CallAddr)).str();
        // An unnamed Linux call may target a retained callback. Use the
        // same exact entry symbol as the address materializer, regardless
        // of which use appears first. This is a link decision, not evidence
        // for a library prototype or a different calling convention.
        if (PreserveUnknownSourceValues && Img && Img->X86LinuxSites &&
            Img->isELF() && CallAddr > 1 && !EmittedFuncNames.count(CallAddr) &&
            !Img->findImportAt(CallAddr) && !Img->findImportStubAt(CallAddr)) {
          const auto *Symbol = imageFunctionSymbolsAt(CallAddr).first;
          if (Symbol && Symbol->Origin == NameOrigin::Stated &&
              !Symbol->Name.empty() &&
              !Symbol->Name.starts_with(kAutoFuncPrefix)) {
            StubName =
                llvm_name::fromObjectSymbol(Symbol->Name, TargetFormat).str();
            qualifyELFLinkName(ELFLinkOwners, *Img, CallAddr, StubName);
          }
        }
        Callee = Mod->getFunction(StubName);
        if (!Callee) {
          auto *StubTy = undescribedCalleeType(false);
          Callee = llvm::Function::Create(
              StubTy, llvm::GlobalValue::ExternalLinkage, StubName, Mod);
          Callee->addFnAttr(llvm::Attribute::NullPointerIsValid);
        }
      }

      // Mixed libm calls without a bound signature carry integers before
      // FP values. Restore source order at every call, including those that
      // reuse a declaration created earlier in the module.
      if (Callee && Callee->isDeclaration() && !Callee->isVarArg() &&
          !PrototypeArguments && !Op.IntegerCallSignature &&
          !Op.ScalarCallSignature && !Op.SourceCallHint && !Op.ExactArguments &&
          Callee->arg_size() >= 2 && Args.size() == Callee->arg_size() &&
          Callee->getFunctionType()->getParamType(0)->isFloatingPointTy()) {
        if (const auto Arity = libc::libcArityForSymbol(
                CalleeName, TargetLibC,
                getTargetRegInfo(TargetArch).PointerSize);
            Arity && Arity->FpFirst && Arity->IntArgs > 0 &&
            Arity->FpArgs > 0 &&
            Arity->IntArgs + Arity->FpArgs == static_cast<int>(Args.size()))
          std::rotate(Args.begin(), Args.begin() + Arity->IntArgs, Args.end());
      }

      if (ImportedPlaceholder) {
        if (Callee) {
          if (Target == ImportedPlaceholder)
            Target = Callee;
          // The function a weak symbol's placeholder becomes is weak too:
          // its address is still null where no module defines it.
          if (ImportedPlaceholder->hasExternalWeakLinkage() &&
              Callee->isDeclaration() && Callee->hasExternalLinkage())
            Callee->setLinkage(llvm::GlobalValue::ExternalWeakLinkage);
          ImportedPlaceholder->replaceAllUsesWith(Callee);
          ImportedPlaceholder->eraseFromParent();
          ImportedSymbolPlaceholders.erase(CalleeName);
          if (!IndirectImportName.empty() && !PreserveHeaderTarget)
            KnownTarget = Callee;
        } else {
          // Defensive only: every direct-call path above creates a callee, but
          // leave a valid canonical declaration if a future path declines.
          ImportedPlaceholder->setName(CalleeName);
        }
      }
    }
  }

  if (!Callee && Target)
    Callee = llvm::dyn_cast_or_null<llvm::Function>(KnownTarget);
  if (auto *Runtime = prepareX86RegistrationSEHRuntimeCall(Op, Builder, Args)) {
    Callee = Runtime;
    KnownTarget = Runtime;
    Target = nullptr;
  }
  if (auto *Runtime =
          prepareX86RegistrationLocalUnwindCall(Op, Builder, Args)) {
    Callee = Runtime;
    KnownTarget = Runtime;
    Target = nullptr;
  }
  if (CookieCheck) {
    Callee = CookieCheck;
    KnownTarget = CookieCheck;
    Target = nullptr;
    Args = std::move(CookieArguments);
  }
  if (Op.X87ImportArguments) {
    if (!Callee) {
      syncError() << "med_llvm_emitter: CRT x87 call has no import identity\n";
      FatalCodePointerResolution = true;
      return;
    }
    if (CallAddr > 1 && Callee->isDeclaration()) {
      auto Identity = rewrite_source::getOriginalVA(*Callee);
      if (!Identity) {
        llvm::consumeError(Identity.takeError());
        FatalCodePointerResolution = true;
        return;
      }
      if (!*Identity)
        rewrite_source::setOriginalVA(*Callee, CallAddr);
    }
    auto Adapter = createX87ImportCallAdapter(*Callee, Op.X87ImportArguments);
    if (!Adapter) {
      syncError() << "med_llvm_emitter: " << llvm::toString(Adapter.takeError())
                  << "\n";
      FatalCodePointerResolution = true;
      return;
    }
    llvm::Value *RuntimeTarget = Target ? Target : Callee;
    if (RuntimeTarget->getType()->isIntegerTy())
      RuntimeTarget = Builder.CreateIntToPtr(RuntimeTarget, PtrTy);
    if (!RuntimeTarget->getType()->isPointerTy()) {
      syncError() << "med_llvm_emitter: CRT x87 call has no native pointer\n";
      FatalCodePointerResolution = true;
      return;
    }
    Args.push_back(RuntimeTarget);
    Callee = *Adapter;
    KnownTarget = Callee;
    Target = nullptr;
  }
  std::vector<int> ArgumentIndices;
  for (unsigned I = 0; I < Args.size(); ++I)
    ArgumentIndices.push_back(I);
  bool BoundArgumentBanks = false;
  std::optional<unsigned> FirstUnsetInteger;
  if (Target && Callee && CI && CI->IntegerRegisterArgCount >= 0 &&
      CI->FloatingRegisterArgCount >= 0 && getLLVMArgumentBanks(*Callee) &&
      !Callee->isVarArg()) {
    // Recovery ends the register arguments at the register that holds the
    // call's own target (MedCallInfo::TargetRegisterArgIdx): no argument is
    // set there.  A routine whose parameters continue on the stack still
    // names that register before them (AAPCS skips r3 for a 64-bit argument
    // that does not fit), so it receives the target, as the machine passes
    // it.
    unsigned Integers = CI->IntegerRegisterArgCount;
    std::vector<llvm::Value *> Values = Args;
    std::optional<unsigned> HeldTarget;
    if (CI->TargetRegisterArgIdx >= 0 &&
        static_cast<unsigned>(CI->TargetRegisterArgIdx) == Integers &&
        getLLVMArgumentBanks(*Callee)->first > Integers &&
        Integers <= Values.size()) {
      HeldTarget = Integers;
      Values.insert(Values.begin() + Integers, GetInput(0));
      ++Integers;
    }
    auto Bound = bindResolvedLLVMArguments(
        *Callee, Values, Integers, CI->FloatingRegisterArgCount, Builder,
        CI->StackArgumentOffsets, CI->StackArgumentSlotBytes);
    if (!Bound) {
      syncError() << "med_llvm_emitter: resolved indirect call to "
                  << Callee->getName()
                  << " lacks recovered argument bank or stack values\n";
      FatalCodePointerResolution = true;
      return;
    }
    ArgumentIndices = std::move(Bound->SourceIndices);
    // Source indices name CI->Args, which holds no value for the target.
    if (HeldTarget) {
      for (int &Index : ArgumentIndices) {
        if (Index == static_cast<int>(*HeldTarget))
          Index = -1;
        else if (Index > static_cast<int>(*HeldTarget))
          --Index;
      }
    }
    Args = std::move(Bound->Values);
    BoundArgumentBanks = true;
    FirstUnsetInteger = Bound->FirstUnsetInteger;
  }
  if (Op.ScalarCallSignature &&
      !Op.ScalarCallSignature->ParameterElements.empty()) {
    const auto &Signature = *Op.ScalarCallSignature;
    if (!Callee ||
        Callee->getFunctionType() != floatingCallType(*Ctx, Signature) ||
        Args.size() != Signature.Scalars.size()) {
      syncError()
          << "med_llvm_emitter: HFA call lost its complete source groups\n";
      FatalCodePointerResolution = true;
      return;
    }
    std::vector<llvm::Value *> Grouped;
    std::vector<int> Indices;
    size_t At = 0;
    for (unsigned Count : Signature.ParameterElements) {
      if (!Count) {
        Grouped.push_back(Args[At]);
        Indices.push_back(ArgumentIndices[At++]);
        continue;
      }
      auto *Element =
          floatingCallElementType(*Ctx, Signature.Scalars[At].Bytes);
      auto *Array = llvm::ArrayType::get(Element, Count);
      llvm::Value *Value = llvm::PoisonValue::get(Array);
      for (unsigned I = 0; I < Count; ++I, ++At) {
        llvm::Value *Lane = Args[At];
        const unsigned Bits = Lane->getType()->getPrimitiveSizeInBits();
        if (!Bits || Lane->getType()->isPointerTy()) {
          syncError()
              << "med_llvm_emitter: HFA member has no scalar bit carrier\n";
          FatalCodePointerResolution = true;
          return;
        }
        if (!Lane->getType()->isIntegerTy())
          Lane = Builder.CreateBitCast(Lane, llvm::Type::getIntNTy(*Ctx, Bits));
        Lane = Builder.CreateZExtOrTrunc(
            Lane, llvm::Type::getIntNTy(*Ctx, Signature.Scalars[At].Bytes * 8));
        Lane = Builder.CreateBitCast(Lane, Element);
        Value = Builder.CreateInsertValue(Value, Lane, {I});
      }
      Grouped.push_back(Value);
      Indices.push_back(-1);
    }
    Args = std::move(Grouped);
    ArgumentIndices = std::move(Indices);
  }
  if (Target && Callee && Args.size() < Callee->arg_size()) {
    syncError() << "med_llvm_emitter: resolved indirect call to "
                << Callee->getName() << " lacks recovered arguments\n";
    FatalCodePointerResolution = true;
    return;
  }

  if (Callee) {
    bindCalleeSourceIdentity(*Callee);
    auto *CalleeTy = Callee->getFunctionType();
    // A formatted call's recovered arguments are the inputs its format
    // names, in the source's order (MedOp::ExactArguments).
    const auto ExactInput = [&](int Index, uint64_t Mask) {
      return Op.ExactArguments && CI && Index >= 0 && Index < 64 &&
             static_cast<size_t>(Index) < CI->Args.size() &&
             static_cast<unsigned>(Index) + 1 < Op.NumInputs &&
             ((Mask >> Index) & 1) && CI->Args[Index] == Op.Inputs[Index + 1];
    };
    std::vector<llvm::Value *> CoercedArgs;
    for (size_t AI = 0; AI < Args.size(); ++AI) {
      llvm::Value *AV = Args[AI];
      if (AI < CalleeTy->getNumParams()) {
        auto *Want = CalleeTy->getParamType(AI);
        const auto FixedKind =
            CalleeTy->isVarArg() ? libc::varArgFixedParamKind(
                                       Callee->getName().str(), AI, TargetLibC)
                                 : libc::VarArgFixedParamKind::Unknown;
        // Symbolize a pointer-width integer arg resolving to a global address
        // when the callee param is itself an integer.  A callee recovered
        // with integer params (e.g. a variadic call whose args were recovered
        // as fixed integer params) never reaches the pointer-param path
        // below, so a computed `&global[i]` would be passed as a stale
        // absolute VA the callee dereferences into unmapped memory.
        // tryResolvePointerArg only fires for a provable data/rodata address,
        // but fixed libc scalars such as snprintf's size can legitimately
        // overlap a low-address relocatable data segment.  The libc signature
        // table keeps those integers scalar.  The width guard keeps other
        // narrow integers untouched; converting back to the integer param keeps
        // a structurally recovered signature valid. Runs before the
        // type-mismatch block so a same-width (i64==i64) pointer arg is
        // symbolized too.
        const int SourceIndex = ArgumentIndices[AI];
        // A fixed, omitted callee can have an i64 declaration for a
        // proven W-register read. Observe only those bits before widening
        // to the declared carrier, not a pointer-sized address.
        if (TargetArch == Arch::AArch64 && CI && !CalleeTy->isVarArg() &&
            CI->FloatingRegisterArgCount == 0 && SourceIndex >= 0 &&
            SourceIndex < CI->IntegerRegisterArgCount &&
            static_cast<size_t>(SourceIndex) < CI->ArgReadBytes.size() &&
            CI->ArgReadBytes[SourceIndex] == sizeof(uint32_t) &&
            AV->getType()->isIntegerTy(64) && Want->isIntegerTy(64))
          AV = Builder.CreateTrunc(AV, I32Ty, "read_word");
        else if (unsigned PtrSz = getTargetRegInfo(TargetArch).PointerSize;
                 Want->isIntegerTy() && AV->getType()->isIntegerTy() && CI &&
                 SourceIndex >= 0 &&
                 static_cast<size_t>(SourceIndex) < CI->Args.size() && PtrSz &&
                 FixedKind != libc::VarArgFixedParamKind::Integer &&
                 Want->getIntegerBitWidth() == PtrSz * 8)
          if (llvm::Value *Sym = tryResolvePointerArg(
                  CI->Args[SourceIndex], /*FailClosed=*/false, Builder))
            AV = Builder.CreatePtrToInt(Sym, Want);
        // The callee reads only the scalar in this floating argument
        // register's low lane (MedCallInfo::ArgReadBytes), though its
        // parameter takes the whole vector register.  The lanes above pass
        // nothing: a scalar instruction such as `cvtsi2sd` or `mulsd` keeps
        // them as the caller found them, its own unknown entry value where
        // nothing set them.  Pass the scalar with zero above it, as HighC
        // passes the scalar alone.
        if (const unsigned Bits = AV->getType()->getPrimitiveSizeInBits();
            Want->isVectorTy() && Bits && !AV->getType()->isPointerTy() && CI &&
            SourceIndex >= 0 &&
            static_cast<size_t>(SourceIndex) < CI->ArgReadBytes.size())
          if (const unsigned ReadBits = CI->ArgReadBytes[SourceIndex] * 8u;
              ReadBits && ReadBits < Bits)
            AV = Builder.CreateTrunc(
                AV->getType()->isIntegerTy()
                    ? AV
                    : Builder.CreateBitCast(AV,
                                            llvm::Type::getIntNTy(*Ctx, Bits)),
                llvm::Type::getIntNTy(*Ctx, ReadBits), "read_lane");
        if (AV->getType() != Want) {
          llvm::Type *AT = AV->getType();
          if (AT->isIntegerTy() && Want->isIntegerTy()) {
            if (AT->getIntegerBitWidth() > Want->getIntegerBitWidth())
              AV = Builder.CreateTrunc(AV, Want);
            else
              AV = Builder.CreateZExt(AV, Want);
          } else if (AT->isIntegerTy() && Want->isPointerTy()) {
            // Symbolize a computed `&global[index]` so the callee
            // dereferences the recompiled global rather than a stale absolute
            // table VA.
            llvm::Value *Sym = nullptr;
            if (CI && SourceIndex >= 0 &&
                static_cast<size_t>(SourceIndex) < CI->Args.size())
              Sym = tryResolvePointerArg(CI->Args[SourceIndex],
                                         /*FailClosed=*/true, Builder);
            AV = Sym ? Sym : Builder.CreateIntToPtr(AV, Want);
          } else if (AT->isPointerTy() && Want->isIntegerTy()) {
            AV = Builder.CreatePtrToInt(AV, Want);
          } else if (!AT->isPointerTy() && !Want->isPointerTy()) {
            // A floating-point/vector argument is held in its register as an
            // integer (XMM/V tracked as i128, a scalar in the low lane as
            // i64). Bridge through an integer of each side's width to reach
            // the vector ABI type <2 x i64>: a same-width reinterpret, or a
            // scalar in the low lane widened (zero high lane) to the full
            // vector.
            unsigned ABits = AT->getPrimitiveSizeInBits();
            unsigned WBits = Want->getPrimitiveSizeInBits();
            if (ABits && WBits) {
              llvm::Value *AsInt =
                  AT->isIntegerTy()
                      ? AV
                      : Builder.CreateBitCast(
                            AV, llvm::Type::getIntNTy(*Ctx, ABits));
              auto *WInt = llvm::Type::getIntNTy(*Ctx, WBits);
              if (ABits > WBits)
                AsInt = Builder.CreateTrunc(AsInt, WInt);
              else if (ABits < WBits)
                AsInt = Builder.CreateZExt(AsInt, WInt);
              AV = Want->isIntegerTy() ? AsInt
                                       : Builder.CreateBitCast(AsInt, Want);
            }
          }
        }
      } else if (const int SourceIndex = ArgumentIndices[AI];
                 TargetArch == Arch::AArch64 && CalleeTy->isVarArg() && CI &&
                 CI->VarArgFixedCount > 0 &&
                 SourceIndex >= CI->VarArgFixedCount &&
                 static_cast<size_t>(SourceIndex) < CI->ArgReadBytes.size() &&
                 CI->ArgReadBytes[SourceIndex] == 4 &&
                 CI->FloatingRegisterArgCount == 0 &&
                 AV->getType()->isIntegerTy(64)) {
        // An ellipsis has no LLVM parameter type to enforce the low W
        // view proven by the caller's integer format contract.
        AV = Builder.CreateTrunc(AV, I32Ty, "read_word");
      } else if (CalleeTy->isVarArg() &&
                 ExactInput(ArgumentIndices[AI], Op.ExactPointerInputs) &&
                 AV->getType()->isIntegerTy(
                     getTargetRegInfo(TargetArch).PointerSize * 8)) {
        // Unlike a fixed parameter, an ellipsis has no LLVM type to
        // force pointer materialization. An integer spelling of a high
        // linked string address may even be an int in C. Preserve the
        // image identity and pointer width only for proven pointer inputs.
        auto *Pointer = tryResolvePointerArg(CI->Args[ArgumentIndices[AI]],
                                             /*FailClosed=*/true, Builder);
        AV = Pointer ? Pointer : Builder.CreateIntToPtr(AV, PtrTy);
      } else if (const int SourceIndex = ArgumentIndices[AI];
                 CalleeTy->isVarArg() && CI && SourceIndex >= 0 &&
                 static_cast<size_t>(SourceIndex) < CI->Args.size() &&
                 !NamedArgs.count(static_cast<size_t>(SourceIndex)) &&
                 AV->getType()->isIntegerTy(
                     getTargetRegInfo(TargetArch).PointerSize * 8) &&
                 summarizeConstantProvenance(CI->Args[SourceIndex])
                     .hasExplicitProvenance()) {
        // An address of data the code forms for an ellipsis names the rebuilt
        // data, as one it forms for an integer parameter does above. Only the
        // code that forms it tells it from a number here: no parameter type
        // does.
        if (auto *Pointer = tryResolvePointerArg(CI->Args[SourceIndex],
                                                 /*FailClosed=*/false, Builder))
          AV = Builder.CreatePtrToInt(Pointer, AV->getType());
      } else if (CalleeTy->isVarArg() &&
                 ExactInput(ArgumentIndices[AI], Op.ExactFloatInputs) &&
                 AV->getType()->isIntegerTy(64)) {
        // A variadic argument keeps its own type.  A formatted call's
        // floating one is the scalar its routine's conversion reads
        // (MedOp::ExactFloatInputs): pass that value, which the convention
        // carries in a vector register.  Its integer bits would travel in an
        // integer register, where the routine reads no floating argument.
        AV = Builder.CreateBitCast(AV, llvm::Type::getDoubleTy(*Ctx),
                                   "formatted_double");
      } else if (CalleeTy->isVarArg() && CI && ArgumentIndices[AI] >= 0 &&
                 recoveredVariadicVectorArgument(*CI, ArgumentIndices[AI],
                                                 TargetArch, TargetFormat) &&
                 AV->getType()->isIntegerTy(128)) {
        // A runtime format gives no scalar consumption proof. Keep the
        // complete recorded SIMD carrier in its own register bank.
        AV = Builder.CreateBitCast(AV, llvm::FixedVectorType::get(I64Ty, 2),
                                   "variadic_vector");
      }
      CoercedArgs.push_back(AV);
    }
    if (!CalleeTy->isVarArg() && CoercedArgs.size() > CalleeTy->getNumParams())
      CoercedArgs.resize(CalleeTy->getNumParams());
    // A reused variadic declaration still has a mandatory fixed prefix.  An
    // unknown external can be recovered with fewer arguments at a later call
    // site; supply neutral values rather than constructing an invalid call and
    // aborting inside LLVM before the module verifier can report anything.
    while (CoercedArgs.size() < CalleeTy->getNumParams()) {
      auto *PadTy = CalleeTy->getParamType(CoercedArgs.size());
      CoercedArgs.push_back(llvm::Constant::getNullValue(PadTy));
    }
    llvm::Value *Callable = Callee;
    if (PreserveHeaderTarget || Authentication) {
      Callable = Target;
      if (Callable->getType()->isIntegerTy())
        Callable = Builder.CreateIntToPtr(Callable, PtrTy);
    }
    auto *Call = Builder.CreateCall(
        CalleeTy, Callable, CoercedArgs, AuthenticationBundles,
        CalleeTy->getReturnType()->isVoidTy() ? "" : "call");
    Call->setCallingConv(Callee->getCallingConv());
    if (Callee->isDeclaration() && Callable == Callee && !Callee->isVarArg() &&
        (TargetArch == Arch::X86 || TargetArch == Arch::X64)) {
      if (auto Helper = x86LinuxRegisterHelperName(Img, Op, Callee->arg_size(),
                                                   Callee->getName());
          !Helper.empty())
        Callee->addFnAttr(LLVMSourceX86LinuxRegisterHelper, Helper);
      else if (TargetArch == Arch::X86) {
        if (auto Prefix = i386LinuxWordRegparm(Img, Op, Callee->arg_size(), CI))
          Callee->addFnAttr(LLVMSourceI386Regparm, std::to_string(*Prefix));
        else if (i386LinuxECXArgument(Img, Op, Callee->arg_size()))
          Callee->addFnAttr(LLVMSourceI386ECXArgument);
      }
    }
    if (Callee->isDeclaration() &&
        isWin64WordPairCall(Op, TargetArch, TargetFormat))
      Call->addFnAttr(llvm::Attribute::get(*Ctx, LLVMWin64WordPairCall));
    // The call hands its callee result storage in X8, which a native callee
    // takes in that register (stateAArch64IndirectResults).
    if (CI && CI->IndirectResultArgument && TargetArch == Arch::AArch64)
      Call->addFnAttr(llvm::Attribute::get(*Ctx, kAArch64IndirectResultCall));
    if (isMIPS(TargetArch) && Op.ScalarCallSignature) {
      const auto &Signature = *Op.ScalarCallSignature;
      if (CalleeTy != floatingCallType(*Ctx, Signature)) {
        syncError() << "med_llvm_emitter: MIPS floating call disagrees with "
                       "its declared LLVM carriers\n";
        FatalCodePointerResolution = true;
        return;
      }
      Callee->setAttributes(mipsFloatingCallAttributes(
          *Ctx, Callee->getAttributes(), Signature, TargetArch));
      Call->setAttributes(mipsFloatingCallAttributes(
          *Ctx, Call->getAttributes(), Signature, TargetArch));
    }
    // A direct arm64e tail transfer forwards the caller's LR. Mark direct
    // argument forwarding so instruction selection can preserve that jump.
    // Restrict it to incoming values, which cannot refer to this frame.
    if (Op.IsTailCall && Img && Img->isArm64e() && Callable == Callee &&
        !CalleeTy->isVarArg() && !Call->hasOperandBundles() &&
        CalleeTy == Call->getFunction()->getFunctionType() &&
        Call->getCallingConv() == Call->getFunction()->getCallingConv() &&
        llvm::all_of(Call->args(), [](const llvm::Use &Arg) {
          return llvm::isa<llvm::Argument>(Arg.get());
        }))
      Call->setTailCallKind(llvm::CallInst::TCK_Tail);
    if (CookieCheck)
      Call->addParamAttr(0, llvm::Attribute::InReg);
    Result = Call;
  } else {
    if (!Target) {
      syncError() << "med_llvm_emitter: call has no resolved target\n";
      FatalCodePointerResolution = true;
      return;
    }
    // Indirect call: the callee is unknown, so its LLVM signature is rebuilt
    // from the recovered register classes.  A target with a separate FP
    // register file (AArch64 v0-v7, x86-64 xmm0-7) passes a floating-point
    // argument in a vector register and returns an FP result in one, so an
    // argument whose recovered source is an FP/vector register must take the
    // vector ABI type (<2 x i64>) — typing it as an integer would route it
    // through the GP registers and the callee would read d0 garbage — and an
    // FP-return-register output makes the call return that vector type so the
    // result is read from d0/v0 instead of x0.  A small struct returned
    // across multiple registers (modelCallStructReturn rewrote the output to
    // a flat aggregate temp) is declared as the matching aggregate so every
    // field register (x0:x1 / v0:v1) is read.  Non-FP, non-aggregate indirect
    // calls keep the original integer signature unchanged.
    const auto &ITRI = getTargetRegInfo(TargetArch);
    auto *Vec2 = llvm::FixedVectorType::get(I64Ty, 2);

    // Floating-point arguments past the FP-argument registers (v0-v7 /
    // xmm0-7) are passed on the stack as their natural 8-byte (double) or
    // 4-byte (float) scalar -- not the 16-byte vector ABI type used for the
    // in-register ones.  A <2 x i64> stack argument would occupy two 8-byte
    // slots and shift every slot the callee reads past it (the 10th double of
    // a `double(*)(double x10)` call then lands in the 9th's high half).  The
    // overflow ones share the FP register file with the in-register ones, so
    // the leading FP arguments (assembled FP-register-first, then stack) fill
    // the registers and only the surplus spills.
    const int NumFPRegs =
        static_cast<int>(ITRI.floatingParamRegs(TargetFormat).size());
    int FPSeen = 0;
    // A variadic indirect call (Darwin AArch64, marked by VarArgFixedCount):
    // every variadic argument -- FP included -- is passed on the stack, none
    // in a vector register.  A variadic FP argument therefore takes its
    // natural 8-byte double type, NOT the 16-byte <2 x i64> register ABI type
    // used for the fixed FP prefix (a <2 x i64> would occupy two stack slots
    // and shift every slot the callee reads off its va_list, so
    // `dsum(n, 1.5, 2.5, ...)` would read 1.5, 0, 2.5, 0, ...).
    const bool IsVariadicCall = CI && CI->VarArgFixedCount >= 0;
    const bool PositionalScalars =
        CI && CI->Args.size() == Args.size() &&
        hasPositionalScalarProjection(*CI, TargetArch, TargetFormat);
    std::vector<llvm::Type *> ParamTys;
    for (size_t AI = 0; AI < Args.size(); ++AI) {
      bool IsFP = CI && AI < CI->Args.size() &&
                  ((CI->Args[AI].Kind == MedVar::Reg &&
                    ITRI.isFPArgReg(CI->Args[AI].RegOff)) ||
                   // An operand bound to a vector register before SSA stays
                   // one where the value it holds took the register's place.
                   (Op.vectorArgumentWidth(AI + 1) && AI + 1 < Op.NumInputs &&
                    CI->Args[AI] == Op.Inputs[AI + 1]));
      bool IsVariadicTail =
          IsVariadicCall && AI >= static_cast<size_t>(CI->VarArgFixedCount);
      if (PositionalScalars && CI->ArgReadBytes[AI]) {
        ParamTys.push_back(floatingCallElementType(*Ctx, CI->ArgReadBytes[AI]));
        ++FPSeen;
      } else if (CI && recoveredVariadicVectorArgument(*CI, AI, TargetArch,
                                                       TargetFormat)) {
        ParamTys.push_back(Vec2);
        ++FPSeen;
      } else if (IsFP) {
        if (FPSeen < NumFPRegs && !IsVariadicTail) {
          ParamTys.push_back(Vec2);
        } else {
          uint16_t Sz = CI->Args[AI].Size;
          ParamTys.push_back(Sz && Sz <= 4 ? llvm::Type::getFloatTy(*Ctx)
                                           : llvm::Type::getDoubleTy(*Ctx));
        }
        ++FPSeen;
      } else {
        ParamTys.push_back(Args[AI]->getType());
      }
    }

    llvm::Type *IRetTy = BoundVoid ? Builder.getVoidTy() : RetTy;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.Size > 0 &&
        ITRI.isVectorReg(Op.Output.RegOff)) {
      IRetTy = Vec2; // scalar FP result returned in v0/d0
    } else if (Op.Output.Kind == MedVar::Reg && Op.Output.Size > 0 &&
               ITRI.isX87StackReg(Op.Output.RegOff)) {
      // Read the complete physical x87 result. Inferring double here would
      // round an unknown long-double result and selects XMM0 on x86-64.
      IRetTy = llvm::Type::getX86_FP80Ty(*Ctx);
    } else if (AggregateRetTy) {
      IRetTy = AggregateRetTy;
    } else if (TargetArch == Arch::X86 && Op.IntegerCallSignature &&
               Op.Output.Kind == MedVar::Reg && Op.Output.Size == 1 &&
               Op.Output.RegOff == ITRI.IntReturnReg && !Op.IsTailCall && CI &&
               CI->IsIndirect && CI->ArgumentsFromPrototype &&
               CI->VarArgFixedCount < 0 && CI->SourceCalleeType &&
               !CI->SourceCalleeType->FunctionVariadic) {
      // A byte use alone is not a declaration. Only bind AL when the
      // checked result and the observed register lane agree.
      const auto &Result = CI->SourceCalleeType->RetType;
      if (Result && Result->Kind == NdTypeKind::Int && Result->Size == 1 &&
          !Result->IsSigned)
        IRetTy = Builder.getInt8Ty();
    }
    // A bound scalar occurrence already owns the complete source ABI,
    // including stack-passed floats and integer results. Reuse that checked
    // signature when the runtime target is unknown as well as for imports.
    // Register class recovery alone cannot type a spilled floating operand.
    auto *BoundFT = Op.ScalarCallSignature
                        ? floatingCallType(*Ctx, *Op.ScalarCallSignature)
                        : nullptr;
    if (BoundFT) {
      ParamTys.assign(BoundFT->param_begin(), BoundFT->param_end());
      IRetTy = BoundFT->getReturnType();
    }

    // Coerce each argument to its reconstructed ABI parameter type.  An
    // integer argument that resolves to a recompiled global address is
    // symbolized (the direct path's tryResolvePointerArg) so a computed
    // `&global[i]` passed to a function pointer dereferences the recompiled
    // global rather than a stale absolute VA; FP/vector arguments are bridged
    // through an integer of each side's width to reach <2 x i64>.
    std::vector<llvm::Value *> CoercedArgs;
    for (size_t AI = 0; AI < Args.size(); ++AI) {
      llvm::Value *AV = Args[AI];
      llvm::Type *Want = ParamTys[AI];
      // Only a pointer-width carrier can round-trip through a pointer. In
      // n32, an untyped integer argument occupies eight bytes even though
      // pointers occupy four; symbolization must not discard its high word.
      if (Want->isIntegerTy(ITRI.PointerSize * 8) &&
          AV->getType()->isIntegerTy() && CI && AI < CI->Args.size())
        if (llvm::Value *Sym = tryResolvePointerArg(
                CI->Args[AI], /*FailClosed=*/false, Builder))
          AV = Builder.CreatePtrToInt(Sym, AV->getType());
      if (AV->getType() != Want) {
        llvm::Type *AT = AV->getType();
        if (AT->isIntegerTy() && Want->isIntegerTy()) {
          AV = AT->getIntegerBitWidth() > Want->getIntegerBitWidth()
                   ? Builder.CreateTrunc(AV, Want)
                   : Builder.CreateZExt(AV, Want);
        } else if (AT->isPointerTy() && Want->isIntegerTy()) {
          AV = Builder.CreatePtrToInt(AV, Want);
        } else if (AT->isIntegerTy() && Want->isPointerTy()) {
          AV = Builder.CreateIntToPtr(AV, Want);
        } else if (!AT->isPointerTy() && !Want->isPointerTy()) {
          unsigned ABits = AT->getPrimitiveSizeInBits();
          unsigned WBits = Want->getPrimitiveSizeInBits();
          if (ABits && WBits) {
            llvm::Value *AsInt =
                AT->isIntegerTy() ? AV
                                  : Builder.CreateBitCast(
                                        AV, llvm::Type::getIntNTy(*Ctx, ABits));
            auto *WInt = llvm::Type::getIntNTy(*Ctx, WBits);
            if (ABits > WBits)
              AsInt = Builder.CreateTrunc(AsInt, WInt);
            else if (ABits < WBits)
              AsInt = Builder.CreateZExt(AsInt, WInt);
            AV = Want->isIntegerTy() ? AsInt
                                     : Builder.CreateBitCast(AsInt, Want);
          }
        }
      }
      CoercedArgs.push_back(AV);
    }

    auto *IndirectFT =
        BoundFT ? BoundFT : llvm::FunctionType::get(IRetTy, ParamTys, false);
    if (CI && CI->VarArgFixedCount >= 0 &&
        static_cast<size_t>(CI->VarArgFixedCount) <= ParamTys.size()) {
      std::vector<llvm::Type *> FixedTys(
          ParamTys.begin(), ParamTys.begin() + CI->VarArgFixedCount);
      IndirectFT = llvm::FunctionType::get(IRetTy, FixedTys, true);
    }
    auto *FPtr =
        Builder.CreateIntToPtr(Target, llvm::PointerType::get(*Ctx, 0));
    auto *Call =
        Builder.CreateCall(IndirectFT, FPtr, CoercedArgs, AuthenticationBundles,
                           IRetTy->isVoidTy()    ? ""
                           : CoercedArgs.empty() ? "icall"
                                                 : "call");
    Result = Call;
    if (Op.IntegerCallSignature && !IndirectFT->isVarArg())
      if (auto Prefix = i386LinuxWordRegparm(Img, Op, Call->arg_size()))
        Call->addFnAttr(llvm::Attribute::get(*Ctx, LLVMSourceI386Regparm,
                                             std::to_string(*Prefix)));
    if (CI && CI->IndirectResultArgument && TargetArch == Arch::AArch64)
      Call->addFnAttr(llvm::Attribute::get(*Ctx, kAArch64IndirectResultCall));
    if (Op.IntegerCallSignature || Op.ScalarCallSignature ||
        Op.CalleeVariadicFrom >= 0)
      Call->addFnAttr(llvm::Attribute::get(*Ctx, LLVMStatedArguments));
  }

  // Itanium call-site ranges are tight around individual calls rather than
  // aligned to machine blocks, so the address this call came from has to
  // survive lowering for the LSDA to be able to name it.
  if (SourceMap && llvm::isa_and_nonnull<llvm::CallBase>(Result) &&
      Op.Addr != InvalidVA) {
    // A local unwind's handler calls stand where its runtime call stood
    // (MedSEHLocalUnwindExit) and have no instruction of their own: the
    // runtime call is where each of them came from.
    int Sequence = Op.OriginSeq;
    if (Sequence < 0 && Op.NumInputs && Op.Inputs[0].isConst())
      for (const MedSEHLocalUnwindExit &Exit : CurMedFunc->SEHLocalUnwindExits)
        if (Exit.CallAddr == Op.Addr &&
            llvm::any_of(Exit.Handlers, [&](const auto &Handler) {
              return Handler.Entry == Op.Inputs[0].ConstVal;
            }))
          Sequence = Exit.CallSeq;
    if (Sequence >= 0)
      SourceMap->Observations.push_back(
          {CurMedFunc->Entry, {Op.Addr, Sequence}, Result});
  }
  if (auto *Emitted = llvm::dyn_cast_or_null<llvm::CallBase>(Result)) {
    AttachSafetyCallsite(*Emitted);
    if (BoundArgumentBanks) {
      const auto Banks = getLLVMArgumentBanks(*Callee);
      setLLVMArgumentBanks(*Emitted, Banks->first, Banks->second);
      if (FirstUnsetInteger)
        setLLVMFirstUnsetInteger(*Emitted, *FirstUnsetInteger);
    } else if (CI && CI->IntegerRegisterArgCount >= 0 &&
               CI->FloatingRegisterArgCount >= 0 &&
               static_cast<unsigned>(CI->IntegerRegisterArgCount) <=
                   Emitted->arg_size() &&
               static_cast<unsigned>(CI->FloatingRegisterArgCount) <=
                   Emitted->arg_size() - CI->IntegerRegisterArgCount) {
      setLLVMArgumentBanks(
          *Emitted, CI->IntegerRegisterArgCount, CI->FloatingRegisterArgCount,
          CI->StackArgumentOffsets, CI->StackArgumentSlotBytes);
    }
  }
  if (auto *Emitted = llvm::dyn_cast_or_null<llvm::CallInst>(Result)) {
    llvm::Metadata *Address = llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), Op.Addr));
    Emitted->setMetadata(language_eh_md::InternalSourceCallAttachment,
                         llvm::MDNode::get(*Ctx, {Address}));
    CallSiteAddrs[Emitted] = Op.Addr;
    // A routine whose C declaration returns a value returns one: its result
    // is not what a void routine leaves in the return register.  The routine
    // is the one a direct call's symbol names, or the import whose slot is
    // called through.
    std::string Routine;
    if (Op.Opcode == NdOp::CALL) {
      Routine = calleeSymbol();
      if (Routine.empty() && Img && CallAddr > 1)
        Routine = Img->getFunctionNameAt(CallAddr);
    } else if (Op.Inputs[0].isConst()) {
      const va_t Slot = Op.Inputs[0].ConstVal;
      if (auto It = EffectiveImportStorageSlots.find(Slot);
          It != EffectiveImportStorageSlots.end() && It->second.Addend == 0)
        Routine = It->second.Name;
      else if (const Import *Imp = Img ? Img->findImportAt(Slot) : nullptr;
               Imp && Imp->IATAddr == Img->hybridImportSlot(Slot))
        Routine = Imp->Name;
      // Whole-module lifting can replace an immutable import load with
      // its external symbol. The slot, not the spelling of that symbol,
      // identifies the routine's contract in the original image.
      if (KnownTarget && KnownTarget->isDeclaration() && !Routine.empty() &&
          llvm_name::fromObjectSymbol(Routine, TargetFormat) ==
              KnownTarget->getName())
        setLLVMImportSlot(*Emitted, *KnownTarget, Slot);
    }
    if (Routine.empty() && KnownTarget) {
      if (Callee && Callee->isDeclaration())
        Routine = Callee->getName().str();
      else if (auto It = ImportedSymbolPlaceholders.find(
                   KnownTarget->getName().str());
               It != ImportedSymbolPlaceholders.end() &&
               It->second == KnownTarget)
        Routine = It->first;
    }
    // The same runtime identity owns direct, IAT and register-carried calls.
    // An imported symbol may still be an opaque global rather than a Function;
    // attaching only declaration attributes silently loses returns-twice on
    // those calls, allowing live values to be stranded in volatile registers.
    std::optional<llvm::Attribute::AttrKind> ControlAttribute;
    // A name a program may define for itself (gawk's own `err`) never
    // returns only where the call's proof says so (MedOp::DoesNotReturn).
    if (libc::isReturnsTwiceFunction(Routine))
      ControlAttribute = llvm::Attribute::ReturnsTwice;
    else if (libc::isNoReturnWhereverDefined(Routine))
      ControlAttribute = llvm::Attribute::NoReturn;
    if (ControlAttribute) {
      Emitted->addFnAttr(*ControlAttribute);
      if (Callee)
        Callee->addFnAttr(*ControlAttribute);
    }
    const auto ReturnsValue = [&](llvm::StringRef Name) {
      return libc::libcReturnsValue(Name, TargetLibC).value_or(false);
    };
    if (!Routine.empty() &&
        (ReturnsValue(Routine) ||
         ReturnsValue(cNameOfSymbol(Routine, TargetFormat, TargetArch))))
      llvm_value_provenance::markSemanticProducer(*Emitted);
  }

  if (Op.DoesNotReturn) {
    if (auto *Emitted = llvm::dyn_cast_or_null<llvm::CallBase>(Result))
      Emitted->addFnAttr(llvm::Attribute::NoReturn);
    Builder.CreateUnreachable();
    return;
  }

  // A direct call returning a small struct by value across multiple registers
  // (modelCallStructReturn rewrote it to a flat aggregate temp): the callee's
  // LLVM type is the matching struct, so flatten the returned aggregate into
  // a packed wide integer that the SUBBYTES extract ops slice into each field
  // return register (the inverse of the callee-side aggregate assembly).
  if (Result && Result->getType()->isStructTy() &&
      Op.Output.Kind == MedVar::Temp && Op.Output.Size > 0) {
    auto *ST = llvm::cast<llvm::StructType>(Result->getType());
    unsigned TotalBits = static_cast<unsigned>(Op.Output.Size) * 8;
    auto *WideTy = llvm::Type::getIntNTy(*Ctx, TotalBits);
    llvm::Value *Acc = llvm::ConstantInt::get(WideTy, 0);
    unsigned CumBits = 0;
    AggregateCallResult &Fields = AggregateCallResults[{
        static_cast<unsigned>(Op.Output.Kind), Op.Output.Id, Op.Output.SSAVer}];
    Fields = {Result, {}};
    for (unsigned I = 0; I < ST->getNumElements(); ++I) {
      llvm::Value *F = Builder.CreateExtractValue(Result, I);
      auto *FT = ST->getElementType(I);
      unsigned FBits = FT->getPrimitiveSizeInBits();
      Fields.FieldBits.push_back(CumBits);
      llvm::Value *Fi =
          FT->isIntegerTy()
              ? F
              : Builder.CreateBitCast(F, llvm::Type::getIntNTy(*Ctx, FBits));
      Fi = Builder.CreateZExt(Fi, WideTy);
      if (CumBits)
        Fi = Builder.CreateShl(Fi, llvm::ConstantInt::get(WideTy, CumBits));
      Acc = Builder.CreateOr(Acc, Fi);
      CumBits += FBits;
    }
    setVar(Op.Output, Acc, Builder);
    defineCallClobbers(Op, Builder);
    return;
  }

  if (Op.Output.Size > 0) {
    // A void source callee does not define its machine return register.
    // Keep a consumed register value explicitly unknown, never a void SSA
    // operand or an invented zero.
    if (Result && Result->getType()->isVoidTy()) {
      auto *Ty = llvm::cast<llvm::IntegerType>(sizeToType(Op.Output.Size));
      // Like other clobbers, a consumed void result must survive source
      // optimization as an unknown. A freeze of undef may fold to zero.
      Result = PreserveUnknownSourceValues
                   ? llvm_source_unknown::create(Builder, Ty)
                   : Builder.CreateFreeze(llvm::UndefValue::get(Ty),
                                          "void_call_result_unknown");
    }
    // A scalar float/double returned through the x87 stack (i386 st0) is held
    // in the 80-bit ST register as the widened FP value, not raw bits: fp-
    // extend it to x86_fp80 so the caller's `fstp` conversion (FLOAT2FLOAT
    // back to float/double) reads the right number instead of a denormal
    // formed from zero-extended narrow-FP bits.
    if (Result && Result->getType()->isFloatingPointTy() &&
        Result->getType()->getPrimitiveSizeInBits() < 80 &&
        getTargetRegInfo(TargetArch).isX87StackReg(Op.Output.RegOff))
      Result = Builder.CreateFPExt(Result, llvm::Type::getX86_FP80Ty(*Ctx));
    setVar(Op.Output, Result, Builder);
  }
  defineCallClobbers(Op, Builder);
  return;
}

} // namespace neverd
