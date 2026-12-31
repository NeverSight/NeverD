//===- MedLLVMIntrinsic.cpp - INTRINSIC dispatch & inline asm ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// INTRINSIC opcode dispatch and inline-asm helper.  Architecture-specific
/// side-effect emitters live in X86/MedLLVMX86Sideeffect.cpp,
/// AArch64/MedLLVMAArch64Sideeffect.cpp, and ARM/MedLLVMARMSideeffect.cpp.
/// Value-producing emitters in X86/MedLLVMX86ValueEmitter.cpp,
/// AArch64/MedLLVMAArch64ValueEmitter.cpp, and ARM/MedLLVMARMValueEmitter.cpp.
/// x86 SIMD intrinsics live in X86/MedLLVMX86SimdEmitter.cpp.
///
//===----------------------------------------------------------------------===//

#include "neverd/backend/GoRegisterRead.h"
#include "neverd/backend/IntegerMemorySource.h"
#include "neverd/backend/PowerPC/PowerPCFixedPointSource.h"
#include "neverd/backend/PowerPC/PowerPCFloatingSource.h"
#include "neverd/backend/PowerPC/PowerPCVMXBuiltin.h"
#include "neverd/backend/PowerPC/PowerPCVMXSource.h"
#include "neverd/backend/RISCV/RISCVCounterSource.h"
#include "neverd/backend/RISCV/RISCVFloatingSource.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/LLVMSyscallAsm.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/X86/X87BCD.h"
#include "neverd/ir/X86/X87Constant.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.h"
#include "neverd/ir/intrinsics/X86/X86CompressExpand.h"
#include "neverd/ir/intrinsics/X86/X86DescriptorState.h"
#include "neverd/ir/intrinsics/X86/X86Sgx.h"

#define DEBUG_TYPE "neverd-med-llvm-intrinsic"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/X86/X64Syscall.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/M68K/FieldByte.h"
#include "neverd/ir/med/M68K/IntegerTrap.h"
#include "neverd/ir/med/M68K/TestAndSet.h"
#include "neverd/ir/med/MedRawEnvironment.h"
#include "neverd/ir/med/MedSyscallConvention.h"
#include "neverd/ir/med/X86/X86RegistrationSEHRegisters.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicsPowerPC.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/ModRef.h"
#include "llvm/TargetParser/Triple.h"

#include <stdexcept>
#include <string>

namespace neverd {

std::optional<uint8_t>
MedLLVMEmitter::atomicIntrinsicAddressInput(const MedOp &Op) const {
  if (!hasValidMedIntrinsicId(Op))
    return std::nullopt;

  using I = Intrinsic;
  const auto IC = static_cast<I>(Op.Inputs[0].ConstVal);
  if (IC == I::M68KTestAndSet && m68k::validTestAndSet(Op, TargetArch))
    return intrinsicMemoryAccessRoles(IC)->Address;
  if (isX86AtomicIntrinsic(IC) &&
      intrinsicApxAtomicShapeIsValid(IC, apxAtomicMedShape(Op, TargetArch)))
    return 1;
  if (TargetArch == Arch::ARM && armExclusiveMedShapeIsValid(Op))
    return intrinsicMemoryAccessRoles(IC)->Address;
  if (TargetArch != Arch::AArch64)
    return std::nullopt;
  switch (IC) {
  case I::A64_LsuiAtomic:
    return aarch64LSUIMedShapeIsValid(Op) ? std::optional<uint8_t>(2)
                                          : std::nullopt;
  case I::A64_AtomicAnd:
  case I::A64_AtomicOr:
  case I::A64_AtomicXor:
  case I::A64_AtomicSmax:
  case I::A64_AtomicSmin:
  case I::A64_AtomicUmax:
  case I::A64_AtomicUmin:
    return Op.NumInputs >= 3 ? std::optional<uint8_t>(2) : std::nullopt;
  case I::A64_Ldxr:
  case I::A64_Ldaxr:
  case I::A64_Ldxp:
  case I::A64_Ldaxp:
    return Op.NumInputs >= 2 ? std::optional<uint8_t>(1) : std::nullopt;
  case I::A64_Stxr:
  case I::A64_Stlxr:
  case I::A64_Stxp:
  case I::A64_Stlxp:
    return Op.NumInputs >= 3 ? std::optional<uint8_t>(2) : std::nullopt;
  case I::A64_Rcwcasp:
  case I::A64_Rcwcaspa:
  case I::A64_Rcwcaspal:
  case I::A64_Rcwcaspl:
  case I::A64_Rcwscasp:
  case I::A64_Rcwscaspa:
  case I::A64_Rcwscaspal:
  case I::A64_Rcwscaspl:
    return Op.NumInputs >= 4 ? std::optional<uint8_t>(3) : std::nullopt;
  case I::A64_Ldclrp:
  case I::A64_Ldclrpa:
  case I::A64_Ldclrpal:
  case I::A64_Ldclrpl:
  case I::A64_Ldsetp:
  case I::A64_Ldsetpa:
  case I::A64_Ldsetpal:
  case I::A64_Ldsetpl:
    return Op.NumInputs >= 3 ? std::optional<uint8_t>(2) : std::nullopt;
  default:
    return std::nullopt;
  }
}

//===----------------------------------------------------------------------===//
// INTRINSIC dispatch
//===----------------------------------------------------------------------===//

llvm::Value *MedLLVMEmitter::emitIntrinsic(const MedOp &Op,
                                           llvm::IRBuilder<> &Builder) {
  if (isMedRawAnalysisOperation(Op) || isMedArchitecturalValue(Op))
    llvm::report_fatal_error(
        "raw environment requirement has no LLVM runtime contract");
  if (!hasValidMedIntrinsicId(Op))
    llvm::report_fatal_error("intrinsic has an invalid intrinsic ID shape");
  const auto IntrCode = static_cast<uint16_t>(Op.Inputs[0].ConstVal);

  using I = Intrinsic;
  auto IC = static_cast<I>(IntrCode);
  auto refuseUnhandled = [&]() -> llvm::Value * {
    if (Op.Output.Size)
      ++UnhandledValueIntrinsicCount;
    // The module is still owned by emit(). Throwing prevents either a direct
    // caller or a pipeline shard from publishing guessed values or effects.
    throw std::runtime_error(
        "unsupported LLVM intrinsic: code=" + std::to_string(IntrCode) + " (" +
        intrinsicName(IC) + ") out_sz=" + std::to_string(Op.Output.Size) +
        " n_in=" + std::to_string(Op.NumInputs) +
        " target=" + std::to_string(static_cast<unsigned>(TargetArch)));
  };
  if (auto Form = ppc::vmxBinaryForm(IC)) {
    if (!isPowerPC(TargetArch) || Op.NumInputs != 3 ||
        Op.Output.Size != ppc::VectorBytes ||
        Op.Inputs[1].Size != ppc::VectorBytes ||
        Op.Inputs[2].Size != ppc::VectorBytes)
      return refuseUnhandled();
    if (!PortableBody)
      Builder.GetInsertBlock()->getParent()->addFnAttr("target-features",
                                                       ppc::VMXFeature);
    const unsigned LaneBytes = Form->LaneBytes;
    auto *Lanes = llvm::FixedVectorType::get(Builder.getIntNTy(8 * LaneBytes),
                                             ppc::VectorBytes / LaneBytes);
    auto *Left = Builder.CreateBitCast(getVar(Op.Inputs[1], Builder), Lanes);
    auto *Right = Builder.CreateBitCast(getVar(Op.Inputs[2], Builder), Lanes);
    llvm::Value *Result;
    switch (Form->Operation) {
    case ppc::VMXOperation::UAddSat:
    case ppc::VMXOperation::USubSat: {
      if (PortableBody)
        return refuseUnhandled();
      // A dead vector destination still updates the sticky VSCR[SAT] bit.
      auto *Type = llvm::FunctionType::get(Lanes, {Lanes, Lanes}, false);
      const auto *Native = ppc::vmxStatusAssembly(IC);
      auto *Asm =
          llvm::InlineAsm::get(Type, Native->LLVM, Native->Constraints, true);
      Result = Builder.CreateCall(Asm, {Left, Right});
      break;
    }
    case ppc::VMXOperation::Add:
      Result = Builder.CreateAdd(Left, Right);
      break;
    case ppc::VMXOperation::Sub:
      Result = Builder.CreateSub(Left, Right);
      break;
    case ppc::VMXOperation::SMin:
      Result =
          Builder.CreateBinaryIntrinsic(llvm::Intrinsic::smin, Left, Right);
      break;
    case ppc::VMXOperation::SMax:
      Result =
          Builder.CreateBinaryIntrinsic(llvm::Intrinsic::smax, Left, Right);
      break;
    case ppc::VMXOperation::UMin:
      Result =
          Builder.CreateBinaryIntrinsic(llvm::Intrinsic::umin, Left, Right);
      break;
    case ppc::VMXOperation::UMax:
      Result =
          Builder.CreateBinaryIntrinsic(llvm::Intrinsic::umax, Left, Right);
      break;
    case ppc::VMXOperation::And:
      Result = Builder.CreateAnd(Left, Right);
      break;
    case ppc::VMXOperation::AndComplement:
      Result = Builder.CreateAnd(Left, Builder.CreateNot(Right));
      break;
    case ppc::VMXOperation::Or:
      Result = Builder.CreateOr(Left, Right);
      break;
    case ppc::VMXOperation::Xor:
      Result = Builder.CreateXor(Left, Right);
      break;
    case ppc::VMXOperation::Nor:
      Result = Builder.CreateNot(Builder.CreateOr(Left, Right));
      break;
    case ppc::VMXOperation::UAvg:
    case ppc::VMXOperation::SAvg:
    case ppc::VMXOperation::AddCarry:
    case ppc::VMXOperation::SubCarry:
      Result = Builder.CreateIntrinsic(Lanes, ppc::vmxBuiltin(IC).LLVMId,
                                       {Left, Right});
      break;
    }
    return Builder.CreateBitCast(Result, sizeToType(Op.Output.Size));
  }
  if (const char *Mnemonic = ppc::doubleMnemonic(IC)) {
    if (!isPowerPC(TargetArch) || isPowerPC64(TargetArch) || PortableBody ||
        Op.NumInputs != 3 || Op.Output.Size != 8 || Op.Inputs[1].Size != 8 ||
        Op.Inputs[2].Size != 8)
      return refuseUnhandled();
    auto *Double = Builder.getDoubleTy();
    auto *Type = llvm::FunctionType::get(Double, {Double, Double}, false);
    auto *Left = getVar(Op.Inputs[1], Builder);
    auto *Right = getVar(Op.Inputs[2], Builder);
    if (!llvm::CastInst::isBitCastable(Left->getType(), Double) ||
        !llvm::CastInst::isBitCastable(Right->getType(), Double))
      return refuseUnhandled();
    auto *Asm = llvm::InlineAsm::get(Type, ppc::doubleAssembly(Mnemonic),
                                     "=d,d,d", true);
    // The native operation reads FPSCR rounding and updates its exception and
    // result fields even if the FPR destination is dead.
    auto *Call =
        Builder.CreateCall(Asm, {Builder.CreateBitCast(Left, Double),
                                 Builder.CreateBitCast(Right, Double)});
    return Builder.CreateBitCast(Call, Builder.getInt64Ty());
  }
  if (IC == I::RISCVFloating || IC == I::RISCVFPControl) {
    const unsigned XLen = getTargetRegInfo(TargetArch).PointerSize;
    if (!isRISCV(TargetArch) || PortableBody || Op.NumInputs < 2 ||
        !Op.Inputs[1].isConst())
      return refuseUnhandled();
    const uint64_t Selector = Op.Inputs[1].ConstVal;
    auto Asm = riscv::fpAssembly(IC, Selector, XLen, '$');
    if (!Asm || Op.NumInputs != 2 + Asm->Count ||
        Op.Output.Size != riscv::fpBytes(Asm->Result, XLen))
      return refuseUnhandled();
    auto Type = [&](riscv::FPValue V) -> llvm::Type * {
      if (V == riscv::FPValue::S)
        return Builder.getFloatTy();
      if (V == riscv::FPValue::D)
        return Builder.getDoubleTy();
      return Builder.getIntNTy(8 * riscv::fpBytes(V, XLen));
    };
    llvm::SmallVector<llvm::Value *, 3> Args;
    llvm::SmallVector<llvm::Type *, 3> Types;
    for (unsigned J = 0; J < Asm->Count; ++J) {
      const unsigned Bytes = riscv::fpBytes(Asm->Inputs[J], XLen);
      if (Op.Inputs[2 + J].Size != Bytes)
        return refuseUnhandled();
      llvm::Value *V = getVar(Op.Inputs[2 + J], Builder);
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, Builder.getIntNTy(Bytes * 8));
      Types.push_back(Type(Asm->Inputs[J]));
      Args.push_back(Builder.CreateBitCast(V, Types.back()));
    }
    auto *FT = llvm::FunctionType::get(Type(Asm->Result), Types, false);
    auto *Call = Builder.CreateCall(
        llvm::InlineAsm::get(FT, Asm->Text, Asm->Constraints, true), Args);
    Call->setMetadata(
        "neverd.riscv.fp",
        llvm::MDNode::get(
            *Ctx,
            {llvm::ConstantAsMetadata::get(Builder.getInt32(unsigned(IC))),
             llvm::ConstantAsMetadata::get(Builder.getInt32(Selector))}));
    return Builder.CreateBitCast(Call, Builder.getIntNTy(Op.Output.Size * 8));
  }
  if (const auto *Asm = riscv::machineCounterAssembly(IC)) {
    const unsigned Bytes = getTargetRegInfo(TargetArch).PointerSize;
    if (PortableBody || Op.NumInputs != 3 || Op.Inputs[1].Size != Bytes ||
        !Op.Inputs[2].isConst() || Op.Inputs[2].Size != sizeof(uint16_t) ||
        !riscv::machineCounter(Op.Inputs[2].ConstVal, TargetArch) ||
        Op.Output.Size != (Asm->readsOld() ? Bytes : 0))
      return refuseUnhandled();
    auto *Word = Builder.getIntNTy(Bytes * 8);
    auto *Selector = Builder.getInt16(Op.Inputs[2].ConstVal);
    llvm::Type *Result =
        Asm->readsOld() ? static_cast<llvm::Type *>(Word) : Builder.getVoidTy();
    auto *FT =
        llvm::FunctionType::get(Result, {Word, Selector->getType()}, false);
    auto *Input = getVar(Op.Inputs[1], Builder);
    if (Input->getType()->isPointerTy())
      Input = Builder.CreatePtrToInt(Input, Word);
    auto *Native = llvm::InlineAsm::get(FT, Asm->Text, Asm->Constraints, true);
    return Builder.CreateCall(Native, {Input, Selector});
  }
  if (riscv::isMISAUpdate(IC)) {
    const auto &Asm = *riscv::misaAssembly(IC);
    const unsigned Bytes = getTargetRegInfo(TargetArch).PointerSize;
    if (PortableBody || !isRISCV(TargetArch) || Op.NumInputs != 3 ||
        Op.Inputs[1].Size != Bytes || !Op.Inputs[2].isConst() ||
        Op.Inputs[2].Size != 1 ||
        !riscv::validMISAOffset(Op.Inputs[2].ConstVal) ||
        Op.Output.Size != (Asm.readsOld() ? Bytes : 0))
      return refuseUnhandled();
    auto *Word = Builder.getIntNTy(Bytes * 8);
    llvm::Type *Result =
        Asm.readsOld() ? static_cast<llvm::Type *>(Word) : Builder.getVoidTy();
    auto *FT = llvm::FunctionType::get(Result, {Word}, false);
    auto *Input = getVar(Op.Inputs[1], Builder);
    if (Input->getType()->isPointerTy())
      Input = Builder.CreatePtrToInt(Input, Word);
    auto *Native = llvm::InlineAsm::get(
        FT, Asm.text(Op.Inputs[2].ConstVal, true), Asm.constraints(), true);
    return Builder.CreateCall(Native, {Input});
  }
  if (IC == I::RISCVHPMRead || riscv::isMachineCSRRead(IC)) {
    const unsigned Bytes = getTargetRegInfo(TargetArch).PointerSize;
    if (Op.NumInputs != 2 || !Op.Inputs[1].isConst() ||
        Op.Inputs[1].Size != sizeof(uint16_t) || Op.Output.Size != Bytes)
      return refuseUnhandled();
    const uint64_t Number = Op.Inputs[1].ConstVal;
    if (IC == I::RISCVHPMRead ? !riscv::hpmCounter(Number, TargetArch)
                              : !riscv::machineCSR(Number, TargetArch, IC))
      return refuseUnhandled();
    auto *CSR = Builder.getInt16(Number);
    auto *Ty = llvm::FunctionType::get(Builder.getIntNTy(Bytes * 8),
                                       {CSR->getType()}, false);
    return Builder.CreateCall(llvm::InlineAsm::get(Ty, riscv::CSRReadAsm,
                                                   riscv::CSRReadConstraints,
                                                   true),
                              {CSR});
  }
  if (const auto *Read = riscv::counterRead(IC)) {
    const unsigned Bytes = getTargetRegInfo(TargetArch).PointerSize;
    if (!Read->admits(TargetArch) || Op.NumInputs != 1 ||
        Op.Output.Size != Bytes)
      return refuseUnhandled();
    auto *Ty = llvm::FunctionType::get(Builder.getIntNTy(Bytes * 8), false);
    auto *Asm = llvm::InlineAsm::get(Ty, std::string(Read->Mnemonic) + " $0",
                                     "=r", /*hasSideEffects=*/true);
    return Builder.CreateCall(Asm);
  }
  if (const auto D = ppc::fixedPoint(IC)) {
    if (!powerPCFixedPointMedShapeIsValid(Op, TargetArch, *D))
      return refuseUnhandled();
    auto *Word = Builder.getIntNTy(Op.Output.Size * 8);
    llvm::Type *Result = D->Record
                             ? static_cast<llvm::Type *>(
                                   llvm::StructType::get(*Ctx, {Word, Word}))
                             : Word;
    auto *Ty = llvm::FunctionType::get(Result, {Word, Word}, false);
    auto *Asm = llvm::InlineAsm::get(Ty, ppc::fixedPointAssembly(*D, '$'),
                                     ppc::fixedPointConstraints(*D), true);
    auto Operand = [&](unsigned I) -> llvm::Value * {
      auto *V = getVar(Op.Inputs[I], Builder);
      return V->getType()->isPointerTy() ? Builder.CreatePtrToInt(V, Word)
                                         : Builder.CreateZExtOrTrunc(V, Word);
    };
    auto *Call = Builder.CreateCall(Asm, {Operand(1), Operand(2)});
    Call->setMetadata(ppc::fixedPointMarker(*D),
                      llvm::MDNode::get(*Ctx, llvm::ConstantAsMetadata::get(
                                                  Builder.getInt16(IntrCode))));
    if (D->Record) {
      PendingIntrinsicOutputs[0] = Builder.CreateExtractValue(Call, 1);
      PendingIntrinsicCount = 1;
      return Builder.CreateExtractValue(Call, 0);
    }
    return Call;
  }
  if (const auto E = spu::effect(IC)) {
    if (!spuEffectMedShapeIsValid(Op, TargetArch, *E))
      return refuseUnhandled();
    // There is no native SPU TargetMachine. Keep device and FPSCR
    // updates visible as one runtime call, even for a dead result.
    llvm::SmallVector<llvm::Type *, 2> Types;
    llvm::SmallVector<llvm::Value *, 2> Args;
    if (E->Selector)
      Args.push_back(Builder.getInt32(Op.Inputs[1].ConstVal));
    // The effect shape already checked each operand's width. Preserve
    // computed word predicates as well as whole register inputs.
    for (unsigned I = 1 + E->Selector; I < Op.NumInputs; ++I) {
      const auto &Data = Op.Inputs[I];
      rejectEscapingAddressFragment(Data, "SPU state");
      auto *V = getVar(Data, Builder);
      if (!V->getType()->isIntegerTy(Data.Size * 8))
        return refuseUnhandled();
      Args.push_back(V);
    }
    for (auto *V : Args)
      Types.push_back(V->getType());
    llvm::Type *Result = Builder.getVoidTy();
    if (E->ResultBytes)
      Result = Builder.getIntNTy(E->ResultBytes * 8);
    auto *Ty = llvm::FunctionType::get(Result, Types, false);
    auto *M = Builder.GetInsertBlock()->getModule();
    const auto *Name = intrinsicCName(IC);
    // Never route this operation through a function from the image.
    constexpr auto Marker = "neverd.spu.effect";
    auto *Existing = M->getNamedValue(Name);
    auto *Helper = llvm::dyn_cast_or_null<llvm::Function>(Existing);
    if (Existing) {
      if (!Helper || !Helper->isDeclaration() ||
          Helper->getFunctionType() != Ty || !Helper->hasFnAttribute(Marker))
        return refuseUnhandled();
    } else {
      Helper = llvm::Function::Create(Ty, llvm::GlobalValue::ExternalLinkage,
                                      Name, M);
      Helper->addFnAttr(Marker);
      if (E->terminates())
        Helper->setDoesNotReturn();
    }
    return Builder.CreateCall(Helper, Args);
  }
  if (integer_memory::owns(IC)) {
    if (Op.NumInputs < 2 || !Op.Inputs[1].isConst())
      return refuseUnhandled();
    const uint64_t Key = Op.Inputs[1].ConstVal;
    auto F = integer_memory::form(TargetArch, IC, Key);
    const unsigned Bytes = getTargetRegInfo(TargetArch).PointerSize;
    if (!F || !F->matchesSignature(Op.NumInputs, Op.Output.Size, Bytes))
      return refuseUnhandled();
    auto *Word = Builder.getIntNTy(Bytes * 8);
    llvm::SmallVector<llvm::Type *, 2> Types(F->inputs(), Word);
    llvm::SmallVector<llvm::Value *, 2> Args;
    for (unsigned I = 2; I < Op.NumInputs; ++I) {
      llvm::Value *V = getVar(Op.Inputs[I], Builder);
      Args.push_back(V->getType()->isPointerTy()
                         ? Builder.CreatePtrToInt(V, Word)
                         : Builder.CreateZExtOrTrunc(V, Word));
    }
    auto *Ty = llvm::FunctionType::get(
        F->hasResult() ? static_cast<llvm::Type *>(Word) : Builder.getVoidTy(),
        Types, false);
    auto *Asm = llvm::InlineAsm::get(
        Ty, integer_memory::assembly(TargetArch, *F, Key, '$'),
        integer_memory::constraints(TargetArch, *F), true);
    auto *Call = Builder.CreateCall(Asm, Args);
    Call->setMetadata(
        integer_memory::SourceMarker,
        llvm::MDNode::get(
            *Ctx,
            {llvm::ConstantAsMetadata::get(Builder.getInt32(unsigned(IC))),
             llvm::ConstantAsMetadata::get(Builder.getInt32(Key))}));
    return Call;
  }
  if (isPortableX87Intrinsic(IC))
    return emitPortableX87Intrinsic(Op, Builder);
  if (mips::isScalarIntrinsic(IC))
    return emitMIPSScalar(Op, IC, Builder);

  if (isX86DescriptorStateIntrinsic(IC))
    return emitX86DescriptorState(Op, IC, Builder);

  if (IC == Intrinsic::X86AMXState)
    return emitX86AmxState(Op, Builder);
  if (isX86RepStateIntrinsic(IC))
    return emitX86RepState(Op, IC, Builder);
  if (IC == Intrinsic::X64CallRCX)
    return emitX64CallRCX(Op, Builder);
  if (isX86BoundedLeafIntrinsic(IC))
    return emitX86BoundedLeaf(Op, IC, Builder);
  if (isX86BoundedLeafPending(IC))
    llvm::report_fatal_error(X86BoundedLeafUnproven);
  if (isX86SgxIntrinsic(IC))
    return emitX86Sgx(Op, IC, Builder);
  if (isX86SystemStateIntrinsic(IC) || IC == I::X86MsrAccess)
    return emitX86SystemState(Op, IC, Builder);

  if (IC == Intrinsic::X86HleState)
    return emitX86Hle(Op, Builder);
  if (isX86VirtualizationIntrinsic(IC))
    return emitX86Virtualization(Op, IC, Builder);

  if (x86_registration::isSEHRegisterIntrinsic(Op))
    return emitSEHRegisterIntrinsic(Op, Builder);

  if (isX87ContextIntrinsic(IC)) {
    if (TargetArch != Arch::X64)
      llvm::report_fatal_error("complete x87 context currently requires x64");
    return emitX86IntrinsicValue(Op, IC, Builder);
  }

  if (IC == I::CetRdSsp || isX86FPStateIntrinsic(IC) ||
      isX87ConstantControlIntrinsic(IC) || isX87GuardedValueIntrinsic(IC) ||
      x87ValueInfo(IC)) {
    if (TargetArch != Arch::X86 && TargetArch != Arch::X64)
      llvm::report_fatal_error("x86 FP state requires an x86 target");
    return emitX86IntrinsicValue(Op, IC, Builder);
  }

  if (IC == I::X86RequireDivPrecondition && TargetArch != Arch::X86 &&
      TargetArch != Arch::X64)
    llvm::report_fatal_error("x86 divide precondition requires an x86 target");

  // LowIR carries AMX as exact 64-byte TILECFG and 1-KiB tile values.  A
  // faithful compiled lowering additionally needs checked strided bulk memory,
  // restart progress in TILECFG.start_row, and an exception continuation that
  // publishes partially completed architectural state.  The sealed runtime
  // ABI currently exposes only scalar memory helpers and no tile-state slots;
  // declaring an ambient helper here would bypass that ABI and turn faults or
  // cross-function tile state into guesses.  Reject the complete family before
  // any target handler can emit an observable instruction.  Once a versioned
  // runtime contract owns those facilities, this single guard is the handoff
  // point for an exact AMX value/side-effect emitter.
  if (isAMXIntrinsic(IC))
    llvm::report_fatal_error(
        "AMX LLVM lowering requires a versioned tile-state, "
        "restartable-memory, and fault-continuation runtime ABI");

  if (isPdepPextIntrinsic(IC) &&
      !intrinsicPdepPextShapeIsValid(IC, pdepPextMedShape(Op)))
    llvm::report_fatal_error(
        "PDEP/PEXT intrinsic has an invalid operand/output contract");

  if (IC == I::X86FourSourceMemory)
    return emitX86FourSource(Op, Builder);

  if (isX86CompactMemory(IC))
    return emitX86CompressExpand(Op, IC, Builder);

  if (IC == I::Vdbpsadbw) {
    if (TargetArch != Arch::X86 && TargetArch != Arch::X64)
      llvm::report_fatal_error("VDBPSADBW intrinsic requires an x86 target");
    return emitVdbpsadbwIntrinsic(Op, IC, Builder);
  }
  if (IC == I::X86FourFMA || isX86VP4DPIntrinsic(IC))
    llvm::report_fatal_error(
        "legacy x86 four-source lowering requires explicit source SSA values");
  if (isX86AtomicIntrinsic(IC))
    return emitX86APXAtomic(Op, IC, Builder);

  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
    if (TargetArch != Arch::X86 && TargetArch != Arch::X64)
      llvm::report_fatal_error(
          "FS/GS memory address spaces require an x86 target");
    if (!intrinsicSupportsMemoryAddressSpace(IC))
      llvm::report_fatal_error(
          "intrinsic does not support a memory address space");
    if (!intrinsicMemoryAddressSpaceShapeIsValid(
            IC, Op.NumInputs, Op.Output.Size,
            Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
            Op.NumInputs > 2 ? Op.Inputs[2].Size : 0,
            Op.NumInputs > 3 ? Op.Inputs[3].Size : 0))
      llvm::report_fatal_error(
          "segmented-memory intrinsic has an invalid operand/output shape");
  }

  if (m68k::isFieldByte(IC)) {
    if (!m68k::validFieldByte(Op, TargetArch))
      llvm::report_fatal_error(m68k::MalformedFieldByte);
    auto *Active = getVar(Op.Inputs[2], Builder);
    if (!Active->getType()->isIntegerTy())
      llvm::report_fatal_error(m68k::MalformedFieldByte);
    auto *Before = Builder.GetInsertBlock();
    auto *Function = Before->getParent();
    auto *Access = llvm::BasicBlock::Create(*Ctx, "m68k.field.byte", Function);
    auto *Continue =
        llvm::BasicBlock::Create(*Ctx, "m68k.field.next", Function);
    Builder.CreateCondBr(Builder.CreateIsNotNull(Active), Access, Continue);
    Builder.SetInsertPoint(Access);
    // The address can be unmapped on the inactive arm. A load followed
    // by select would already have accessed the byte.
    auto *Address =
        resolveAtomicMemoryPtr(Op.Inputs[1], 1, Builder.getInt8Ty(), Builder);
    llvm::Value *Byte = nullptr;
    if (IC == I::M68KLoadFieldByte) {
      Byte = Builder.CreateLoad(Builder.getInt8Ty(), Address);
    } else {
      auto *Value = getVar(Op.Inputs[3], Builder);
      if (!Value->getType()->isIntegerTy())
        llvm::report_fatal_error(m68k::MalformedFieldByte);
      Builder.CreateStore(Builder.CreateZExtOrTrunc(Value, Builder.getInt8Ty()),
                          Address);
    }
    auto *After = Builder.GetInsertBlock();
    Builder.CreateBr(Continue);
    Builder.SetInsertPoint(Continue);
    if (!Byte)
      return nullptr;
    auto *Result = Builder.CreatePHI(Builder.getInt8Ty(), 2);
    Result->addIncoming(Builder.getInt8(0), Before);
    Result->addIncoming(Byte, After);
    return Result;
  }

  if (IC == I::M68KTestAndSet) {
    if (!m68k::validTestAndSet(Op, TargetArch))
      llvm::report_fatal_error(m68k::MalformedTestAndSet);
    auto *Address = resolveAtomicMemoryPtr(Op.Inputs[2], Op.Output.Size,
                                           Builder.getInt8Ty(), Builder);
    return Builder.CreateAtomicRMW(
        llvm::AtomicRMWInst::Or, Address,
        Builder.getInt8(m68k::kTestAndSetMask), llvm::Align(1),
        llvm::AtomicOrdering::SequentiallyConsistent);
  }
  if (emitSideeffectIntrinsic(Op, IC, Builder))
    return nullptr;

  // Masked stores are value-dispatch intrinsics with a void result.  They must
  // be dispatched before refusing unhandled void operations. The arity check
  // also makes the
  // handler's nullptr-success convention unambiguous.
  if ((TargetArch == Arch::X86 || TargetArch == Arch::X64) &&
      (IC == I::MaskedStoreB || IC == I::MaskedStoreW ||
       IC == I::MaskedStoreD || IC == I::MaskedStoreQ)) {
    if (Op.NumInputs < 4 || Op.Output.Size != 0)
      llvm::report_fatal_error(
          "masked-store intrinsic has an invalid operand/output shape");
    (void)emitMaskedMemOp(Op, IC, Builder);
    return nullptr;
  }

  // GFNI is an x86 value-producing family.  Dispatch it before the generic
  // void refusal so a malformed zero-width shape receives its own diagnostic.
  const bool IsGfni =
      IC == I::Gf2p8MulB || IC == I::Gf2p8AffineQb || IC == I::Gf2p8AffineInvQb;
  if (IsGfni) {
    if (TargetArch != Arch::X86 && TargetArch != Arch::X64)
      llvm::report_fatal_error("GFNI intrinsic requires an x86 target");
    return emitGfniIntrinsic(Op, IC, Builder);
  }

  if (TargetArch == Arch::AArch64 && isAArch64WritebackAuxiliaryLoad(IC))
    return emitAArch64IntrinsicValue(Op, IC, Builder);

  // A call's closure context, handed over just before the call: the support
  // library keeps it in the goroutine's state (GoClosureContext below).
  if (IC == I::GoSetClosureContext) {
    if (Op.NumInputs != 2 || Op.Output.Size != 0 || Op.Inputs[1].Size != 8)
      llvm::report_fatal_error(
          "Go closure context handed over in a malformed shape");
    rejectEscapingAddressFragment(Op.Inputs[1], "a Go closure context");
    llvm::FunctionCallee Set =
        Builder.GetInsertBlock()->getModule()->getOrInsertFunction(
            intrinsicCName(IC),
            llvm::FunctionType::get(Builder.getVoidTy(), {Builder.getPtrTy()},
                                    false));
    // It writes the goroutine's state alone, which the program cannot
    // reach: its loads and stores may move across it, the call after it not.
    if (auto *Declared = llvm::dyn_cast<llvm::Function>(Set.getCallee())) {
      Declared->setMemoryEffects(
          llvm::MemoryEffects::inaccessibleMemOnly(llvm::ModRefInfo::Mod));
      Declared->setDoesNotThrow();
      Declared->setWillReturn();
    }
    llvm::Value *Context = getVar(Op.Inputs[1], Builder);
    if (!Context->getType()->isPointerTy())
      Context = Builder.CreateIntToPtr(Context, Builder.getPtrTy());
    return Builder.CreateCall(Set, {Context});
  }

  if (Op.Output.Size == 0)
    return refuseUnhandled();

  if (const SyscallConvention *Syscall = modeledSyscallConvention(IC))
    return emitLinuxSyscall(Op, *Syscall, Builder);

  // The goroutine Go's internal ABI keeps in a register of its own: R14 or
  // R28, which the code reads where getg() does.
  if (IC == I::GoCurrentGoroutine) {
    const auto Read = goRegisterRead(IC, TargetArch);
    if (Op.NumInputs != 1 || Op.Output.Size != 8 || !Read)
      llvm::report_fatal_error("Go goroutine read of a malformed shape");
    return Builder.CreateCall(
        llvm::InlineAsm::get(
            llvm::FunctionType::get(Builder.getInt64Ty(), false),
            Read->LLVMAssembly, "=r", /*hasSideEffects=*/true),
        {}, "go.g");
  }
  // The closure context Go's internal ABI passes a func value in a register
  // of its own (RDX, R26), which translated C keeps in the support library's
  // goroutine state: a closure reads it at its entry, and a caller hands it
  // over just before the call (resources/c-support/neverd_go.h).
  if (IC == I::GoClosureContext) {
    if (Op.NumInputs != 1 || Op.Output.Size != 8)
      llvm::report_fatal_error("Go closure context of a malformed shape");
    llvm::FunctionCallee Get =
        Builder.GetInsertBlock()->getModule()->getOrInsertFunction(
            intrinsicCName(IC),
            llvm::FunctionType::get(Builder.getPtrTy(), false));
    if (auto *Declared = llvm::dyn_cast<llvm::Function>(Get.getCallee())) {
      Declared->setMemoryEffects(
          llvm::MemoryEffects::inaccessibleMemOnly(llvm::ModRefInfo::Ref));
      Declared->setDoesNotThrow();
      Declared->setWillReturn();
    }
    return Builder.CreatePtrToInt(Builder.CreateCall(Get, {}, "go.closure"),
                                  Builder.getInt64Ty());
  }
  // A Darwin thread-local variable's address: the thunk the descriptor
  // starts with, which dyld points at tlv_get_addr, called with the
  // descriptor (DarwinThreadLocalCalls.h).  A helper the module defines once
  // makes the call, so the descriptor stays its argument: folded against
  // the descriptor's initial word, the load would name the
  // `__tlv_bootstrap` dyld replaces.
  if (IC == I::DarwinThreadLocalAddress) {
    if (Op.NumInputs != 2 || Op.Output.Size != 8 ||
        (TargetArch != Arch::X64 && TargetArch != Arch::AArch64))
      llvm::report_fatal_error(
          "Darwin thread-local address of a malformed shape");
    static constexpr llvm::StringLiteral Marker("neverd.darwin-tlv-helper");
    llvm::Module *Module = Builder.GetInsertBlock()->getModule();
    const std::string Base = intrinsicCName(IC);
    std::string Name = Base;
    llvm::Function *Helper = nullptr;
    for (unsigned Suffix = 1;; ++Suffix) {
      llvm::GlobalValue *Existing = Module->getNamedValue(Name);
      Helper = llvm::dyn_cast_or_null<llvm::Function>(Existing);
      if (!Existing || (Helper && Helper->hasFnAttribute(Marker)))
        break;
      Name = Base + "." + std::to_string(Suffix);
    }
    if (!Helper) {
      auto *Type = llvm::FunctionType::get(Builder.getInt64Ty(),
                                           {Builder.getInt64Ty()}, false);
      // Every module defines the same body, which linking the shards keeps
      // once.
      Helper = llvm::Function::Create(
          Type, llvm::GlobalValue::LinkOnceODRLinkage, Name, Module);
      Helper->addFnAttr(llvm::Attribute::NoInline);
      Helper->addFnAttr(Marker);
      Helper->addFnAttr(LLVMSourceBody);
      llvm::IRBuilder<> Body(
          llvm::BasicBlock::Create(Module->getContext(), "entry", Helper));
      llvm::Value *Descriptor =
          Body.CreateIntToPtr(Helper->getArg(0), Body.getPtrTy(), "descriptor");
      llvm::Value *Thunk =
          Body.CreateLoad(Body.getPtrTy(), Descriptor, "thunk");
      llvm::Value *Address = Body.CreateCall(
          llvm::FunctionType::get(Body.getPtrTy(), {Body.getPtrTy()}, false),
          Thunk, {Descriptor}, "address");
      Body.CreateRet(Body.CreatePtrToInt(Address, Body.getInt64Ty()));
    }
    llvm::Value *Descriptor = getVar(Op.Inputs[1], Builder);
    Descriptor =
        Descriptor->getType()->isPointerTy()
            ? Builder.CreatePtrToInt(Descriptor, Builder.getInt64Ty())
            : Builder.CreateZExtOrTrunc(Descriptor, Builder.getInt64Ty());
    return Builder.CreateCall(Helper, {Descriptor}, "tlv.address");
  }

  llvm::Value *R = nullptr;

  switch (TargetArch) {
  case Arch::X86:
  case Arch::X64:
    if ((R = emitAesIntrinsic(Op, IC, Builder)))
      return R;
    if ((R = emitShaIntrinsic(Op, IC, Builder)))
      return R;
    if ((R = emitShuffleIntrinsic(Op, IC, Builder)))
      return R;
    if ((R = emitPackedShift(Op, IC, Builder)))
      return R;
    if ((R = emitMiscSimd(Op, IC, Builder)))
      return R;
    if ((R = emitX86IntrinsicValue(Op, IC, Builder)))
      return R;
    break;
  case Arch::AArch64:
    if ((R = emitAArch64IntrinsicValue(Op, IC, Builder)))
      return R;
    break;
  case Arch::ARM:
    if ((R = emitARMIntrinsicValue(Op, IC, Builder)))
      return R;
    break;
  default:
    break;
  }

  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    llvm::report_fatal_error(
        "segmented-memory intrinsic was not handled by the target backend");

  return refuseUnhandled();
}

//===----------------------------------------------------------------------===//
// Inline asm helper
//===----------------------------------------------------------------------===//

void MedLLVMEmitter::emitVoidInlineAsm(const char *Mnemonic, const MedOp &Op,
                                       llvm::IRBuilder<> &Builder) {
  auto *VoidTy = llvm::Type::getVoidTy(*Ctx);
  std::vector<llvm::Type *> ParamTys;
  std::vector<llvm::Value *> ParamVals;
  for (uint16_t I = 1; I < Op.NumInputs; ++I) {
    auto *V = getVar(Op.Inputs[I], Builder);
    ParamTys.push_back(V->getType());
    ParamVals.push_back(V);
  }
  std::string Cstr;
  for (size_t I = 0; I < ParamVals.size(); ++I)
    Cstr += (Cstr.empty() ? "r" : ",r");
  Cstr += (Cstr.empty() ? "~{memory}" : ",~{memory}");
  auto *AsmFnTy = llvm::FunctionType::get(VoidTy, ParamTys, false);
  auto *IA = llvm::InlineAsm::get(AsmFnTy, Mnemonic, Cstr, true);
  Builder.CreateCall(IA, ParamVals);
}

//===----------------------------------------------------------------------===//
// Side-effect intrinsic dispatcher
//===----------------------------------------------------------------------===//

bool MedLLVMEmitter::emitSideeffectIntrinsic(const MedOp &Op, Intrinsic IC,
                                             llvm::IRBuilder<> &Builder) {
  const auto TrapWhen = [&](llvm::Value *Predicate, llvm::StringRef Label) {
    auto *Function = Builder.GetInsertBlock()->getParent();
    auto *Trap = llvm::BasicBlock::Create(*Ctx, Label + ".trap", Function);
    auto *Continue = llvm::BasicBlock::Create(*Ctx, Label + ".ok", Function);
    Builder.CreateCondBr(Predicate, Trap, Continue);
    Builder.SetInsertPoint(Trap);
    llvm::Function *TrapFn =
        llvm::Intrinsic::getOrInsertDeclaration(Mod, llvm::Intrinsic::trap);
    Builder.CreateCall(TrapFn, {});
    Builder.CreateUnreachable();
    Builder.SetInsertPoint(Continue);
  };
  if (m68k::isIntegerTrap(IC)) {
    if (!m68k::validTrap(Op, TargetArch))
      llvm::report_fatal_error(m68k::MalformedTrap);
    auto *Predicate = getVar(Op.Inputs[1], Builder);
    if (!Predicate->getType()->isIntegerTy())
      llvm::report_fatal_error(m68k::MalformedTrap);
    TrapWhen(Builder.CreateIsNotNull(Predicate), "m68k.exception");
    return true;
  }
  if (IC == Intrinsic::RequireAligned) {
    if ((Op.NumInputs != 3 && Op.NumInputs != 4) || Op.Output.Size != 0 ||
        Op.Inputs[1].Size != 8 || Op.Inputs[2].Size != 8 ||
        !Op.Inputs[2].isConst() ||
        (Op.NumInputs == 4 && Op.Inputs[3].Size != 1))
      llvm::report_fatal_error("invalid alignment precondition intrinsic");
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      llvm::report_fatal_error(
          "segmented alignment precondition requires an architectural "
          "FS/GS base");
    const uint64_t Alignment = Op.Inputs[2].ConstVal;
    if (Alignment == 0 || (Alignment & (Alignment - 1)) != 0)
      llvm::report_fatal_error("alignment precondition is not a power of two");
    llvm::Value *Value = getVar(Op.Inputs[1], Builder);
    if (!Value->getType()->isIntegerTy())
      llvm::report_fatal_error("alignment precondition value is not integer");
    llvm::Value *Misaligned = Builder.CreateICmpNE(
        Builder.CreateAnd(
            Value, llvm::ConstantInt::get(Value->getType(), Alignment - 1)),
        llvm::ConstantInt::get(Value->getType(), 0), "misaligned");
    if (Op.NumInputs == 4) {
      llvm::Value *Guard = getVar(Op.Inputs[3], Builder);
      if (!Guard->getType()->isIntegerTy(8))
        llvm::report_fatal_error(
            "alignment precondition guard is not an i8 predicate");
      llvm::Value *Active = Builder.CreateICmpNE(
          Guard, llvm::ConstantInt::get(Guard->getType(), 0),
          "alignment.active");
      Misaligned =
          Builder.CreateAnd(Active, Misaligned, "active.and.misaligned");
    }
    TrapWhen(Misaligned, "alignment");
    return true;
  }
  // An SMC or HVC #0 runs under the SMC Calling Convention with its registers
  // pinned. Only the input prefix is read; all four results remain available.
  if (Op.NumInputs >= 2 && Op.Inputs[1].isConst())
    if (const unsigned Arguments = Op.NumInputs - 2;
        smcccInputCountIsValid(TargetArch, Arguments) &&
        !smcccArgumentRegisters(TargetArch, IC, Op.Inputs[1].ConstVal)
             .empty()) {
      const bool AArch64 = TargetArch == Arch::AArch64;
      auto *RegisterTy = AArch64 ? Builder.getInt64Ty() : Builder.getInt32Ty();
      llvm::SmallVector<llvm::Value *, 8> Values;
      for (unsigned Index = 0; Index < Arguments; ++Index) {
        llvm::Value *Value = getVar(Op.Inputs[2 + Index], Builder);
        Values.push_back(Value->getType()->isPointerTy()
                             ? Builder.CreatePtrToInt(Value, RegisterTy)
                             : Builder.CreateZExtOrTrunc(Value, RegisterTy));
      }
      auto *ResultTy = llvm::StructType::get(
          *Ctx, {RegisterTy, RegisterTy, RegisterTy, RegisterTy});
      llvm::SmallVector<llvm::Type *, 8> Types(Arguments, RegisterTy);
      auto *Call = Builder.CreateCall(
          llvm::InlineAsm::get(llvm::FunctionType::get(ResultTy, Types, false),
                               intrinsicInstructionText(IC, 0),
                               smcccInlineAsmConstraints(TargetArch, Arguments),
                               /*hasSideEffects=*/true),
          Values, "smccc");
      // On return each fixed register contains a concrete machine value.
      // Preserve that fact when LLVM merges results from SMC and HVC arms.
      Call->addRetAttr(llvm::Attribute::NoUndef);
      for (unsigned Index = 0; Index < kSmcccResultCount; ++Index)
        PendingIntrinsicOutputs[Index] =
            Builder.CreateExtractValue(Call, {Index}, "smccc.result");
      PendingIntrinsicCount = kSmcccResultCount;
      if (Op.Output.Size > 0)
        setVar(Op.Output,
               Builder.CreateZExtOrTrunc(PendingIntrinsicOutputs[0],
                                         sizeToType(Op.Output.Size)),
               Builder);
      return true;
    }
  if (IC == Intrinsic::PPCTrap) {
    Builder.CreateIntrinsic(Builder.getVoidTy(), llvm::Intrinsic::trap, {});
    return true;
  }
  bool Matched = false;
  switch (TargetArch) {
  case Arch::X86:
  case Arch::X64:
    Matched = emitX86Sideeffect(Op, IC, Builder);
    break;
  case Arch::AArch64:
    Matched = emitAArch64Sideeffect(Op, IC, Builder);
    break;
  case Arch::ARM:
    Matched = emitARMSideeffect(Op, IC, Builder);
    break;
  default:
    break;
  }
  if (Matched && Op.Output.Size > 0) {
    auto *OutTy = sizeToType(Op.Output.Size);
    setVar(Op.Output, llvm::ConstantInt::get(OutTy, 0), Builder);
  }
  return Matched;
}

llvm::Value *
MedLLVMEmitter::emitLinuxSyscall(const MedOp &Op,
                                 const SyscallConvention &Convention,
                                 llvm::IRBuilder<> &Builder) {
  if (TargetArch != Convention.TheArch || TargetFormat != BinaryFormat::ELF ||
      !llvm::Triple(Mod->getTargetTriple()).isOSLinux())
    llvm::report_fatal_error(
        "a Linux supervisor call requires the Linux execution ABI");
  if (Op.NumInputs != 2u + Convention.ArgumentCount ||
      Op.Output.Size != Convention.RegisterSize ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None)
    llvm::report_fatal_error("invalid Linux supervisor call register operands");
  auto *RegisterTy = sizeToType(Convention.RegisterSize);
  // getVar can materialize a known scalar through register backing loads.
  // Use the relocation-aware MedIR control proof to identify the syscall.
  const auto KnownNumber = controlConstantMayRelocate(Op.Inputs[1])
                               ? std::nullopt
                               : traceControlConst(Op.Inputs[1]);
  const std::optional<unsigned> Read =
      KnownNumber ? linuxSyscallArgumentCount(Convention.TheArch, *KnownNumber)
                  : std::nullopt;
  std::vector<llvm::Value *> Arguments = {
      Builder.CreateZExtOrTrunc(getVar(Op.Inputs[1], Builder), RegisterTy)};
  for (unsigned I = 0; I < Convention.ArgumentCount; ++I)
    // A verified syscall reads only its own arguments: invent no dependency
    // on an undefined register it ignores.
    Arguments.push_back(
        Read && I >= *Read
            ? llvm::ConstantInt::get(RegisterTy, 0)
            : Builder.CreateZExtOrTrunc(getVar(Op.Inputs[2 + I], Builder),
                                        RegisterTy));
  std::vector<llvm::Type *> Types(Arguments.size(), RegisterTy);
  auto *Asm = llvm::InlineAsm::get(
      llvm::FunctionType::get(RegisterTy, Types, false),
      syscallAsmString(Convention), syscallAsmConstraints(Convention), true);
  return Builder.CreateCall(Asm, Arguments, "syscall_result");
}

} // namespace neverd
