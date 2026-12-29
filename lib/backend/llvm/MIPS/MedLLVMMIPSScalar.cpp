//===- MedLLVMMIPSScalar.cpp - MIPS scalar LLVM lowering -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve byte-level merge-load footprints and reject observable undefined
/// architectural results instead of substituting LLVM poison or zero.
//===----------------------------------------------------------------------===//

#include "neverd/ArchSupport.h"
#include "neverd/backend/MIPS/MIPSBarrierSource.h"
#include "neverd/backend/MIPS/MIPSDSPSource.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/MIPS/MIPSMSASource.h"
#include "neverd/backend/MIPS/MIPSR5900FloatSource.h"
#include "neverd/backend/MIPS/MIPSScalarFPSource.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"

#include "llvm/IR/Intrinsics.h"

#include <stdexcept>

namespace neverd {

#include "neverd/backend/MIPS/MIPSMemorySource.inc"

llvm::Value *MedLLVMEmitter::emitMIPSScalar(const MedOp &Op, Intrinsic Id,
                                            llvm::IRBuilder<> &B) {
  if (!mipsScalarMedShapeIsValid(Op, TargetArch))
    throw std::runtime_error(mips::kMalformedScalar);
  if (Id == Intrinsic::MIPSUnpredictable)
    throw std::runtime_error(mips::kUnpredictableResult);
  if (Id == Intrinsic::MIPSAccumulatorAfterWrite)
    throw std::runtime_error(mips::kAccumulatorHistoryUnknown);
  if (Id == Intrinsic::MIPSLwrUpper)
    throw std::runtime_error(mips::kPartialLwrRequiresWord);
  if (const auto F = mips::r5900FloatForm(Id)) {
    // The R5900's own unit runs it: its arithmetic is not IEEE 754's.
    if (!Img || !Img->MIPS || !Img->MIPS->R5900)
      throw std::runtime_error(
          "native R5900 floating point requires an R5900 image");
    const auto Asm = mips::r5900FloatAssembly(*F);
    auto &Entry = B.GetInsertBlock()->getParent()->getEntryBlock();
    llvm::IRBuilder<> Frame(&Entry, Entry.getFirstInsertionPt());
    llvm::SmallVector<llvm::Value *, 4> Args;
    llvm::SmallVector<llvm::Type *, 4> Types;
    llvm::Value *Result = nullptr;
    if (!F->WritesCondition) {
      Result = Frame.CreateAlloca(B.getInt32Ty(), nullptr, "r5900.fp");
      Args.push_back(Result);
    }
    for (unsigned J = 0; J < F->arity(); ++J) {
      auto *Slot = Frame.CreateAlloca(B.getInt32Ty(), nullptr, "r5900.fp");
      B.CreateStore(
          B.CreateZExtOrTrunc(getVar(Op.Inputs[1 + J], B), B.getInt32Ty()),
          Slot);
      Args.push_back(Slot);
    }
    for (auto *V : Args)
      Types.push_back(V->getType());
    auto *Ty = llvm::FunctionType::get(
        F->WritesCondition ? static_cast<llvm::Type *>(B.getInt32Ty())
                           : B.getVoidTy(),
        Types, false);
    auto *Call = B.CreateCall(
        llvm::InlineAsm::get(Ty, Asm.llvmText(), Asm.Constraints, true), Args);
    if (F->WritesCondition)
      return B.CreateTrunc(B.CreateAnd(B.CreateLShr(Call, 23), B.getInt32(1)),
                           B.getInt8Ty());
    return B.CreateLoad(B.getInt32Ty(), Result);
  }
  const bool ScalarFP =
      mips::isScalarFPArithmetic(Id) || mips::isScalarFPControl(Id);
  if (ScalarFP || mips::isMSANativeVector(Id) || mips::isMSAControl(Id)) {
    if (!Img || !Img->MIPS ||
        (ScalarFP ? ((Img->MIPS->ISARevision != 6 &&
                      !Img->MIPS->hasScalarFPABI(TargetArch)) ||
                     !mips::scalarFPAvailable(
                         Id, Img->MIPS->ISARevision,
                         Img->MIPS->hasScalarFP32ABI(TargetArch),
                         Img->MIPS->HistoricalISA))
                  : (!Img->MIPS->HasMSA || Img->MIPS->ISARevision != 5)))
      throw std::runtime_error(
          "native MIPS FP source requires a matching scalar or MSA profile");
    const unsigned Selector =
        (mips::isMSAControl(Id) || mips::scalarFPHasSelector(Id))
            ? Op.Inputs[1].ConstVal
            : 0;
    if (mips::isScalarFPControl(Id) &&
        !mips::scalarFPControlSelector(Selector,
                                       Id == Intrinsic::MIPSWriteFPControl,
                                       Img->MIPS->HistoricalISA))
      throw std::runtime_error(
          "FP control register is absent from historical ISA");
    const auto Asm =
        ScalarFP
            ? mips::scalarFPAssembly(Id, Selector,
                                     mips::instructionModeFromLLVM(
                                         *B.GetInsertBlock()->getParent()) ==
                                         InstructionMode::MicroMIPS,
                                     Img->MIPS->hasScalarFP32ABI(TargetArch))
            : mips::msaAssembly(Id, Selector, archLittleEndian(TargetArch));
    llvm::SmallVector<llvm::Value *, 4> Args;
    llvm::SmallVector<llvm::Type *, 4> Types;
    llvm::Value *Result = nullptr;
    if (Asm.Write) {
      auto *V = getVar(Op.Inputs[2], B);
      Args.push_back(V->getType()->isPointerTy()
                         ? B.CreatePtrToInt(V, B.getInt32Ty())
                         : B.CreateZExtOrTrunc(V, B.getInt32Ty()));
    } else if (Asm.Pointers) {
      auto &Entry = B.GetInsertBlock()->getParent()->getEntryBlock();
      llvm::IRBuilder<> Frame(&Entry, Entry.getFirstInsertionPt());
      const bool Compare =
          ScalarFP && mips::scalarFPOperation(Id).writesCondition();
      for (unsigned I = 0; I < Asm.Pointers; ++I) {
        const unsigned Bytes =
            ScalarFP ? (I || Compare ? mips::scalarFPOperation(Id).InputBytes
                                     : mips::scalarFPOperation(Id).OutputBytes)
                     : 16;
        auto *Slot = Frame.CreateAlloca(B.getIntNTy(8 * Bytes), nullptr,
                                        ScalarFP ? "mips.fp" : "msa.vec");
        Slot->setAlignment(llvm::Align(16));
        Args.push_back(Slot);
        if (I || Compare)
          B.CreateStore(getVar(Op.Inputs[I + (Compare ? 2 : 0)], B), Slot);
        else
          Result = Slot;
      }
    }
    for (auto *V : Args)
      Types.push_back(V->getType());
    auto *Ty = llvm::FunctionType::get(
        Asm.Read ? static_cast<llvm::Type *>(B.getInt32Ty()) : B.getVoidTy(),
        Types, false);
    auto *Call = B.CreateCall(
        llvm::InlineAsm::get(Ty, Asm.llvmText(), Asm.Constraints, true), Args);
    Call->setMetadata(
        ScalarFP ? "neverd.mips.scalar.fp" : "neverd.mips.msa",
        llvm::MDNode::get(
            *Ctx, {llvm::ConstantAsMetadata::get(B.getInt32(unsigned(Id))),
                   llvm::ConstantAsMetadata::get(B.getInt32(Selector))}));
    if (Result)
      return B.CreateLoad(
          B.getIntNTy(ScalarFP ? mips::scalarFPOperation(Id).OutputBytes * 8
                               : 128),
          Result);
    return Call;
  }
  if (mips::isStatefulScalar(Id))
    throw std::runtime_error(mips::kStatefulSourceUnsupported);
  if (mips::isBarrier(Id)) {
    const auto Assembly = mips::barrierAssembly(
        Id, Id == Intrinsic::MIPSSync ? Op.Inputs[1].ConstVal : 0);
    auto *Module = B.GetInsertBlock()->getModule();
    const auto Base = std::string(mips::BarrierHelperPrefix) + Assembly;
    auto Name = Base;
    llvm::Function *Helper = nullptr;
    for (unsigned Suffix = 1;; ++Suffix) {
      auto *Existing = Module->getNamedValue(Name);
      Helper = llvm::dyn_cast_or_null<llvm::Function>(Existing);
      if (!MIPSBarrierReservedNames.contains(Name) &&
          (!Existing ||
           (Helper && Helper->hasFnAttribute(mips::BarrierSourceMarker))))
        break;
      Name = Base + "." + std::to_string(Suffix);
    }
    if (!Helper) {
      auto *Type = llvm::FunctionType::get(B.getVoidTy(), false);
      Helper = llvm::Function::Create(Type, llvm::GlobalValue::InternalLinkage,
                                      Name, Module);
      // A target instruction in a classic helper must not be inlined into a
      // compressed function by subsequent optimization.
      Helper->addFnAttr(llvm::Attribute::NoInline);
      Helper->addFnAttr(mips::BarrierSourceMarker);
      Helper->addFnAttr(LLVMSourceBody);
      mips::applyInstructionModeLLVMAttributes(*Helper,
                                               InstructionMode::MIPSClassic);
      llvm::IRBuilder<> HB(llvm::BasicBlock::Create(*Ctx, "entry", Helper));
      HB.CreateCall(
          llvm::InlineAsm::get(Type, Assembly, mips::BarrierConstraints, true));
      HB.CreateRetVoid();
    }
    return B.CreateCall(Helper);
  }
  if (mips::isDSPPartialControl(Id)) {
    mips::applyDSPSourceAttributes(*B.GetInsertBlock()->getParent());
    const auto &A = mips::dspPartialOperation(Id);
    llvm::SmallVector<llvm::Type *, 2> Types(A.Inputs, B.getInt32Ty());
    llvm::SmallVector<llvm::Value *, 2> Args;
    for (unsigned I = 0; I != A.Inputs; ++I) {
      auto *V = getVar(Op.Inputs[I + 1], B);
      Args.push_back(V->getType()->isPointerTy()
                         ? B.CreatePtrToInt(V, B.getInt32Ty())
                         : B.CreateZExtOrTrunc(V, B.getInt32Ty()));
    }
    auto *Ty = llvm::FunctionType::get(B.getVoidTy(), Types, false);
    return B.CreateCall(llvm::InlineAsm::get(Ty, A.LLVM, A.Constraints, true),
                        Args);
  }
  if (Id == Intrinsic::MIPSReadDSPControl ||
      Id == Intrinsic::MIPSWriteDSPControl) {
    mips::applyDSPSourceAttributes(*B.GetInsertBlock()->getParent());
    const bool Write = Id == Intrinsic::MIPSWriteDSPControl;
    llvm::SmallVector<llvm::Type *, 1> Parameters;
    llvm::SmallVector<llvm::Value *, 1> Arguments;
    if (Write) {
      Parameters.push_back(B.getInt32Ty());
      auto *Value = getVar(Op.Inputs[1], B);
      Arguments.push_back(Value->getType()->isPointerTy()
                              ? B.CreatePtrToInt(Value, B.getInt32Ty())
                              : B.CreateZExtOrTrunc(Value, B.getInt32Ty()));
    }
    auto *Type = llvm::FunctionType::get(Write ? B.getVoidTy() : B.getInt32Ty(),
                                         Parameters, false);
    return B.CreateCall(
        llvm::InlineAsm::get(
            Type, Write ? mips::DSPWriteAsm : mips::DSPReadAsm,
            Write ? mips::DSPWriteConstraints : mips::DSPReadConstraints, true),
        Arguments);
  }
  const auto Coerce = [&](llvm::Value *V, llvm::Type *T) {
    return V->getType()->isPointerTy() ? B.CreatePtrToInt(V, T)
                                       : B.CreateZExtOrTrunc(V, T);
  };
  const auto Require = [&](llvm::Value *Valid, const char *Domain) {
    auto *Function = B.GetInsertBlock()->getParent();
    auto *Trap =
        llvm::BasicBlock::Create(*Ctx, llvm::Twine(Domain) + ".trap", Function);
    auto *Continue =
        llvm::BasicBlock::Create(*Ctx, llvm::Twine(Domain) + ".ok", Function);
    B.CreateCondBr(Valid, Continue, Trap);
    B.SetInsertPoint(Trap);
    B.CreateCall(
        llvm::Intrinsic::getOrInsertDeclaration(Mod, llvm::Intrinsic::trap));
    B.CreateUnreachable();
    B.SetInsertPoint(Continue);
  };
  if (Id == Intrinsic::MIPSRequireTakenBranch) {
    Require(B.CreateIsNotNull(getVar(Op.Inputs[1], B)),
            "mips.r6.forbidden.slot");
    return nullptr;
  }
  if (Id == Intrinsic::MIPSTrapIf) {
    Require(B.CreateIsNull(getVar(Op.Inputs[1], B)), "mips.conditional");
    return nullptr;
  }
  if (Id == Intrinsic::MIPSExtractResult ||
      Id == Intrinsic::MIPSRelease6DivideResult) {
    auto *Failed = getVar(Op.Inputs[1], B);
    Require(B.CreateIsNull(Failed), Id == Intrinsic::MIPSExtractResult
                                        ? "mips.extract.position"
                                        : "mips.divide.zero");
    return getVar(Op.Inputs[2], B);
  }
  if (Id == Intrinsic::MIPSRequireWord) {
    auto *First =
        Coerce(getVar(Op.Inputs[1], B), sizeToType(Op.Inputs[1].Size));
    auto *Word =
        B.CreateSExt(B.CreateTrunc(First, B.getInt32Ty()), First->getType());
    Require(B.CreateICmpEQ(First, Word), "mips.word");
    return nullptr;
  }
  if (mips::isWordDivision(Id)) {
    auto *A = Coerce(getVar(Op.Inputs[1], B), B.getInt32Ty());
    auto *D = Coerce(getVar(Op.Inputs[2], B), B.getInt32Ty());
    // This qualifies the source domain, not an architectural divide exception.
    Require(B.CreateICmpNE(D, B.getInt32(0)), "mips.divisor.domain");
    llvm::Value *X = A, *Y = D;
    auto *NegativeA = B.CreateICmpSLT(A, B.getInt32(0));
    auto *NegativeD = B.CreateICmpSLT(D, B.getInt32(0));
    if (Id == Intrinsic::MIPSDivWord) {
      X = B.CreateSelect(NegativeA, B.CreateNeg(A), A);
      Y = B.CreateSelect(NegativeD, B.CreateNeg(D), D);
    }
    llvm::Value *Q = B.CreateUDiv(X, Y), *R = B.CreateURem(X, Y);
    if (Id == Intrinsic::MIPSDivWord) {
      Q = B.CreateSelect(B.CreateXor(NegativeA, NegativeD), B.CreateNeg(Q), Q);
      R = B.CreateSelect(NegativeA, B.CreateNeg(R), R);
    }
    return B.CreateOr(B.CreateShl(B.CreateZExt(R, B.getInt64Ty()), 32),
                      B.CreateZExt(Q, B.getInt64Ty()));
  }

  const auto Load = *mips::mergeMemory(Id);
  const bool Store = mips::mergeStore(Id).has_value();
  const bool Little = archLittleEndian(TargetArch);
  const auto &AddressValue = Op.Inputs[1];
  auto VA = AddressValue.isConst()
                ? std::optional<uint64_t>(AddressValue.ConstVal)
                : traceSSAConst(AddressValue);
  if (VA && AddressValue.Size == 4)
    VA = uint32_t(*VA);
  // Keep guest alignment bits separate from a relocated byte-array pointer.
  auto *First =
      VA ? llvm::ConstantInt::get(sizeToType(AddressValue.Size), *VA)
         : Coerce(getVar(AddressValue, B), sizeToType(AddressValue.Size));
  auto *AddressTy = First->getType();
  auto *ValueTy = sizeToType(Load.Bytes);
  auto *OutputTy = Store ? ValueTy : sizeToType(Op.Output.Size);
  auto *Old = Coerce(getVar(Op.Inputs[2], B), OutputTy);
  // A lane fits in a native word on every MIPS profile, including n32.
  const auto C = [&](unsigned V) { return B.getInt32(V); };
  auto *AddressMask = llvm::ConstantInt::get(AddressTy, Load.Bytes - 1);
  auto *Offset =
      B.CreateZExtOrTrunc(B.CreateAnd(First, AddressMask), B.getInt32Ty());
  const bool Forward = Load.Left != Little;
  // In the forward direction the last lane is the complement of the offset
  // within the aligned word. In the other direction it is the offset itself.
  auto *LaneMask = C(Load.Bytes - 1);
  auto *Last = Forward ? B.CreateXor(Offset, LaneMask) : Offset;
  auto *DestinationByte = Load.Left ? B.CreateXor(Last, LaneMask) : C(0);
  llvm::Value *Memory = nullptr;
  if (VA) {
    const auto Access = mips::mergeAccess(Load, *VA, Little);
    if (Store && Img) {
      if (const auto *Segment = Img->getSegmentFor(Access.First);
          Segment && !Segment->isWritable())
        throw std::runtime_error(kMIPSMergeImageAddress);
    }
    auto Begin = MedVar::makeConst(Access.First, AddressValue.Size);
    Begin.Provenance = AddressValue.Provenance;
    Begin.AddressOwnerVA = AddressValue.AddressOwnerVA;
    if (Img)
      Memory = tryResolveDirectGlobalDataAddress(Begin, Access.Count);
    if (!Memory && Img && Img->getSegmentFor(Access.First))
      throw std::runtime_error(kMIPSMergeImageAddress);
    if (!Memory)
      Memory = getMemoryPtr(llvm::ConstantInt::get(AddressTy, Access.First),
                            B.getInt8Ty(), B);
  } else {
    if (Img && !usesOriginalImageStorage() &&
        (tryResolveWritableData(AddressValue, 1, B) ||
         tryResolveReadOnlyDataPtr(AddressValue, 1, true, B)))
      throw std::runtime_error(kMIPSMergeImageAddress);
    rejectEscapingAddressFragment(AddressValue, kMIPSMergeImageAddress);
    Memory = getMemoryPtr(First, B.getInt8Ty(), B);
    if (!Forward)
      Memory = B.CreateGEP(B.getInt8Ty(), Memory, B.CreateNeg(Offset));
  }

  auto *Initial = B.CreateZExtOrTrunc(Old, ValueTy);
  auto *Entry = B.GetInsertBlock();
  auto *Function = Entry->getParent();
  auto *Loop = llvm::BasicBlock::Create(*Ctx, "mips.merge.byte", Function);
  auto *Done = llvm::BasicBlock::Create(*Ctx, "mips.merge.done", Function);
  B.CreateBr(Loop);
  B.SetInsertPoint(Loop);
  auto *Index = B.CreatePHI(B.getInt32Ty(), 2, "mips.merge.index");
  auto *Result = Store ? nullptr : B.CreatePHI(ValueTy, 2, "mips.merge.value");
  Index->addIncoming(C(0), Entry);
  if (Result)
    Result->addIncoming(Initial, Entry);
  auto *Pointer = B.CreateGEP(B.getInt8Ty(), Memory, Index);
  auto *Lane =
      Little ? static_cast<llvm::Value *>(Index) : B.CreateSub(Last, Index);
  auto *Shift = B.CreateZExtOrTrunc(
      B.CreateShl(B.CreateAdd(DestinationByte, Lane), C(3)), ValueTy);
  llvm::Value *Next = nullptr;
  if (Store) {
    auto *Byte = B.CreateTrunc(B.CreateLShr(Initial, Shift), B.getInt8Ty());
    auto *Write = B.CreateStore(Byte, Pointer);
    Write->setVolatile(true);
    Write->setAlignment(llvm::Align(1));
  } else {
    auto *Byte = B.CreateLoad(B.getInt8Ty(), Pointer);
    // A discarded destination must still perform its original reads/faults.
    Byte->setVolatile(true);
    Byte->setAlignment(llvm::Align(1));
    auto *Mask = B.CreateShl(llvm::ConstantInt::get(ValueTy, 255), Shift);
    Next = B.CreateOr(B.CreateAnd(Result, B.CreateNot(Mask)),
                      B.CreateShl(B.CreateZExt(Byte, ValueTy), Shift));
  }
  auto *NextIndex = B.CreateAdd(Index, C(1));
  auto *Backedge = B.GetInsertBlock();
  B.CreateCondBr(B.CreateICmpEQ(Index, Last), Done, Loop);
  Index->addIncoming(NextIndex, Backedge);
  if (Result)
    Result->addIncoming(Next, Backedge);
  B.SetInsertPoint(Done);
  return Store ? nullptr : B.CreateSExtOrTrunc(Next, OutputTy);
}

} // namespace neverd
