//===- MedLLVMAArch64ValueEmitter.cpp - AArch64 value intrinsics --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// AArch64-specific value-producing intrinsic emission (RBIT).
///
/// Side-effect-only intrinsics live in MedLLVMAArch64Sideeffect.cpp.
///
//===----------------------------------------------------------------------===//

#include "../../AArch64OriginalMemory.h"
#include "AArch64SVEPredicate.h"

#include "neverd/backend/llvm/AArch64StructureMemoryAsm.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64MemoryImage.h"

#define DEBUG_TYPE "neverd-med-llvm-aarch64-value"
#include "neverd/ir/intrinsics/AArch64/AArch64Atomic.h"
#include "neverd/ir/intrinsics/AArch64/AArch64CPA.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LSUI.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxAlternative.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxFault.h"
#include "neverd/ir/intrinsics/AArch64/AArch64MemoryTag.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVECount.h"
#include "neverd/ir/intrinsics/AArch64/AArch64ShadowCallStack.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WindowsLse.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicsAArch64.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace neverd {

//===----------------------------------------------------------------------===//
// Bit reversal (RBIT)
//===----------------------------------------------------------------------===//

llvm::Value *
MedLLVMEmitter::emitAArch64IntrinsicValue(const MedOp &Op, Intrinsic IC,
                                          llvm::IRBuilder<> &Builder) {
  using I = Intrinsic;

  if (IC == I::A64_WindowsLseProbe) {
    if (!AnalysisRecoveryForSource || !Img ||
        Img->Format != BinaryFormat::COFF || !Op.NumInputs ||
        !aarch64WindowsLseShapeIsValid(Op.NumInputs - 1, Op.Output.Size,
                                       Op.IntrinsicOutputs.size()))
      throw std::invalid_argument(kMalformedAArch64WindowsLse);
    auto *Type = llvm::FunctionType::get(Builder.getInt32Ty(), false);
    const llvm::StringRef Name = intrinsicCName(IC);
    llvm::Function *Probe = Mod->getFunction(Name);
    if (Mod->getNamedValue(Name)) {
      if (!Probe || !Probe->isDeclaration() ||
          Probe->getFunctionType() != Type ||
          !Probe->hasFnAttribute(kAArch64WindowsLseAttribute))
        throw std::invalid_argument("conflicting Windows ARM64 LSE routine");
    } else {
      Probe = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                     Name, *Mod);
      Probe->addFnAttr(kAArch64WindowsLseAttribute);
    }
    return Builder.CreateCall(Probe, {}, "lse.feature");
  }

  if (IC == I::A64_LinuxFaultLoad || IC == I::A64_LinuxFaultStore) {
    const bool Pair = IC == I::A64_LinuxFaultLoad;
    if (Op.NumInputs < 4 || !Op.Inputs[1].isConst() ||
        !Op.Inputs[2].isConst() || Op.Inputs[3].Size != 8 ||
        Op.Output.Size != (Pair ? 16 : 4))
      throw std::invalid_argument(aarch64_linux::BadAccess);
    const auto Access = aarch64_linux::Access::get(Op.Inputs[1].ConstVal,
                                                   Op.Inputs[2].ConstVal);
    if (!Access || Pair != Access->Op.writesRegister() ||
        Op.NumInputs != (Access->Op.takesValue() ? 5 : 4) ||
        (Op.NumInputs == 5 && Op.Inputs[4].Size != 8))
      throw std::invalid_argument(aarch64_linux::BadAccess);
    auto *Word = Builder.getInt64Ty();
    llvm::Type *Result = Builder.getInt32Ty();
    if (Pair)
      Result = llvm::StructType::get(Word, Word);
    llvm::SmallVector<llvm::Value *, 2> Args{getVar(Op.Inputs[3], Builder)};
    if (Op.NumInputs == 5)
      Args.push_back(getVar(Op.Inputs[4], Builder));
    llvm::Type *Types[] = {Word, Word};
    auto *Type = llvm::FunctionType::get(
        Result, llvm::ArrayRef(Types).take_front(Args.size()), false);
    auto *Asm = llvm::InlineAsm::get(Type, Access->assembly(true),
                                     Access->constraints(), true);
    // Both paths set the entire status register and any result. Preserve
    // that guarantee when LLVM freezes a value or merges it via a PHI.
    auto *Call = Builder.CreateCall(Asm, Args, "access.fault");
    Call->addRetAttr(llvm::Attribute::NoUndef);
    if (!Pair)
      return Call;
    auto *Value = Builder.CreateExtractValue(Call, 0);
    auto *Fault = Builder.CreateExtractValue(Call, 1);
    auto *Wide = Builder.getInt128Ty();
    return Builder.CreateOr(
        Builder.CreateZExt(Value, Wide),
        Builder.CreateShl(Builder.CreateZExt(Fault, Wide), 64));
  }

  if (IC == I::A64_LinuxKVMAT) {
    const auto *Translation =
        Op.NumInputs == 3 && Op.Inputs[1].isConst()
            ? aarch64_linux::translation(Op.Inputs[1].ConstVal)
            : nullptr;
    if (!Translation || Op.Output.Size != 4 || Op.Inputs[2].Size != 8)
      throw std::invalid_argument(aarch64_linux::BadTranslation);
    auto *Type = llvm::FunctionType::get(Builder.getInt32Ty(),
                                         {Builder.getInt64Ty()}, false);
    auto *Asm =
        llvm::InlineAsm::get(Type, Translation->assembly("${0:w}", "$1"),
                             aarch64_linux::TranslationConstraints, true);
    auto *Fault =
        Builder.CreateCall(Asm, {getVar(Op.Inputs[2], Builder)}, "at.fault");
    Fault->addRetAttr(llvm::Attribute::NoUndef);
    return Fault;
  }

  if (IC == I::Mrs && Op.NumInputs == 3) {
    if (Op.Output.Size != 8 || !Op.Inputs[1].isConst() ||
        Op.Inputs[1].ConstVal != kAArch64LinuxPerCPUField ||
        !Op.Inputs[2].isConst() ||
        !isAArch64LinuxAlternativeCapability(Op.Inputs[2].ConstVal))
      throw std::invalid_argument(kMalformedAArch64LinuxLoad);
    auto *Type = llvm::FunctionType::get(Builder.getInt64Ty(),
                                         {Builder.getInt32Ty()}, false);
    auto *Asm = llvm::InlineAsm::get(Type, aarch64LinuxPerCPULLVMAsm(),
                                     AArch64LinuxPerCPUConstraints, true);
    return Builder.CreateCall(Asm, {Builder.getInt32(Op.Inputs[2].ConstVal)},
                              "percpu.offset");
  }
  if (IC == I::A64_LinuxAlternativeLoad) {
    if (Op.NumInputs != 5 || Op.Inputs[1].Size != 8 ||
        !Op.Inputs[2].isConst() || Op.Inputs[2].ConstVal != Op.Output.Size ||
        !Op.Inputs[3].isConst() || !Op.Inputs[4].isConst() ||
        !isAArch64LinuxAlternativeCapability(Op.Inputs[3].ConstVal))
      throw std::invalid_argument(kMalformedAArch64LinuxLoad);
    const auto *Form =
        aarch64LinuxLoadForm(Op.Output.Size, Op.Inputs[4].ConstVal);
    if (!Form)
      throw std::invalid_argument(kMalformedAArch64LinuxLoad);
    auto *Word = Builder.getInt64Ty();
    auto *Type = llvm::FunctionType::get(Builder.getIntNTy(Form->Bytes * 8),
                                         {Word, Builder.getInt32Ty()}, false);
    auto *Asm = llvm::InlineAsm::get(Type, Form->LLVMAssembly,
                                     AArch64LinuxLoadConstraints, true);
    auto *Address = getVar(Op.Inputs[1], Builder);
    if (Address->getType()->isPointerTy())
      Address = Builder.CreatePtrToInt(Address, Word);
    return Builder.CreateCall(
        Asm, {Address, Builder.getInt32(Op.Inputs[3].ConstVal)}, "alt.load");
  }
  if (IC == I::A64_LinuxAlternativeApplied) {
    if (Op.Output.Size == 8 && Op.NumInputs == 3 && Op.Inputs[1].Size == 8 &&
        Op.Inputs[2].isConst() &&
        isAArch64LinuxHypVACapability(Op.Inputs[2].ConstVal)) {
      auto *Word = Builder.getInt64Ty();
      auto *Type =
          llvm::FunctionType::get(Word, {Word, Builder.getInt32Ty()}, false);
      auto *Asm = llvm::InlineAsm::get(Type, aarch64LinuxHypVALLVMAsm(),
                                       AArch64LinuxHypVAConstraints, true);
      auto *Input = getVar(Op.Inputs[1], Builder);
      if (Input->getType()->isPointerTy())
        Input = Builder.CreatePtrToInt(Input, Word);
      return Builder.CreateCall(
          Asm, {Input, Builder.getInt32(Op.Inputs[2].ConstVal)}, "hyp.va");
    }
    const bool Offset = Op.Output.Size == 8 && Op.NumInputs == 2 &&
                        Op.Inputs[1].isConst() &&
                        Op.Inputs[1].ConstVal == kAArch64LinuxAlwaysCallback;
    if ((!Offset && Op.Output.Size != 4) || Op.NumInputs < 2 ||
        !Op.Inputs[1].isConst())
      throw std::invalid_argument(kMalformedAArch64LinuxAlternative);
    llvm::Value *Argument = nullptr;
    llvm::StringRef Assembly;
    if (Op.NumInputs == 2 && (Offset || isAArch64LinuxAlternativeCapability(
                                            Op.Inputs[1].ConstVal))) {
      Argument = Builder.getInt32(Op.Inputs[1].ConstVal);
      Assembly = Offset ? aarch64LinuxPhysvirtLLVMAsm()
                        : aarch64LinuxAlternativeLLVMAsm();
    } else if (Op.NumInputs == 3 && Op.Inputs[1].Size == 8 &&
               isDataAddressProvenance(Op.Inputs[1].Provenance) &&
               Op.Inputs[2].isConst() && Op.Inputs[2].ConstVal <= 1) {
      Argument = getVar(Op.Inputs[1], Builder);
      Assembly = aarch64LinuxJumpLabelLLVMAsm(Op.Inputs[2].ConstVal != 0);
    }
    if (!llvm::isa_and_nonnull<llvm::Constant>(Argument))
      throw std::invalid_argument(kMalformedAArch64LinuxAlternative);
    auto *Type = llvm::FunctionType::get(Offset ? Builder.getInt64Ty()
                                                : Builder.getInt32Ty(),
                                         {Argument->getType()}, false);
    return Builder.CreateCall(
        llvm::InlineAsm::get(Type, Assembly, AArch64LinuxAlternativeConstraints,
                             true),
        {Argument}, Offset ? "physvirt.offset" : "patch.selected");
  }

  if (isAArch64ShadowCallStackAccess(IC)) {
    const bool Push = IC == I::A64_ShadowCallStackPush;
    if (Op.NumInputs != (Push ? 2 : 1) || Op.Output.Size != (Push ? 0 : 8) ||
        (Push && Op.Inputs[1].Size != 8))
      throw std::invalid_argument("invalid AArch64 shadow call stack access");
    llvm::SmallVector<llvm::Value *, 1> Args;
    llvm::SmallVector<llvm::Type *, 1> Types;
    if (Push) {
      Args.push_back(Builder.CreateZExtOrTrunc(getVar(Op.Inputs[1], Builder),
                                               Builder.getInt64Ty()));
      Types.push_back(Builder.getInt64Ty());
    }
    auto *Type = llvm::FunctionType::get(
        Push ? Builder.getVoidTy() : Builder.getInt64Ty(), Types, false);
    return Builder.CreateCall(
        llvm::InlineAsm::get(Type, aarch64ShadowCallStackAssembly(IC, "$0"),
                             Push ? "r,~{memory}" : "=r,~{memory}", true),
        Args, Push ? "" : "shadow.link");
  }

  if (isAArch64AddressMemoryIntrinsic(IC)) {
    if (!aarch64AddressMemoryMedShapeIsValid(Op))
      llvm::report_fatal_error(kAddressMemoryMalformed);
    const auto Instruction = *aarch64AddressMemoryInstruction(
        Op.Inputs[kAddressMemoryWordOperand + 1].ConstVal);
    const bool Immediate = !Instruction.hasRegisterIndex();
    // Runtime bases already supply GPR bits. Image-derived immediate bases
    // require a complete storage run below; register indices remain separate
    // because the instruction owns their extension, scale and checked addition.
    llvm::Value *Base = nullptr;
    if (!Immediate && Instruction.isLoad() && OriginalImageStorageForSource &&
        Img)
      if (const auto *Table = recoveredJumpTableForLoad(Op))
        if (const auto Storage =
                aarch64OriginalJumpTableMemory(*Img, Instruction, *Table)) {
          // The result is consumed only by the authenticated switch. Keep
          // the actual read, using original bytes rather than inventing
          // callable identities for physical slots the switch cannot reach.
          const auto Name =
              kOriginalMemoryLLVMNamePrefix + llvm::utohexstr(Storage->Base);
          std::vector<uint8_t> Bytes(Storage->Pad, 0);
          Bytes.insert(Bytes.end(), Storage->Bytes.begin(),
                       Storage->Bytes.end());
          auto *Initializer = llvm::ConstantDataArray::get(*Ctx, Bytes);
          auto *Global = new llvm::GlobalVariable(
              *Mod, Initializer->getType(), false,
              llvm::GlobalValue::PrivateLinkage, Initializer, Name);
          Global->setAlignment(llvm::Align(limits::kMaxEmbeddedDataAlignment));
          Base = Builder.CreateGEP(
              Builder.getInt8Ty(), Global,
              Builder.getInt64(Storage->Pad + Table->BaseAddr - Storage->Base));
        }
    if (!Instruction.stackBase() && !Immediate && !Base)
      Base = resolveAtomicMemoryPtr(
          Op.Inputs[kAddressMemoryBaseOperand + 1], Instruction.accessBytes(),
          sizeToType(Instruction.accessBytes()), Builder);
    if (Immediate && !Instruction.stackBase() && Img) {
      uint64_t OriginalBase = 0;
      uint64_t Owner = InvalidVA;
      if (resolveMaterializableDataAddress(
              Op.Inputs[kAddressMemoryBaseOperand + 1], OriginalBase, &Owner)) {
        if (!aarch64ImmediateMemoryImageSpan(
                *Img, Instruction, OriginalBase,
                ConstantAddressProvenance::DataAddress, Owner))
          llvm::report_fatal_error(kAddressMemoryImmediateImageUnsupported);
        if (Owner == InvalidVA)
          Owner = Img->layoutAddressOwner(OriginalBase);
        // Resolve the raw base into one complete storage run, never a suffix
        // copy of the accessed bytes. The original instruction still applies
        // its displacement and performs the access-EL checked addition.
        Base = tryResolveOwnedGlobalData(OriginalBase, Owner,
                                         kAddressMemoryPointerBytes, true);
        if (!Base)
          llvm::report_fatal_error(kAddressMemoryImmediateImageUnsupported);
      } else {
        rejectEscapingAddressFragment(Op.Inputs[kAddressMemoryBaseOperand + 1],
                                      kAddressMemoryImmediateImageUnsupported);
      }
    }
    const auto &Machine = Instruction.machine();
    auto Integer = [&](const MedVar &Input) -> llvm::Value * {
      auto *Value = getVar(Input, Builder);
      if (Value->getType()->isPointerTy())
        return Builder.CreatePtrToInt(Value, Builder.getInt64Ty());
      if (!Value->getType()->isIntegerTy())
        llvm::report_fatal_error(kAddressMemoryMalformed);
      return Builder.CreateZExtOrTrunc(Value, Builder.getInt64Ty());
    };
    auto *BaseInteger = Base
                            ? Builder.CreatePtrToInt(Base, Builder.getInt64Ty())
                            : Integer(Op.Inputs[kAddressMemoryBaseOperand + 1]);
    if (Instruction.isVector()) {
      auto *VectorType = llvm::FixedVectorType::get(
          Builder.getInt64Ty(),
          kAddressMemoryVectorBytes / kAddressMemoryPointerBytes);
      if (!Instruction.isLoad()) {
        llvm::Value *Data =
            getVar(Op.Inputs[kAddressMemoryDataOperand + 1], Builder);
        if (!Data->getType()->isIntegerTy())
          llvm::report_fatal_error(kAddressMemoryMalformed);
        Data = Builder.CreateZExtOrTrunc(
            Data, Builder.getIntNTy(kAddressMemoryVectorBits));
        Data = Builder.CreateBitCast(Data, VectorType);
        auto *Asm = llvm::InlineAsm::get(
            llvm::FunctionType::get(Builder.getVoidTy(),
                                    {Builder.getInt64Ty(), Builder.getInt64Ty(),
                                     Builder.getInt32Ty(), VectorType},
                                    false),
            Machine.Asm, Machine.Constraints, true);
        return Builder.CreateCall(
            Asm,
            {BaseInteger, Integer(Op.Inputs[kAddressMemoryIndexOperand + 1]),
             Builder.getInt32(Instruction.scratchWord()), Data});
      }
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(VectorType,
                                  {Builder.getInt64Ty(), Builder.getInt64Ty(),
                                   Builder.getInt32Ty()},
                                  false),
          Machine.Asm, Machine.Constraints, true);
      auto *Result = Builder.CreateCall(
          Asm,
          {BaseInteger, Integer(Op.Inputs[kAddressMemoryIndexOperand + 1]),
           Builder.getInt32(Instruction.scratchWord())},
          kAddressLoadResult);
      return Builder.CreateZExtOrTrunc(
          Builder.CreateBitCast(Result,
                                Builder.getIntNTy(kAddressMemoryVectorBits)),
          sizeToType(Op.Output.Size));
    }
    if (!Instruction.isLoad()) {
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(Builder.getVoidTy(),
                                  {Builder.getInt64Ty(), Builder.getInt64Ty(),
                                   Builder.getInt32Ty(), Builder.getInt64Ty()},
                                  false),
          Machine.Asm, Machine.Constraints, /*hasSideEffects=*/true);
      return Builder.CreateCall(
          Asm, {BaseInteger, Integer(Op.Inputs[kAddressMemoryIndexOperand + 1]),
                Builder.getInt32(Instruction.scratchWord()),
                Integer(Op.Inputs[kAddressMemoryDataOperand + 1])});
    }
    auto *Asm = llvm::InlineAsm::get(
        llvm::FunctionType::get(
            Builder.getInt64Ty(),
            {Builder.getInt64Ty(), Builder.getInt64Ty(), Builder.getInt32Ty()},
            false),
        Machine.Asm, Machine.Constraints, /*hasSideEffects=*/true);
    auto *Result = Builder.CreateCall(
        Asm,
        {BaseInteger, Integer(Op.Inputs[kAddressMemoryIndexOperand + 1]),
         Builder.getInt32(Instruction.scratchWord())},
        kAddressLoadResult);
    return Builder.CreateZExtOrTrunc(Result, sizeToType(Op.Output.Size));
  }

  if (isAArch64WritebackMemoryIntrinsic(IC)) {
    if (!aarch64WritebackMemoryMedShapeIsValid(Op))
      llvm::report_fatal_error(kWritebackMalformed);
    const auto Instruction = *aarch64WritebackMemoryInstruction(
        Op.Inputs[kWritebackWordOperand + 1].ConstVal);
    const auto &BaseInput = Op.Inputs[kWritebackBaseOperand + 1];
    llvm::Value *Base = nullptr;
    if (Img) {
      uint64_t OriginalBase = 0;
      uint64_t Owner = InvalidVA;
      if (resolveMaterializableDataAddress(BaseInput, OriginalBase, &Owner)) {
        if (!aarch64ImmediateMemoryImageSpan(
                *Img, Instruction, OriginalBase,
                ConstantAddressProvenance::DataAddress, Owner))
          llvm::report_fatal_error(kAddressMemoryImmediateImageUnsupported);
        if (Owner == InvalidVA)
          Owner = Img->layoutAddressOwner(OriginalBase);
        Base = tryResolveOwnedGlobalData(OriginalBase, Owner,
                                         kAddressMemoryPointerBytes, true);
        if (!Base)
          llvm::report_fatal_error(kAddressMemoryImmediateImageUnsupported);
      } else {
        rejectEscapingAddressFragment(BaseInput,
                                      kAddressMemoryImmediateImageUnsupported);
      }
    }
    if (!Base)
      Base = getVar(BaseInput, Builder);
    if (Base->getType()->isPointerTy())
      Base = Builder.CreatePtrToInt(Base, Builder.getInt64Ty());
    if (!Base->getType()->isIntegerTy(kAddressMemoryPointerBits))
      llvm::report_fatal_error(kWritebackMalformed);
    if (Instruction.isStructure()) {
      const auto Structure = Instruction.structure();
      const auto Plan = aarch64StructureMemoryAsm(Structure);
      auto *VectorType = llvm::FixedVectorType::get(
          Builder.getInt64Ty(),
          kAddressMemoryVectorBytes / kAddressMemoryPointerBytes);
      std::vector<llvm::Type *> InputTypes{Builder.getInt64Ty(),
                                           Builder.getInt64Ty()};
      auto *Index = getVar(Op.Inputs[kStructureIndexOperand + 1], Builder);
      std::vector<llvm::Value *> Inputs{
          Base, Index->getType()->isPointerTy()
                    ? Builder.CreatePtrToInt(Index, Builder.getInt64Ty())
                    : Index};
      if (!Structure.isLoad() || Structure.laneLoad())
        for (unsigned I = 0; I != Structure.vectors(); ++I) {
          InputTypes.push_back(VectorType);
          Inputs.push_back(Builder.CreateBitCast(
              getVar(Op.Inputs[kStructureDataOperand + I + 1], Builder),
              VectorType));
        }
      InputTypes.push_back(Builder.getInt32Ty());
      Inputs.push_back(Builder.getInt32(Structure.scratchWord()));
      llvm::Type *ResultType = Builder.getInt64Ty();
      if (Structure.isLoad()) {
        std::vector<llvm::Type *> Outputs(Structure.vectors(), VectorType);
        Outputs.push_back(Builder.getInt64Ty());
        ResultType = llvm::StructType::get(*Ctx, Outputs);
      }
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(ResultType, InputTypes, false), Plan.Text,
          Plan.Constraints, true);
      auto *Result = Builder.CreateCall(Asm, Inputs, kWritebackResult);
      if (!Structure.isLoad())
        return Result;
      for (unsigned I = 0; I != Structure.vectors(); ++I)
        PendingIntrinsicOutputs[I] =
            Builder.CreateBitCast(Builder.CreateExtractValue(Result, {I}),
                                  Builder.getIntNTy(kAddressMemoryVectorBits));
      auto *Updated = Builder.CreateExtractValue(Result, {Structure.vectors()});
      PendingIntrinsicOutputs[Structure.vectors()] = Updated;
      PendingIntrinsicCount = intrinsicOutputCount(IC);
      return Updated;
    }
    if (Instruction.isPair()) {
      llvm::Type *ValueType = Builder.getInt64Ty();
      if (Instruction.isVector())
        ValueType = llvm::FixedVectorType::get(Builder.getInt64Ty(),
                                               kAddressMemoryVectorBytes /
                                                   kAddressMemoryPointerBytes);
      if (!Instruction.isLoad()) {
        auto *First = getVar(Op.Inputs[kWritebackDataOperand + 1], Builder);
        auto *Second = getVar(Op.Inputs[kPairSecondDataOperand + 1], Builder);
        const auto Data = [&](llvm::Value *Value) {
          if (Instruction.isVector())
            return Builder.CreateBitCast(Value, ValueType);
          return Value->getType()->isPointerTy()
                     ? Builder.CreatePtrToInt(Value, ValueType)
                     : Value;
        };
        auto *Asm = llvm::InlineAsm::get(
            llvm::FunctionType::get(Builder.getInt64Ty(),
                                    {Builder.getInt64Ty(), ValueType, ValueType,
                                     Builder.getInt32Ty()},
                                    false),
            Instruction.machine().Asm, Instruction.machine().Constraints, true);
        return Builder.CreateCall(Asm,
                                  {Base, Data(First), Data(Second),
                                   Builder.getInt32(Instruction.scratchWord())},
                                  kWritebackResult);
      }
      auto *ResultType = llvm::StructType::get(
          *Ctx, {ValueType, ValueType, Builder.getInt64Ty()});
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(
              ResultType, {Builder.getInt64Ty(), Builder.getInt32Ty()}, false),
          Instruction.machine().Asm, Instruction.machine().Constraints, true);
      auto *Result = Builder.CreateCall(
          Asm, {Base, Builder.getInt32(Instruction.scratchWord())},
          kWritebackResult);
      for (unsigned I = 0; I != kPairValues; ++I) {
        auto *Value = Builder.CreateExtractValue(Result, {I});
        PendingIntrinsicOutputs[I] =
            Instruction.isVector()
                ? Builder.CreateBitCast(
                      Value, Builder.getIntNTy(kAddressMemoryVectorBits))
                : Value;
      }
      auto *Updated = Builder.CreateExtractValue(Result, {kPairBaseIndex});
      PendingIntrinsicOutputs[kPairBaseIndex] = Updated;
      PendingIntrinsicCount = intrinsicOutputCount(IC);
      return Updated;
    }
    if (Instruction.isVector()) {
      auto *VectorType = llvm::FixedVectorType::get(
          Builder.getInt64Ty(),
          kAddressMemoryVectorBytes / kAddressMemoryPointerBytes);
      if (!Instruction.isLoad()) {
        auto *Data = getVar(Op.Inputs[kWritebackDataOperand + 1], Builder);
        if (!Data->getType()->isIntegerTy(kAddressMemoryVectorBits))
          llvm::report_fatal_error(kWritebackMalformed);
        auto *Asm = llvm::InlineAsm::get(
            llvm::FunctionType::get(
                Builder.getInt64Ty(),
                {Builder.getInt64Ty(), VectorType, Builder.getInt32Ty()},
                false),
            Instruction.machine().Asm, Instruction.machine().Constraints, true);
        return Builder.CreateCall(Asm,
                                  {Base,
                                   Builder.CreateBitCast(Data, VectorType),
                                   Builder.getInt32(Instruction.scratchWord())},
                                  kWritebackResult);
      }
      auto *ResultType =
          llvm::StructType::get(*Ctx, {VectorType, Builder.getInt64Ty()});
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(
              ResultType, {Builder.getInt64Ty(), Builder.getInt32Ty()}, false),
          Instruction.machine().Asm, Instruction.machine().Constraints, true);
      auto *Result = Builder.CreateCall(
          Asm, {Base, Builder.getInt32(Instruction.scratchWord())},
          kWritebackResult);
      PendingIntrinsicOutputs[kWritebackValueIndex] = Builder.CreateBitCast(
          Builder.CreateExtractValue(Result, {kWritebackValueIndex}),
          Builder.getIntNTy(kAddressMemoryVectorBits));
      auto *Updated = Builder.CreateExtractValue(Result, {kWritebackBaseIndex});
      PendingIntrinsicOutputs[kWritebackBaseIndex] = Updated;
      PendingIntrinsicCount = intrinsicOutputCount(IC);
      return Updated;
    }
    if (!Instruction.isLoad()) {
      auto *Data = getVar(Op.Inputs[kWritebackDataOperand + 1], Builder);
      if (Data->getType()->isPointerTy())
        Data = Builder.CreatePtrToInt(Data, Builder.getInt64Ty());
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(Builder.getInt64Ty(),
                                  {Builder.getInt64Ty(), Builder.getInt64Ty(),
                                   Builder.getInt32Ty()},
                                  false),
          Instruction.machine().Asm, Instruction.machine().Constraints, true);
      return Builder.CreateCall(
          Asm, {Base, Data, Builder.getInt32(Instruction.scratchWord())},
          kWritebackResult);
    }
    auto *ResultType = llvm::StructType::get(
        *Ctx, {Builder.getInt64Ty(), Builder.getInt64Ty()});
    auto *Asm = llvm::InlineAsm::get(
        llvm::FunctionType::get(
            ResultType, {Builder.getInt64Ty(), Builder.getInt32Ty()}, false),
        Instruction.machine().Asm, Instruction.machine().Constraints, true);
    auto *Result = Builder.CreateCall(
        Asm, {Base, Builder.getInt32(Instruction.scratchWord())},
        kWritebackResult);
    auto *PairType = Builder.getIntNTy(kWritebackPairBits);
    return Builder.CreateOr(
        Builder.CreateZExt(
            Builder.CreateExtractValue(Result, {kWritebackValueIndex}),
            PairType),
        Builder.CreateShl(Builder.CreateZExt(Builder.CreateExtractValue(
                                                 Result, {kWritebackBaseIndex}),
                                             PairType),
                          kAddressMemoryPointerBits));
  }

  if (isAArch64PAuthLoadIntrinsic(IC)) {
    if (!aarch64PAuthLoadMedShapeIsValid(Op))
      llvm::report_fatal_error(kPAuthLoadMalformed);
    const auto Instruction =
        *aarch64PAuthLoadInstruction(Op.Inputs[2].ConstVal);
    llvm::Value *Base = getVar(Op.Inputs[1], Builder);
    if (Base->getType()->isPointerTy())
      Base = Builder.CreatePtrToInt(Base, Builder.getInt64Ty());
    auto *ResultType = llvm::StructType::get(
        *Ctx, {Builder.getInt64Ty(), Builder.getInt64Ty()});
    auto *Asm = llvm::InlineAsm::get(
        llvm::FunctionType::get(
            ResultType, {Builder.getInt64Ty(), Builder.getInt32Ty()}, false),
        Instruction.llvmAsm(), Instruction.llvmConstraints(),
        /*hasSideEffects=*/true);
    llvm::Value *Result = Builder.CreateCall(
        Asm, {Base, Builder.getInt32(Instruction.scratchWord())},
        kPAuthLoadResult);
    auto *PairType = Builder.getIntNTy(kPAuthLoadPairBits);
    return Builder.CreateOr(
        Builder.CreateZExt(
            Builder.CreateExtractValue(Result, {kPAuthLoadValueIndex}),
            PairType),
        Builder.CreateShl(Builder.CreateZExt(Builder.CreateExtractValue(
                                                 Result, {kPAuthLoadBaseIndex}),
                                             PairType),
                          kPAuthLoadPointerBits));
  }

  if (const auto Auth = aarch64PAuthExtendedOperation(IC)) {
    if (!aarch64PAuthMedShapeIsValid(Op))
      llvm::report_fatal_error(kAArch64PAuthMalformedOperation);
    llvm::SmallVector<llvm::Value *, 3> Args;
    for (unsigned Index = 1; Index < Op.NumInputs; ++Index) {
      llvm::Value *Value = getVar(Op.Inputs[Index], Builder);
      if (Value->getType()->isPointerTy())
        Value = Builder.CreatePtrToInt(Value, Builder.getInt64Ty());
      Args.push_back(Value);
    }
    auto *Asm = llvm::InlineAsm::get(
        llvm::FunctionType::get(Builder.getInt64Ty(),
                                llvm::SmallVector<llvm::Type *, 4>(
                                    Auth->operandCount(), Builder.getInt64Ty()),
                                false),
        Auth->llvmAsm(), Auth->llvmConstraints(), /*hasSideEffects=*/true);
    return Builder.CreateCall(Asm, Args, kAArch64PAuthResultName);
  }

  if (const auto Operation = aarch64CPAOperation(IC)) {
    if (!aarch64CPAMedShapeIsValid(Op))
      llvm::report_fatal_error(kAArch64CPAMalformedOperation);
    llvm::SmallVector<llvm::Value *, 3> Args;
    llvm::SmallVector<llvm::Type *, 3> Types;
    for (unsigned Index = 1; Index < Op.NumInputs; ++Index) {
      llvm::Value *Value = getVar(Op.Inputs[Index], Builder);
      if (Value->getType()->isPointerTy())
        Value = Builder.CreatePtrToInt(Value, Builder.getInt64Ty());
      Args.push_back(Value);
      Types.push_back(Builder.getInt64Ty());
    }
    auto *Asm = llvm::InlineAsm::get(
        llvm::FunctionType::get(Builder.getInt64Ty(), Types, false),
        Operation->MachineAsm, Operation->llvmConstraints(),
        /*hasSideEffects=*/true);
    return Builder.CreateCall(Asm, Args, kAArch64CPAResultName);
  }

  if (const auto Auth = aarch64PAuthOperation(IC)) {
    if (!aarch64PAuthMedShapeIsValid(Op))
      llvm::report_fatal_error(kAArch64PAuthMalformedOperation);
    llvm::SmallVector<llvm::Value *, 2> Args;
    llvm::SmallVector<llvm::Type *, 2> Types;
    for (unsigned I = 1; I < Op.NumInputs; ++I) {
      llvm::Value *V = getVar(Op.Inputs[I], Builder);
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, Builder.getInt64Ty());
      Args.push_back(V);
      Types.push_back(Builder.getInt64Ty());
    }
    // The tied output is the original pointer. In particular, AUT's poisoned
    // result on failure is observable, unlike llvm.ptrauth.auth's trap
    // contract.
    auto *IA = llvm::InlineAsm::get(
        llvm::FunctionType::get(Builder.getInt64Ty(), Types, false),
        Auth->llvmAsm(), Auth->llvmConstraints(), /*hasSideEffects=*/true);
    return Builder.CreateCall(IA, Args, kAArch64PAuthResultName);
  }
  if (IC == I::A64_AuthBranch) {
    if (!aarch64PAuthMedShapeIsValid(Op))
      llvm::report_fatal_error(kAArch64PAuthMalformedBranch);
    auto integer = [&](const MedVar &V) {
      llvm::Value *Value = getVar(V, Builder);
      return Value->getType()->isPointerTy()
                 ? Builder.CreatePtrToInt(Value, Builder.getInt64Ty())
                 : Value;
    };
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::ptrauth_auth);
    auto *Authenticated = Builder.CreateCall(
        Fn,
        {integer(Op.Inputs[1]), Builder.getInt32(Op.Inputs[2].ConstVal),
         integer(Op.Inputs[3])},
        kAArch64PAuthTargetName);
    auto *Use = llvm::InlineAsm::get(
        llvm::FunctionType::get(Builder.getVoidTy(), {Builder.getInt64Ty()},
                                false),
        kAArch64AuthenticatedTargetUseAsm, kAArch64PAuthTargetUseConstraints,
        true);
    Builder.CreateCall(Use, {Authenticated});
    return Authenticated;
  }

  auto getObservableValue = [&](uint8_t InputIndex) -> llvm::Value * {
    if (InputIndex >= Op.NumInputs)
      return llvm::ConstantInt::get(llvm::Type::getInt64Ty(*Ctx), 0);
    if (llvm::Value *Code =
            tryResolveCodeIdentityOperand(Op.Inputs[InputIndex], Builder))
      return Code;
    return getVar(Op.Inputs[InputIndex], Builder);
  };

  // An MRS, or a SYSL, the lift kept the field of reads its register.
  if (Op.Output.Size == 8 && Op.NumInputs == 2 && Op.Inputs[1].isConst()) {
    const std::string Asm = aarch64SystemInstructionAsm(
        IC, Op.Inputs[1].ConstVal, /*HasOutput=*/true, /*HasRegister=*/false);
    if (!Asm.empty())
      return Builder.CreateCall(
          llvm::InlineAsm::get(
              llvm::FunctionType::get(Builder.getInt64Ty(), false), Asm,
              "=r,~{memory}", /*hasSideEffects=*/true),
          {}, "system.register");
  }

  if (IC == I::A64_WspWrite && Op.Output.Size == 8 && Op.NumInputs >= 2) {
    llvm::Value *Value = getVar(Op.Inputs[1], Builder);
    if (!Value->getType()->isIntegerTy(32))
      Value = Builder.CreateZExtOrTrunc(Value, Builder.getInt32Ty());
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_wsp_write);
    Builder.CreateCall(Fn, {Value});
    return Builder.CreateZExt(Value, Builder.getInt64Ty(), "wsp.value");
  }

  if (IC == I::A64_WspZeroExtend && Op.Output.Size == 8) {
    auto *Read = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_wsp_read);
    llvm::Value *Value = Builder.CreateCall(Read, {}, "wsp.current");
    auto *Write = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_wsp_write);
    Builder.CreateCall(Write, {Value});
    return Builder.CreateZExt(Value, Builder.getInt64Ty(), "wsp.value");
  }

  if (IC == I::A64_SveScalarCount || IC == I::A64_SveVectorCount) {
    const auto Count = Op.NumInputs >= 2 && Op.Inputs[1].isConst()
                           ? aarch64_sve::decodeCount(Op.Inputs[1].ConstVal)
                           : std::nullopt;
    if (!Count || !Op.IntrinsicOutputs.empty() ||
        !Count->hasShape(IC == I::A64_SveVectorCount, Op.NumInputs - 1,
                         Op.Output.Size, Op.Inputs[1].Size,
                         Op.NumInputs == 3 ? Op.Inputs[2].Size : 0))
      llvm::report_fatal_error(aarch64_sve::kMalformedCount);
    aarch64_sve::requireFeature(
        Builder, Count->Form == aarch64_sve::CountForm::CounterPopulation
                     ? "+sme2"
                     : "+sve");
    auto *RegisterTy = Count->Narrow && Count->Unsigned ? Builder.getInt32Ty()
                                                        : Builder.getInt64Ty();
    llvm::SmallVector<llvm::Type *, 1> Types;
    llvm::SmallVector<llvm::Value *, 1> Args;
    std::string Constraints;
    if (Count->Vector) {
      Constraints = "~{z" + std::to_string(Count->reg()) + "}";
    } else {
      Constraints = "=r";
      if (Count->readsScalar()) {
        auto *Input = getVar(Op.Inputs[2], Builder);
        Args.push_back(Input->getType()->isPointerTy()
                           ? Builder.CreatePtrToInt(Input, RegisterTy)
                           : Builder.CreateZExtOrTrunc(Input, RegisterTy));
        Types.push_back(RegisterTy);
        Constraints += ",0";
      }
    }
    Constraints += ",~{memory}";
    llvm::Type *ResultTy = RegisterTy;
    if (Count->Vector)
      ResultTy = Builder.getVoidTy();
    auto *Type = llvm::FunctionType::get(ResultTy, Types, false);
    auto *Call = Builder.CreateCall(
        llvm::InlineAsm::get(Type, Count->assembly(), Constraints, true), Args);
    return RegisterTy->isIntegerTy(32)
               ? Builder.CreateZExt(Call, Builder.getInt64Ty())
               : Call;
  }

  if (aarch64_sve::vectorOperation(IC) && !aarch64VectorMedShapeIsValid(Op))
    llvm::report_fatal_error(aarch64_sve::kMalformedVector);
  auto scalableToState = [&](llvm::Value *Value, unsigned StateBytes,
                             llvm::StringRef Name) -> llvm::Value * {
    auto *StateTy = llvm::IntegerType::get(*Ctx, StateBytes * 8);
    auto *Slot = Builder.CreateAlloca(StateTy, nullptr, Name + ".slot");
    Slot->setAlignment(llvm::Align(16));
    Builder.CreateStore(llvm::ConstantInt::get(StateTy, 0), Slot)
        ->setAlignment(llvm::Align(16));
    Builder.CreateStore(Value, Slot)->setAlignment(llvm::Align(1));
    return Builder.CreateLoad(StateTy, Slot, Name + ".state");
  };
  auto stateToScalable = [&](llvm::Value *State, llvm::Type *ScalableTy,
                             llvm::StringRef Name) -> llvm::Value * {
    auto *Slot =
        Builder.CreateAlloca(State->getType(), nullptr, Name + ".slot");
    Slot->setAlignment(llvm::Align(16));
    Builder.CreateStore(State, Slot)->setAlignment(llvm::Align(16));
    return Builder.CreateLoad(ScalableTy, Slot, Name);
  };

  if (const auto CPA = aarch64_sve::cpaOperation(IC)) {
    const auto Roles = aarch64_sve::cpaRoles(CPA->Form);
    auto *VectorTy = llvm::ScalableVectorType::get(
        Builder.getInt64Ty(), aarch64_sve::kCPAMinimumLanes);
    std::vector<llvm::Type *> Types;
    std::vector<llvm::Value *> Args;
    const auto Operation = *aarch64_sve::vectorOperation(IC);
    for (unsigned I = 0; I != Roles.Count; ++I) {
      llvm::Type *Ty = Operation.consumesPredicate(I)
                           ? aarch64_sve::svboolType(*Ctx)
                           : VectorTy;
      Types.push_back(Ty);
      Args.push_back(stateToScalable(getVar(Op.Inputs[I + 1], Builder), Ty,
                                     aarch64_sve::kCPAInputName));
    }
    auto *Type = llvm::FunctionType::get(VectorTy, Types, false);
    auto *Asm =
        llvm::InlineAsm::get(Type, CPA->MachineAsm, CPA->Constraints, true);
    auto *Result = Builder.CreateCall(Asm, Args, aarch64_sve::kCPAValueName);
    return scalableToState(Result, aarch64_sve::kVectorStorageBytes,
                           aarch64_sve::kCPAValueName);
  }

  if (const auto Prefix = aarch64_sve::prefixOperation(IC)) {
    using namespace aarch64_sve;
    auto *VectorTy =
        llvm::ScalableVectorType::get(Builder.getInt64Ty(), kCPAMinimumLanes);
    auto *PredicateTy =
        llvm::ScalableVectorType::get(Builder.getInt1Ty(), kCPAMinimumLanes);
    auto Input = [&](unsigned Index, llvm::Type *Type) {
      return stateToScalable(getVar(Op.Inputs[Index + 1], Builder), Type,
                             kPrefixInputName);
    };
    auto *Predicate = fromSVBool(
        Builder, Input(kPrefixPredicateInput, svboolType(*Ctx)), PredicateTy);
    auto *Source = Input(kPrefixSourceInput, VectorTy);
    auto *Inactive = Prefix->Form == PrefixForm::Merging
                         ? Input(kPrefixMergeInput, VectorTy)
                         : llvm::Constant::getNullValue(VectorTy);
    auto *Result =
        Builder.CreateSelect(Predicate, Source, Inactive, kPrefixResultName);
    return scalableToState(Result, kVectorStorageBytes, kPrefixResultName);
  }

  if (IC == I::A64_SvePtrue) {
    if (!aarch64PtrueMedShapeIsValid(Op))
      llvm::report_fatal_error(aarch64_sve::kMalformedPtrue);
    const unsigned ElemBytes = Op.Inputs[2].ConstVal;
    auto *PredTy = llvm::ScalableVectorType::get(
        llvm::Type::getInt1Ty(*Ctx),
        aarch64_sve::kMinimumPredicateLanes / ElemBytes);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_sve_ptrue, {PredTy});
    llvm::Value *Pattern = Builder.getInt32(Op.Inputs[1].ConstVal);
    llvm::Value *Pred = Builder.CreateCall(Fn, {Pattern}, "svptrue");
    return scalableToState(aarch64_sve::toSVBool(Builder, Pred), a64reg::PSize,
                           "sve.pred");
  }

  if (IC == I::A64_SveDup && Op.Output.Size == a64reg::ZSize &&
      Op.NumInputs >= 3) {
    unsigned ElemBytes = Op.Inputs[2].ConstVal;
    auto *ElemTy = llvm::IntegerType::get(*Ctx, ElemBytes * 8);
    auto *VecTy = llvm::ScalableVectorType::get(ElemTy, 16 / ElemBytes);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_sve_dup_x, {VecTy});
    llvm::Value *Scalar = getVar(Op.Inputs[1], Builder);
    if (Scalar->getType() != ElemTy)
      Scalar = Builder.CreateZExtOrTrunc(Scalar, ElemTy);
    llvm::Value *Vec = Builder.CreateCall(Fn, {Scalar}, "svdup");
    return scalableToState(Vec, a64reg::ZSize, "sve.vector");
  }

  if (IC == I::A64_SveIndex && Op.Output.Size == a64reg::ZSize &&
      Op.NumInputs >= 4) {
    unsigned ElemBytes = Op.Inputs[3].ConstVal;
    auto *ElemTy = llvm::IntegerType::get(*Ctx, ElemBytes * 8);
    auto *VecTy = llvm::ScalableVectorType::get(ElemTy, 16 / ElemBytes);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_sve_index, {VecTy});
    llvm::Value *Start = getVar(Op.Inputs[1], Builder);
    llvm::Value *Step = getVar(Op.Inputs[2], Builder);
    if (Start->getType() != ElemTy)
      Start = Builder.CreateZExtOrTrunc(Start, ElemTy);
    if (Step->getType() != ElemTy)
      Step = Builder.CreateZExtOrTrunc(Step, ElemTy);
    llvm::Value *Vec = Builder.CreateCall(Fn, {Start, Step}, "svindex");
    return scalableToState(Vec, a64reg::ZSize, "sve.vector");
  }

  if (IC == I::A64_SveLastb && Op.Output.Size > 0 && Op.NumInputs >= 4) {
    unsigned ElemBytes = Op.Inputs[3].ConstVal;
    auto *ElemTy = llvm::IntegerType::get(*Ctx, ElemBytes * 8);
    auto *PredTy = llvm::ScalableVectorType::get(llvm::Type::getInt1Ty(*Ctx),
                                                 16 / ElemBytes);
    auto *VecTy = llvm::ScalableVectorType::get(ElemTy, 16 / ElemBytes);
    llvm::Value *PredState = getVar(Op.Inputs[1], Builder);
    llvm::Value *VecState = getVar(Op.Inputs[2], Builder);
    llvm::Value *Pred = stateToScalable(
        PredState, aarch64_sve::svboolType(*Ctx), "sve.pred.value");
    Pred = aarch64_sve::fromSVBool(Builder, Pred, PredTy);
    llvm::Value *Vec = stateToScalable(VecState, VecTy, "sve.vector.value");
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_sve_lastb, {VecTy});
    llvm::Value *Last = Builder.CreateCall(Fn, {Pred, Vec}, "svlastb");
    auto *OutTy = sizeToType(Op.Output.Size);
    return Last->getType() == OutTy ? Last
                                    : Builder.CreateZExtOrTrunc(Last, OutTy);
  }

  if (IC == I::A64_SmeCntsb) {
    aarch64_sve::requireFeature(Builder, "+sme");
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_sme_cntsd);
    return Builder.CreateShl(Builder.CreateCall(Fn), 3, "svl.bytes");
  }

  const bool IsSVECount = IC == I::A64_SveCntb || IC == I::A64_SveCnth ||
                          IC == I::A64_SveCntw || IC == I::A64_SveCntd;
  if (IsSVECount && Op.Output.Size > 0 && Op.NumInputs >= 2) {
    aarch64_sve::requireFeature(Builder, "+sve");
    llvm::Intrinsic::ID LLVMID = llvm::Intrinsic::aarch64_sve_cntb;
    if (IC == I::A64_SveCnth)
      LLVMID = llvm::Intrinsic::aarch64_sve_cnth;
    else if (IC == I::A64_SveCntw)
      LLVMID = llvm::Intrinsic::aarch64_sve_cntw;
    else if (IC == I::A64_SveCntd)
      LLVMID = llvm::Intrinsic::aarch64_sve_cntd;
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, LLVMID);
    llvm::Value *Pattern = getVar(Op.Inputs[1], Builder);
    Pattern = Pattern->getType()->isIntegerTy(32)
                  ? Pattern
                  : Builder.CreateZExtOrTrunc(Pattern, Builder.getInt32Ty());
    llvm::Value *Count = Builder.CreateCall(Fn, {Pattern}, "svcnt");
    auto *OutTy = sizeToType(Op.Output.Size);
    return Count->getType() == OutTy ? Count
                                     : Builder.CreateZExtOrTrunc(Count, OutTy);
  }

  if (IC == I::A64_LsuiAtomic) {
    if (!aarch64LSUIMedShapeIsValid(Op))
      throw std::invalid_argument(AArch64LSUI::Malformed);
    const AArch64LSUI Form{static_cast<uint32_t>(Op.Inputs[3].ConstVal)};
    if (Form.base() == 31)
      throw std::invalid_argument(AArch64LSUI::UnsupportedSP);
    // An ordinary atomicrmw would lose the access regime. Keep the
    // instruction, but still resolve the base to the same rebuilt object
    // used by neighboring atomics, loads and stores.
    auto *Ty = sizeToType(Form.bytes());
    auto *Address =
        resolveAtomicMemoryPtr(Op.Inputs[2], Form.bytes(), Ty, Builder);
    const auto Value = [&](unsigned Index) {
      auto *V = getVar(Op.Inputs[Index], Builder);
      return V->getType()->isPointerTy() ? Builder.CreatePtrToInt(V, Ty)
                                         : Builder.CreateZExtOrTrunc(V, Ty);
    };
    llvm::SmallVector<llvm::Value *, 3> Args{Value(1), Address};
    llvm::SmallVector<llvm::Type *, 3> Types{Ty, Address->getType()};
    if (Form.tied()) {
      Args.push_back(Value(4));
      Types.push_back(Ty);
    }
    auto *Type = llvm::FunctionType::get(
        Form.discard() ? Builder.getVoidTy() : Ty, Types, false);
    const char *Constraints = Form.tied()      ? "=r,0,r,r,~{memory}"
                              : Form.discard() ? "r,r,~{memory}"
                                               : "=r,r,r,~{memory}";
    return Builder.CreateCall(
        llvm::InlineAsm::get(Type, Form.assembly(false), Constraints, true),
        Args, Form.discard() ? "" : "lsui.old");
  }

  const bool IsScalarAtomicRMW =
      IC == I::A64_AtomicAnd || IC == I::A64_AtomicOr ||
      IC == I::A64_AtomicXor || IC == I::A64_AtomicSmax ||
      IC == I::A64_AtomicSmin || IC == I::A64_AtomicUmax ||
      IC == I::A64_AtomicUmin;
  if (IsScalarAtomicRMW) {
    if (Op.NumInputs < 5 ||
        (Op.Output.Size != 1 && Op.Output.Size != 2 && Op.Output.Size != 4 &&
         Op.Output.Size != 8) ||
        !Op.Inputs[3].isConst() || Op.Inputs[3].ConstVal != Op.Output.Size ||
        !Op.Inputs[4].isConst() ||
        Op.Inputs[4].ConstVal != aarch64AtomicOrder(Op.MemoryOrdering))
      llvm::report_fatal_error("malformed scalar LSE atomic RMW");

    llvm::AtomicOrdering Ordering = llvm::AtomicOrdering::Monotonic;
    switch (Op.MemoryOrdering) {
    case NdMemoryOrdering::Relaxed:
      break;
    case NdMemoryOrdering::Acquire:
      Ordering = llvm::AtomicOrdering::Acquire;
      break;
    case NdMemoryOrdering::Release:
      Ordering = llvm::AtomicOrdering::Release;
      break;
    case NdMemoryOrdering::AcquireRelease:
      Ordering = llvm::AtomicOrdering::AcquireRelease;
      break;
    case NdMemoryOrdering::SequentiallyConsistent:
      Ordering = llvm::AtomicOrdering::SequentiallyConsistent;
      break;
    case NdMemoryOrdering::None:
      llvm::report_fatal_error("scalar LSE atomic RMW requires ordering");
    }

    llvm::AtomicRMWInst::BinOp AtomicOp = llvm::AtomicRMWInst::And;
    if (IC == I::A64_AtomicOr)
      AtomicOp = llvm::AtomicRMWInst::Or;
    else if (IC == I::A64_AtomicXor)
      AtomicOp = llvm::AtomicRMWInst::Xor;
    else if (IC == I::A64_AtomicSmax)
      AtomicOp = llvm::AtomicRMWInst::Max;
    else if (IC == I::A64_AtomicSmin)
      AtomicOp = llvm::AtomicRMWInst::Min;
    else if (IC == I::A64_AtomicUmax)
      AtomicOp = llvm::AtomicRMWInst::UMax;
    else if (IC == I::A64_AtomicUmin)
      AtomicOp = llvm::AtomicRMWInst::UMin;

    llvm::Type *ValueTy = sizeToType(Op.Output.Size);
    llvm::Value *Operand = getObservableValue(1);
    if (Operand->getType() != ValueTy)
      Operand =
          Builder.CreateIntCast(Operand, ValueTy, false, "atomic_rmw_operand");
    if (IC == I::A64_AtomicAnd)
      Operand = Builder.CreateNot(Operand, "ldclr.mask");

    // The address commonly reaches an LSE instruction through ADRP+ADD copies
    // and a loop PHI.  Resolve that MedIR identity before materializing the
    // LLVM value, matching the generic ATOMIC_ADD/ATOMIC_XCHG path.  Otherwise
    // a low relocatable-object .data/.bss VA folds to inttoptr while adjacent
    // LOAD/STORE operations use the rebuilt global, splitting one atomic
    // object into two unrelated locations after relinking.
    llvm::Value *Address =
        resolveAtomicMemoryPtr(Op.Inputs[2], Op.Output.Size, ValueTy, Builder);
    return Builder.CreateAtomicRMW(AtomicOp, Address, Operand,
                                   llvm::MaybeAlign(Op.Output.Size), Ordering);
  }

  if (IC == I::A64_Pacga) {
    if (!aarch64PAuthMedShapeIsValid(Op))
      llvm::report_fatal_error(kAArch64PAuthMalformedOperation);
    auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
    auto coerceI64 = [&](llvm::Value *Value) {
      if (Value->getType()->isPointerTy())
        return Builder.CreatePtrToInt(Value, I64Ty);
      return Value->getType() == I64Ty
                 ? Value
                 : Builder.CreateZExtOrTrunc(Value, I64Ty);
    };
    llvm::Value *Value = coerceI64(getVar(Op.Inputs[1], Builder));
    llvm::Value *Discriminator = coerceI64(getVar(Op.Inputs[2], Builder));
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::ptrauth_sign_generic);
    return Builder.CreateCall(Fn, {Value, Discriminator},
                              kAArch64PAuthResultName);
  }

  // Exclusive instructions can receive an ADRP+ADD-derived MedIR value for a
  // relocatable .data/.bss address.  Resolve that identity to the rebuilt
  // writable global before emitting the target intrinsic; materializing the
  // folded object-file VA as inttoptr would make the exclusive access refer to
  // a different object than ordinary LOAD/STORE operations after relinking.
  const bool IsExclusiveLoad = IC == I::A64_Ldxr || IC == I::A64_Ldaxr ||
                               IC == I::A64_Ldxp || IC == I::A64_Ldaxp;
  if (IsExclusiveLoad && Op.Output.Size > 0 && Op.NumInputs >= 3) {
    const unsigned Bytes = Op.Inputs[2].isConst()
                               ? static_cast<unsigned>(Op.Inputs[2].ConstVal)
                               : Op.Output.Size;
    if (Bytes != 1 && Bytes != 2 && Bytes != 4 && Bytes != 8 && Bytes != 16)
      return nullptr;

    auto *OutTy = sizeToType(Op.Output.Size);
    auto *AccessTy = llvm::IntegerType::get(*Ctx, Bytes * 8);
    llvm::Value *Address =
        resolveAtomicMemoryPtr(Op.Inputs[1], Bytes, AccessTy, Builder);
    const bool Acquire = IC == I::A64_Ldaxr || IC == I::A64_Ldaxp;
    const bool Pair = IC == I::A64_Ldxp || IC == I::A64_Ldaxp;
    if (Pair && Bytes == 16) {
      auto IID = Acquire ? llvm::Intrinsic::aarch64_ldaxp
                         : llvm::Intrinsic::aarch64_ldxp;
      auto *I128Ty = llvm::IntegerType::get(*Ctx, 128);
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID);
      auto *Result = Builder.CreateCall(Fn, {Address}, "ldxp");
      llvm::Value *Lo = Builder.CreateExtractValue(Result, {0}, "ldxp.lo");
      llvm::Value *Hi = Builder.CreateExtractValue(Result, {1}, "ldxp.hi");
      llvm::Value *Packed = Builder.CreateOr(
          Builder.CreateZExt(Lo, I128Ty),
          Builder.CreateShl(Builder.CreateZExt(Hi, I128Ty), 64), "ldxp.pair");
      return Packed->getType() == OutTy
                 ? Packed
                 : Builder.CreateZExtOrTrunc(Packed, OutTy);
    }

    auto IID = Acquire ? llvm::Intrinsic::aarch64_ldaxr
                       : llvm::Intrinsic::aarch64_ldxr;
    auto *Fn =
        llvm::Intrinsic::getOrInsertDeclaration(Mod, IID, {Address->getType()});
    auto *Call = Builder.CreateCall(Fn, {Address}, "ldxr");
    Call->addParamAttr(
        0, llvm::Attribute::get(*Ctx, llvm::Attribute::ElementType, AccessTy));
    llvm::Value *Result = Builder.CreateTruncOrBitCast(Call, AccessTy);
    return Result->getType() == OutTy
               ? Result
               : Builder.CreateZExtOrTrunc(Result, OutTy);
  }

  const bool IsExclusiveStore = IC == I::A64_Stxr || IC == I::A64_Stlxr ||
                                IC == I::A64_Stxp || IC == I::A64_Stlxp;
  if (IsExclusiveStore && Op.Output.Size > 0 && Op.NumInputs >= 4) {
    const unsigned Bytes = Op.Inputs[3].isConst()
                               ? static_cast<unsigned>(Op.Inputs[3].ConstVal)
                               : Op.Inputs[1].Size;
    if (Bytes != 1 && Bytes != 2 && Bytes != 4 && Bytes != 8 && Bytes != 16)
      return nullptr;

    llvm::Value *Value = getObservableValue(1);
    auto *AccessTy = llvm::IntegerType::get(*Ctx, Bytes * 8);
    llvm::Value *Address =
        resolveAtomicMemoryPtr(Op.Inputs[2], Bytes, AccessTy, Builder);
    const bool Release = IC == I::A64_Stlxr || IC == I::A64_Stlxp;
    const bool Pair = IC == I::A64_Stxp || IC == I::A64_Stlxp;
    llvm::Value *Status = nullptr;
    if (Pair && Bytes == 16) {
      auto IID = Release ? llvm::Intrinsic::aarch64_stlxp
                         : llvm::Intrinsic::aarch64_stxp;
      auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
      auto *I128Ty = llvm::IntegerType::get(*Ctx, 128);
      if (Value->getType()->isPointerTy())
        Value = Builder.CreatePtrToInt(Value, I128Ty);
      else if (Value->getType() != I128Ty)
        Value = Builder.CreateZExtOrTrunc(Value, I128Ty);
      llvm::Value *Lo = Builder.CreateTrunc(Value, I64Ty);
      llvm::Value *Hi =
          Builder.CreateTrunc(Builder.CreateLShr(Value, 64), I64Ty);
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID);
      Status = Builder.CreateCall(Fn, {Lo, Hi, Address}, "stxp");
    } else {
      auto IID = Release ? llvm::Intrinsic::aarch64_stlxr
                         : llvm::Intrinsic::aarch64_stxr;
      auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
      if (Value->getType()->isPointerTy())
        Value = Builder.CreatePtrToInt(Value, AccessTy);
      else if (Value->getType() != AccessTy)
        Value = Builder.CreateZExtOrTrunc(Value, AccessTy);
      Value = Builder.CreateZExtOrBitCast(Value, I64Ty);
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID,
                                                         {Address->getType()});
      auto *Call = Builder.CreateCall(Fn, {Value, Address}, "stxr");
      Call->addParamAttr(1, llvm::Attribute::get(
                                *Ctx, llvm::Attribute::ElementType, AccessTy));
      Status = Call;
    }

    auto *OutTy = sizeToType(Op.Output.Size);
    return Status->getType() == OutTy
               ? Status
               : Builder.CreateZExtOrTrunc(Status, OutTy);
  }

  if ((IC == I::Addg || IC == I::Subg) && Op.Output.Size > 0 &&
      Op.NumInputs >= 4 && Op.Inputs[2].isConst() && Op.Inputs[3].isConst()) {
    const uint64_t AddressOffset = Op.Inputs[2].ConstVal;
    const uint64_t TagOffset = Op.Inputs[3].ConstVal;
    if (AddressOffset > 1008 || AddressOffset % 16 != 0 || TagOffset > 15)
      return nullptr;

    auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
    auto *PtrTy = llvm::PointerType::getUnqual(*Ctx);
    auto *OutTy = sizeToType(Op.Output.Size);
    llvm::Value *Source = getVar(Op.Inputs[1], Builder);
    if (Source->getType()->isPointerTy())
      Source = Builder.CreatePtrToInt(Source, I64Ty);
    else if (Source->getType() != I64Ty)
      Source = Builder.CreateZExtOrTrunc(Source, I64Ty);
    llvm::Value *Pointer = Builder.CreateIntToPtr(Source, PtrTy);
    llvm::Value *Result = nullptr;

    if (IC == I::Addg) {
      Pointer = Builder.CreateGEP(llvm::Type::getInt8Ty(*Ctx), Pointer,
                                  llvm::ConstantInt::get(I64Ty, AddressOffset),
                                  "addg.address");
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
          Mod, llvm::Intrinsic::aarch64_addg);
      Result = Builder.CreateCall(
          Fn, {Pointer, llvm::ConstantInt::get(I64Ty, TagOffset)}, "mte.addg");
    } else {
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
          Mod, llvm::Intrinsic::aarch64_subg);
      Result = Builder.CreateCall(Fn,
                                  {Pointer,
                                   llvm::ConstantInt::get(I64Ty, AddressOffset),
                                   llvm::ConstantInt::get(I64Ty, TagOffset)},
                                  "mte.subg");
    }

    if (OutTy->isPointerTy())
      return Result;
    Result = Builder.CreatePtrToInt(Result, I64Ty);
    return Result->getType() == OutTy
               ? Result
               : Builder.CreateZExtOrTrunc(Result, OutTy);
  }

  if (IC == I::Ldgm) {
    if (Op.Output.Size != 8 || Op.NumInputs != 2 || Op.Inputs[1].Size != 8)
      throw std::invalid_argument(aarch64_mte::BadAccess);
    constexpr auto *Tag = aarch64_mte::operation(I::Ldgm);
    auto *I64 = Builder.getInt64Ty();
    auto *Address = getVar(Op.Inputs[1], Builder);
    if (Address->getType()->isPointerTy())
      Address = Builder.CreatePtrToInt(Address, I64);
    auto *Ty = llvm::FunctionType::get(I64, {I64}, false);
    auto *Asm =
        llvm::InlineAsm::get(Ty, Tag->MachineAsm, Tag->constraints(), true);
    return Builder.CreateCall(Asm, {Address}, "mte.ldgm");
  }

  if (IC == I::Irg && Op.NumInputs == 1 && Op.Output.Size == 8) {
    auto *Type = llvm::FunctionType::get(Builder.getInt64Ty(), false);
    auto *Asm = llvm::InlineAsm::get(Type, aarch64_mte::RandomTagAsm,
                                     aarch64_mte::RandomTagConstraints, true);
    return Builder.CreateCall(Asm, {}, "mte.tag");
  }

  if (IC == I::Ldg || IC == I::Irg) {
    if (Op.Output.Size != 8 || Op.NumInputs != 3 || Op.Inputs[1].Size != 8 ||
        Op.Inputs[2].Size != 8)
      throw std::invalid_argument(aarch64_mte::BadAccess);
    auto *PtrTy = llvm::PointerType::getUnqual(*Ctx);
    auto asPointer = [&](const MedVar &Input) -> llvm::Value * {
      llvm::Value *Value = getVar(Input, Builder);
      if (Value->getType()->isPointerTy())
        return Value;
      return Builder.CreateIntToPtr(Value, PtrTy);
    };
    llvm::Value *ResultAddress = asPointer(Op.Inputs[1]);
    llvm::Value *Second;
    if (IC == I::Irg) {
      Second = getVar(Op.Inputs[2], Builder);
      if (Second->getType()->isPointerTy())
        Second = Builder.CreatePtrToInt(Second, Builder.getInt64Ty());
    } else {
      Second = asPointer(Op.Inputs[2]);
    }
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, IC == I::Irg ? llvm::Intrinsic::aarch64_irg
                          : llvm::Intrinsic::aarch64_ldg);
    llvm::Value *Result = Builder.CreateCall(
        Fn, {ResultAddress, Second}, IC == I::Irg ? "mte.irg" : "mte.ldg");
    auto *OutTy = sizeToType(Op.Output.Size);
    if (OutTy->isPointerTy())
      return Result;
    Result = Builder.CreatePtrToInt(Result, llvm::Type::getInt64Ty(*Ctx));
    return Result->getType() == OutTy
               ? Result
               : Builder.CreateZExtOrTrunc(Result, OutTy);
  }

  if ((IC == I::A64_Rcwcasp || IC == I::A64_Rcwcaspa ||
       IC == I::A64_Rcwcaspal || IC == I::A64_Rcwcaspl ||
       IC == I::A64_Rcwscasp || IC == I::A64_Rcwscaspa ||
       IC == I::A64_Rcwscaspal || IC == I::A64_Rcwscaspl) &&
      Op.Output.Size == 16 && Op.NumInputs >= 4) {
    auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
    auto *I128Ty = llvm::IntegerType::get(*Ctx, 128);
    auto coerceI128 = [&](llvm::Value *V) -> llvm::Value * {
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, I64Ty);
      return V->getType() == I128Ty ? V : Builder.CreateZExtOrTrunc(V, I128Ty);
    };
    auto lowHalf = [&](llvm::Value *V) {
      return Builder.CreateTrunc(V, I64Ty);
    };
    auto highHalf = [&](llvm::Value *V) {
      return Builder.CreateTrunc(Builder.CreateLShr(V, 64), I64Ty);
    };

    llvm::Value *Expected = coerceI128(getObservableValue(1));
    llvm::Value *Desired = coerceI128(getObservableValue(2));
    llvm::Value *Address =
        resolveAtomicMemoryPtr(Op.Inputs[3], 16, I128Ty, Builder);

    auto *ResultTy = llvm::StructType::get(*Ctx, {I64Ty, I64Ty});
    auto *AsmTy = llvm::FunctionType::get(
        ResultTy, {I64Ty, I64Ty, Address->getType(), I64Ty, I64Ty}, false);
    std::string Asm =
        std::string(intrinsicAsmMnemonic(IC)) + " x0, x1, x2, x3, [x4]";
    auto *IA = llvm::InlineAsm::get(
        AsmTy, Asm, "={x0},={x1},{x2},{x3},{x4},0,1,~{memory},~{cc}", true);
    llvm::Value *Pair =
        Builder.CreateCall(IA,
                           {lowHalf(Desired), highHalf(Desired), Address,
                            lowHalf(Expected), highHalf(Expected)},
                           "rcwcasp");
    llvm::Value *OldLo = Builder.CreateExtractValue(Pair, {0}, "rcwcasp.lo");
    llvm::Value *OldHi = Builder.CreateExtractValue(Pair, {1}, "rcwcasp.hi");
    return Builder.CreateOr(
        Builder.CreateZExt(OldLo, I128Ty),
        Builder.CreateShl(Builder.CreateZExt(OldHi, I128Ty), 64),
        "rcwcasp.old");
  }

  const bool IsLdclrp = IC == I::A64_Ldclrp || IC == I::A64_Ldclrpa ||
                        IC == I::A64_Ldclrpal || IC == I::A64_Ldclrpl;
  const bool IsLdsetp = IC == I::A64_Ldsetp || IC == I::A64_Ldsetpa ||
                        IC == I::A64_Ldsetpal || IC == I::A64_Ldsetpl;
  if ((IsLdclrp || IsLdsetp) && Op.Output.Size == 16 && Op.NumInputs >= 3) {
    auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
    auto *I128Ty = llvm::IntegerType::get(*Ctx, 128);
    auto coerceI128 = [&](llvm::Value *V) -> llvm::Value * {
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, I64Ty);
      return V->getType() == I128Ty ? V : Builder.CreateZExtOrTrunc(V, I128Ty);
    };

    llvm::Value *Mask = coerceI128(getObservableValue(1));
    llvm::Value *Address =
        resolveAtomicMemoryPtr(Op.Inputs[2], 16, I128Ty, Builder);

    llvm::AtomicOrdering Ordering = llvm::AtomicOrdering::Monotonic;
    if (IC == I::A64_Ldclrpa || IC == I::A64_Ldsetpa)
      Ordering = llvm::AtomicOrdering::Acquire;
    else if (IC == I::A64_Ldclrpal || IC == I::A64_Ldsetpal)
      Ordering = llvm::AtomicOrdering::AcquireRelease;
    else if (IC == I::A64_Ldclrpl || IC == I::A64_Ldsetpl)
      Ordering = llvm::AtomicOrdering::Release;

    auto AtomicOp =
        IsLdsetp ? llvm::AtomicRMWInst::Or : llvm::AtomicRMWInst::And;
    llvm::Value *Operand = IsLdsetp ? Mask : Builder.CreateNot(Mask);
    return Builder.CreateAtomicRMW(AtomicOp, Address, Operand,
                                   llvm::MaybeAlign(16), Ordering);
  }

  if (IC == I::A64_MopsCpyFP && Op.Output.Size > 0 && Op.NumInputs >= 4) {
    auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
    auto coerceI64 = [&](llvm::Value *V) -> llvm::Value * {
      if (V->getType()->isPointerTy())
        return Builder.CreatePtrToInt(V, I64Ty);
      if (V->getType() == I64Ty)
        return V;
      return Builder.CreateZExtOrTrunc(V, I64Ty);
    };

    llvm::Value *Dst = coerceI64(getVar(Op.Inputs[1], Builder));
    llvm::Value *Src = coerceI64(getVar(Op.Inputs[2], Builder));
    llvm::Value *Count = coerceI64(getVar(Op.Inputs[3], Builder));
    auto *ResultTy = llvm::StructType::get(*Ctx, {I64Ty, I64Ty, I64Ty, I64Ty});
    auto *AsmTy =
        llvm::FunctionType::get(ResultTy, {I64Ty, I64Ty, I64Ty}, false);
    auto *IA =
        llvm::InlineAsm::get(AsmTy, "cpyfp [$0]!, [$1]!, $2!\n\tmrs $3, nzcv",
                             "=r,=r,=r,=r,0,1,2,~{memory},~{cc}", true);
    auto *Result = Builder.CreateCall(IA, {Dst, Src, Count}, "mops.cpyfp");
    auto *DstOut = Builder.CreateExtractValue(Result, {0}, "mops.dst");
    auto *SrcOut = Builder.CreateExtractValue(Result, {1}, "mops.src");
    auto *CountOut = Builder.CreateExtractValue(Result, {2}, "mops.count");
    auto *NzcvOut = Builder.CreateExtractValue(Result, {3}, "mops.nzcv");
    PendingIntrinsicOutputs[0] = DstOut;
    PendingIntrinsicOutputs[1] = SrcOut;
    PendingIntrinsicOutputs[2] = CountOut;
    PendingIntrinsicOutputs[3] = NzcvOut;
    PendingIntrinsicCount = 4;

    auto *OutTy = sizeToType(Op.Output.Size);
    return DstOut->getType() == OutTy
               ? DstOut
               : Builder.CreateZExtOrTrunc(DstOut, OutTy);
  }

  if ((IC == I::A64_MopsSetP || IC == I::A64_MopsSetPN ||
       IC == I::A64_MopsSetPT || IC == I::A64_MopsSetPTN) &&
      Op.Output.Size > 0 && Op.NumInputs >= 4) {
    auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
    auto coerceI64 = [&](llvm::Value *V) -> llvm::Value * {
      if (V->getType()->isPointerTy())
        return Builder.CreatePtrToInt(V, I64Ty);
      if (V->getType() == I64Ty)
        return V;
      return Builder.CreateZExtOrTrunc(V, I64Ty);
    };

    llvm::Value *Dst = coerceI64(getVar(Op.Inputs[1], Builder));
    llvm::Value *Count = coerceI64(getVar(Op.Inputs[2], Builder));
    llvm::Value *Fill = coerceI64(getVar(Op.Inputs[3], Builder));
    auto *ResultTy = llvm::StructType::get(*Ctx, {I64Ty, I64Ty, I64Ty});
    auto *AsmTy =
        llvm::FunctionType::get(ResultTy, {I64Ty, I64Ty, I64Ty}, false);
    std::string Asm = std::string(intrinsicAsmMnemonic(IC)) +
                      " [$0]!, $1!, $3\n\tmrs $2, nzcv";
    auto *IA = llvm::InlineAsm::get(AsmTy, Asm,
                                    "=r,=r,=r,r,0,1,~{memory},~{cc}", true);
    // Clang's +r lowering places untied inputs before the tied destination and
    // count inputs: fill, old destination, old count.
    auto *Result = Builder.CreateCall(IA, {Fill, Dst, Count}, "mops.setp");
    auto *DstOut = Builder.CreateExtractValue(Result, {0}, "mops.dst");
    auto *CountOut = Builder.CreateExtractValue(Result, {1}, "mops.count");
    auto *NzcvOut = Builder.CreateExtractValue(Result, {2}, "mops.nzcv");
    PendingIntrinsicOutputs[0] = DstOut;
    PendingIntrinsicOutputs[1] = CountOut;
    PendingIntrinsicOutputs[2] = NzcvOut;
    PendingIntrinsicCount = 3;

    auto *OutTy = sizeToType(Op.Output.Size);
    return DstOut->getType() == OutTy
               ? DstOut
               : Builder.CreateZExtOrTrunc(DstOut, OutTy);
  }

  if ((IC == I::A64_GetFPSR || IC == I::A64_GetFPCR) && Op.Output.Size > 0) {
    llvm::Intrinsic::ID IID = IC == I::A64_GetFPSR
                                  ? llvm::Intrinsic::aarch64_get_fpsr
                                  : llvm::Intrinsic::aarch64_get_fpcr;
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID);
    llvm::Value *R =
        Builder.CreateCall(Fn, {}, IC == I::A64_GetFPSR ? "fpsr" : "fpcr");
    auto *OutTy = sizeToType(Op.Output.Size);
    return (R->getType() == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
  }

  if (IC == I::A64_Frinti && Op.Output.Size > 0 && Op.NumInputs >= 3 &&
      Op.Inputs[2].isConst()) {
    unsigned ElemBytes = static_cast<unsigned>(Op.Inputs[2].ConstVal);
    llvm::Type *FloatTy = nullptr;
    switch (ElemBytes) {
    case 2:
      FloatTy = llvm::Type::getHalfTy(*Ctx);
      break;
    case 4:
      FloatTy = llvm::Type::getFloatTy(*Ctx);
      break;
    case 8:
      FloatTy = llvm::Type::getDoubleTy(*Ctx);
      break;
    default:
      return nullptr;
    }

    auto *BitsTy = llvm::IntegerType::get(*Ctx, ElemBytes * 8);
    llvm::Value *Lane = getVar(Op.Inputs[1], Builder);
    if (Lane->getType()->isPointerTy())
      Lane = Builder.CreatePtrToInt(Lane, BitsTy);
    else if (Lane->getType()->isFloatingPointTy())
      Lane = Builder.CreateBitCast(Lane, BitsTy);
    if (Lane->getType() != BitsTy)
      Lane = Builder.CreateZExtOrTrunc(Lane, BitsTy);

    llvm::Value *FPValue = Builder.CreateBitCast(Lane, FloatTy);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::experimental_constrained_nearbyint, {FloatTy});
    llvm::Value *Rounded = Builder.CreateConstrainedFPCall(
        Fn, {FPValue}, "frinti", llvm::RoundingMode::Dynamic,
        llvm::fp::ebIgnore);
    llvm::Value *Result = Builder.CreateBitCast(Rounded, BitsTy);
    auto *OutTy = sizeToType(Op.Output.Size);
    return Result->getType() == OutTy
               ? Result
               : Builder.CreateZExtOrTrunc(Result, OutTy);
  }

  // Scalar FP16 fixed-point conversions have a single architectural rounding
  // step.  Expanding them into separate conversion and multiply operations can
  // overflow in half precision or double-round through a wider FP type.  Keep
  // the exact instruction in the generated AArch64 code instead.
  if ((IC == I::A64_ScvtfFixed || IC == I::A64_UcvtfFixed ||
       IC == I::A64_FcvtzsFixed || IC == I::A64_FcvtzuFixed) &&
      Op.Output.Size > 0 && Op.NumInputs >= 3) {
    bool IntToFP = (IC == I::A64_ScvtfFixed || IC == I::A64_UcvtfFixed);
    bool IsUnsigned = (IC == I::A64_UcvtfFixed || IC == I::A64_FcvtzuFixed);
    const MedVar &Imm = Op.Inputs[2];
    if (!Imm.isConst())
      return nullptr;

    unsigned FBits = static_cast<unsigned>(Imm.ConstVal);
    unsigned GprBytes = IntToFP ? Op.Inputs[1].Size : Op.Output.Size;
    unsigned FpBytes = IntToFP ? Op.Output.Size : Op.Inputs[1].Size;
    if (FpBytes != 2 || (GprBytes != 4 && GprBytes != 8) || FBits == 0 ||
        FBits > GprBytes * 8)
      return nullptr;

    auto *OutTy = sizeToType(Op.Output.Size);
    auto *GprTy = llvm::IntegerType::get(*Ctx, GprBytes * 8);
    auto *I16Ty = llvm::Type::getInt16Ty(*Ctx);
    auto *HalfTy = llvm::Type::getHalfTy(*Ctx);
    auto coerceInteger = [&](llvm::Value *V,
                             llvm::IntegerType *Ty) -> llvm::Value * {
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, Ty);
      if (V->getType()->isFloatingPointTy()) {
        auto *BitsTy = llvm::IntegerType::get(
            *Ctx, V->getType()->getPrimitiveSizeInBits());
        V = Builder.CreateBitCast(V, BitsTy);
      }
      return (V->getType() == Ty) ? V : Builder.CreateZExtOrTrunc(V, Ty);
    };

    auto *Scale = llvm::ConstantInt::get(llvm::Type::getInt32Ty(*Ctx), FBits);
    if (IntToFP) {
      llvm::Intrinsic::ID IID = IsUnsigned
                                    ? llvm::Intrinsic::aarch64_ucvtf_fixed
                                    : llvm::Intrinsic::aarch64_scvtf_fixed;
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID, {GprTy});
      llvm::Value *Src = coerceInteger(getVar(Op.Inputs[1], Builder), GprTy);
      llvm::Value *R = Builder.CreateCall(
          Fn, {Src, Scale}, IsUnsigned ? "ucvtf.fixed" : "scvtf.fixed");
      R = Builder.CreateBitCast(R, I16Ty);
      return (R->getType() == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
    }

    llvm::Intrinsic::ID IID = IsUnsigned
                                  ? llvm::Intrinsic::aarch64_fcvtzu_fixed
                                  : llvm::Intrinsic::aarch64_fcvtzs_fixed;
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID, {GprTy});
    llvm::Value *Bits = coerceInteger(getVar(Op.Inputs[1], Builder), I16Ty);
    llvm::Value *Src = Builder.CreateBitCast(Bits, HalfTy);
    llvm::Value *R = Builder.CreateCall(
        Fn, {Src, Scale}, IsUnsigned ? "fcvtzu.fixed" : "fcvtzs.fixed");
    return (R->getType() == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
  }

  if (IC == I::A64_Rbit && Op.Output.Size > 0) {
    auto *OutTy = sizeToType(Op.Output.Size);
    if (Op.NumInputs >= 2) {
      auto *Src = getVar(Op.Inputs[1], Builder);
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
          Mod, llvm::Intrinsic::bitreverse, {Src->getType()});
      llvm::Value *R = Builder.CreateCall(Fn, {Src}, "rbit");
      if (R->getType() != OutTy)
        R = Builder.CreateZExtOrTrunc(R, OutTy);
      return R;
    }
    return llvm::ConstantInt::get(OutTy, 0);
  }

  if (IC == I::A64_Crc32b || IC == I::A64_Crc32h || IC == I::A64_Crc32w ||
      IC == I::A64_Crc32x || IC == I::A64_Crc32cb || IC == I::A64_Crc32ch ||
      IC == I::A64_Crc32cw || IC == I::A64_Crc32cx) {
    if (Op.NumInputs < 3)
      return nullptr;
    auto *AccRaw = getVar(Op.Inputs[1], Builder);
    auto *SrcRaw = getVar(Op.Inputs[2], Builder);
    auto *I32Ty = llvm::Type::getInt32Ty(*Ctx);
    auto *Acc = Builder.CreateTrunc(AccRaw, I32Ty);

    llvm::Intrinsic::ID IID;
    llvm::Type *SrcTy;
    bool IsCastanea = (IC == I::A64_Crc32cb || IC == I::A64_Crc32ch ||
                       IC == I::A64_Crc32cw || IC == I::A64_Crc32cx);
    if (IC == I::A64_Crc32b || IC == I::A64_Crc32cb) {
      IID = IsCastanea ? llvm::Intrinsic::aarch64_crc32cb
                       : llvm::Intrinsic::aarch64_crc32b;
      SrcTy = I32Ty;
    } else if (IC == I::A64_Crc32h || IC == I::A64_Crc32ch) {
      IID = IsCastanea ? llvm::Intrinsic::aarch64_crc32ch
                       : llvm::Intrinsic::aarch64_crc32h;
      SrcTy = I32Ty;
    } else if (IC == I::A64_Crc32w || IC == I::A64_Crc32cw) {
      IID = IsCastanea ? llvm::Intrinsic::aarch64_crc32cw
                       : llvm::Intrinsic::aarch64_crc32w;
      SrcTy = I32Ty;
    } else {
      IID = IsCastanea ? llvm::Intrinsic::aarch64_crc32cx
                       : llvm::Intrinsic::aarch64_crc32x;
      SrcTy = llvm::Type::getInt64Ty(*Ctx);
    }

    llvm::Value *Src;
    if (SrcTy == SrcRaw->getType())
      Src = SrcRaw;
    else if (SrcTy->getPrimitiveSizeInBits() >
             SrcRaw->getType()->getPrimitiveSizeInBits())
      Src = Builder.CreateZExt(SrcRaw, SrcTy);
    else
      Src = Builder.CreateTrunc(SrcRaw, SrcTy);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID);
    auto *CR = Builder.CreateCall(Fn, {Acc, Src}, "crc32");
    auto *OutTy = sizeToType(Op.Output.Size);
    return Builder.CreateZExtOrBitCast(CR, OutTy);
  }

  // Scalar / 64-bit-lane saturating add & subtract (SQADD/SQSUB/UQADD/UQSUB).
  // The lifter handles small vector lanes with a manual clamp but routes the
  // scalar (b/h/s/d) and 64-bit-lane (.2d) forms here, where a manual clamp
  // would need unrepresentable i128 signed bounds.  Lower to the matching LLVM
  // saturating intrinsic so codegen emits the real sqadd/uqadd/sqsub/uqsub and
  // the recompiled code matches the original bit-for-bit under Unicorn.
  {
    llvm::Intrinsic::ID IID = llvm::Intrinsic::not_intrinsic;
    switch (IC) {
    case I::A64Sqadd:
      IID = llvm::Intrinsic::sadd_sat;
      break;
    case I::A64Uqadd:
      IID = llvm::Intrinsic::uadd_sat;
      break;
    case I::A64Sqsub:
      IID = llvm::Intrinsic::ssub_sat;
      break;
    case I::A64Uqsub:
      IID = llvm::Intrinsic::usub_sat;
      break;
    default:
      break;
    }
    if (IID != llvm::Intrinsic::not_intrinsic && Op.Output.Size > 0 &&
        Op.NumInputs >= 3) {
      auto *OutTy = sizeToType(Op.Output.Size);
      auto *Ty = llvm::IntegerType::get(*Ctx, Op.Output.Size * 8);
      auto coerce = [&](const MedVar &In) -> llvm::Value * {
        llvm::Value *V = getVar(In, Builder);
        if (V->getType()->isPointerTy())
          V = Builder.CreatePtrToInt(V, Ty);
        return Builder.CreateZExtOrTrunc(V, Ty);
      };
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID, {Ty});
      llvm::Value *R =
          Builder.CreateCall(Fn, {coerce(Op.Inputs[1]), coerce(Op.Inputs[2])});
      return (R->getType() == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
    }
  }

  // NEON saturating / rounding variable shifts (SQSHL/UQSHL/SQSHLU/SQRSHL/
  // UQRSHL/SRSHL/URSHL).  All lower to a (data, per-lane shift vector) AArch64
  // intrinsic; the immediate forms pass a splat shift vector, except SQSHLU,
  // which passes its immediate for the shift vector to splat here.  Inputs:
  // {data, shiftVec or immConst, elemSizeConst}.
  {
    llvm::Intrinsic::ID IID = llvm::Intrinsic::not_intrinsic;
    switch (IC) {
    case I::A64_Sqshl:
      IID = llvm::Intrinsic::aarch64_neon_sqshl;
      break;
    case I::A64_Uqshl:
      IID = llvm::Intrinsic::aarch64_neon_uqshl;
      break;
    case I::A64_Sqshlu:
      IID = llvm::Intrinsic::aarch64_neon_sqshlu;
      break;
    case I::A64_Sqrshl:
      IID = llvm::Intrinsic::aarch64_neon_sqrshl;
      break;
    case I::A64_Uqrshl:
      IID = llvm::Intrinsic::aarch64_neon_uqrshl;
      break;
    case I::A64_Srshl:
      IID = llvm::Intrinsic::aarch64_neon_srshl;
      break;
    case I::A64_Urshl:
      IID = llvm::Intrinsic::aarch64_neon_urshl;
      break;
    default:
      break;
    }
    if (IID != llvm::Intrinsic::not_intrinsic && Op.Output.Size > 0 &&
        Op.NumInputs >= 4) {
      auto *OutTy = sizeToType(Op.Output.Size);
      const MedVar &Last = Op.Inputs[Op.NumInputs - 1];
      unsigned ElemSz =
          Last.isConst() ? static_cast<unsigned>(Last.ConstVal) : 4;
      unsigned Bytes = Op.Output.Size;
      unsigned NLanes = ElemSz ? Bytes / ElemSz : 0;
      if (NLanes < 1 || NLanes * ElemSz != Bytes)
        return llvm::ConstantInt::get(OutTy, 0);
      auto *ElemTy = llvm::IntegerType::get(*Ctx, ElemSz * 8);
      auto *VecTy = llvm::FixedVectorType::get(ElemTy, NLanes);
      auto *IntTy = llvm::IntegerType::get(*Ctx, Bytes * 8);
      auto toVec = [&](const MedVar &In) -> llvm::Value * {
        llvm::Value *V = getVar(In, Builder);
        if (V->getType()->isPointerTy())
          V = Builder.CreatePtrToInt(V, IntTy);
        if (V->getType() != IntTy)
          V = (V->getType()->getPrimitiveSizeInBits() == Bytes * 8)
                  ? Builder.CreateBitCast(V, IntTy)
                  : Builder.CreateZExtOrTrunc(V, IntTy);
        return Builder.CreateBitCast(V, VecTy);
      };
      llvm::Value *Shift = nullptr;
      if (IC == I::A64_Sqshlu) {
        if (!Op.Inputs[2].isConst())
          llvm::report_fatal_error("SQSHLU shift is not an immediate");
        Shift = llvm::ConstantVector::getSplat(
            llvm::ElementCount::getFixed(NLanes),
            llvm::ConstantInt::get(ElemTy, Op.Inputs[2].ConstVal));
      } else {
        Shift = toVec(Op.Inputs[2]);
      }
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID, {VecTy});
      llvm::Value *R = Builder.CreateCall(Fn, {toVec(Op.Inputs[1]), Shift});
      R = Builder.CreateBitCast(R, IntTy);
      return (IntTy == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
    }
  }

  // NEON narrowing saturating shift-right by immediate (SQSHRN/SQRSHRN/UQSHRN/
  // SQSHRUN/SQRSHRUN/UQRSHRN).  Lower to the AArch64 intrinsic taking the wide
  // vector and an i32 immediate, yielding the narrow vector.  Inputs:
  // {wideData(16 bytes), immConst, narrowElemSizeConst}.
  {
    llvm::Intrinsic::ID IID = llvm::Intrinsic::not_intrinsic;
    switch (IC) {
    case I::A64_Sqshrn:
      IID = llvm::Intrinsic::aarch64_neon_sqshrn;
      break;
    case I::A64_Sqrshrn:
      IID = llvm::Intrinsic::aarch64_neon_sqrshrn;
      break;
    case I::A64_Uqshrn:
      IID = llvm::Intrinsic::aarch64_neon_uqshrn;
      break;
    case I::A64_Sqshrun:
      IID = llvm::Intrinsic::aarch64_neon_sqshrun;
      break;
    case I::A64_Sqrshrun:
      IID = llvm::Intrinsic::aarch64_neon_sqrshrun;
      break;
    case I::A64_Uqrshrn:
      IID = llvm::Intrinsic::aarch64_neon_uqrshrn;
      break;
    default:
      break;
    }
    if (IID != llvm::Intrinsic::not_intrinsic && Op.Output.Size > 0 &&
        Op.NumInputs >= 4) {
      auto *OutTy = sizeToType(Op.Output.Size);
      unsigned Imm = Op.Inputs[2].isConst()
                         ? static_cast<unsigned>(Op.Inputs[2].ConstVal)
                         : 0;
      unsigned NarrowSz = Op.Inputs[3].isConst()
                              ? static_cast<unsigned>(Op.Inputs[3].ConstVal)
                              : 2;
      unsigned WideSz = NarrowSz * 2;
      unsigned NLanes =
          WideSz ? 16u / WideSz : 0; // wide source is a Q register
      if (NLanes < 1)
        return llvm::ConstantInt::get(OutTy, 0);
      auto *WideVecTy = llvm::FixedVectorType::get(
          llvm::IntegerType::get(*Ctx, WideSz * 8), NLanes);
      auto *NarrowVecTy = llvm::FixedVectorType::get(
          llvm::IntegerType::get(*Ctx, NarrowSz * 8), NLanes);
      auto *WideIntTy = llvm::IntegerType::get(*Ctx, 128);
      llvm::Value *W = getVar(Op.Inputs[1], Builder);
      if (W->getType()->isPointerTy())
        W = Builder.CreatePtrToInt(W, WideIntTy);
      if (W->getType() != WideIntTy)
        W = (W->getType()->getPrimitiveSizeInBits() == 128)
                ? Builder.CreateBitCast(W, WideIntTy)
                : Builder.CreateZExtOrTrunc(W, WideIntTy);
      auto *WVec = Builder.CreateBitCast(W, WideVecTy);
      auto *Fn =
          llvm::Intrinsic::getOrInsertDeclaration(Mod, IID, {NarrowVecTy});
      llvm::Value *R = Builder.CreateCall(
          Fn,
          {WVec, llvm::ConstantInt::get(llvm::Type::getInt32Ty(*Ctx), Imm)});
      auto *NarrowIntTy = llvm::IntegerType::get(*Ctx, NLanes * NarrowSz * 8);
      R = Builder.CreateBitCast(R, NarrowIntTy);
      return (NarrowIntTy == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
    }
  }

  // PMULL/PMULL2 — polynomial (carry-less) multiply long.  p8 multiplies eight
  // i8 pairs to <8 x i16> (@llvm.aarch64.neon.pmull); p64 multiplies two i64 to
  // a 128-bit result (@llvm.aarch64.neon.pmull64).  The element width is the
  // trailing constant input (1 = p8, 8 = p64); the 64-bit lane selection ("2"
  // form) was already applied in the lifter.
  if (IC == I::A64_Pmull && Op.Output.Size == 16 && Op.NumInputs >= 4) {
    auto *OutTy = sizeToType(Op.Output.Size);
    const MedVar &Last = Op.Inputs[Op.NumInputs - 1];
    unsigned ElemSz = Last.isConst() ? static_cast<unsigned>(Last.ConstVal) : 1;
    auto *I128Ty = llvm::IntegerType::get(*Ctx, 128);
    if (ElemSz == 8) {
      auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
      auto *A = Builder.CreateZExtOrTrunc(getVar(Op.Inputs[1], Builder), I64Ty);
      auto *B = Builder.CreateZExtOrTrunc(getVar(Op.Inputs[2], Builder), I64Ty);
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
          Mod, llvm::Intrinsic::aarch64_neon_pmull64);
      llvm::Value *R = Builder.CreateCall(Fn, {A, B}, "pmull64");
      R = Builder.CreateBitCast(R, I128Ty);
      return (I128Ty == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
    }
    auto *V8I8 = llvm::FixedVectorType::get(llvm::Type::getInt8Ty(*Ctx), 8);
    auto *V8I16 = llvm::FixedVectorType::get(llvm::Type::getInt16Ty(*Ctx), 8);
    auto *I64Ty = llvm::Type::getInt64Ty(*Ctx);
    auto toV8I8 = [&](const MedVar &In) -> llvm::Value * {
      llvm::Value *V = getVar(In, Builder);
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, I64Ty);
      V = Builder.CreateZExtOrTrunc(V, I64Ty);
      return Builder.CreateBitCast(V, V8I8);
    };
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_neon_pmull, {V8I16});
    llvm::Value *R = Builder.CreateCall(
        Fn, {toV8I8(Op.Inputs[1]), toV8I8(Op.Inputs[2])}, "pmull");
    R = Builder.CreateBitCast(R, I128Ty);
    return (I128Ty == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
  }

  // PMUL — polynomial (carry-less) multiply, same element width, per-byte
  // (i8 lanes, `.8b`/`.16b`).  GF(2)[x] multiply, NOT ordinary integer
  // multiply; map to @llvm.aarch64.neon.pmul (the SVE2 group had lifted it as
  // INT_MULT).
  if (IC == I::A64_Pmul && Op.Output.Size > 0 && Op.NumInputs >= 3) {
    auto *OutTy = sizeToType(Op.Output.Size);
    unsigned NLanes = Op.Output.Size; // 8 (.8b) or 16 (.16b)
    auto *VecTy =
        llvm::FixedVectorType::get(llvm::Type::getInt8Ty(*Ctx), NLanes);
    auto *IntTy = llvm::IntegerType::get(*Ctx, NLanes * 8);
    auto toVec = [&](const MedVar &In) -> llvm::Value * {
      llvm::Value *V = getVar(In, Builder);
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, IntTy);
      if (V->getType() != IntTy)
        V = (V->getType()->getPrimitiveSizeInBits() == NLanes * 8)
                ? Builder.CreateBitCast(V, IntTy)
                : Builder.CreateZExtOrTrunc(V, IntTy);
      return Builder.CreateBitCast(V, VecTy);
    };
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_neon_pmul, {VecTy});
    llvm::Value *R = Builder.CreateCall(
        Fn, {toVec(Op.Inputs[1]), toVec(Op.Inputs[2])}, "pmul");
    R = Builder.CreateBitCast(R, IntTy);
    return (IntTy == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
  }

  // BFMMLA treats its 128-bit operands as four f32 accumulators and two
  // matrices of eight bfloat16 elements.  A scalar floating multiply-add loses
  // three result lanes and interprets the source bits with the wrong format.
  if (IC == I::A64_Bfmmla && Op.Output.Size == 16 && Op.NumInputs >= 4) {
    auto *OutTy = sizeToType(Op.Output.Size);
    auto *I128Ty = llvm::IntegerType::get(*Ctx, 128);
    auto *V4F32Ty = llvm::FixedVectorType::get(llvm::Type::getFloatTy(*Ctx), 4);
    auto *V8BF16Ty =
        llvm::FixedVectorType::get(llvm::Type::getBFloatTy(*Ctx), 8);
    auto toI128 = [&](const MedVar &In) -> llvm::Value * {
      llvm::Value *V = getVar(In, Builder);
      if (V->getType()->isPointerTy())
        V = Builder.CreatePtrToInt(V, I128Ty);
      if (V->getType() == I128Ty)
        return V;
      if (V->getType()->getPrimitiveSizeInBits() == 128)
        return Builder.CreateBitCast(V, I128Ty);
      return Builder.CreateZExtOrTrunc(V, I128Ty);
    };

    llvm::Value *Acc = Builder.CreateBitCast(toI128(Op.Inputs[1]), V4F32Ty);
    llvm::Value *A = Builder.CreateBitCast(toI128(Op.Inputs[2]), V8BF16Ty);
    llvm::Value *B = Builder.CreateBitCast(toI128(Op.Inputs[3]), V8BF16Ty);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_neon_bfmmla);
    llvm::Value *R = Builder.CreateCall(Fn, {Acc, A, B}, "bfmmla");
    R = Builder.CreateBitCast(R, I128Ty);
    return (I128Ty == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
  }

  // NEON reciprocal / reciprocal-sqrt estimate & step and FEAT_FAMINMAX.
  // The estimates are
  // architecturally-defined approximations that cannot be expressed as plain FP
  // ops; lower to the matching AArch64 NEON intrinsic so codegen emits the real
  // frecpe/frecps/frsqrte/frsqrts (and urecpe/ursqrte) instruction and the
  // recompiled code runs bit-identically under Unicorn (keep the binary
  // instruction; do NOT approximate with a true divide).  The float element
  // width (f32/f64) is passed by the lifter as a trailing constant; the
  // unsigned integer estimates always operate on u32 lanes.
  {
    llvm::Intrinsic::ID IID = llvm::Intrinsic::not_intrinsic;
    bool Binary = false;
    bool IsFloat = true;
    switch (IC) {
    case I::A64_Frecpe:
      IID = llvm::Intrinsic::aarch64_neon_frecpe;
      break;
    case I::A64_Frecpx:
      IID = llvm::Intrinsic::aarch64_neon_frecpx;
      break;
    case I::A64_Frsqrte:
      IID = llvm::Intrinsic::aarch64_neon_frsqrte;
      break;
    case I::A64_Frecps:
      IID = llvm::Intrinsic::aarch64_neon_frecps;
      Binary = true;
      break;
    case I::A64_Frsqrts:
      IID = llvm::Intrinsic::aarch64_neon_frsqrts;
      Binary = true;
      break;
    case I::A64_Fmulx:
      IID = llvm::Intrinsic::aarch64_neon_fmulx;
      Binary = true;
      break;
    case I::A64_Famax:
      IID = llvm::Intrinsic::aarch64_neon_famax;
      Binary = true;
      break;
    case I::A64_Famin:
      IID = llvm::Intrinsic::aarch64_neon_famin;
      Binary = true;
      break;
    case I::A64_Urecpe:
      IID = llvm::Intrinsic::aarch64_neon_urecpe;
      IsFloat = false;
      break;
    case I::A64_Ursqrte:
      IID = llvm::Intrinsic::aarch64_neon_ursqrte;
      IsFloat = false;
      break;
    default:
      break;
    }
    if (IID != llvm::Intrinsic::not_intrinsic && Op.Output.Size > 0) {
      auto *OutTy = sizeToType(Op.Output.Size);
      unsigned Bytes = Op.Output.Size;
      unsigned ElemSz = 4;
      if (IsFloat && Op.NumInputs >= 1) {
        const MedVar &Last = Op.Inputs[Op.NumInputs - 1];
        if (Last.isConst() &&
            (Last.ConstVal == 2 || Last.ConstVal == 4 || Last.ConstVal == 8))
          ElemSz = static_cast<unsigned>(Last.ConstVal);
      }
      unsigned NLanes = ElemSz ? Bytes / ElemSz : 0;
      unsigned Needed = Binary ? 3u : 2u;
      if (NLanes < 1 || NLanes * ElemSz != Bytes || Op.NumInputs < Needed)
        return llvm::ConstantInt::get(OutTy, 0);
      llvm::Type *ElemTy =
          IsFloat ? (ElemSz == 8   ? (llvm::Type *)llvm::Type::getDoubleTy(*Ctx)
                     : ElemSz == 2 ? (llvm::Type *)llvm::Type::getHalfTy(*Ctx)
                                   : (llvm::Type *)llvm::Type::getFloatTy(*Ctx))
                  : (llvm::Type *)llvm::Type::getInt32Ty(*Ctx);
      llvm::Type *ValTy =
          (NLanes == 1)
              ? ElemTy
              : (llvm::Type *)llvm::FixedVectorType::get(ElemTy, NLanes);
      auto *IntTy = llvm::IntegerType::get(*Ctx, Bytes * 8);
      auto toVal = [&](const MedVar &In) -> llvm::Value * {
        llvm::Value *V = getVar(In, Builder);
        if (V->getType()->isPointerTy())
          V = Builder.CreatePtrToInt(V, IntTy);
        if (V->getType() != IntTy) {
          if (V->getType()->getPrimitiveSizeInBits() == Bytes * 8)
            V = Builder.CreateBitCast(V, IntTy);
          else
            V = Builder.CreateZExtOrTrunc(V, IntTy);
        }
        return Builder.CreateBitCast(V, ValTy);
      };
      llvm::SmallVector<llvm::Value *, 2> Args;
      Args.push_back(toVal(Op.Inputs[1]));
      if (Binary)
        Args.push_back(toVal(Op.Inputs[2]));
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID, {ValTy});
      llvm::Value *R = Builder.CreateCall(Fn, Args);
      auto *RInt = Builder.CreateBitCast(R, IntTy);
      if (IntTy == OutTy)
        return RInt;
      return Builder.CreateZExtOrTrunc(RInt, OutTy);
    }
  }

  // FJCVTZS (FEAT_JSCVT): JavaScript double->int32.  Map to the real
  // llvm.aarch64.fjcvtzs (returns i32) so codegen emits `fjcvtzs` and the
  // recompiled code wraps modulo-2^32 (and gives 0 for NaN/Inf) exactly like
  // hardware -- plain FPToSI would saturate instead.
  if (IC == I::A64_Fjcvtzs && Op.Output.Size > 0 && Op.NumInputs >= 2) {
    auto *OutTy = sizeToType(Op.Output.Size);
    auto *DblTy = llvm::Type::getDoubleTy(*Ctx);
    auto *I64 = llvm::Type::getInt64Ty(*Ctx);
    llvm::Value *In = getVar(Op.Inputs[1], Builder);
    if (In->getType()->isPointerTy())
      In = Builder.CreatePtrToInt(In, I64);
    if (In->getType() != DblTy) {
      if (In->getType()->getPrimitiveSizeInBits() != 64)
        In = Builder.CreateZExtOrTrunc(In, I64);
      In = Builder.CreateBitCast(In, DblTy);
    }
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_fjcvtzs);
    llvm::Value *R = Builder.CreateCall(Fn, {In}, "fjcvtzs"); // i32
    return Builder.CreateZExtOrTrunc(R, OutTy);
  }

  // FCVTXN: FP inexact narrowing f64->f32 with round-to-odd.  Scalar form (Sd,
  // 4-byte output) uses llvm.aarch64.sisd.fcvtxn (float<-double); the .2s
  // vector form (8-byte output) uses llvm.aarch64.neon.fcvtxn (<2 x float><-<2
  // x double>).  Round-to-odd differs from FLOAT_FLOAT2FLOAT (round-even) on
  // every inexact narrowing, so emit the real instruction.
  if (IC == I::A64_Fcvtxn && Op.Output.Size > 0 && Op.NumInputs >= 2) {
    auto *OutTy = sizeToType(Op.Output.Size);
    auto *I64 = llvm::Type::getInt64Ty(*Ctx);
    if (Op.Output.Size == 4) {
      auto *DblTy = llvm::Type::getDoubleTy(*Ctx);
      llvm::Value *In = getVar(Op.Inputs[1], Builder);
      if (In->getType()->isPointerTy())
        In = Builder.CreatePtrToInt(In, I64);
      if (In->getType() != DblTy) {
        if (In->getType()->getPrimitiveSizeInBits() != 64)
          In = Builder.CreateZExtOrTrunc(In, I64);
        In = Builder.CreateBitCast(In, DblTy);
      }
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
          Mod, llvm::Intrinsic::aarch64_sisd_fcvtxn);
      llvm::Value *R = Builder.CreateCall(Fn, {In}, "fcvtxn"); // float
      auto *RInt = Builder.CreateBitCast(R, llvm::Type::getInt32Ty(*Ctx));
      return Builder.CreateZExtOrTrunc(RInt, OutTy);
    }
    // Vector .2s <- .2d.
    auto *I128 = llvm::IntegerType::get(*Ctx, 128);
    auto *V2F64 = llvm::FixedVectorType::get(llvm::Type::getDoubleTy(*Ctx), 2);
    auto *V2F32 = llvm::FixedVectorType::get(llvm::Type::getFloatTy(*Ctx), 2);
    llvm::Value *In = getVar(Op.Inputs[1], Builder);
    if (In->getType()->isPointerTy())
      In = Builder.CreatePtrToInt(In, I128);
    if (In->getType() != I128) {
      if (In->getType()->getPrimitiveSizeInBits() == 128)
        In = Builder.CreateBitCast(In, I128);
      else
        In = Builder.CreateZExtOrTrunc(In, I128);
    }
    auto *InV = Builder.CreateBitCast(In, V2F64);
    auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(
        Mod, llvm::Intrinsic::aarch64_neon_fcvtxn, {V2F32, V2F64});
    llvm::Value *R = Builder.CreateCall(Fn, {InV}, "fcvtxn"); // <2 x float>
    auto *RInt = Builder.CreateBitCast(R, I64);
    return Builder.CreateZExtOrTrunc(RInt, OutTy);
  }

  // Crypto — AES / SHA1 / SHA256.  The placeholder lift used to emit a generic
  // x86 intrinsic with no AArch64 handler, folding the whole function to 0.
  // Lower each to the matching LLVM AArch64 crypto intrinsic so codegen emits
  // the real aese/aesmc/sha1c/sha256h... and the recompiled code runs bit-for-
  // bit under Unicorn.  Inputs[1..] are the sources in instruction order
  // (destructive ops pass the old Vd first); the crypto intrinsics are not
  // overloaded so they take fixed <16 x i8>/<4 x i32>/i32 operands.
  {
    auto *V16I8 = llvm::FixedVectorType::get(llvm::Type::getInt8Ty(*Ctx), 16);
    auto *V4I32 = llvm::FixedVectorType::get(llvm::Type::getInt32Ty(*Ctx), 4);
    auto *V2I64 = llvm::FixedVectorType::get(llvm::Type::getInt64Ty(*Ctx), 2);
    auto *I32 = llvm::Type::getInt32Ty(*Ctx);
    auto *I64 = llvm::Type::getInt64Ty(*Ctx);
    auto *I128 = llvm::IntegerType::get(*Ctx, 128);

    llvm::Intrinsic::ID IID = llvm::Intrinsic::not_intrinsic;
    llvm::SmallVector<llvm::Type *, 3> ArgTys;
    // SM3TT* carry a trailing i64 ImmArg (the Vm lane index) after the vectors.
    bool ImmTail = false;
    switch (IC) {
    case I::A64_Aese:
      IID = llvm::Intrinsic::aarch64_crypto_aese;
      ArgTys = {V16I8, V16I8};
      break;
    case I::A64_Aesd:
      IID = llvm::Intrinsic::aarch64_crypto_aesd;
      ArgTys = {V16I8, V16I8};
      break;
    case I::A64_Aesmc:
      IID = llvm::Intrinsic::aarch64_crypto_aesmc;
      ArgTys = {V16I8};
      break;
    case I::A64_Aesimc:
      IID = llvm::Intrinsic::aarch64_crypto_aesimc;
      ArgTys = {V16I8};
      break;
    case I::A64_Sha1c:
      IID = llvm::Intrinsic::aarch64_crypto_sha1c;
      ArgTys = {V4I32, I32, V4I32};
      break;
    case I::A64_Sha1p:
      IID = llvm::Intrinsic::aarch64_crypto_sha1p;
      ArgTys = {V4I32, I32, V4I32};
      break;
    case I::A64_Sha1m:
      IID = llvm::Intrinsic::aarch64_crypto_sha1m;
      ArgTys = {V4I32, I32, V4I32};
      break;
    case I::A64_Sha1h:
      IID = llvm::Intrinsic::aarch64_crypto_sha1h;
      ArgTys = {I32};
      break;
    case I::A64_Sha1su0:
      IID = llvm::Intrinsic::aarch64_crypto_sha1su0;
      ArgTys = {V4I32, V4I32, V4I32};
      break;
    case I::A64_Sha1su1:
      IID = llvm::Intrinsic::aarch64_crypto_sha1su1;
      ArgTys = {V4I32, V4I32};
      break;
    case I::A64_Sha256h:
      IID = llvm::Intrinsic::aarch64_crypto_sha256h;
      ArgTys = {V4I32, V4I32, V4I32};
      break;
    case I::A64_Sha256h2:
      IID = llvm::Intrinsic::aarch64_crypto_sha256h2;
      ArgTys = {V4I32, V4I32, V4I32};
      break;
    case I::A64_Sha256su0:
      IID = llvm::Intrinsic::aarch64_crypto_sha256su0;
      ArgTys = {V4I32, V4I32};
      break;
    case I::A64_Sha256su1:
      IID = llvm::Intrinsic::aarch64_crypto_sha256su1;
      ArgTys = {V4I32, V4I32, V4I32};
      break;
    // SHA512 / SM3 / SM4 (ARMv8.2).  SHA512 operates on <2 x i64>; SM3/SM4 on
    // <4 x i32>.  SM3TT* take a trailing i64 lane-index ImmArg.
    case I::A64_Sha512h:
      IID = llvm::Intrinsic::aarch64_crypto_sha512h;
      ArgTys = {V2I64, V2I64, V2I64};
      break;
    case I::A64_Sha512h2:
      IID = llvm::Intrinsic::aarch64_crypto_sha512h2;
      ArgTys = {V2I64, V2I64, V2I64};
      break;
    case I::A64_Sha512su0:
      IID = llvm::Intrinsic::aarch64_crypto_sha512su0;
      ArgTys = {V2I64, V2I64};
      break;
    case I::A64_Sha512su1:
      IID = llvm::Intrinsic::aarch64_crypto_sha512su1;
      ArgTys = {V2I64, V2I64, V2I64};
      break;
    case I::A64_Sm3partw1:
      IID = llvm::Intrinsic::aarch64_crypto_sm3partw1;
      ArgTys = {V4I32, V4I32, V4I32};
      break;
    case I::A64_Sm3partw2:
      IID = llvm::Intrinsic::aarch64_crypto_sm3partw2;
      ArgTys = {V4I32, V4I32, V4I32};
      break;
    case I::A64_Sm3ss1:
      IID = llvm::Intrinsic::aarch64_crypto_sm3ss1;
      ArgTys = {V4I32, V4I32, V4I32};
      break;
    case I::A64_Sm3tt1a:
      IID = llvm::Intrinsic::aarch64_crypto_sm3tt1a;
      ArgTys = {V4I32, V4I32, V4I32};
      ImmTail = true;
      break;
    case I::A64_Sm3tt1b:
      IID = llvm::Intrinsic::aarch64_crypto_sm3tt1b;
      ArgTys = {V4I32, V4I32, V4I32};
      ImmTail = true;
      break;
    case I::A64_Sm3tt2a:
      IID = llvm::Intrinsic::aarch64_crypto_sm3tt2a;
      ArgTys = {V4I32, V4I32, V4I32};
      ImmTail = true;
      break;
    case I::A64_Sm3tt2b:
      IID = llvm::Intrinsic::aarch64_crypto_sm3tt2b;
      ArgTys = {V4I32, V4I32, V4I32};
      ImmTail = true;
      break;
    case I::A64_Sm4e:
      IID = llvm::Intrinsic::aarch64_crypto_sm4e;
      ArgTys = {V4I32, V4I32};
      break;
    case I::A64_Sm4ekey:
      IID = llvm::Intrinsic::aarch64_crypto_sm4ekey;
      ArgTys = {V4I32, V4I32};
      break;
    default:
      break;
    }
    unsigned NeedIns = ArgTys.size() + 1 + (ImmTail ? 1u : 0u);
    if (IID != llvm::Intrinsic::not_intrinsic && Op.Output.Size > 0 &&
        Op.NumInputs >= NeedIns) {
      auto *OutTy = sizeToType(Op.Output.Size);
      auto coerce = [&](const MedVar &In, llvm::Type *Ty) -> llvm::Value * {
        llvm::Value *V = getVar(In, Builder);
        if (V->getType()->isPointerTy())
          V = Builder.CreatePtrToInt(V, I128);
        if (Ty->isIntegerTy())
          return Builder.CreateZExtOrTrunc(V, Ty);
        unsigned VBits = Ty->getPrimitiveSizeInBits();
        auto *IntTy = llvm::IntegerType::get(*Ctx, VBits);
        if (V->getType() != IntTy)
          V = (V->getType()->getPrimitiveSizeInBits() == VBits)
                  ? Builder.CreateBitCast(V, IntTy)
                  : Builder.CreateZExtOrTrunc(V, IntTy);
        return Builder.CreateBitCast(V, Ty);
      };
      llvm::SmallVector<llvm::Value *, 4> Args;
      for (size_t I = 0; I < ArgTys.size(); ++I)
        Args.push_back(coerce(Op.Inputs[I + 1], ArgTys[I]));
      if (ImmTail) {
        const MedVar &ImmIn = Op.Inputs[ArgTys.size() + 1];
        uint64_t Idx =
            ImmIn.isConst() ? static_cast<uint64_t>(ImmIn.ConstVal) : 0;
        Args.push_back(llvm::ConstantInt::get(I64, Idx));
      }
      auto *Fn = llvm::Intrinsic::getOrInsertDeclaration(Mod, IID);
      llvm::Value *R = Builder.CreateCall(Fn, Args);
      if (R->getType()->isVectorTy())
        R = Builder.CreateBitCast(
            R, llvm::IntegerType::get(*Ctx,
                                      R->getType()->getPrimitiveSizeInBits()));
      return (R->getType() == OutTy) ? R : Builder.CreateZExtOrTrunc(R, OutTy);
    }
  }

  return nullptr;
}

} // namespace neverd
