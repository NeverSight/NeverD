//===- LLVMCIntrinsicRenderARM.cpp - ARM inline-asm rendering ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ARM/AArch64-specific inline-assembly-to-C rendering: asm-mnemonic lookup
/// table and GCC __asm__ volatile / ACLE translation.
///
//===----------------------------------------------------------------------===//

#include "AArch64SystemRegister.h"
#include "AArch64TimedWait.h"

#include "neverd/backend/c/render/AArch64/AArch64AddressMemoryC.h"
#include "neverd/backend/c/render/AArch64/AArch64BreakC.h"
#include "neverd/backend/c/render/AArch64/AArch64CPAC.h"
#include "neverd/backend/c/render/AArch64/AArch64LinuxAlternativeC.h"
#include "neverd/backend/c/render/AArch64/AArch64MemoryTagC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/backend/c/render/AArch64/AArch64PAuthLoadC.h"
#include "neverd/backend/c/render/AArch64/AArch64PointerC.h"
#include "neverd/backend/c/render/AArch64/AArch64StructureMemoryC.h"
#include "neverd/backend/c/render/AArch64/AArch64WritebackMemoryC.h"
#include "neverd/backend/c/render/ARM/ArmCoprocessorAcle.h"
#include "neverd/backend/c/render/LLVMC/LLVMCIntrinsicRender.h"
#include "neverd/backend/llvm/AArch64StructureMemoryAsm.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVEVector.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/loader/AArch64LinuxKernel.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Support/AtomicOrdering.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>

namespace neverd {

namespace {

static const AsmToCEntry ARMAsmTable[] = {
#define M(a, c) {a, c},
#include "LLVMCAsmToCARM.inc"
#undef M
};

} // anonymous namespace

static bool isSystemRegisterName(llvm::StringRef Name) {
  return !Name.empty() && llvm::all_of(Name, [](char C) {
    return llvm::isAlnum(C) || C == '_';
  });
}

static llvm::StringRef mrsRegister(llvm::StringRef Text) {
  return Text.consume_front("mrs $0, ") && isSystemRegisterName(Text)
             ? Text
             : llvm::StringRef();
}

bool isAArch64SystemRegisterRead(Arch TheArch, const llvm::CallInst &Call) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  return TheArch == Arch::AArch64 && Asm && Call.arg_empty() &&
         Call.getType()->isIntegerTy(64) &&
         !Call.getFunctionType()->isVarArg() && Asm->hasSideEffects() &&
         !Asm->isAlignStack() && !Asm->canThrow() &&
         Asm->getDialect() == llvm::InlineAsm::AD_ATT &&
         Asm->getConstraintString() == "=r,~{memory}" &&
         !mrsRegister(Asm->getAsmString()).empty();
}

static const AArch64LinuxLoadForm *linuxLoadForm(llvm::StringRef Text) {
  if (Text.starts_with("661: ld"))
    for (const auto &Form : aarch64LinuxLoadForms())
      if (Text == Form.LLVMAssembly)
        return &Form;
  return nullptr;
}

bool validateAArch64LinuxLoadCall(Arch TheArch, const llvm::CallInst &Call) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (!Asm)
    return false;
  const auto *Form = linuxLoadForm(Asm->getAsmString());
  const bool PerCPU = Asm->getAsmString() == aarch64LinuxPerCPULLVMAsm();
  if (!Form && !PerCPU)
    return false;
  const unsigned CapIndex = PerCPU ? 0 : 1;
  const auto *Cap =
      Call.arg_size() == CapIndex + 1
          ? llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(CapIndex))
          : nullptr;
  if (TheArch != Arch::AArch64 || !Cap || !Cap->getType()->isIntegerTy(32) ||
      !isAArch64LinuxAlternativeCapability(Cap->getZExtValue()) ||
      !Call.getType()->isIntegerTy(PerCPU ? 64 : 8 * Form->Bytes) ||
      (!PerCPU && !Call.getArgOperand(0)->getType()->isIntegerTy(64)) ||
      Call.getFunctionType()->isVarArg() || Call.hasOperandBundles() ||
      Call.getCallingConv() != llvm::CallingConv::C || Call.doesNotReturn() ||
      Call.hasFnAttr(llvm::Attribute::Speculatable) ||
      Call.getMemoryEffects() != llvm::MemoryEffects::unknown() ||
      !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
      Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
      Asm->getConstraintString() != (PerCPU ? AArch64LinuxPerCPUConstraints
                                            : AArch64LinuxLoadConstraints))
    throw std::invalid_argument(kMalformedAArch64LinuxLoad);
  return true;
}

bool validateAArch64AddressMemoryCall(Arch TheArch,
                                      const llvm::CallInst &Call) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (!Asm)
    return false;
  const auto *Machine =
      llvm::find_if(kAddressMemoryMachines, [&](const auto &M) {
        return Asm->getAsmString() == M.Asm;
      });
  if (Machine == std::end(kAddressMemoryMachines))
    return false;
  const bool Store = Machine->Store;
  const bool Vector = Machine->Vector;
  const auto ValueType = [&](llvm::Type *Type) {
    if (!Vector)
      return Type->isIntegerTy(kAddressMemoryPointerBits);
    const auto *VectorType = llvm::dyn_cast<llvm::FixedVectorType>(Type);
    return VectorType &&
           VectorType->getNumElements() ==
               kAddressMemoryVectorBytes / kAddressMemoryPointerBytes &&
           VectorType->getElementType()->isIntegerTy(kAddressMemoryPointerBits);
  };
  const unsigned Count =
      Store ? kAddressStoreOperandCount : kAddressLoadOperandCount;
  if (TheArch != Arch::AArch64 ||
      Asm->getConstraintString() != Machine->Constraints ||
      !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
      Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
      Call.arg_size() != Count || Call.getFunctionType()->isVarArg() ||
      Call.getNumOperandBundles() ||
      Call.getCallingConv() != llvm::CallingConv::C || Call.doesNotReturn() ||
      Call.hasFnAttr(llvm::Attribute::Speculatable) ||
      Call.getMemoryEffects() != llvm::MemoryEffects::unknown() ||
      (Store ? !Call.getType()->isVoidTy() : !ValueType(Call.getType())) ||
      !Call.getArgOperand(kAddressMemoryBaseOperand)
           ->getType()
           ->isIntegerTy(kAddressMemoryPointerBits) ||
      !Call.getArgOperand(kAddressMemoryIndexOperand)
           ->getType()
           ->isIntegerTy(kAddressMemoryPointerBits) ||
      !Call.getArgOperand(kAddressMemoryWordOperand)
           ->getType()
           ->isIntegerTy(kAddressMemoryWordBytes * CHAR_BIT))
    throw std::invalid_argument(kAddressMemoryMalformed);
  if (Store &&
      !ValueType(Call.getArgOperand(kAddressMemoryDataOperand)->getType()))
    throw std::invalid_argument(kAddressMemoryMalformed);
  const auto *Word = llvm::dyn_cast<llvm::ConstantInt>(
      Call.getArgOperand(kAddressMemoryWordOperand));
  const auto Instruction =
      Word ? aarch64AddressMemoryInstruction(Word->getZExtValue())
           : std::nullopt;
  const auto *Index = llvm::dyn_cast<llvm::ConstantInt>(
      Call.getArgOperand(kAddressMemoryIndexOperand));
  if (!Instruction || Instruction->isLoad() == Store ||
      Instruction->isVector() != Vector ||
      Instruction->stackBase() != Machine->StackBase ||
      (!Machine->StackBase &&
       Instruction->base() != kAddressMemoryScratchBase) ||
      (Instruction->hasRegisterIndex()
           ? Instruction->index() != kAddressMemoryScratchIndex
           : !Index || !Index->isZero()) ||
      Instruction->destination() != kAddressMemoryScratchValue)
    throw std::invalid_argument(kAddressMemoryMalformed);
  return true;
}

std::optional<InlineAsmRender> renderAArch64AddressMemoryCall(
    Arch TheArch, const llvm::CallInst &Call, const std::string &ResultName,
    bool ResultLive, const std::vector<std::string> &Args,
    const std::function<std::string(uint32_t)> &HelperName) {
  if (!validateAArch64AddressMemoryCall(TheArch, Call))
    return std::nullopt;
  const bool Store = Call.getType()->isVoidTy();
  if (Store && (ResultLive || !ResultName.empty()))
    throw std::invalid_argument(kAddressMemoryMalformed);
  if (Args.size() !=
      (Store ? kAddressStoreOperandCount : kAddressLoadOperandCount))
    throw std::invalid_argument(kAddressMemoryMalformed);
  const auto *Word = llvm::cast<llvm::ConstantInt>(
      Call.getArgOperand(kAddressMemoryWordOperand));
  const auto Instruction =
      *aarch64AddressMemoryInstruction(Word->getZExtValue());
  std::string Data = Store ? Args[kAddressMemoryDataOperand] : std::string{};
  if (Store && Instruction.isVector())
    Data = llvm::formatv(kAddressVectorToBitsC, Data).str();
  const auto Value = aarch64AddressMemoryC(
      Instruction, Args[kAddressMemoryBaseOperand],
      Args[kAddressMemoryIndexOperand], Data,
      HelperName ? HelperName(Instruction.scratchWord()) : std::string{});
  const auto Result = !Store && Instruction.isVector()
                          ? llvm::formatv(kAddressVectorFromBitsC, Value).str()
                          : Value;
  return InlineAsmRender{
      ResultLive && !ResultName.empty()
          ? llvm::formatv(kAArch64PointerCAssignment, ResultName, Result).str()
          : llvm::formatv(kAArch64PointerCDiscardStatement, Value).str(),
      false};
}

namespace {
std::optional<AArch64WritebackMemoryInstruction>
validatedAArch64WritebackMemoryCall(Arch TheArch, const llvm::CallInst &Call) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (!Asm)
    return std::nullopt;
  const auto &Text = Asm->getAsmString();
  if (llvm::StringRef(Text).starts_with(kStructureAsmPrefix)) {
    const auto *Word = Call.arg_empty()
                           ? nullptr
                           : llvm::dyn_cast<llvm::ConstantInt>(
                                 Call.getArgOperand(Call.arg_size() - 1));
    const auto I =
        Word && Word->getBitWidth() == kAddressMemoryWordBytes * CHAR_BIT
            ? aarch64StructureMemoryInstruction(Word->getZExtValue())
            : std::nullopt;
    if (!I)
      throw std::invalid_argument(kWritebackMalformed);
    const auto Plan = aarch64StructureMemoryAsm(*I);
    const auto Vector = [](llvm::Type *T) {
      const auto *V = llvm::dyn_cast<llvm::FixedVectorType>(T);
      return V &&
             V->getNumElements() ==
                 kAddressMemoryVectorBytes / kAddressMemoryPointerBytes &&
             V->getElementType()->isIntegerTy(kAddressMemoryPointerBits);
    };
    bool ResultValid = Call.getType()->isIntegerTy(kAddressMemoryPointerBits);
    if (I->isLoad()) {
      const auto *Tuple = llvm::dyn_cast<llvm::StructType>(Call.getType());
      ResultValid = Tuple && !Tuple->isPacked() &&
                    Tuple->getNumElements() == Plan.Outputs;
      if (ResultValid) {
        ResultValid = Tuple->getElementType(I->vectors())
                          ->isIntegerTy(kAddressMemoryPointerBits);
        for (unsigned N = 0; N != I->vectors(); ++N)
          ResultValid &= Vector(Tuple->getElementType(N));
      }
    }
    if (TheArch != Arch::AArch64 || !ResultValid || Text != Plan.Text ||
        Asm->getConstraintString() != Plan.Constraints ||
        !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
        Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
        Call.arg_size() != Plan.Inputs || Call.getFunctionType()->isVarArg() ||
        Call.getNumOperandBundles() ||
        Call.getCallingConv() != llvm::CallingConv::C || Call.doesNotReturn() ||
        Call.hasFnAttr(llvm::Attribute::Speculatable) ||
        Call.getMemoryEffects() != llvm::MemoryEffects::unknown() ||
        !Call.getArgOperand(0)->getType()->isIntegerTy(
            kAddressMemoryPointerBits) ||
        !Call.getArgOperand(1)->getType()->isIntegerTy(
            kAddressMemoryPointerBits) ||
        (!I->stackBase() && I->base() != kAddressMemoryScratchBase) ||
        I->destination() != kStructureScratchVector ||
        (I->hasRegisterIndex() && I->index() != kStructureScratchIndex))
      throw std::invalid_argument(kWritebackMalformed);
    for (unsigned N = 2; N + 1 < Call.arg_size(); ++N)
      if (!Vector(Call.getArgOperand(N)->getType()))
        throw std::invalid_argument(kWritebackMalformed);
    if (!I->hasRegisterIndex()) {
      const auto *Index =
          llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(1));
      if (!Index || !Index->isZero())
        throw std::invalid_argument(kWritebackMalformed);
    }
    return AArch64WritebackMemoryInstruction{I->Word};
  }
  const auto *Machine =
      std::find_if(std::begin(AArch64WritebackMemoryMachines),
                   std::end(AArch64WritebackMemoryMachines),
                   [&](const auto &M) { return Text == M.Asm; });
  if (Machine == std::end(AArch64WritebackMemoryMachines)) {
    if (llvm::any_of(AArch64WritebackMemoryMachines, [&](const auto &M) {
          return llvm::StringRef(Text).starts_with(
              llvm::StringRef(M.Asm).split('\n').first);
        }))
      throw std::invalid_argument(kWritebackMalformed);
    return std::nullopt;
  }
  const bool Pair = Machine->Pair;
  const bool Vector = Machine->Vector;
  const bool Load = Machine->Load;
  const auto MatchesVector = [](llvm::Type *Type) {
    const auto *V = llvm::dyn_cast<llvm::FixedVectorType>(Type);
    return V &&
           V->getNumElements() ==
               kAddressMemoryVectorBytes / kAddressMemoryPointerBytes &&
           V->getElementType()->isIntegerTy(kAddressMemoryPointerBits);
  };
  const unsigned Count =
      Load ? kWritebackLoadOperands
           : (Pair ? kPairStoreOperands : kWritebackStoreOperands);
  const unsigned BaseIndex = Pair ? kPairBaseIndex : kWritebackBaseIndex;
  const auto *Result = llvm::dyn_cast<llvm::StructType>(Call.getType());
  bool ResultValid = Call.getType()->isIntegerTy(kAddressMemoryPointerBits);
  if (Load) {
    ResultValid = Result && !Result->isPacked() &&
                  Result->getNumElements() == BaseIndex + 1 &&
                  Result->getElementType(BaseIndex)->isIntegerTy(
                      kAddressMemoryPointerBits);
    if (ResultValid)
      for (unsigned I = 0; I != BaseIndex; ++I)
        ResultValid &= Vector ? MatchesVector(Result->getElementType(I))
                              : Result->getElementType(I)->isIntegerTy(
                                    kAddressMemoryPointerBits);
  }
  if (TheArch != Arch::AArch64 || !ResultValid ||
      Asm->getConstraintString() != Machine->Constraints ||
      !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
      Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
      Call.arg_size() != Count || Call.getFunctionType()->isVarArg() ||
      Call.getNumOperandBundles() ||
      Call.getCallingConv() != llvm::CallingConv::C || Call.doesNotReturn() ||
      Call.hasFnAttr(llvm::Attribute::Speculatable) ||
      Call.getMemoryEffects() != llvm::MemoryEffects::unknown() ||
      !Call.getArgOperand(0)->getType()->isIntegerTy(
          kAddressMemoryPointerBits) ||
      !Call.getArgOperand(Count - 1)->getType()->isIntegerTy(
          kAddressMemoryWordBytes * CHAR_BIT))
    throw std::invalid_argument(kWritebackMalformed);
  if (!Load)
    for (unsigned I = 1; I != Count - 1; ++I)
      if (Vector ? !MatchesVector(Call.getArgOperand(I)->getType())
                 : !Call.getArgOperand(I)->getType()->isIntegerTy(
                       kAddressMemoryPointerBits))
        throw std::invalid_argument(kWritebackMalformed);
  // LLVM store arguments are base, data, word; the source contract remains
  // base, word, data. The encoded word is metadata, never an address value.
  const auto *Word =
      llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(Count - 1));
  const auto Instruction =
      Word ? aarch64WritebackMemoryInstruction(Word->getZExtValue())
           : std::nullopt;
  if (!Instruction || Instruction->isLoad() != Load ||
      Instruction->isVector() != Vector || Instruction->isPair() != Pair ||
      (Pair && Instruction->secondDestination() != kPairSecondScratch) ||
      Instruction->stackBase() != Machine->StackBase ||
      (!Instruction->stackBase() &&
       Instruction->base() != kAddressMemoryScratchBase) ||
      Instruction->destination() != kAddressMemoryScratchValue)
    throw std::invalid_argument(kWritebackMalformed);
  return Instruction;
}
} // namespace

bool validateAArch64WritebackMemoryCall(Arch TheArch,
                                        const llvm::CallInst &Call) {
  return validatedAArch64WritebackMemoryCall(TheArch, Call).has_value();
}

std::optional<InlineAsmRender>
renderAArch64WritebackMemoryCall(Arch TheArch, const llvm::CallInst &Call,
                                 const std::string &ResultName, bool ResultLive,
                                 const std::vector<std::string> &Args) {
  const auto Instruction = validatedAArch64WritebackMemoryCall(TheArch, Call);
  if (!Instruction)
    return std::nullopt;
  if (Args.size() != Call.arg_size())
    throw std::invalid_argument(kWritebackMalformed);
  const bool Vector = Instruction->isVector();
  const bool Load = Instruction->isLoad();
  if (Instruction->isStructure()) {
    const auto I = Instruction->structure();
    std::vector<std::string> Data, Outputs;
    for (unsigned N = 2; N + 1 < Args.size(); ++N)
      Data.push_back(llvm::formatv(kAddressVectorToBitsC, Args[N]).str());
    if (Load)
      for (unsigned N = 0; N != I.vectors() + 1; ++N)
        Outputs.push_back(
            ResultLive && !ResultName.empty()
                ? llvm::formatv(kStructureCField, ResultName, N).str()
                : std::string());
    const auto Code =
        aarch64StructureMemoryC(I, Args[0], Args[1], Data, Outputs, true);
    if (Load)
      return InlineAsmRender{Code, false};
    return InlineAsmRender{
        llvm::formatv(ResultLive && !ResultName.empty()
                          ? kWritebackCAssignment
                          : kAArch64PointerCDiscardStatement,
                      ResultLive && !ResultName.empty() ? ResultName : Code,
                      Code)
            .str(),
        false};
  }
  if (Instruction->isPair()) {
    if (Load) {
      std::array<std::string, kPairBaseIndex + 1> Outputs;
      if (ResultLive && !ResultName.empty())
        for (unsigned I = 0; I != Outputs.size(); ++I)
          Outputs[I] = llvm::formatv(kPairCField, ResultName, I).str();
      return InlineAsmRender{
          aarch64PairMemoryCStatement(*Instruction, Args[0], Outputs, Vector),
          false};
    }
    const auto First =
        Vector ? llvm::formatv(kAddressVectorToBitsC, Args[1]).str() : Args[1];
    const auto Second =
        Vector ? llvm::formatv(kAddressVectorToBitsC, Args[2]).str() : Args[2];
    const auto Value =
        aarch64PairStoreMemoryC(*Instruction, Args[0], First, Second);
    return InlineAsmRender{
        llvm::formatv(ResultLive && !ResultName.empty()
                          ? kWritebackCAssignment
                          : kAArch64PointerCDiscardStatement,
                      ResultLive && !ResultName.empty() ? ResultName : Value,
                      Value)
            .str(),
        false};
  }
  if (Vector && Load)
    return InlineAsmRender{
        aarch64VectorWritebackMemoryCStatement(
            *Instruction, Args[0],
            ResultLive && !ResultName.empty()
                ? llvm::formatv(kWritebackCValueField, ResultName).str()
                : std::string(),
            ResultLive && !ResultName.empty()
                ? llvm::formatv(kWritebackCBaseField, ResultName).str()
                : std::string(),
            true),
        false};
  const auto Data = !Load && Vector
                        ? llvm::formatv(kAddressVectorToBitsC, Args[1]).str()
                        : (!Load ? Args[1] : std::string());
  const auto Value = aarch64WritebackMemoryC(*Instruction, Args[0], Data);
  if (!ResultLive || ResultName.empty())
    return InlineAsmRender{
        llvm::formatv(kAArch64PointerCDiscardStatement, Value).str(), false};
  if (!Load)
    return InlineAsmRender{
        llvm::formatv(kWritebackCAssignment, ResultName, Value).str(), false};
  const auto PairName =
      aarch64PAuthTemporary(kWritebackCPair, {ResultName, Args[0], Args[1]});
  return InlineAsmRender{
      llvm::formatv(kWritebackCStructAssignment, PairName, Value, ResultName)
          .str(),
      false};
}

std::optional<InlineAsmRender>
renderAArch64PAuthLoadCall(Arch TheArch, const llvm::CallInst &Call,
                           const std::string &ResultName, bool ResultLive,
                           const std::vector<std::string> &Args) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (!Asm || (Asm->getAsmString() != kPAuthLoadAsm &&
               !Asm->getAsmString().starts_with(kPAuthLoadSPPrefix)))
    return std::nullopt;
  const bool StackBase = Asm->getAsmString() == kPAuthLoadSPAsm;
  const auto *Result = llvm::dyn_cast<llvm::StructType>(Call.getType());
  if (TheArch != Arch::AArch64 ||
      Asm->getAsmString() != (StackBase ? kPAuthLoadSPAsm : kPAuthLoadAsm) ||
      Asm->getConstraintString() !=
          (StackBase ? kPAuthLoadSPConstraints : kPAuthLoadConstraints) ||
      !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
      Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
      Call.getFunctionType()->isVarArg() || Call.getNumOperandBundles() ||
      Call.getCallingConv() != llvm::CallingConv::C || Call.doesNotReturn() ||
      Call.hasFnAttr(llvm::Attribute::Speculatable) ||
      Call.getMemoryEffects() != llvm::MemoryEffects::unknown() ||
      Call.arg_size() != kPAuthLoadOperandCount ||
      Args.size() != kPAuthLoadOperandCount || !Result || Result->isPacked() ||
      Result->getNumElements() != kPAuthLoadOperandCount ||
      !Result->getElementType(kPAuthLoadValueIndex)
           ->isIntegerTy(kPAuthLoadPointerBits) ||
      !Result->getElementType(kPAuthLoadBaseIndex)
           ->isIntegerTy(kPAuthLoadPointerBits) ||
      !Call.getArgOperand(0)->getType()->isIntegerTy(kPAuthLoadPointerBits) ||
      !Call.getArgOperand(1)->getType()->isIntegerTy(kPAuthLoadWordBytes *
                                                     CHAR_BIT))
    throw std::invalid_argument(kPAuthLoadMalformed);
  const auto *Word = llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(1));
  const auto Instruction =
      Word ? aarch64PAuthLoadInstruction(Word->getZExtValue()) : std::nullopt;
  if (!Instruction || Instruction->stackBase() != StackBase ||
      (!StackBase && Instruction->base() != kPAuthLoadScratchBase) ||
      Instruction->destination() != kPAuthLoadScratchValue)
    throw std::invalid_argument(kPAuthLoadMalformed);
  const auto Value = aarch64PAuthLoadC(*Instruction, Args[0]);
  if (!ResultLive || ResultName.empty())
    return InlineAsmRender{
        llvm::formatv(kAArch64PointerCDiscardStatement, Value).str(), false};
  const auto PairName =
      aarch64PAuthTemporary(kPAuthLoadCPair, {ResultName, Args[0], Args[1]});
  return InlineAsmRender{
      llvm::formatv(kPAuthLoadCStructAssignment, PairName, Value, ResultName)
          .str(),
      false};
}

const char *lookupArmAsmToC(const char *Mnem) {
  for (const auto &E : ARMAsmTable)
    if (std::strcmp(Mnem, E.AsmStr) == 0)
      return E.CName;
  return nullptr;
}

InlineAsmRender renderARMInlineAsm(Arch TheArch, const std::string &AsmStr,
                                   const std::string &Mnemonic,
                                   const std::string &ResultName,
                                   bool ResultLive,
                                   const std::vector<std::string> &Args,
                                   llvm::StringRef Constraints) {
  const bool AArch64 = TheArch == Arch::AArch64;
  if (AArch64 && Mnemonic == "brk" && !Args.empty()) {
    llvm::StringRef Operand(AsmStr);
    uint16_t Code;
    if (Args.size() == 2 && Operand.consume_front("brk #") &&
        !Operand.getAsInteger(0, Code)) {
      const auto Guard = aarch64_linux::cfiBreak(Code);
      if (Guard && Constraints == Guard->constraints())
        return {aarch64CFIBreakC(*Guard, Args[0], Args[1]) + ";\n", false};
    }
    throw std::invalid_argument(aarch64_linux::BadCFIBreak);
  }
  if (AArch64 && (AsmStr == "wfit $0" || AsmStr == "wfet $0")) {
    if (Args.size() != 1 || Constraints != "r,~{memory}")
      throw std::invalid_argument("malformed AArch64 timed wait");
    return {aarch64TimedWaitC(AsmStr, Args.front()) + ";\n", false};
  }
  if (AArch64 && AsmStr == aarch64_mte::RandomTagAsm) {
    if (Constraints != aarch64_mte::RandomTagConstraints || !Args.empty())
      throw std::invalid_argument(aarch64_mte::BadAccess);
    return {
        (ResultLive && !ResultName.empty() ? ResultName + " = " : "(void)") +
            aarch64MemoryTagC(Intrinsic::Irg, {}) + ";\n",
        false};
  }
  if (AArch64 &&
      (Mnemonic == "ldgm" || llvm::StringRef(Mnemonic).starts_with("st")))
    for (const auto &Op : aarch64_mte::Operations) {
      if (AsmStr != Op.MachineAsm || Constraints != Op.constraints())
        continue;
      const std::string Value = aarch64MemoryTagC(Op.Id, Args);
      if (!Op.loadsTags())
        return {Value + ";\n", false};
      return {
          (ResultLive && !ResultName.empty() ? ResultName + " = " : "(void)") +
              Value + ";\n",
          false};
    }
  if (AArch64 && llvm::StringRef(AsmStr).starts_with("661: "))
    if (const auto Access =
            aarch64_linux::memoryAssembly(AsmStr, Constraints)) {
      if (Args.size() != (Access->Op.takesValue() ? 2u : 1u))
        throw std::invalid_argument(aarch64_linux::BadAccess);
      const auto Value = aarch64FaultAccessC(*Access, Args[0],
                                             Args.size() == 1 ? "" : Args[1]);
      if (!ResultLive || ResultName.empty())
        return {"(void)" + Value + ";\n", false};
      if (!Access->Op.writesRegister())
        return {ResultName + " = " + Value + ";\n", false};
      const auto Temp =
          aarch64PAuthTemporary(kWritebackCPair, {ResultName, Args[0]});
      return {
          llvm::formatv(kWritebackCStructAssignment, Temp, Value, ResultName)
              .str(),
          false};
    }
  if (AArch64 && Constraints == aarch64_linux::TranslationConstraints &&
      Args.size() == 1 && llvm::StringRef(AsmStr).starts_with("661: "))
    for (const auto &Op : aarch64_linux::Translations)
      if (AsmStr == Op.assembly("${0:w}", "$1"))
        return {(ResultLive ? ResultName + " = " : "") +
                    aarch64KVMTranslationC(Op, Args.front()) + ";\n",
                false};
  if (AArch64 && Constraints == AArch64LinuxPerCPUConstraints &&
      Args.size() == 1 && AsmStr == aarch64LinuxPerCPULLVMAsm())
    return {(ResultLive ? ResultName + " = " : "") +
                aarch64LinuxPerCPUC(Args.front()) + ";\n",
            false};
  if (AArch64 && Constraints == AArch64LinuxLoadConstraints && Args.size() == 2)
    if (const auto *Form = linuxLoadForm(AsmStr))
      return {(ResultLive ? ResultName + " = " : "") +
                  aarch64LinuxLoadC(*Form, Args[0], Args[1]) + ";\n",
              false};
  if (AArch64 && Constraints == AArch64LinuxHypVAConstraints &&
      Args.size() == 2 && AsmStr == aarch64LinuxHypVALLVMAsm())
    return {(ResultLive ? ResultName + " = " : "") +
                aarch64LinuxHypVAC(Args[0], Args[1]) + ";\n",
            false};
  if (AArch64 && Constraints == AArch64LinuxAlternativeConstraints &&
      Args.size() == 1) {
    std::string Value;
    if (AsmStr == aarch64LinuxAlternativeLLVMAsm())
      Value = aarch64LinuxAlternativeC(Args.front());
    else if (AsmStr == aarch64LinuxPhysvirtLLVMAsm())
      Value = aarch64LinuxPhysvirtC(Args.front());
    else if (AsmStr == aarch64LinuxJumpLabelLLVMAsm(true))
      Value = aarch64LinuxJumpLabelC(Args.front(), true);
    else if (AsmStr == aarch64LinuxJumpLabelLLVMAsm(false))
      Value = aarch64LinuxJumpLabelC(Args.front(), false);
    if (!Value.empty())
      return {(ResultLive ? ResultName + " = " : "") + Value + ";\n", false};
  }
  if (AArch64 && AsmStr == kAArch64AuthenticatedTargetUseAsm &&
      Args.size() == 1 && !ResultLive)
    return {aarch64PAuthTargetUseC(Args[0]) + "\n", false};
  // Preserve the tied input/output of machine PAC/AUT/XPAC; the generic asm
  // renderer cannot infer that constraint from operand numbers alone.
  if (AArch64) {
    for (const auto &Auth : llvm::concat<const AArch64PAuthLROperation>(
             kAArch64PAuthLROperations, kAArch64PAuthMOperations)) {
      if (AsmStr != Auth.llvmAsm())
        continue;
      const std::string Value = aarch64PAuthLRC(Auth, Args);
      return {
          ResultLive && !ResultName.empty()
              ? llvm::formatv(kAArch64PointerCAssignment, ResultName, Value)
                    .str()
              : llvm::formatv(kAArch64PointerCDiscardStatement, Value).str(),
          false};
    }
    for (const auto &Operation : kAArch64CPAOperations) {
      if (AsmStr != Operation.MachineAsm)
        continue;
      const auto Value = aarch64CPAC(Operation, Args);
      return {
          ResultLive && !ResultName.empty()
              ? llvm::formatv(kAArch64PointerCAssignment, ResultName, Value)
                    .str()
              : llvm::formatv(kAArch64PointerCDiscardStatement, Value).str(),
          false};
    }
    for (const auto &Auth : kAArch64PAuthOperations) {
      if (AsmStr != Auth.llvmAsm() || Args.size() != (Auth.Strip ? 1 : 2))
        continue;
      const std::string Value =
          aarch64PAuthMachineC(Auth, Args[0], Auth.Strip ? "" : Args[1]);
      return {
          ResultLive && !ResultName.empty()
              ? llvm::formatv(kAArch64PointerCAssignment, ResultName, Value)
                    .str()
              : llvm::formatv(kAArch64PointerCDiscardStatement, Value).str(),
          false};
    }
  }
  if (Mnemonic == "sel" && Args.size() >= 2) {
    std::string Result;
    if (ResultLive && !ResultName.empty())
      Result = ResultName + " = ";
    Result += "__sel(" + Args[0] + ", " + Args[1] + ");\n";
    return {Result, true};
  }

  // A barrier runs as the ACLE intrinsic of its own option: `dsb ishst` is
  // `__dsb(0xA)`, not the mnemonic's default.
  if (Mnemonic == "dmb" || Mnemonic == "dsb" || Mnemonic == "isb") {
    const llvm::StringRef Option =
        llvm::StringRef(AsmStr).drop_front(Mnemonic.size()).trim();
    const std::optional<uint64_t> CRm = Option.empty()
                                            ? std::optional<uint64_t>(0xF)
                                            : armBarrierOptionValue(Option);
    if (CRm && Args.empty())
      return {"__" + Mnemonic + "(0x" + llvm::utohexstr(*CRm) + ");" +
                  (Option.empty() ? "" : " /* " + AsmStr + " */") + "\n",
              true};
  }
  // An AArch64 system register as ACLE names it: `mrs $0, tpidr_el0` reads
  // __arm_rsr64("tpidr_el0"), and `msr tpidr_el0, $0` writes __arm_wsr64.
  // AArch32's status registers (`mrs $0, apsr`) are no such register.
  if (const auto Register = mrsRegister(AsmStr);
      AArch64 && Args.empty() && !Register.empty())
    return {(ResultLive && !ResultName.empty() ? ResultName + " = "
                                               : std::string()) +
                "__arm_rsr64(\"" + Register.str() + "\");\n",
            true};
  if (llvm::StringRef Register = AsmStr;
      AArch64 && Register.consume_front("msr ") &&
      Register.consume_back(", $0") && Args.size() == 1 &&
      isSystemRegisterName(Register))
    return {"__arm_wsr64(\"" + aarch64ACLEWriteRegister(Register).str() +
                "\", " + Args[0] + ");\n",
            true};

  // A coprocessor transfer is ACLE's __arm_mrc or kin, with the numbers its
  // assembly carries.
  if (const auto Transfer = armCoprocessorAsmField(AsmStr)) {
    const auto [Id, Field] = *Transfer;
    const bool Writes = Id == Intrinsic::ArmMcr || Id == Intrinsic::ArmMcrr;
    if (Args.size() == (Writes ? 1u : 0u))
      return {(!Writes && ResultLive && !ResultName.empty() ? ResultName + " = "
                                                            : std::string()) +
                  armCoprocessorAcleCall(Id, Field,
                                         Writes ? Args[0] : std::string()) +
                  ";\n",
              true};
  }

  const char *ArmC = lookupArmAsmToC(AsmStr.c_str());
  // Raw exception assembly preserves its code and continuation. Only an
  // explicit llvm.trap grants the stronger, non-returning builtin contract.
  std::string Comment;
  if (!ArmC) {
    ArmC = lookupArmAsmToC(Mnemonic.c_str());
    if (ArmC && AsmStr != Mnemonic)
      Comment = " /* " + AsmStr + " */";
  }
  // A mnemonic-only builtin cannot publish an explicit scalable clobber.
  if (ArmC && (!AArch64 ||
               (!Constraints.contains("~{p") && !Constraints.contains("~{z"))))
    return {std::string(ArmC) + ";" + Comment + "\n", true};

  // LLVM's `$N` is GNU C's `%N`, and an operand the arguments do not fill is
  // the output, which comes first (`sysl $0, #3, c15, c0, #1`).
  std::string Template;
  size_t Operands = 0;
  for (size_t I = 0; I < AsmStr.size(); ++I) {
    if (AArch64 && I + 5 < AsmStr.size() && AsmStr[I] == '$' &&
        AsmStr[I + 1] == '{' && llvm::isDigit(AsmStr[I + 2]) &&
        AsmStr[I + 3] == ':' &&
        (AsmStr[I + 4] == 'w' || AsmStr[I + 4] == 'x') &&
        AsmStr[I + 5] == '}') {
      Operands = std::max<size_t>(Operands, AsmStr[I + 2] - '0' + 1);
      Template += '%';
      Template += AsmStr[I + 4];
      Template += AsmStr[I + 2];
      I += 5;
      continue;
    }
    if (AsmStr[I] == '$' && I + 1 < AsmStr.size() &&
        llvm::isDigit(AsmStr[I + 1])) {
      Operands = std::max<size_t>(Operands, AsmStr[I + 1] - '0' + 1);
      Template += '%';
      continue;
    }
    Template += AsmStr[I];
  }
  const bool TiedGPR =
      AArch64 && ((Args.size() == 1 && (Constraints == "=r,0" ||
                                        Constraints.starts_with("=r,0,"))) ||
                  (Args.size() == 3 && Constraints == "=r,0,r,r,~{memory}"));
  const bool HasOutput = TiedGPR || Operands > Args.size();
  // An output nothing reads still needs a place to go, in a register.
  const bool ScratchOutput = HasOutput && (!ResultLive || ResultName.empty());
  std::string Result = ScratchOutput ? std::string("{ ") +
                                           (AArch64 ? "uint64_t" : "uint32_t") +
                                           " result; "
                                     : "";
  Result += "__asm__ volatile(\"" + Template + "\"";
  if (HasOutput || !Args.empty()) {
    Result += " : ";
    if (HasOutput)
      Result += "\"=r\"(" +
                (ScratchOutput ? std::string("result") : ResultName) + ") ";
    Result += ":";
    for (size_t I = 0; I < Args.size(); ++I) {
      Result += I > 0 ? ", " : " ";
      if (AArch64 && !HasOutput && Args.size() == 1) {
        Result += aarch64SystemInput(Mnemonic, Args[I]);
      } else {
        Result += TiedGPR && I == 0 ? "\"0\"(" : "\"r\"(";
        Result += Args[I];
        Result += ')';
      }
    }
    Result += " :";
  } else {
    Result += " :::";
  }
  // An AArch32 MSR writes the condition flags.
  Result += " \"memory\"";
  if (!AArch64 && Mnemonic == "msr")
    Result += ", \"cc\"";
  // LLVM records the destination of a physical P/Z transfer as a clobber.
  // Carry that register to the C compiler even when the asm has no SSA result.
  while (AArch64 && !Constraints.empty()) {
    auto [Item, Rest] = Constraints.split(',');
    Constraints = Rest;
    if (!Item.consume_front("~{") || !Item.consume_back("}") ||
        !(Item.starts_with("z") || Item.starts_with("p")))
      continue;
    if (Item != "za" && Item != "zt0") {
      const bool Predicate = Item.front() == 'p';
      auto Number = Item.drop_front();
      if (Predicate)
        Number.consume_front("n"); // PN aliases the corresponding P register.
      unsigned Reg;
      if (Number.getAsInteger(10, Reg) ||
          Reg >= (Predicate ? aarch64_sve::kPredicateRegisterCount
                            : aarch64_sve::kVectorRegisterCount))
        throw std::invalid_argument(
            "invalid AArch64 scalable register clobber");
    }
    Result += ", \"" + Item.str() + "\"";
  }
  Result += ");";
  Result += ScratchOutput ? " }\n" : "\n";
  return {Result, false};
}

std::string renderARMFence(llvm::AtomicOrdering Ordering) {
  switch (Ordering) {
  case llvm::AtomicOrdering::SequentiallyConsistent:
    return "__dmb(0xF);\n";
  case llvm::AtomicOrdering::Acquire:
    return "__dmb(0x9);\n";
  case llvm::AtomicOrdering::Release:
    return "__dmb(0xA);\n";
  default:
    return "__asm__ volatile(\"dmb ish\" ::: \"memory\");\n";
  }
}

const char *renderARMDebugBreak() { return "__builtin_debugtrap();\n"; }

} // namespace neverd
