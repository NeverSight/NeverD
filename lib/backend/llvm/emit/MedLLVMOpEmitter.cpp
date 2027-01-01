//===- MedLLVMOpEmitter.cpp - MedIR operation emission ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Core MedIR operation emission: translates individual MedOps to LLVM IR
/// instructions via the main opcode switch.  CALL/INDIR_CALL and RETURN
/// lowering live in MedLLVMCall.cpp and MedLLVMReturn.cpp; intrinsic dispatch
/// lives in MedLLVMIntrinsic.cpp; architecture-specific SIMD/crypto intrinsics
/// in the per-arch emitters under X86/, AArch64/, and ARM/.
///
//===----------------------------------------------------------------------===//

#include "../../RelocatedCodePointer.h"

#include "neverd/Limits.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/llvm/AArch64/LLVMEntryABI.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/backend/llvm/X86/X86AtomicRmw.h"
#include "neverd/backend/llvm/X86/X86RegistrationFrame.h"
#include "neverd/backend/llvm/X86RegistrationSEHThread.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedIntrinsicOutputs.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"

#define DEBUG_TYPE "neverd-med-llvm-op-emitter"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <stdexcept>

namespace neverd {

namespace {

// A single stack adjustment fans out to all six arithmetic flags. Share
// the native address in the entry prologue even in an unoptimized view;
// the per-use offset computations stay at their original instructions.
llvm::Value *stackFlagBase(llvm::Function &F) {
  constexpr auto Id = llvm::Intrinsic::addressofreturnaddress;
  auto &Entry = F.getEntryBlock();
  const auto At = Entry.getFirstNonPHIOrDbgOrAlloca();
  llvm::IRBuilder<> Setup(&Entry, At);
  if (At != Entry.end())
    if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&*At);
        Call && Call->getIntrinsicID() == Id &&
        Call->getType() == Setup.getPtrTy())
      return Call;
  Setup.SetCurrentDebugLocation({});
  return Setup.CreateIntrinsic(Id, {Setup.getPtrTy()}, {});
}

unsigned llvmMemoryAddressSpace(NdMemoryAddressSpace AddressSpace) {
  return llvmX86MemoryAddressSpace(AddressSpace);
}

llvm::AtomicOrdering toLLVMAtomicOrdering(NdMemoryOrdering Ordering) {
  switch (Ordering) {
  case NdMemoryOrdering::None:
    return llvm::AtomicOrdering::NotAtomic;
  case NdMemoryOrdering::Relaxed:
    return llvm::AtomicOrdering::Monotonic;
  case NdMemoryOrdering::Acquire:
    return llvm::AtomicOrdering::Acquire;
  case NdMemoryOrdering::Release:
    return llvm::AtomicOrdering::Release;
  case NdMemoryOrdering::AcquireRelease:
    return llvm::AtomicOrdering::AcquireRelease;
  case NdMemoryOrdering::SequentiallyConsistent:
    return llvm::AtomicOrdering::SequentiallyConsistent;
  }
  llvm_unreachable("unknown NeverD memory ordering");
}

llvm::AtomicOrdering
toLLVMAtomicCmpXchgFailureOrdering(NdMemoryOrdering Ordering) {
  switch (Ordering) {
  case NdMemoryOrdering::Relaxed:
  case NdMemoryOrdering::Release:
    return llvm::AtomicOrdering::Monotonic;
  case NdMemoryOrdering::Acquire:
  case NdMemoryOrdering::AcquireRelease:
    return llvm::AtomicOrdering::Acquire;
  case NdMemoryOrdering::SequentiallyConsistent:
    return llvm::AtomicOrdering::SequentiallyConsistent;
  case NdMemoryOrdering::None:
    break;
  }
  llvm::report_fatal_error("atomic compare-exchange requires memory ordering");
}

} // anonymous namespace

llvm::Value *MedLLVMEmitter::resolveAtomicMemoryPtr(
    const MedVar &AddressVar, uint16_t AccessBytes, llvm::Type *AccessTy,
    llvm::IRBuilder<> &Builder, NdMemoryAddressSpace AddressSpace) {
  llvm::Value *Address = nullptr;
  if (AddressSpace == NdMemoryAddressSpace::Default && Img)
    Address = tryResolveDirectGlobalDataAddress(AddressVar, AccessBytes);
  if (!Address && AddressSpace == NdMemoryAddressSpace::Default && Img &&
      !usesOriginalImageStorage()) {
    Address = tryResolveWritableData(AddressVar, AccessBytes, Builder);
    if (!Address)
      Address = tryResolveCodePtrTablePtr(AddressVar, Builder);
    if (!Address)
      Address = tryResolveI386GotRelativeReadOnlyPtr(AddressVar, AccessBytes,
                                                     Builder);
    if (!Address)
      // Native memory operations need the same all-arms address proof as an
      // ordinary load. A selected or recurrent immutable base must not fall
      // back to an integer address in the original image.
      Address = tryResolveReadOnlyDataPtr(AddressVar, AccessBytes,
                                          /*FailClosed=*/true, Builder);
  }
  if (!Address) {
    rejectEscapingAddressFragment(AddressVar,
                                  "an unresolved atomic memory address");
    llvm::Value *NumericAddress =
        AddressSpace == NdMemoryAddressSpace::Default
            ? getVar(AddressVar, Builder)
            : getRawSegmentOffset(AddressVar, Builder);
    if (AddressSpace == NdMemoryAddressSpace::Default)
      Address = getMemoryPtr(NumericAddress, AccessTy, Builder);
    else
      Address = Builder.CreateIntToPtr(
          NumericAddress,
          llvm::PointerType::get(*Ctx, llvmMemoryAddressSpace(AddressSpace)),
          "segment_atomic_ptr");
  }
  return Address;
}

void MedLLVMEmitter::emitOp(const MedOp &Op, llvm::IRBuilder<> &Builder,
                            int BlockId, int OpIdx) {
  if (Op.Dead || SuppressedTableAddressOps.count({BlockId, OpIdx}) ||
      AArch64ReturnProtectionOps.contains(&Op) ||
      AArch64CallAuthentications.contains(&Op))
    return;

  const auto Read = AArch64ReturnProtectionAddressReads.find(&Op);
  if (Read != AArch64ReturnProtectionAddressReads.end() &&
      Op.Opcode == NdOp::INTRINSIC) {
    setVar(Op.Output, getVar(Read->second, Builder), Builder);
    return;
  }

  const bool IsSyntheticX87StatusRead =
      Op.Opcode == NdOp::INTRINSIC && Op.NumInputs > 0 &&
      Op.Inputs[0].isConst() &&
      static_cast<Intrinsic>(Op.Inputs[0].ConstVal) == Intrinsic::X87ReadStatus;
  if (!IsSyntheticX87StatusRead) {
    PendingX87Status = nullptr;
    PendingX87StatusBlock = nullptr;
  }

  if (!isKnownMemoryAddressSpace(Op.MemoryAddressSpace))
    llvm::report_fatal_error("MedIR contains an unknown memory address space");
  const bool IsSegmentRelative =
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
  if (IsSegmentRelative) {
    if (TargetArch != Arch::X86 && TargetArch != Arch::X64)
      llvm::report_fatal_error(
          "FS/GS memory address spaces require an x86 target");
    if (!opcodeSupportsMemoryAddressSpace(Op.Opcode))
      llvm::report_fatal_error(
          "memory address space is attached to a non-memory operation");
  }

  // ELF FS/GS offsets can name per-CPU state. An intervening reader can
  // observe even two updates that cancel. Preserve each ordinary access
  // through LLVM optimization, without adding a lock or changing the FS
  // chain operations that Windows registration recovery authenticates.
  const bool ObserveSegment = IsSegmentRelative &&
                              TargetFormat == BinaryFormat::ELF &&
                              Op.MemoryOrdering == NdMemoryOrdering::None;

  // A Darwin va_list can walk beyond all the named arguments. With no
  // materialized overflow parameters, those bytes belong to the caller.
  // Keep the lifted locals and any named stack homes in the private frame.
  const bool NativeVariadicStack =
      FrameBaseInt &&
      usesDarwinVariadicEntryStack(*CurMedFunc, TargetArch, TargetFormat);
  const auto VariadicAddress =
      [&](DarwinVariadicStackValue Source) -> llvm::Value * {
    if (!Source.Base)
      return nullptr;
    const MedVar &V = *Source.Base;
    if (!NativeVariadicStack ||
        V.Size != getTargetRegInfo(TargetArch).PointerSize)
      return nullptr;
    auto Slot = canonicalFrameSlotKey(V, /*RequireEntryStackPointer=*/true);
    if (!Slot)
      return nullptr;
    const int64_t Offset = Source.offsetFrom(Slot->second);
    llvm::Value *Base;
    if (Offset >= CurMedFunc->VariadicOverflowBase) {
      // Inlining into a different function would change the incoming SP.
      CurFunc->addFnAttr(llvm::Attribute::NoInline);
      Base = Builder.CreateIntrinsic(llvm::Intrinsic::sponentry,
                                     {Builder.getPtrTy()}, {});
    } else {
      Base = Builder.CreateIntToPtr(FrameBaseInt, Builder.getPtrTy());
    }
    return Builder.CreateConstGEP1_64(Builder.getInt8Ty(), Base, Offset);
  };

  // A 68000 address is 32 bits even when the generated IR is compiled
  // on a 64-bit host. Preserve the alloca pointer for a proved, bounded
  // slot instead of truncating the host pointer to the guest's width.
  const auto FrameSlotAddress = [&](const MedVar &V,
                                    unsigned Bytes) -> llvm::Value * {
    if (TargetArch != Arch::M68K || !FrameAlloca || !Bytes ||
        V.Size != getTargetRegInfo(TargetArch).PointerSize)
      return nullptr;
    auto *Storage =
        llvm::dyn_cast<llvm::ArrayType>(FrameAlloca->getAllocatedType());
    if (!Storage || !Storage->getElementType()->isIntegerTy(8))
      return nullptr;
    const auto Slot =
        canonicalFrameSlotKey(V, /*RequireEntryStackPointer=*/true);
    if (!Slot || FrameEntrySPOffset > Storage->getNumElements())
      return nullptr;
    const uint64_t Size = Storage->getNumElements();
    const int64_t Offset = Slot->second;
    if (Offset < 0 ? -uint64_t(Offset) > FrameEntrySPOffset
                   : uint64_t(Offset) > Size - FrameEntrySPOffset)
      return nullptr;
    const uint64_t Index = FrameEntrySPOffset + uint64_t(Offset);
    if (Bytes > Size - Index)
      return nullptr;
    return Builder.CreateConstGEP1_64(Builder.getInt8Ty(), FrameAlloca, Index);
  };

  // Only machine instruction outputs write the physical error result. SSA edge
  // copies and call-clobber bookkeeping update the value map independently.
  auto WritesDarwinErrorRegister = [&](const MedVar &Output) {
    return Op.OriginSeq >= 0 && Output.Kind == MedVar::Reg &&
           Output.RegOff == a64reg::X21 && Img && Img->isArm64e();
  };
  auto SetOutput = [&](const MedVar &Output, llvm::Value *Value) {
    if (NativeVariadicStack)
      if (auto *Pointer = VariadicAddress(darwinVariadicStackDefinition(
              Op, getTargetRegInfo(TargetArch), TargetFormat,
              CurMedFunc->EntryKind)))
        Value = Builder.CreatePtrToInt(Pointer, sizeToType(Output.Size));
    setVar(Output, Value, Builder);
    if (WritesDarwinErrorRegister(Output))
      writeDarwinAArch64ErrorRegister(Builder, getVar(Output, Builder));
  };
  auto GetInput = [&](uint8_t Idx) -> llvm::Value * {
    if (Idx >= Op.NumInputs)
      return llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
    return getVar(Op.Inputs[Idx], Builder);
  };

  // Some operation contexts prove that a constant is a bit pattern or offset,
  // not a standalone address.  Materialize it without the general data-global
  // symbolization performed by getVar.  A completed address remains eligible
  // for normal symbolization when it is later used by a memory operation.
  auto GetRawInput = [&](uint8_t Idx) -> llvm::Value * {
    if (Idx >= Op.NumInputs)
      return llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
    const MedVar &V = Op.Inputs[Idx];
    if (!V.isConst())
      return getVar(V, Builder);
    auto *IntTy = llvm::cast<llvm::IntegerType>(sizeToType(V.Size));
    return llvm::ConstantInt::get(
        *Ctx, llvm::APInt(IntTy->getBitWidth(), V.ConstVal,
                          /*isSigned=*/false, /*implicitTrunc=*/true));
  };

  // Integer relations and arithmetic must consume the same relocatable code
  // identity that observable value sinks use.  Keep this occurrence-scoped:
  // an AArch32 architectural-PC seed used as a switch arithmetic base stays
  // with its established numeric owner, while an authenticated function or an
  // exact lifted-block address on targets without a readable PC GPR becomes a
  // relocation-aware ptrtoint identity.
  auto GetRelocatableIdentityInput = [&](uint8_t Idx) -> llvm::Value * {
    if (CurMedFunc && CurMedFunc->SkippedSSA)
      return GetInput(Idx);
    if (Idx >= Op.NumInputs)
      return llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
    const auto &V = Op.Inputs[Idx];
    if (PreserveUnknownSourceValues && Img && CurMedFunc &&
        x86StackFlagCandidate(Op, V) &&
        x86LinuxStackAdjustmentFlags(*Img, *CurMedFunc, Op, V.Size)) {
      if (auto Slot =
              canonicalFrameSlotKey(V, /*RequireEntryStackPointer=*/true)) {
        CurFunc->addFnAttr(llvm::Attribute::NoInline);
        auto *SP =
            Builder.CreatePtrToInt(stackFlagBase(*CurFunc), sizeToType(V.Size));
        return Builder.CreateAdd(
            SP, llvm::ConstantInt::get(SP->getType(), Slot->second));
      }
    }
    if (llvm::Value *Code =
            tryResolveCodeIdentityOperand(Op.Inputs[Idx], Builder))
      return Code;
    return GetInput(Idx);
  };

  auto UnsignedBounds = [&]() {
    if (PreserveUnknownSourceValues && Img && CurMedFunc)
      if (auto Side = x86LinuxEntryStackBound(*Img, *CurMedFunc, Op)) {
        CurFunc->addFnAttr(llvm::Attribute::NoInline);
        auto *Slot = Builder.CreateIntrinsic(
            llvm::Intrinsic::addressofreturnaddress, {Builder.getPtrTy()}, {});
        auto *SP =
            Builder.CreatePtrToInt(Slot, sizeToType(Op.Inputs[*Side].Size));
        auto *Arg = GetRelocatableIdentityInput(1 - *Side);
        return *Side ? std::make_pair(Arg, SP) : std::make_pair(SP, Arg);
      }
    return std::make_pair(GetRelocatableIdentityInput(0),
                          GetRelocatableIdentityInput(1));
  };

  auto Coerce = [&](llvm::Value *A,
                    llvm::Value *B) -> std::pair<llvm::Value *, llvm::Value *> {
    if (A->getType() == B->getType())
      return {A, B};
    if (A->getType()->isPointerTy())
      A = Builder.CreatePtrToInt(A, llvm::Type::getInt64Ty(*Ctx));
    if (B->getType()->isPointerTy())
      B = Builder.CreatePtrToInt(B, llvm::Type::getInt64Ty(*Ctx));
    if (A->getType() != B->getType()) {
      unsigned ABits = A->getType()->getIntegerBitWidth();
      unsigned BBits = B->getType()->getIntegerBitWidth();
      if (ABits > BBits)
        B = Builder.CreateZExt(B, A->getType());
      else
        A = Builder.CreateZExt(A, B->getType());
    }
    return {A, B};
  };

  // AArch64/ARM SDIV/UDIV are non-trapping: divide-by-zero yields 0 and the
  // signed INT_MIN / -1 overflow wraps to INT_MIN.  LLVM's div/rem make both
  // undefined (poison), so guard the divisor to keep the IR well-defined.  The
  // guard folds away when the divisor is provably non-zero; x86 div faults on a
  // zero divisor, so it is emitted raw.
  auto GuardDivRem = [&](llvm::Value *L, llvm::Value *R, bool IsSigned,
                         bool IsRem) -> llvm::Value * {
    auto Raw = [&](llvm::Value *Den) -> llvm::Value * {
      if (IsRem)
        return IsSigned ? Builder.CreateSRem(L, Den, "srem")
                        : Builder.CreateURem(L, Den, "urem");
      return IsSigned ? Builder.CreateSDiv(L, Den, "sdiv")
                      : Builder.CreateUDiv(L, Den, "udiv");
    };
    bool NonTrapping = (TargetArch == Arch::AArch64 || TargetArch == Arch::ARM);
    if (!NonTrapping || !L->getType()->isIntegerTy())
      return Raw(R);
    auto *Ty = L->getType();
    auto *Zero = llvm::ConstantInt::get(Ty, 0);
    auto *One = llvm::ConstantInt::get(Ty, 1);
    auto *IsZero = Builder.CreateICmpEQ(R, Zero, "divz");
    llvm::Value *NeedSafe = IsZero;
    if (IsSigned) {
      auto *IntMin = llvm::ConstantInt::get(
          Ty, llvm::APInt::getSignedMinValue(Ty->getIntegerBitWidth()));
      auto *IsOvf = Builder.CreateAnd(
          Builder.CreateICmpEQ(L, IntMin),
          Builder.CreateICmpEQ(R, llvm::ConstantInt::getSigned(Ty, -1)));
      NeedSafe = Builder.CreateOr(IsZero, IsOvf, "divguard");
    }
    auto *SafeR = Builder.CreateSelect(NeedSafe, One, R, "divsafe");
    return Builder.CreateSelect(IsZero, Zero, Raw(SafeR), "divres");
  };

  llvm::Value *Result = nullptr;

  switch (Op.Opcode) {
  case NdOp::COPY: {
    if (Op.RegistrationRoot != MedOp::RegistrationRootKind::None) {
      if (TargetArch != Arch::X86 || !FrameBaseInt || !CurMedFunc)
        throw std::invalid_argument("invalid PE32 registration runtime root");
      Result = emitX86RegistrationRoot(
          *CurMedFunc, Op,
          Builder.CreateTrunc(FrameBaseInt, Builder.getInt32Ty()), Builder);
      break;
    }
    if (CurMedFunc && CurMedFunc->SkippedSSA) {
      Result = GetInput(0);
      break;
    }
    // A non-ELF i386 call-next/POP keeps the real LOAD/COPY in MedIR so an
    // independently reachable POP never inherits a synthetic PC.  Only the
    // final CFG-authenticated, post-SSA occurrence may replace that exact COPY
    // with the raw architectural PC used by PIC arithmetic.
    if (CurMedFunc) {
      const AddressProvenanceVarKey OutputKey =
          addressProvenanceVarKey(Op.Output);
      auto GetPc = std::find_if(CurMedFunc->I386GetPcModels.begin(),
                                CurMedFunc->I386GetPcModels.end(),
                                [&](const MedI386GetPcModel &Model) {
                                  return Model.Output.Size != 0 &&
                                         addressProvenanceVarKey(
                                             Model.Output) == OutputKey;
                                });
      if (GetPc != CurMedFunc->I386GetPcModels.end()) {
        Result =
            llvm::ConstantInt::get(sizeToType(Op.Output.Size), GetPc->PCValue);
        break;
      }
    }
    // A direct occurrence that names an emitted function is unambiguous even
    // before a later use supplies a code role. Materialize it once at the COPY
    // so PHI/SELECT transports and no-opt IR cannot retain a dead original VA.
    // Keep executable interior addresses on the ordinary path: architectural
    // PC/switch arithmetic needs use-role analysis before choosing
    // BlockAddress versus numeric layout semantics.
    const MedVar &Input = Op.Inputs[0];
    llvm::Function *KnownFunction = nullptr;
    const bool MixedMIPS = Img && (hasCompressedMIPSCode(Img->Mode));
    if (Input.isConst() && isExactAddressProvenance(Input.Provenance) &&
        !(MixedMIPS &&
          Input.Provenance == ConstantAddressProvenance::DataAddress)) {
      const va_t Normalized =
          normalizeCodeAddress(Input.ConstVal, Img ? Img->Arch : TargetArch,
                               Img ? Img->Mode : InstructionMode::Default);
      if (!Img || Img->Arch != Arch::ARM ||
          !isCodeAddressProvenance(Input.Provenance) ||
          armCodeConstant(*Img, Input.ConstVal))
        KnownFunction = resolveLiftedFunctionEntry(Normalized);
      if (KnownFunction && Img &&
          !mips::serializedCodeTarget(*Img, Input.ConstVal)) {
        if (Input.Provenance == ConstantAddressProvenance::CodeAddress) {
          FatalCodePointerResolution = true;
          throw std::invalid_argument(
              "MIPS copied callable has an invalid mode tag");
        }
        KnownFunction = nullptr; // A code-byte address is not a callable.
      }
      if (KnownFunction)
        mips::requireNumericCodePointerSource(Img, Normalized);
    }
    // A code address no rebuilt code names, as the return PC a SYSCALL
    // leaves in RCX, refuses the body where it is read. Store nothing, so
    // that a copy nothing reads, a clobber nobody looks at, refuses nothing;
    // a read of its slot refuses the body (settleDeferredCodeCopies). An
    // output SetOutput does more for is stored, as Darwin's error register.
    if (!KnownFunction && Input.isConst() && Op.Output.Size != 0 &&
        Input.Size == Op.Output.Size && !NativeVariadicStack &&
        !WritesDarwinErrorRegister(Op.Output) && namesNoCode(Input)) {
      // A version-zero output has no slot yet (emitFunc leaves version zero
      // to getVar); make it as setVar would.
      llvm::AllocaInst *&Slot =
          VarAllocs[std::make_pair(Op.Output.Id, Op.Output.SSAVer)];
      if (!Slot) {
        llvm::BasicBlock &Entry = CurFunc->getEntryBlock();
        llvm::IRBuilder<> AllocBuilder(&Entry, Entry.begin());
        Slot = AllocBuilder.CreateAlloca(sizeToType(Op.Output.Size), nullptr,
                                         Op.Output.display());
      }
      DeferredCodeCopies.push_back({Input, Slot});
      break;
    }
    Result = KnownFunction ? Builder.CreatePtrToInt(KnownFunction,
                                                    sizeToType(Op.Output.Size),
                                                    "code.copy")
                           : GetInput(0);
    break;
  }
  case NdOp::INT_ADD: {
    if (CurMedFunc && CurMedFunc->SkippedSSA) {
      auto [L, R] = Coerce(GetInput(0), GetInput(1));
      Result = Builder.CreateAdd(L, R, "add");
      break;
    }
    // R_386_GOTPC is a relocation-defined scalar model, not an ordinary
    // address addition.  LowIR proves the exact get-PC input and relocation
    // field on the final CFG; LowToMed then binds that exact output after SSA
    // and propagation.  Emit zero only for that complete occurrence identity.
    if (valueIsAuthenticatedModelZero(Op.Output)) {
      Result = llvm::ConstantInt::get(sizeToType(Op.Output.Size), 0);
      break;
    }
    if (auto *Dyn = tryResolveDynVlaAddr(Op, Builder)) {
      Result = Dyn;
      break;
    }
    // ARM materializes a function pointer as `add rN, pc, ldr[pc]` (literal
    // pool); the LOAD keeps this INT_ADD from folding to a constant, so resolve
    // it to `ptrtoint @func` here.  Other arches fold to a constant the getVar
    // path symbolizes, so this trace is confined to ARM to avoid the cost.
    if (TargetArch == Arch::ARM) {
      if (auto *FP = tryResolveCodeRefValue(Op.Output, Builder)) {
        Result = FP;
        break;
      }
    }
    // A constant added to a frame-derived value is a stack displacement.  Its
    // numeric value may coincide with a low-VA data relocation (notably i386
    // array offsets such as 0x100); symbolizing that operand would turn
    // `sp + index + offset` into `sp + index + &global`.
    bool RawL = Op.NumInputs > 1 && Op.Inputs[0].isConst() &&
                varIsFrameDerived(Op.Inputs[1]);
    bool RawR = Op.NumInputs > 1 && Op.Inputs[1].isConst() &&
                varIsFrameDerived(Op.Inputs[0]);
    auto AddInput = [&](uint8_t Idx) -> llvm::Value * {
      return ((Idx == 0 && RawL) || (Idx == 1 && RawR))
                 ? GetRawInput(Idx)
                 : GetRelocatableIdentityInput(Idx);
    };
    if (TargetArch == Arch::AArch64 && Op.Output.Size > 0 &&
        Op.Output.Size <= 4) {
      auto *Ty = sizeToType(Op.Output.Size);
      llvm::Value *L = AddInput(0);
      llvm::Value *R = AddInput(1);
      if (L->getType() != Ty)
        L = L->getType()->getIntegerBitWidth() > Ty->getIntegerBitWidth()
                ? Builder.CreateTrunc(L, Ty)
                : Builder.CreateZExt(L, Ty);
      if (R->getType() != Ty)
        R = R->getType()->getIntegerBitWidth() > Ty->getIntegerBitWidth()
                ? Builder.CreateTrunc(R, Ty)
                : Builder.CreateZExt(R, Ty);
      Result = Builder.CreateAdd(L, R, "add");
    } else {
      auto [L, R] = Coerce(AddInput(0), AddInput(1));
      Result = Builder.CreateAdd(L, R, "add");
    }
    break;
  }
  case NdOp::INT_SUB: {
    if (CurMedFunc && CurMedFunc->SkippedSSA) {
      auto [L, R] = Coerce(GetInput(0), GetInput(1));
      Result = Builder.CreateSub(L, R, "sub");
      break;
    }
    if (auto *Dyn = tryEmitDynamicStackAlloc(Op, Builder)) {
      Result = Dyn;
      break;
    }
    if (auto *Dyn = tryResolveDynVlaAddr(Op, Builder)) {
      Result = Dyn;
      break;
    }
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    Result = Builder.CreateSub(L, R, "sub");
    break;
  }
  case NdOp::INT_MULT: {
    if (TargetArch == Arch::AArch64 && Op.Output.Size > 0 &&
        Op.Output.Size <= 4) {
      auto *Ty = sizeToType(Op.Output.Size);
      llvm::Value *L = GetRelocatableIdentityInput(0);
      llvm::Value *R = GetRelocatableIdentityInput(1);
      if (L->getType() != Ty)
        L = L->getType()->getIntegerBitWidth() > Ty->getIntegerBitWidth()
                ? Builder.CreateTrunc(L, Ty)
                : Builder.CreateZExt(L, Ty);
      if (R->getType() != Ty)
        R = R->getType()->getIntegerBitWidth() > Ty->getIntegerBitWidth()
                ? Builder.CreateTrunc(R, Ty)
                : Builder.CreateZExt(R, Ty);
      Result = Builder.CreateMul(L, R, "mul");
    } else {
      auto [L, R] = Coerce(GetRelocatableIdentityInput(0),
                           GetRelocatableIdentityInput(1));
      Result = Builder.CreateMul(L, R, "mul");
    }
    break;
  }
  case NdOp::INT_DIV: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    if (!CurMedFunc || !CurMedFunc->SkippedSSA)
      Result = emitX86WideDivRem(Builder, L, R, /*IsSigned=*/false,
                                 /*WantRem=*/false);
    if (!Result)
      Result = GuardDivRem(L, R, /*IsSigned=*/false, /*IsRem=*/false);
    break;
  }
  case NdOp::INT_SDIV: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    if (!CurMedFunc || !CurMedFunc->SkippedSSA)
      Result = emitX86WideDivRem(Builder, L, R, /*IsSigned=*/true,
                                 /*WantRem=*/false);
    if (!Result)
      Result = GuardDivRem(L, R, /*IsSigned=*/true, /*IsRem=*/false);
    break;
  }
  case NdOp::INT_REM: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    if (!CurMedFunc || !CurMedFunc->SkippedSSA)
      Result = emitX86WideDivRem(Builder, L, R, /*IsSigned=*/false,
                                 /*WantRem=*/true);
    if (!Result)
      Result = GuardDivRem(L, R, /*IsSigned=*/false, /*IsRem=*/true);
    break;
  }
  case NdOp::INT_SREM: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    if (!CurMedFunc || !CurMedFunc->SkippedSSA)
      Result = emitX86WideDivRem(Builder, L, R, /*IsSigned=*/true,
                                 /*WantRem=*/true);
    if (!Result)
      Result = GuardDivRem(L, R, /*IsSigned=*/true, /*IsRem=*/true);
    break;
  }
  case NdOp::INT_AND: {
    auto *L = GetRelocatableIdentityInput(0);
    auto *R = GetRelocatableIdentityInput(1);
    // Fix i128 AND masks created from 64-bit NdVar::cst: sign-extend
    // negative constants so bitmasks like 0xFFFFFFFFFFFF0000 become
    // 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFF0000 instead of being zero-extended.
    auto MaybeSExtMask = [&](llvm::Value *V) -> llvm::Value * {
      if (CurMedFunc && CurMedFunc->SkippedSSA)
        return V;
      auto *CI = llvm::dyn_cast<llvm::ConstantInt>(V);
      if (!CI)
        return V;
      unsigned Bits = CI->getType()->getIntegerBitWidth();
      if (Bits <= 64)
        return V;
      const llvm::APInt &Val = CI->getValue();
      if (Val.getActiveBits() <= 64 && Val.trunc(64).isNegative()) {
        llvm::APInt SExt = Val.trunc(64).sext(Bits);
        return llvm::ConstantInt::get(CI->getType(), SExt);
      }
      return V;
    };
    L = MaybeSExtMask(L);
    R = MaybeSExtMask(R);
    if (L->getType() != R->getType()) {
      auto [Lc, Rc] = Coerce(L, R);
      L = Lc;
      R = Rc;
    }
    Result = Builder.CreateAnd(L, R, "and");
    break;
  }
  case NdOp::INT_OR: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    Result = Builder.CreateOr(L, R, "or");
    break;
  }
  case NdOp::INT_XOR: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    Result = Builder.CreateXor(L, R, "xor");
    break;
  }
  case NdOp::INT_LEFT: {
    // Shift operands are bit patterns, but an explicitly relocatable code
    // occurrence must first become ptrtoint(function/blockaddress).  The
    // occurrence-aware helper leaves ordinary ARM MOVT immediates raw even
    // when their numeric value collides with a relocation VA.
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    unsigned Bits = L->getType()->getIntegerBitWidth();
    auto *Zero = llvm::ConstantInt::get(L->getType(), 0);
    auto *Limit = llvm::ConstantInt::get(R->getType(), Bits);
    auto *Safe = Builder.CreateICmpULT(R, Limit);
    auto *Shifted = Builder.CreateShl(L, Builder.CreateURem(R, Limit), "shl");
    Result = Builder.CreateSelect(Safe, Shifted, Zero);
    break;
  }
  case NdOp::INT_RIGHT: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    unsigned Bits = L->getType()->getIntegerBitWidth();
    auto *Zero = llvm::ConstantInt::get(L->getType(), 0);
    auto *Limit = llvm::ConstantInt::get(R->getType(), Bits);
    auto *Safe = Builder.CreateICmpULT(R, Limit);
    auto *Shifted = Builder.CreateLShr(L, Builder.CreateURem(R, Limit), "lshr");
    Result = Builder.CreateSelect(Safe, Shifted, Zero);
    break;
  }
  case NdOp::INT_ASHR: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    unsigned Bits = L->getType()->getIntegerBitWidth();
    auto *MaxShift = llvm::ConstantInt::get(R->getType(), Bits - 1);
    auto *Limit = llvm::ConstantInt::get(R->getType(), Bits);
    auto *Safe = Builder.CreateICmpULT(R, Limit);
    auto *ClampedR = Builder.CreateSelect(Safe, R, MaxShift);
    Result = Builder.CreateAShr(L, ClampedR, "ashr");
    break;
  }
  case NdOp::INT_EQUAL: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    Result = Builder.CreateZExt(Builder.CreateICmpEQ(L, R, "eq"),
                                llvm::Type::getInt8Ty(*Ctx));
    break;
  }
  case NdOp::INT_NOTEQUAL: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    Result = Builder.CreateZExt(Builder.CreateICmpNE(L, R, "ne"),
                                llvm::Type::getInt8Ty(*Ctx));
    break;
  }
  case NdOp::INT_LESS: {
    auto [A, B] = UnsignedBounds();
    auto [L, R] = Coerce(A, B);
    Result = Builder.CreateZExt(Builder.CreateICmpULT(L, R, "ult"),
                                llvm::Type::getInt8Ty(*Ctx));
    break;
  }
  case NdOp::INT_SLESS: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    Result = Builder.CreateZExt(Builder.CreateICmpSLT(L, R, "slt"),
                                llvm::Type::getInt8Ty(*Ctx));
    break;
  }
  case NdOp::INT_LESSEQUAL: {
    auto [A, B] = UnsignedBounds();
    auto [L, R] = Coerce(A, B);
    Result = Builder.CreateZExt(Builder.CreateICmpULE(L, R, "ule"),
                                llvm::Type::getInt8Ty(*Ctx));
    break;
  }
  case NdOp::INT_SLESSEQUAL: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    Result = Builder.CreateZExt(Builder.CreateICmpSLE(L, R, "sle"),
                                llvm::Type::getInt8Ty(*Ctx));
    break;
  }
  case NdOp::INT_CARRY: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    auto *Sum = Builder.CreateAdd(L, R, "uadd");
    Result = Builder.CreateZExt(Builder.CreateICmpULT(Sum, L, "carry"),
                                llvm::Type::getInt8Ty(*Ctx));
    break;
  }
  case NdOp::INT_SOVF: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    auto *Sum = Builder.CreateAdd(L, R);
    auto *XorAB = Builder.CreateXor(L, R);
    auto *XorSA = Builder.CreateXor(Sum, L);
    auto *NxorAB = Builder.CreateNot(XorAB);
    auto *OvBits = Builder.CreateAnd(NxorAB, XorSA);
    auto *SignBit = Builder.CreateLShr(
        OvBits,
        llvm::ConstantInt::get(OvBits->getType(),
                               OvBits->getType()->getIntegerBitWidth() - 1));
    Result = Builder.CreateZExt(
        Builder.CreateTrunc(SignBit, llvm::Type::getInt1Ty(*Ctx)),
        llvm::Type::getInt8Ty(*Ctx), "scarry");
    break;
  }
  case NdOp::INT_SBOR: {
    auto [L, R] =
        Coerce(GetRelocatableIdentityInput(0), GetRelocatableIdentityInput(1));
    auto *Diff = Builder.CreateSub(L, R);
    auto *XorAB = Builder.CreateXor(L, R);
    auto *XorDA = Builder.CreateXor(Diff, L);
    auto *OvBits = Builder.CreateAnd(XorAB, XorDA);
    auto *SignBit = Builder.CreateLShr(
        OvBits,
        llvm::ConstantInt::get(OvBits->getType(),
                               OvBits->getType()->getIntegerBitWidth() - 1));
    Result = Builder.CreateZExt(
        Builder.CreateTrunc(SignBit, llvm::Type::getInt1Ty(*Ctx)),
        llvm::Type::getInt8Ty(*Ctx), "sborrow");
    break;
  }
  case NdOp::INT_NEGATE:
  case NdOp::INT_NOT: {
    Result = Builder.CreateNot(GetRelocatableIdentityInput(0), "not");
    break;
  }
  case NdOp::INT_NEG2: {
    Result = Builder.CreateNeg(GetRelocatableIdentityInput(0), "neg");
    break;
  }
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR: {
    auto Truth = [&](unsigned I) {
      auto *Value = GetRelocatableIdentityInput(I);
      return Builder.CreateICmpNE(Value,
                                  llvm::ConstantInt::get(Value->getType(), 0));
    };
    auto *Left = Truth(0);
    auto *Right = Truth(1);
    Result = Op.Opcode == NdOp::BOOL_AND  ? Builder.CreateAnd(Left, Right)
             : Op.Opcode == NdOp::BOOL_OR ? Builder.CreateOr(Left, Right)
                                          : Builder.CreateXor(Left, Right);
    Result = Builder.CreateZExt(Result, sizeToType(Op.Output.Size));
    break;
  }
  case NdOp::BOOL_NOT: {
    auto *Operand = GetRelocatableIdentityInput(0);
    auto *Zero = llvm::ConstantInt::get(Operand->getType(), 0);
    auto *IsZero = Builder.CreateICmpEQ(Operand, Zero, "bnot");
    Result = Builder.CreateZExt(IsZero, Operand->getType());
    break;
  }
  case NdOp::INT_ZEXT: {
    auto *Operand = GetRelocatableIdentityInput(0);
    auto *DstTy = sizeToType(Op.Output.Size);
    unsigned SrcW = Operand->getType()->isIntegerTy()
                        ? Operand->getType()->getIntegerBitWidth()
                        : 64;
    unsigned DstW = DstTy->isIntegerTy() ? DstTy->getIntegerBitWidth() : 64;
    if (SrcW < DstW)
      Result = Builder.CreateZExt(Operand, DstTy, "zext");
    else if (SrcW > DstW)
      Result = Builder.CreateTrunc(Operand, DstTy, "ztrunc");
    else
      Result = Operand;
    break;
  }
  case NdOp::INT_SEXT: {
    auto *Operand = GetRelocatableIdentityInput(0);
    auto *DstTy = sizeToType(Op.Output.Size);
    unsigned SrcW = Operand->getType()->isIntegerTy()
                        ? Operand->getType()->getIntegerBitWidth()
                        : 64;
    unsigned DstW = DstTy->isIntegerTy() ? DstTy->getIntegerBitWidth() : 64;
    if (SrcW < DstW)
      Result = Builder.CreateSExt(Operand, DstTy, "sext");
    else if (SrcW > DstW)
      Result = Builder.CreateTrunc(Operand, DstTy, "strunc");
    else
      Result = Operand;
    break;
  }
  case NdOp::FLOAT_TRUNC: {
    Result = emitFloatOp(Op, Builder);
    break;
  }
  case NdOp::CONCAT: {
    // A SIMD broadcast/pack of an ARM32 PC-relative literal-pool address-of a
    // WRITABLE global (clang vectorizes `tab[i] = &G` into a `vdup`/`pshufd`
    // broadcast of &A/&B packed into one wide store — the ptab512 shape).  The
    // per-lane scalar pointer is packed into a vector lane here, so the wide
    // store can no longer be symbolized as a single pointer and the scalar
    // never reaches the store-value resolver: symbolize it to the recompiled @G
    // now. Scoped to CONCAT (vector / register-pair construction) so a scalar
    // address-of used as an ordinary address keeps its existing re-based
    // handling — symbolizing it in getVar instead double-relocates those uses.
    auto LaneInput = [&](uint8_t Idx) -> llvm::Value * {
      if (CurMedFunc && CurMedFunc->SkippedSSA)
        return GetInput(Idx);
      if (Idx < Op.NumInputs)
        if (llvm::Value *Code =
                tryResolveCodeIdentityOperand(Op.Inputs[Idx], Builder))
          return Code;
      if (Idx < Op.NumInputs && TargetArch == Arch::ARM && Img && CurMedFunc &&
          !Op.Inputs[Idx].isConst()) {
        uint64_t ExactVA = 0;
        uint64_t ExactOwnerVA = InvalidVA;
        if (resolveMaterializableDataAddress(Op.Inputs[Idx], ExactVA,
                                             &ExactOwnerVA) &&
            ExactOwnerVA != InvalidVA) {
          // getVar has already selected this occurrence's authenticated owner.
          // Do not replace it below through a value-only lookup: an owner's
          // one-past address may equal the beginning of an adjacent object.
          return GetInput(Idx);
        }
        std::set<DataAddressIdentity> Identities;
        if (recoverAbsoluteDataPointerLoadIdentities(Op.Inputs[Idx],
                                                     Identities)) {
          if (Identities.size() == 1) {
            const DataAddressIdentity &Identity = *Identities.begin();
            MedVar Owned = MedVar::makeConst(
                Identity.VA, Op.Inputs[Idx].Size,
                ConstantAddressProvenance::DataAddress, Identity.OwnerVA);
            if (Identity.OwnerVA != InvalidVA &&
                writableDataSegOf(Owned, /*RequireRelocBase=*/true))
              if (auto *G = tryResolveOwnedGlobalData(
                      Identity.VA, Identity.OwnerVA, Op.Inputs[Idx].Size))
                return Builder.CreatePtrToInt(
                    G, sizeToType(Op.Inputs[Idx].Size), "wlitlane");
          }
          // The relocation mirror has already materialized this lane. Never
          // replace an owner-bearing absolute pointer through a value-only
          // lookup that may select an adjacent section with the same VA.
          return GetInput(Idx);
        }
        bool SawLoad = false;
        if (auto VA = traceTableBaseConst(Op.Inputs[Idx], 0, &SawLoad))
          if (SawLoad && *VA != 0 &&
              symbolizesWritableRelocPtr(*VA, Op.Inputs[Idx].Size))
            if (auto *G = tryResolveGlobalData(*VA))
              return Builder.CreatePtrToInt(G, sizeToType(Op.Inputs[Idx].Size),
                                            "wlitlane");
      }
      return GetInput(Idx);
    };
    auto *Hi = LaneInput(0);
    auto *Lo = LaneInput(1);
    unsigned OutBits = Op.Output.Size * 8;
    if (OutBits == 0)
      OutBits = 64;
    unsigned HiBits =
        Hi->getType()->isIntegerTy() ? Hi->getType()->getIntegerBitWidth() : 64;
    unsigned LoBits =
        Lo->getType()->isIntegerTy() ? Lo->getType()->getIntegerBitWidth() : 64;
    if (OutBits < HiBits + LoBits)
      OutBits = HiBits + LoBits;
    auto *WideTy = llvm::IntegerType::get(*Ctx, OutBits);
    auto *HiExt = (HiBits < OutBits) ? Builder.CreateZExt(Hi, WideTy)
                                     : Builder.CreateTrunc(Hi, WideTy);
    auto *LoExt = (LoBits < OutBits) ? Builder.CreateZExt(Lo, WideTy)
                                     : Builder.CreateTrunc(Lo, WideTy);
    auto *HiShifted =
        Builder.CreateShl(HiExt, llvm::ConstantInt::get(WideTy, LoBits));
    Result = Builder.CreateOr(HiShifted, LoExt, "piece");
    if (Op.Output.Size > 0) {
      auto *FinalTy = sizeToType(Op.Output.Size);
      if (Result->getType() != FinalTy) {
        if (OutBits > Op.Output.Size * 8u)
          Result = Builder.CreateTrunc(Result, FinalTy);
        else
          Result = Builder.CreateZExt(Result, FinalTy);
      }
    }
    break;
  }
  case NdOp::SUBBYTES: {
    auto *Src = GetRelocatableIdentityInput(0);
    if (Op.Output.Size == 0) {
      Result = Src;
      break;
    }
    auto *OffVal = GetInput(1);
    uint64_t ByteOff = 0;
    if (auto *CI = llvm::dyn_cast<llvm::ConstantInt>(OffVal))
      ByteOff = CI->getZExtValue();

    // Bytes of an aggregate a call returns in several registers come from
    // its fields, each shifted to where the packed flat temporary holds it:
    // the packed value, wider than any C integer type for a record of three
    // or more words, need not exist for them.
    if (const auto Call =
            AggregateCallResults.find({static_cast<unsigned>(Op.Inputs[0].Kind),
                                       Op.Inputs[0].Id, Op.Inputs[0].SSAVer});
        Call != AggregateCallResults.end() &&
        llvm::isa<llvm::ConstantInt>(OffVal) && Op.Output.Size > 0 &&
        Op.Output.Size <= 16) {
      const auto *Aggregate =
          llvm::cast<llvm::StructType>(Call->second.Aggregate->getType());
      const uint64_t Low = ByteOff * 8;
      const uint64_t High = Low + Op.Output.Size * 8u;
      auto *OutTy = llvm::IntegerType::get(*Ctx, Op.Output.Size * 8);
      llvm::Value *Bytes = nullptr;
      for (unsigned I = 0; I < Call->second.FieldBits.size(); ++I) {
        const uint64_t Start = Call->second.FieldBits[I];
        const unsigned Width =
            Aggregate->getElementType(I)->getPrimitiveSizeInBits();
        if (Start + Width <= Low || Start >= High)
          continue;
        llvm::Value *Field =
            Builder.CreateExtractValue(Call->second.Aggregate, I);
        if (!Field->getType()->isIntegerTy())
          Field =
              Builder.CreateBitCast(Field, llvm::IntegerType::get(*Ctx, Width));
        if (Start < Low)
          Field = Builder.CreateLShr(Field, Low - Start);
        Field = Builder.CreateZExtOrTrunc(Field, OutTy);
        if (Start > Low)
          Field = Builder.CreateShl(Field, Start - Low);
        Bytes = Bytes ? Builder.CreateOr(Bytes, Field) : Field;
      }
      Result = Bytes ? Bytes : llvm::ConstantInt::get(OutTy, 0);
      break;
    }

    // Keep aligned x86 SIMD subpieces in their exact element type.  Expressing
    // the operation as an integer shift and truncate allows combines to widen
    // the extract across adjacent lanes before it reaches instruction
    // selection.  A vector extract preserves the byte-slice boundary while
    // remaining a bit-identical operation on the supported little-endian x86
    // targets.
    unsigned SrcBits = Src->getType()->getIntegerBitWidth();
    unsigned OutBits = Op.Output.Size * 8;
    bool IsX86 = TargetArch == Arch::X86 || TargetArch == Arch::X64;
    uint64_t SrcBytes = SrcBits / 8;
    if (IsX86 && SrcBits >= 128 && OutBits != 0 && OutBits <= 64 &&
        SrcBits % OutBits == 0 && ByteOff % Op.Output.Size == 0 &&
        ByteOff <= SrcBytes && Op.Output.Size <= SrcBytes - ByteOff) {
      auto *ElemTy = llvm::IntegerType::get(*Ctx, OutBits);
      auto *VecTy = llvm::FixedVectorType::get(ElemTy, SrcBits / OutBits);
      auto *Vec = Builder.CreateBitCast(Src, VecTy, "subbytes.vec");
      Result = Builder.CreateExtractElement(
          Vec, Builder.getInt64(ByteOff / Op.Output.Size), "subbytes.lane");
      break;
    }

    if (ByteOff != 0) {
      unsigned ShiftBits = static_cast<unsigned>(ByteOff * 8);
      if (ShiftBits >= SrcBits) {
        Src = llvm::ConstantInt::get(Src->getType(), 0);
      } else {
        Src = Builder.CreateLShr(
            Src, llvm::ConstantInt::get(Src->getType(), ShiftBits));
      }
    }
    if (OutBits < Src->getType()->getIntegerBitWidth())
      Src = Builder.CreateTrunc(Src, llvm::IntegerType::get(*Ctx, OutBits));
    Result = Src;
    break;
  }
  case NdOp::POPCOUNT: {
    auto *Operand = GetRelocatableIdentityInput(0);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::ctpop, {Operand->getType()});
    Result = Builder.CreateCall(Fn, {Operand}, "popcount");
    auto *OutTy = sizeToType(Op.Output.Size);
    if (Result->getType() != OutTy)
      Result = Builder.CreateZExtOrTrunc(Result, OutTy);
    break;
  }
  case NdOp::LZCOUNT: {
    auto *Operand = GetRelocatableIdentityInput(0);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::ctlz, {Operand->getType()});
    Result = Builder.CreateCall(
        Fn, {Operand, llvm::ConstantInt::getFalse(*Ctx)}, "lzcnt");
    auto *OutTy = sizeToType(Op.Output.Size);
    if (Result->getType() != OutTy)
      Result = Builder.CreateZExtOrTrunc(Result, OutTy);
    break;
  }
  case NdOp::FLOAT_ADD:
  case NdOp::FLOAT_SUB:
  case NdOp::FLOAT_MULT:
  case NdOp::FLOAT_DIV:
  case NdOp::FLOAT_FMA:
  case NdOp::FLOAT_NEG:
  case NdOp::FLOAT_ABS:
  case NdOp::FLOAT_SQRT:
  case NdOp::FLOAT_CEIL:
  case NdOp::FLOAT_FLOOR:
  case NdOp::FLOAT_ROUND:
  case NdOp::FLOAT_ROUNDEVEN:
  case NdOp::FLOAT_MIN:
  case NdOp::FLOAT_MAX:
  case NdOp::FLOAT_MINNUM:
  case NdOp::FLOAT_MAXNUM:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
  case NdOp::FLOAT_ISNAN:
  case NdOp::FLOAT_FLOAT2INT:
  case NdOp::FLOAT_FLOAT2UINT:
  case NdOp::FLOAT_INT2FLOAT:
  case NdOp::FLOAT_UINT2FLOAT:
  case NdOp::FLOAT_FLOAT2FLOAT: {
    Result = emitFloatOp(Op, Builder);
    break;
  }
  case NdOp::LOAD: {
    auto *ValTy = sizeToType(Op.Output.Size);
    if (PreserveUnknownSourceValues && TargetArch == Arch::X86 && Img &&
        CurMedFunc)
      if (auto Offset = i386LinuxEntryStackRead(*Img, *CurMedFunc, Op)) {
        // On x86 the address (not the value) of the C return slot is
        // the incoming SP, independent of the compiler's prologue.
        CurFunc->addFnAttr(llvm::Attribute::NoInline);
        auto *Base = Builder.CreateIntrinsic(
            llvm::Intrinsic::addressofreturnaddress, {Builder.getPtrTy()}, {});
        auto *Ptr =
            Builder.CreateConstGEP1_32(Builder.getInt8Ty(), Base, *Offset);
        auto *Read = Builder.CreateLoad(ValTy, Ptr, "entry_stack");
        Read->setAlignment(llvm::Align(1));
        Result = Read;
        break;
      }
    // The return address the call pushed, which the function never
    // overwrites: read it as the function's own, not from the frame copy.
    if (Op.ReturnAddressRead) {
      auto *RA = Builder.CreateIntrinsic(
          llvm::Intrinsic::returnaddress, {llvm::PointerType::getUnqual(*Ctx)},
          {llvm::ConstantInt::get(llvm::Type::getInt32Ty(*Ctx), 0)});
      llvm_value_provenance::markSemanticProducer(*RA);
      Result = Builder.CreatePtrToInt(RA, ValTy, "retaddr");
      break;
    }
    if (CurMedFunc && CurMedFunc->SkippedSSA) {
      auto *Ptr =
          Builder.CreateIntToPtr(GetInput(0), llvm::PointerType::get(*Ctx, 0));
      auto *Load = Builder.CreateLoad(ValTy, Ptr, "ld");
      Load->setAlignment(llvm::Align(1));
      Result = Load;
      break;
    }
    // A resolver-authenticated target LOAD whose entire post-SSA value flow is
    // consumed by this recovered switch does not need to read the suppressed
    // code-pointer relocation bytes at all.  The branch emitter replaces its
    // sole terminal use with the selector switch; leaving the raw LOAD in the
    // rebuilt IR would instead demand a global relocation mirror for slots the
    // same JT deliberately and exclusively owns.  The helper requires exact
    // Addr+OriginSeq+width, storage-role, and all-use certificates.
    // The same proof covers a compact index read consumed exclusively by the
    // authenticated target read; its index is already composed into the switch.
    if (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        recoveredJumpTableForLoad(Op)) {
      Result = llvm::ConstantInt::get(ValTy, 0);
      break;
    }
    // In an original-image view, a frame reload of an authenticated i386 PC
    // or GOT address, as clang -O0 spills them, is that address in the
    // storage, which keeps the image's layout: the PIC arithmetic on it then
    // reaches the storage's bytes. Elsewhere the reload stays a load, and the
    // address resolvers fold through it (foldAuthenticatedI386PicAddress).
    if (TargetArch == Arch::X86 && Img && CurMedFunc &&
        usesOriginalImageStorage() && !CurMedFunc->I386GetPcModels.empty() &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Op.MemoryOrdering == NdMemoryOrdering::None)
      if (const auto Rooted = foldAuthenticatedI386PicAddress(Op.Output)) {
        if (auto [Storage, Base] = originalImageStorage(*Rooted); Storage) {
          Result = Builder.CreatePtrToInt(
              llvm::ConstantExpr::getGetElementPtr(
                  llvm::Type::getInt8Ty(*Ctx), Storage,
                  llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx),
                                         *Rooted - Base)),
              ValTy, "pic");
          break;
        }
      }
    llvm::Value *Ptr = nullptr;
    const MedVar &AddrVar = Op.Inputs[0];
    if (!IsSegmentRelative && Op.MemoryOrdering == NdMemoryOrdering::None &&
        Img) {
      const auto VA = AddrVar.isConst()
                          ? std::optional<uint64_t>(AddrVar.ConstVal)
                          : traceSSAConst(AddrVar);
      if (VA)
        if (auto Value = Img->readImmutableARMLiteral(*VA, Op.Output.Size)) {
          Result = llvm::ConstantInt::get(ValTy, *Value);
          break;
        }
    }
    if (!IsSegmentRelative && Op.MemoryOrdering == NdMemoryOrdering::None &&
        Img && Op.Output.Size == Img->getPointerSize()) {
      ensureImportStorageSnapshot();
      auto Slot = AddrVar.isConst() ? std::optional<uint64_t>(AddrVar.ConstVal)
                                    : traceSSAConst(AddrVar);
      if (!Slot)
        if (const auto *Value = llvm::dyn_cast<llvm::ConstantInt>(GetInput(0));
            Value && Value->getBitWidth() <= 64)
          Slot = Value->getZExtValue();
      if (!Slot && CurMedFunc && TargetArch == Arch::X86 &&
          (!Img->isELF() || !Img->IsRelocatable))
        Slot = foldAuthenticatedI386PicAddress(AddrVar);
      // ARM PIC forms the slot address from PC plus an immutable literal.
      // Use the same width-aware literal/address evaluator as table access;
      // SSA COPY tracing alone does not see that addition.
      if (!Slot)
        Slot = traceTableBaseConst(AddrVar);
      if (Slot)
        if (auto It = DataSymbolBindings.find(*Slot);
            It != DataSymbolBindings.end() && It->second.Immutable) {
          Result = resolveDataSymbolAddress(It->second);
          break;
        }
    }
    if (!IsSegmentRelative && Op.NumInputs >= 1 && Img)
      Ptr = tryResolveDirectGlobalDataAddress(AddrVar, Op.Output.Size);
    bool IsGlobalData = (Ptr != nullptr);
    // Live image operands already carry runtime addresses. Mirror resolution
    // proves how to move file bytes to independent globals; applying it here
    // would rebase loaded pointers or reject legitimate runtime pointer merges.
    if (!IsSegmentRelative && !Ptr && Img && Op.NumInputs >= 1 &&
        !usesOriginalImageStorage()) {
      // Runtime-indexed access into a writable .data / .bss segment: redirect
      // into the cohesive mutable global so it aliases the direct (constant)
      // loads/stores of the same global.  Checked first as it is the only path
      // that claims writable data (the rodata resolvers below reject it).
      Ptr = tryResolveWritableData(AddrVar, Op.Output.Size, Builder);
      if (!Ptr)
      // Function-pointer table dispatch: addr = code_ptr_table + idx*ptrsize.
      // Checked next so a `.data.rel.ro` code-pointer table is rebuilt as a
      // `ptrtoint @func` array instead of falling into the raw-byte data
      // path.
      {
        bool AllowImplicitZeroBase = false;
        if (const JumpTable *JT = authenticatedJumpTableForLoad(Op))
          AllowImplicitZeroBase = JT->HasBaseAddr && JT->BaseAddr == 0;
        const MedVar *LoadedRole =
            Op.Output.Size == getTargetRegInfo(TargetArch).PointerSize
                ? &Op.Output
                : nullptr;
        Ptr = tryResolveCodePtrTablePtr(AddrVar, Builder, AllowImplicitZeroBase,
                                        LoadedRole);
      }
      if (!Ptr)
        Ptr = tryResolveI386GotRelativeReadOnlyPtr(AddrVar, Op.Output.Size,
                                                   Builder);
      if (!Ptr)
        // Immutable-data resolver arbitration is shared with pointer
        // arguments: the generic all-arms audit defers a pure recurrent PHI to
        // the induction owner, while ambiguous provenance fails closed before
        // any narrower indexed/literal matcher can claim it.
        Ptr = tryResolveReadOnlyDataPtr(AddrVar, Op.Output.Size,
                                        /*FailClosed=*/true, Builder);
      if (Ptr)
        IsGlobalData = true;
    }
    if (!Ptr && !IsSegmentRelative)
      Ptr = VariadicAddress({&AddrVar});
    if (!Ptr && !IsSegmentRelative)
      Ptr = FrameSlotAddress(AddrVar, Op.Output.Size);
    if (!Ptr) {
      rejectEscapingAddressFragment(AddrVar, "an unresolved load address");
      auto *Addr = IsSegmentRelative ? getRawSegmentOffset(AddrVar, Builder)
                                     : GetInput(0);
      const unsigned LLVMAddressSpace =
          llvmMemoryAddressSpace(Op.MemoryAddressSpace);
      Ptr = LLVMAddressSpace == 0
                ? getMemoryPtr(Addr, ValTy, Builder)
                : Builder.CreateIntToPtr(
                      Addr, llvm::PointerType::get(*Ctx, LLVMAddressSpace),
                      "segmentptr");
    }
    auto *LI = Builder.CreateLoad(ValTy, Ptr, "ld");
    const bool ThreadSelf =
        CurMedFunc && CurMedFunc->RegistrationStates &&
        isX86RegistrationThreadSelfLoad(Op, *CurMedFunc->RegistrationStates);
    if (CurMedFunc && CurMedFunc->RegistrationStates && Op.OriginSeq >= 0 &&
        (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default ||
         ThreadSelf)) {
      auto [It, Inserted] = RegistrationMemoryIR.emplace(
          std::make_pair(Op.Addr, Op.OriginSeq), LI);
      if (!Inserted)
        It->second = nullptr;
    }
    if (CurMedFunc && CurMedFunc->RegistrationStates && Op.OriginSeq >= 0 &&
        CurMedFunc->RegistrationStates->incomingFrameAccess(Op.Addr,
                                                            Op.OriginSeq)) {
      auto [It, Inserted] = RegistrationIncomingIR.emplace(
          std::make_pair(Op.Addr, Op.OriginSeq), LI);
      if (!Inserted)
        It->second = nullptr;
    }
    if (Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS && !ThreadSelf &&
        Op.OriginSeq >= 0) {
      auto [It, Inserted] = RegistrationChainIR.emplace(
          std::make_pair(Op.Addr, Op.OriginSeq), LI);
      if (!Inserted)
        It->second = nullptr;
    }
    // A machine address does not inherit the accessed type's ABI alignment.
    // Keep ordinary accesses byte-aligned; atomic requirements remain below.
    LI->setAlignment(llvm::Align(1));
    if (Op.MemoryOrdering != NdMemoryOrdering::None) {
      if (Op.MemoryOrdering == NdMemoryOrdering::Release ||
          Op.MemoryOrdering == NdMemoryOrdering::AcquireRelease)
        llvm::report_fatal_error("release ordering is invalid on a load");
      if (!llvm::isPowerOf2_64(Op.Output.Size))
        llvm::report_fatal_error("atomic load size must be a power of two");
      LI->setAlignment(llvm::Align(Op.Output.Size));
      LI->setAtomic(toLLVMAtomicOrdering(Op.MemoryOrdering));
    }
    if (IsGlobalData || Op.SourceObserved || ObserveSegment)
      LI->setVolatile(true);
    if (IsGlobalData && Op.SourceObserved)
      LI->setMetadata(llvm_value_provenance::ObservedLoadAttachment,
                      llvm::MDNode::get(LI->getContext(), {}));
    Result = LI;
    break;
  }
  case NdOp::STORE: {
    // A prologue save keeps the caller's register, which no source reads.
    // Registration reconstruction still binds every source memory occurrence.
    // Retain these writes until that contract is built; LLVM can subsequently
    // remove unobservable saves from the generated private frame.
    if (Op.PrologueSave && (!CurMedFunc || !CurMedFunc->RegistrationStates))
      return;
    // An observable save of the entry FP keeps the caller's frame link.
    // It differs from publishing this frame's address after setting up FP.
    // `__builtin_frame_address(1)` reads back the register a C function was
    // entered with, which the frame its use gives the function saves. An x86
    // registration frame keeps its saves for the runtime's own frame proof,
    // and without SSA a register's version zero is no entry value.
    const bool CallerFrame = [&] {
      if (!PreserveUnknownSourceValues || !CurMedFunc || Op.NumInputs < 2 ||
          Op.Inputs[1].Kind != MedVar::Reg)
        return false;
      const MedVar &Saved = Op.Inputs[1];
      if (TargetArch == Arch::AArch64)
        return Saved.Size == 8 && Saved.RegOff == a64reg::X29 &&
               isEntryLiveInValue(*CurMedFunc, Saved, a64reg::X29);
      const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
      return (TargetArch == Arch::X86 || TargetArch == Arch::X64) &&
             !CurMedFunc->RegistrationStates && !CurMedFunc->SkippedSSA &&
             Saved.Size == TRI.PointerSize &&
             TRI.isFramePointer(Saved.RegOff) &&
             isEntryLiveInValue(*CurMedFunc, Saved, Saved.RegOff);
    }();
    const bool FrameAddress =
        CallerFrame || Read != AArch64ReturnProtectionAddressReads.end() ||
        (PreserveUnknownSourceValues && Img && CurMedFunc &&
         publishesX86LinuxFrame(*Img, *CurMedFunc, Op));
    llvm::Value *Val;
    if (FrameAddress) {
      auto *Frame = Builder.CreateIntrinsic(
          llvm::Intrinsic::frameaddress, {Builder.getPtrTy()},
          {Builder.getInt32(CallerFrame ? 1 : 0)});
      llvm_value_provenance::markSemanticProducer(*Frame);
      Val = Builder.CreatePtrToInt(Frame,
                                   Builder.getIntNTy(Op.Inputs[1].Size * 8));
    } else {
      Val = GetInput(1);
    }
    if (CurMedFunc && CurMedFunc->SkippedSSA) {
      auto *Ptr =
          Builder.CreateIntToPtr(GetInput(0), llvm::PointerType::get(*Ctx, 0));
      Builder.CreateStore(Val, Ptr)->setAlignment(llvm::Align(1));
      return;
    }
    llvm::Value *Ptr = nullptr;
    const MedVar &AddrVar = Op.Inputs[0];
    if (!IsSegmentRelative && Op.NumInputs >= 1 && Img) {
      uint16_t Hint = 0;
      if (Val->getType()->isSized()) {
        uint64_t Bits = Mod->getDataLayout().getTypeSizeInBits(Val->getType());
        if (Bits > 0 && Bits <= 64 && (Bits % 8) == 0)
          Hint = static_cast<uint16_t>(Bits / 8);
      }
      Ptr = tryResolveDirectGlobalDataAddress(AddrVar, Hint);
    }
    bool IsGlobalData = (Ptr != nullptr);
    // Live image operands already carry runtime addresses. Mirror resolution
    // proves how to move file bytes to independent globals; applying it here
    // would rebase loaded pointers or reject legitimate runtime pointer merges.
    if (!IsSegmentRelative && !Ptr && Img && Op.NumInputs >= 1 &&
        !usesOriginalImageStorage()) {
      // Runtime-indexed store into a writable .data / .bss segment: redirect
      // into the cohesive mutable global so it aliases that global's loads.
      Ptr = tryResolveWritableData(AddrVar, AddrVar.Size, Builder);
      if (!Ptr)
        // Store into a writable function-pointer table (`ft[i] = &f`): use the
        // SAME base+index resolver the LOAD uses.  Its Path 1 isolates the RAW
        // table base const and forms `GEP(@codeptr, (Base - segVA) + index)`,
        // getVar-ing only the runtime index terms.  This MUST precede
        // tryResolveCodePtrSegPtr, whose `getVar(addr) - segVA` rebase double-
        // applies the base when getVar has already symbolized the table base
        // const to `@codeptr` — yielding `@codeptr + (@codeptr + idx - segVA)`
        // (the fptab store, whose load was already correct via this path).
        Ptr = tryResolveCodePtrTablePtr(AddrVar, Builder);
      if (!Ptr)
        // Store into a writable function-pointer global (.data slot holding a
        // code pointer): route to the relocated code-pointer segment mirror.
        Ptr = tryResolveCodePtrSegPtr(AddrVar, Builder);
      if (Ptr)
        IsGlobalData = true;
    }
    if (!Ptr && !IsSegmentRelative)
      Ptr = VariadicAddress({&AddrVar});
    if (!Ptr && !IsSegmentRelative)
      Ptr = FrameSlotAddress(AddrVar, Op.Inputs[1].Size);
    if (!Ptr) {
      rejectEscapingAddressFragment(AddrVar, "an unresolved store address");
      auto *Addr = IsSegmentRelative ? getRawSegmentOffset(AddrVar, Builder)
                                     : GetInput(0);
      const unsigned LLVMAddressSpace =
          llvmMemoryAddressSpace(Op.MemoryAddressSpace);
      Ptr = LLVMAddressSpace == 0
                ? getMemoryPtr(Addr, Val->getType(), Builder)
                : Builder.CreateIntToPtr(
                      Addr, llvm::PointerType::get(*Ctx, LLVMAddressSpace),
                      "segmentptr");
    }
    // A stored VALUE that is itself a writable-global address (`*pp = &g`, a
    // global pointer array `gp[i] = A`, a global function pointer) must be
    // symbolized, or the pointer written to memory is a stale absolute VA the
    // later dereference misses — a value read back through a global/heap
    // pointer is never re-symbolized at its use (the resolver stops at the
    // LOAD).  A spill to a STACK slot of a global base the consumer
    // re-symbolizes via `GEP(@run, val - segVA)` must keep the RAW VA
    // (symbolizing it would double- relocate), so a frame-derived store is
    // normally excluded — UNLESS the slot is read only through a runtime index
    // (a local pointer array `t[k]={A,B}` whose indexed load key never matches
    // the constant store key), where the use is NOT re-symbolized and the slot
    // must therefore hold the recompiled pointer.  frameSlotHasMatchingKeyLoad
    // distinguishes the two (the dual of the #482 store-to-load forward).  Only
    // a pointer-width value and only the conservative writable-data resolver
    // are considered (an ordinary integer store is never an address; a code
    // pointer is already symbolized at source).
    // The local-spill exemption matters only for a fragment or a value the
    // code-identity resolver might relocate. Ordinary scalar stores must not
    // audit every frame reload merely to skip an inapplicable code resolver.
    // A projected frame record belongs to the compiler. Resolving its input
    // again in live-image mode would restore the lifted stack address.
    const bool StoresInput = Op.NumInputs >= 2 && !FrameAddress;
    const bool NeedsLocalValueTransport =
        StoresInput &&
        (occurrenceHasAddressFragmentTaint(Op.Inputs[1]) ||
         codeIdentityOccurrenceMayRelocate(Op.Inputs[1],
                                           /*IncludeLayoutCodeOwners=*/true));
    const bool IsLocalValueTransport =
        NeedsLocalValueTransport &&
        addressFragmentCanStayInLocalFrameSlot(Op.Inputs[0], Op.Inputs[1].Size);
    if (StoresInput && !IsLocalValueTransport)
      if (llvm::Value *Code = tryResolveCodeAddressValue(
              Op.Inputs[1], /*RequireCodeRole=*/false, Builder))
        Val = Code;
    const ConstantProvenanceSummary StoredOccurrence =
        StoresInput ? summarizeConstantProvenance(Op.Inputs[1])
                    : ConstantProvenanceSummary{};
    if (StoresInput && !IsLocalValueTransport)
      rejectEscapingAddressFragment(Op.Inputs[1], "a stored value");
    const bool StoredAddressRelation =
        StoredOccurrence.Model ==
        ConstantProvenanceSummary::ValueModel::Address;
    auto traceStoredAddress = [&]() -> std::optional<uint64_t> {
      // Address is producer evidence that this value is a complete address
      // relation, so its consumer may use the width-aware arithmetic folder.
      // Keep ordinary/unknown values on the COPY-only trace: widening that
      // path would again turn low integer coincidences into data pointers.
      return StoredAddressRelation ? traceValueVA(Op.Inputs[1])
                                   : traceSSAConst(Op.Inputs[1]);
    };
    // A number a relocated image stores is none of its objects' addresses
    // (constantNamesNoImageObject), whatever lies at that place.
    if (Img && !usesOriginalImageStorage() && StoresInput && Val &&
        Val->getType()->isIntegerTy() &&
        (!StoredOccurrence.hasExplicitProvenance() || StoredAddressRelation) &&
        !constantNamesNoImageObject(Op.Inputs[1])) {
      const bool HasMatchingSlotReload =
          frameSlotHasMatchingKeyLoad(Op.Inputs[0]);
      bool FrameReSymbolized =
          varIsFrameDerived(Op.Inputs[0]) && HasMatchingSlotReload;
      unsigned PtrSz = getTargetRegInfo(TargetArch).PointerSize;
      llvm::Value *Sym = nullptr;
      if (!FrameReSymbolized && PtrSz && Op.Inputs[1].Size == PtrSz) {
        Sym = tryResolveWritableData(Op.Inputs[1], Op.Inputs[1].Size, Builder,
                                     /*IsValueOperand=*/true);
        // Exact relocation ownership outranks the numeric target.  In
        // particular `&A[N]` may equal the next section B's start; value-only
        // lookup would silently store &B instead of A's one-past pointer.
        if (!Sym) {
          uint64_t OwnedVA = 0;
          uint64_t OwnerVA = InvalidVA;
          if (resolveMaterializableDataAddress(Op.Inputs[1], OwnedVA,
                                               &OwnerVA) &&
              OwnerVA != InvalidVA)
            Sym =
                tryResolveOwnedGlobalData(OwnedVA, OwnerVA, Op.Inputs[1].Size);
        }
        // The stored value may be a pointer to a read-only pointer TABLE — a
        // vtable / const dispatch-table base (`obj->vt = &VT`).  Its slots are
        // relocated by the code-pointer mirror, so a raw store leaves the later
        // `vt->m()` dereference reading the stale absolute VA (unmapped).  The
        // writable-data resolver above only covers .data/.bss, so symbolize a
        // const-table base whose segment carries relocated pointer slots
        // through tryResolveGlobalData (which routes it to the mirror).  A
        // frame-derived base the consumer re-symbolizes is already excluded
        // above.
        if (!Sym)
          if (auto C = traceStoredAddress()) {
            // A vtable / dispatch-table base lives in read-only-after-reloc
            // DATA
            // (`.data.rel.ro` / `.rodata`), never in executable code.  An
            // integer value that merely equals a low .text VA — an i386 PIC
            // get-PC seed
            // (`pop %eax` after `call .+0` lifts to the constant next-PC) or a
            // small literal accumulator seed (`long long sum = 1`) — lands in
            // the executable segment ONLY because that segment carries a GOTOFF
            // function-pointer reloc slot, which makes segHasPtrRelocSlots true
            // for .text.  Such a value is a plain integer, not a data pointer,
            // so never embed the code bytes as a fabricated data global (the
            // #456/ #459/#499 "small constant collides with a reloc-target VA"
            // family).
            const Segment *VSeg = Img->getSegmentFor(*C);
            if (VSeg && !VSeg->isExecutable() && segHasPtrRelocSlots(VSeg))
              Sym = tryResolveGlobalData(*C, Op.Inputs[1].Size);
          }
        // The i386 PIC form `GOT_base + slot@GOTOFF` of a code-pointer-table
        // base (a vtable / dispatch-table address `obj->vt = &VT`) does not
        // fold to a constant, so traceSSAConst above misses it.  Resolve it
        // through the segment walk tryResolveCodePtrSegPtr uses — the same
        // resolver the STORE-address path already applies for storing INTO such
        // a segment — so the stored vtable pointer is the recompiled mirror,
        // not a stale VA the later `vt->m()` indirect call would fetch from
        // unmapped memory.
        // A fixed stack-slot reload will reach this same pointer-table resolver
        // later in an ADDRESS context, which is the point where an arithmetic
        // value has actual pointer evidence.  Keep the stored value raw here.
        // Besides avoiding a double rebase, this prevents an unrelated scalar
        // constant inside the value expression from becoming evidence merely
        // because it numerically falls inside a low-VA i386 jump-table segment
        // (for example `h ^ 0xff` beside a table at 0xe4).
        if (!Sym && !HasMatchingSlotReload)
          Sym = tryResolveCodePtrSegPtr(Op.Inputs[1], Builder);
      }
      // A stored read-only (rodata) pointer — a const string/table address
      // returned or passed by value, which the consumer (often a different
      // function, e.g. a switch returning const string pointers `pick()`) can
      // no longer trace back — must be symbolized to the rebuilt rodata global,
      // or the value written to memory is a stale absolute VA the later
      // dereference reads as unmapped.  Unlike the writable-data spill this is
      // NOT gated by FrameReSymbolized (a read-only pointer is never re-based
      // at its use); it is instead restricted to a slot whose reload merely
      // ESCAPES — a slot whose reload is dereferenced/walked locally (`p = &W;
      // *p; p++`) keeps the original VA so the re-base resolvers resolve it
      // exactly once.  ARM32's PC-relative literal pool does not fold to a
      // constant getVar can symbolize (resolve through the literal-pool base);
      // x86-64/AArch64/i386 fold the address to a constant rodata VA.
      if (!Sym && PtrSz && Op.Inputs[1].Size == PtrSz &&
          !frameSlotReloadUsedLocally(Op.Inputs[0])) {
        if (TargetArch == Arch::ARM)
          Sym = tryResolveLiteralPoolBase(Op.Inputs[1], Op.Inputs[1].Size,
                                          Builder);
        if (!Sym)
          if (auto C = rebuiltStoredAddress(Op.Inputs[0], Op.Inputs[1]))
            Sym = tryResolveGlobalData(*C, Op.Inputs[1].Size);
      }
      if (Sym)
        Val = Builder.CreatePtrToInt(Sym, Val->getType());
    }
    auto *SI = Builder.CreateStore(Val, Ptr);
    if (CurMedFunc && CurMedFunc->RegistrationStates && Op.OriginSeq >= 0 &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      auto [It, Inserted] = RegistrationMemoryIR.emplace(
          std::make_pair(Op.Addr, Op.OriginSeq), SI);
      if (!Inserted)
        It->second = nullptr;
    }
    if (CurMedFunc && CurMedFunc->RegistrationStates && Op.OriginSeq >= 0 &&
        CurMedFunc->RegistrationStates->incomingFrameAccess(Op.Addr,
                                                            Op.OriginSeq)) {
      auto [It, Inserted] = RegistrationIncomingIR.emplace(
          std::make_pair(Op.Addr, Op.OriginSeq), SI);
      if (!Inserted)
        It->second = nullptr;
    }
    if (Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS &&
        Op.OriginSeq >= 0) {
      auto [It, Inserted] = RegistrationChainIR.emplace(
          std::make_pair(Op.Addr, Op.OriginSeq), SI);
      if (!Inserted)
        It->second = nullptr;
    }
    if (SourceMap && Op.Addr != InvalidVA && Op.OriginSeq >= 0)
      SourceMap->Observations.push_back(
          {CurMedFunc->Entry, {Op.Addr, Op.OriginSeq}, SI});
    SI->setAlignment(llvm::Align(1));
    if (Op.MemoryOrdering != NdMemoryOrdering::None) {
      if (Op.MemoryOrdering == NdMemoryOrdering::Acquire ||
          Op.MemoryOrdering == NdMemoryOrdering::AcquireRelease)
        llvm::report_fatal_error("acquire ordering is invalid on a store");
      if (Op.NumInputs < 2 || !llvm::isPowerOf2_64(Op.Inputs[1].Size))
        llvm::report_fatal_error("atomic store size must be a power of two");
      SI->setAlignment(llvm::Align(Op.Inputs[1].Size));
      SI->setAtomic(toLLVMAtomicOrdering(Op.MemoryOrdering));
    }
    if (IsGlobalData || Op.SourceObserved || ObserveSegment)
      SI->setVolatile(true);
    if (Op.SourceObserved)
      SI->setMetadata(llvm_value_provenance::ObservedStoreAttachment,
                      llvm::MDNode::get(SI->getContext(), {}));
    return;
  }
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD: {
    if (Op.NumInputs < 2 || Op.Output.Size == 0 ||
        Op.Inputs[1].Size != Op.Output.Size)
      llvm::report_fatal_error("atomic RMW has inconsistent operands");
    if (Op.MemoryOrdering == NdMemoryOrdering::None)
      llvm::report_fatal_error("atomic RMW requires memory ordering");
    if (!llvm::isPowerOf2_64(Op.Output.Size))
      llvm::report_fatal_error("atomic RMW size must be a power of two");

    llvm::Value *Val = GetRelocatableIdentityInput(1);
    llvm::Type *ValTy = sizeToType(Op.Output.Size);
    if (Val->getType() != ValTy)
      Val = Builder.CreateIntCast(Val, ValTy, false, "atomic_rmw_val");
    llvm::Value *Ptr;
    if (Op.SourceReturnSlotOffset) {
      Ptr = Builder.CreateIntrinsic(llvm::Intrinsic::addressofreturnaddress,
                                    {Builder.getPtrTy()}, {}, nullptr,
                                    "return_slot");
      if (*Op.SourceReturnSlotOffset)
        Ptr = Builder.CreateConstGEP1_64(Builder.getInt8Ty(), Ptr,
                                         *Op.SourceReturnSlotOffset);
    } else {
      Ptr = resolveAtomicMemoryPtr(Op.Inputs[0], Op.Output.Size, ValTy, Builder,
                                   Op.MemoryAddressSpace);
    }
    if (const auto Plan = x86AtomicRmwPlan(
            TargetArch, Op.Opcode, Op.Output.Size, Op.MemoryAddressSpace)) {
      // Generic atomicrmw with natural alignment would assert a fact the
      // decoded address never supplied. Its unaligned libcall expansion
      // also loses the original hardware transaction and fault behavior.
      auto *Type =
          llvm::FunctionType::get(ValTy, {Ptr->getType(), ValTy}, false);
      auto *Assembly = llvm::InlineAsm::get(Type, Plan->assembly(),
                                            Plan->constraints(), true);
      Result = Builder.CreateCall(Assembly, {Ptr, Val}, "atomic_old");
      break;
    }
    llvm::AtomicRMWInst::BinOp RMWOp = Op.Opcode == NdOp::ATOMIC_ADD
                                           ? llvm::AtomicRMWInst::Add
                                           : llvm::AtomicRMWInst::Xchg;
    Result = Builder.CreateAtomicRMW(RMWOp, Ptr, Val,
                                     llvm::MaybeAlign(Op.Output.Size),
                                     toLLVMAtomicOrdering(Op.MemoryOrdering));
    break;
  }
  case NdOp::ATOMIC_CMPXCHG: {
    if (Op.NumInputs < 3 || Op.Output.Size == 0 ||
        Op.Inputs[1].Size != Op.Output.Size ||
        Op.Inputs[2].Size != Op.Output.Size)
      llvm::report_fatal_error(
          "atomic compare-exchange has inconsistent operands");
    if (Op.MemoryOrdering == NdMemoryOrdering::None)
      llvm::report_fatal_error(
          "atomic compare-exchange requires memory ordering");
    if (!llvm::isPowerOf2_64(Op.Output.Size))
      llvm::report_fatal_error(
          "atomic compare-exchange size must be a power of two");

    llvm::Type *ValTy = sizeToType(Op.Output.Size);
    llvm::Value *Expected = GetRelocatableIdentityInput(1);
    llvm::Value *Desired = GetRelocatableIdentityInput(2);
    if (Expected->getType() != ValTy)
      Expected =
          Builder.CreateIntCast(Expected, ValTy, false, "atomic_cmp_expected");
    if (Desired->getType() != ValTy)
      Desired =
          Builder.CreateIntCast(Desired, ValTy, false, "atomic_cmp_desired");
    llvm::Value *Ptr = resolveAtomicMemoryPtr(
        Op.Inputs[0], Op.Output.Size, ValTy, Builder, Op.MemoryAddressSpace);
    // MC68020 CAS can address an unaligned operand. The size of a
    // transfer alone is not an alignment promise on this processor.
    const auto Alignment =
        TargetArch == Arch::M68K ? llvm::Align(1) : llvm::Align(Op.Output.Size);
    auto *CmpXchg = Builder.CreateAtomicCmpXchg(
        Ptr, Expected, Desired, Alignment,
        toLLVMAtomicOrdering(Op.MemoryOrdering),
        toLLVMAtomicCmpXchgFailureOrdering(Op.MemoryOrdering));
    CmpXchg->setWeak(false);
    Result = Builder.CreateExtractValue(CmpXchg, 0, "atomic_cmp_old");
    break;
  }
  case NdOp::BRANCH: {
    return;
  }
  case NdOp::COND_BR: {
    return;
  }
  case NdOp::SELECT: {
    auto *Cond = GetInput(0);
    auto *TrueVal = GetRelocatableIdentityInput(1);
    auto *FalseVal = GetRelocatableIdentityInput(2);
    auto [TV, FV] = Coerce(TrueVal, FalseVal);
    if (Cond->getType() != llvm::Type::getInt1Ty(*Ctx)) {
      auto *Zero = llvm::ConstantInt::get(Cond->getType(), 0);
      Cond = Builder.CreateICmpNE(Cond, Zero, "sel_cond");
    }
    Result = Builder.CreateSelect(Cond, TV, FV, "sel");
    break;
  }
  case NdOp::INDIR_CALL:
  case NdOp::CALL:
    emitCallOp(Op, Builder, BlockId, OpIdx);
    return;
  case NdOp::INTRINSIC: {
    // Intrinsics return through this arm rather than the common value path.
    // Observe the emitted effect itself: a packed/query result can disappear
    // during optimization while the CPUID, fence or memory effect survives.
    auto *SourceBlock = Builder.GetInsertBlock();
    const auto Insert = Builder.GetInsertPoint();
    auto *Previous =
        Insert == SourceBlock->begin() ? nullptr : &*std::prev(Insert);
    auto *Following = Insert == SourceBlock->end() ? nullptr : &*Insert;
    Result = emitIntrinsic(Op, Builder);
    if (SourceMap && Op.Addr != InvalidVA && Op.OriginSeq >= 0) {
      if (!Previous || Previous->getParent() == SourceBlock)
        for (auto *I = Previous               ? Previous->getNextNode()
                       : SourceBlock->empty() ? nullptr
                                              : &SourceBlock->front();
             I && I != Following; I = I->getNextNode())
          if (I->mayHaveSideEffects() || llvm::isa<llvm::CallBase>(I))
            SourceMap->Observations.push_back(
                {CurMedFunc->Entry, {Op.Addr, Op.OriginSeq}, I});
      if (llvm::isa_and_nonnull<llvm::Instruction>(Result))
        SourceMap->Observations.push_back(
            {CurMedFunc->Entry, {Op.Addr, Op.OriginSeq}, Result});
    }
    if (Result && Op.Output.Size > 0)
      SetOutput(Op.Output, Result);

    if (PendingIntrinsicCount > 0) {
      for (auto &Blk : CurMedFunc->Blocks) {
        if (Blk.Id != BlockId)
          continue;
        const auto Bindings = collectMedIntrinsicOutputBindings(
            Blk, static_cast<size_t>(OpIdx), PendingIntrinsicCount);
        for (size_t I = 0; I < Bindings.size(); ++I) {
          if (!PendingIntrinsicOutputs[I])
            llvm::report_fatal_error("intrinsic output is missing a value");
          SetOutput(Bindings[I].Source, PendingIntrinsicOutputs[I]);
        }
        break;
      }
      for (auto &V : PendingIntrinsicOutputs)
        V = nullptr;
      PendingIntrinsicCount = 0;
    }
    return;
  }
  case NdOp::RETURN:
    emitReturnOp(Op, Builder, BlockId);
    if (SourceMap && Op.Addr != InvalidVA && Op.OriginSeq >= 0)
      if (auto *Block = Builder.GetInsertBlock())
        if (auto *Return = llvm::dyn_cast_or_null<llvm::ReturnInst>(
                Block->getTerminator()))
          SourceMap->Observations.push_back(
              {CurMedFunc->Entry, {Op.Addr, Op.OriginSeq}, Return});
    return;
  case NdOp::NOP:
    return;
  default:
    if (Op.Output.Size > 0) {
      Result = llvm::ConstantInt::get(sizeToType(Op.Output.Size), 0);
    } else {
      return;
    }
    break;
  }

  if (SourceMap && Result && Op.Output.Size > 0 && Op.Addr != InvalidVA &&
      Op.OriginSeq >= 0 && Op.Opcode != NdOp::COPY)
    SourceMap->Observations.push_back(
        {CurMedFunc->Entry, {Op.Addr, Op.OriginSeq}, Result});
  if (Result && Op.Output.Size > 0)
    SetOutput(Op.Output, Result);
}

} // namespace neverd
