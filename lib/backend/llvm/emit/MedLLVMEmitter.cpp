//===- MedLLVMEmitter.cpp - MedIR to LLVM IR emitter core ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Core MedIR to LLVM IR emission: type conversion, the memory-pointer
/// primitive, function declaration and module emission.  The per-function
/// body emission (blocks, terminators, the op dispatch loop, phi
/// placement and EH wiring) lives in MedLLVMFuncBody.cpp.  The rest of the
/// emitter is split by concern: operation dispatch in MedLLVMOpEmitter.cpp,
/// CALL/RETURN in MedLLVMCall.cpp and MedLLVMReturn.cpp, INTRINSIC in
/// MedLLVMIntrinsic.cpp, floating-point ops in MedLLVMFloatEmitter.cpp,
/// jump-table switch lowering in MedLLVMSwitch.cpp and
/// MedLLVMSwitchIndex.cpp.  Address tracing, variable access and frame
/// classification live under resolve/; global-data embedding and constant
/// classification under data/; exception metadata and native EH lowering
/// under eh/.
///
//===----------------------------------------------------------------------===//

#include "neverd/backend/llvm/MedLLVMEmitter.h"

#include "../../AArch64ImmediateMemoryBase.h"
#include "../AArch64/LinuxCallDeclaration.h"
#include "../MIPS/LLVMRecordABI.h"
#include "../eh/SEHHandlerResume.h"

#include "neverd/Common.h"
#include "neverd/backend/ExceptionRewriteContract.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSBarrierSource.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/MIPS/MIPSSourceCompiler.h"
#include "neverd/backend/RISCV/RISCVCounterSource.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/AArch64/LLVMEntryABI.h"
#include "neverd/backend/llvm/AArch64/LLVMIndirectResult.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/backend/llvm/LLVMFloatingCall.h"
#include "neverd/backend/llvm/LLVMName.h"
#include "neverd/backend/llvm/LLVMSourceCallValue.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/PEImportShadow.h"
#include "neverd/backend/llvm/SourceFrameBytes.h"
#include "neverd/backend/llvm/SourceImageBytes.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/WindowsEHNativeSource.h"
#include "neverd/backend/llvm/X86/X86RegistrationEntry.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64ExceptionReturn.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/X86/X86Unsupported.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MedCodeIdentity.h"
#include "neverd/ir/med/MedRawEnvironment.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/X86/X86CompactShape.h"
#include "neverd/ir/med/X86/X86FourSourceShape.h"
#include "neverd/ir/med/X86/X86LinuxNativeFrame.h"
#include "neverd/ir/med/X86/X86RegistrationEntry.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.h"
#include "neverd/loader/AArch64MemoryImage.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/ELF/PowerPCABI.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/X86/X64DispatchFrame.h"

#define DEBUG_TYPE "neverd-med-llvm-emitter"
#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Mangler.h"
#include "llvm/IR/Verifier.h"
#include "llvm/MC/BinaryRewrite.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// Only the exact address and spelling prove that a leading underscore
/// belongs to the object format. Index only the queries for this emission so
/// memory stays bounded by the functions under consideration.
using ObjectFunctionNames =
    llvm::DenseMap<std::pair<va_t, llvm::StringRef>, bool>;

ObjectFunctionNames
collectObjectFunctionNames(const BinaryImage *Img, BinaryFormat Format,
                           llvm::ArrayRef<MedFunc> Funcs,
                           llvm::ArrayRef<MedFunc> Declarations) {
  ObjectFunctionNames Names;
  if (!Img || Format != BinaryFormat::MachO)
    return Names;
  for (auto Functions : {Funcs, Declarations})
    for (const MedFunc &Func : Functions)
      if (llvm_name::fromObjectSymbol(Func.Name, Format) != Func.Name)
        Names.try_emplace({Func.Entry, Func.Name}, false);

  size_t Missing = Names.size();
  auto Match = [&](const auto &Symbols) {
    for (const auto &Symbol : Symbols) {
      if (!Missing)
        return;
      auto It = Names.find({Symbol.Addr, Symbol.Name});
      if (It != Names.end() && !It->second) {
        It->second = true;
        --Missing;
      }
    }
  };
  Match(Img->Symbols);
  Match(Img->Exports);
  return Names;
}

/// Records on \p Func's function the blocks a termination handler's local
/// unwind resumes it at (MedFunc::SEHHandlerUnwindTargets) that no edge of the
/// function reaches from its entry, over its branches and into its pads.
/// Printed C removes such a block with its code, while the handler names its
/// address as the parent plus an offset (resolveLiftedCodeAddress).
void noteUnreachedSEHUnwindTargets(
    const MedFunc &Func,
    const std::map<std::pair<va_t, int>, llvm::BasicBlock *> &Blocks) {
  if (Func.SEHHandlerUnwindTargets.empty())
    return;
  std::vector<std::pair<va_t, const llvm::BasicBlock *>> Targets;
  llvm::Function *Parent = nullptr;
  for (const MedBlock &Block : Func.Blocks) {
    const auto Found = Blocks.find({Func.Entry, Block.Id});
    if (Found == Blocks.end() || !Found->second->getParent() ||
        !Func.SEHHandlerUnwindTargets.count(Block.StartAddr))
      continue;
    Parent = Found->second->getParent();
    Targets.emplace_back(Block.StartAddr, Found->second);
  }
  if (!Parent || Parent->empty())
    return;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Reached;
  llvm::SmallVector<const llvm::BasicBlock *, 32> Work{
      &Parent->getEntryBlock()};
  while (!Work.empty()) {
    const llvm::BasicBlock *Block = Work.pop_back_val();
    if (Reached.insert(Block).second)
      llvm::append_range(Work, llvm::successors(Block));
  }
  llvm::sort(Targets, llvm::less_first());
  llvm::LLVMContext &Context = Parent->getContext();
  llvm::SmallVector<llvm::Metadata *, 4> Unreached;
  for (const auto &[Address, Block] : Targets)
    if (Block->getParent() == Parent && !Reached.contains(Block))
      Unreached.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(llvm::Type::getInt64Ty(Context), Address)));
  if (!Unreached.empty())
    Parent->setMetadata(windows_eh_md::UnreachedUnwindTargets,
                        llvm::MDTuple::get(Context, Unreached));
}

} // namespace

void MedLLVMEmitter::ensureImportStorageSnapshot() const {
  if (ImportStorageSnapshotImage == Img)
    return;
  ImportStorageSnapshotImage = Img;
  EffectiveImportStorageSlots.clear();
  ConflictingImportStorageSlots.clear();
  DataSymbolBindings.clear();
  ExternalFunctionPointerSlots.clear();
  if (!Img)
    return;
  DataSymbolBindings = collectDataSymbolBindings(*Img);
  ImportStorageSlotCollection ImportStorage = Img->collectImportStorageSlots();
  EffectiveImportStorageSlots = std::move(ImportStorage.Slots);
  ConflictingImportStorageSlots = std::move(ImportStorage.Conflicts);
  for (auto &[Slot, Name] : collectExternalFunctionPointers(*Img))
    if (!EffectiveImportStorageSlots.count(Slot) &&
        !ConflictingImportStorageSlots.count(Slot))
      ExternalFunctionPointerSlots.emplace(Slot, std::move(Name));
  // A word has one owner. A function-pointer variable is callable storage
  // that starts at an import's identity, which the lines above keep; the
  // data binding of the same word would start it at an alias instead.
  for (const auto &[Slot, Name] : ExternalFunctionPointerSlots) {
    (void)Name;
    DataSymbolBindings.erase(Slot);
  }
}

bool MedLLVMEmitter::sameCxxContinuationReturnValue(const MedVar &Left,
                                                    const MedVar &Right) {
  if (Left.Kind != Right.Kind || Left.TheArch != Right.TheArch ||
      Left.RenameTag != Right.RenameTag || Left.Id != Right.Id ||
      Left.SSAVer != Right.SSAVer || Left.Size != Right.Size ||
      Left.Provenance != Right.Provenance ||
      Left.AddressOwnerVA != Right.AddressOwnerVA)
    return false;
  switch (Left.Kind) {
  case MedVar::Reg:
  case MedVar::Param:
    return Left.RegOff == Right.RegOff;
  case MedVar::Stack:
    return Left.StackOff == Right.StackOff;
  case MedVar::Const:
    return Left.ConstVal == Right.ConstVal;
  default:
    return true;
  }
}

void MedLLVMEmitter::initializeCxxContinuationPlans(
    const std::vector<MedFunc> &Funcs, const std::vector<char> *BodyMask) {
  // Only a unit with catch metadata or return evidence needs target
  // arbitration. Once needed, every entry counts, even in another shard.
  if (llvm::none_of(Funcs, [](const MedFunc &Func) {
        return (Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx) ||
               !Func.CxxContinuationExits.empty();
      }))
    return;
  CxxContinuationPlans.resize(Funcs.size());

  for (size_t I = 0; I < Funcs.size(); ++I) {
    const MedFunc &Func = Funcs[I];
    CxxContinuationFunctionPlan &Plan = CxxContinuationPlans[I];
    Plan.SourceVA = Func.Entry;
    CxxContinuationFunctionEntries.insert(Func.Entry);
    if (Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx) {
      const ExceptionFunction &EH = *Func.ExceptionMetadata;
      const CxxExceptionInfo &Cxx = *EH.Cxx;
      Plan.CodeRangeBegin = EH.CodeRange.Begin;
      Plan.CodeRangeEnd = EH.CodeRange.End;
      Plan.NativeFuncInfoVA = Cxx.NativeFuncInfoVA;
      Plan.IsFH3RangeOwnerCandidate =
          EH.Kind == RuntimeFunctionKind::Primary &&
          EH.ParseStatus == ExceptionParseStatus::Complete &&
          Cxx.NativeEncoding == CxxExceptionInfo::Encoding::FH3;
      Plan.HasFH3GroupIdentity =
          EH.Kind == RuntimeFunctionKind::Primary &&
          EH.ParseStatus == ExceptionParseStatus::Complete &&
          EH.CodeRange.Begin < EH.CodeRange.End &&
          EH.CodeRange.Begin == Func.Entry &&
          EH.Personality == ExceptionPersonality::CxxFrameHandler3 &&
          Cxx.NativeEncoding == CxxExceptionInfo::Encoding::FH3 &&
          Cxx.NativeFuncInfoVA != 0 && Cxx.NativeFuncInfoVA != InvalidVA;
      Plan.IsSeparated = Cxx.IsSeparated;
      Plan.IsCatchFunclet = Cxx.IsCatchFunclet;
    }
    Plan.BodyEmitted = (!BodyMask || (*BodyMask)[I]) && !Func.Name.empty() &&
                       !Func.Blocks.empty();
    auto Name = EmittedFuncNames.find(Func.Entry);
    if (Name != EmittedFuncNames.end())
      Plan.SourceFunction = Mod->getFunction(Name->second);
    Plan.PreconditionsComplete =
        TargetArch == Arch::X64 && TargetFormat == BinaryFormat::COFF &&
        Plan.BodyEmitted && Plan.SourceFunction && Plan.HasFH3GroupIdentity &&
        Plan.IsSeparated && Plan.IsCatchFunclet &&
        Func.CxxContinuationExitAnalysisComplete &&
        !Func.CxxContinuationExits.empty();
    Plan.Bindings.reserve(Func.CxxContinuationExits.size());

    for (const MedCxxContinuationExitEvidence &Evidence :
         Func.CxxContinuationExits) {
      CxxContinuationReturnBinding Binding;
      Binding.BlockId = Evidence.BlockId;
      Binding.ReturnAddr = Evidence.ReturnAddr;
      Binding.ReturnSeq = Evidence.ReturnSeq;
      Binding.ReturnValue = Evidence.ReturnValue;
      if (std::optional<va_t> Target = Evidence.uniqueTarget())
        Binding.TargetVA = *Target;
      else
        Plan.PreconditionsComplete = false;
      if (Binding.BlockId < 0 || Binding.ReturnAddr == InvalidVA ||
          Binding.ReturnSeq < 0 || Binding.ReturnValue.Size == 0 ||
          Binding.ReturnValue.Size !=
              getTargetRegInfo(TargetArch).PointerSize ||
          Binding.TargetVA == InvalidVA ||
          Binding.ReturnAddr < Plan.CodeRangeBegin ||
          Binding.ReturnAddr >= Plan.CodeRangeEnd)
        Plan.PreconditionsComplete = false;

      for (const CxxContinuationReturnBinding &Previous : Plan.Bindings)
        if (Previous.BlockId == Binding.BlockId &&
            Previous.ReturnAddr == Binding.ReturnAddr &&
            Previous.ReturnSeq == Binding.ReturnSeq &&
            sameCxxContinuationReturnValue(Previous.ReturnValue,
                                           Binding.ReturnValue))
          Plan.PreconditionsComplete = false;
      Plan.Bindings.push_back(std::move(Binding));
    }
  }

  // Two source records resolving to the same lifted function (or the same
  // source VA) cannot independently own a RETURN occurrence.
  std::map<va_t, size_t> SeenSourceVAs;
  std::map<llvm::Function *, size_t> SeenSourceFunctions;
  for (size_t I = 0; I < CxxContinuationPlans.size(); ++I) {
    CxxContinuationFunctionPlan &Plan = CxxContinuationPlans[I];
    auto [VAIt, InsertedVA] = SeenSourceVAs.try_emplace(Plan.SourceVA, I);
    if (!InsertedVA) {
      Plan.PreconditionsComplete = false;
      CxxContinuationPlans[VAIt->second].PreconditionsComplete = false;
    }
    if (!Plan.SourceFunction)
      continue;
    auto [FunctionIt, InsertedFunction] =
        SeenSourceFunctions.try_emplace(Plan.SourceFunction, I);
    if (!InsertedFunction) {
      Plan.PreconditionsComplete = false;
      CxxContinuationPlans[FunctionIt->second].PreconditionsComplete = false;
    }
  }

  // A separated catch contribution is authorized only by one parent record in
  // the same native FuncInfo group, and that parent must declare this exact
  // catch entry exactly once in its handler map.
  for (size_t I = 0; I < CxxContinuationPlans.size(); ++I) {
    CxxContinuationFunctionPlan &CatchPlan = CxxContinuationPlans[I];
    if (!CatchPlan.HasFH3GroupIdentity || !CatchPlan.IsSeparated ||
        !CatchPlan.IsCatchFunclet)
      continue;
    size_t ParentCount = 0;
    size_t HandlerDeclarationCount = 0;
    for (size_t J = 0; J < CxxContinuationPlans.size(); ++J) {
      const CxxContinuationFunctionPlan &ParentPlan = CxxContinuationPlans[J];
      if (!ParentPlan.HasFH3GroupIdentity || !ParentPlan.IsSeparated ||
          ParentPlan.IsCatchFunclet ||
          ParentPlan.NativeFuncInfoVA != CatchPlan.NativeFuncInfoVA)
        continue;
      ++ParentCount;
      const MedFunc &Parent = Funcs[J];
      if (!Parent.ExceptionMetadata || !Parent.ExceptionMetadata->Cxx)
        continue;
      for (const CxxTryBlock &Try : Parent.ExceptionMetadata->Cxx->TryBlocks)
        for (const CxxCatchHandler &Handler : Try.Handlers)
          if (Handler.HandlerVA == CatchPlan.SourceVA)
            ++HandlerDeclarationCount;
    }
    if (ParentCount != 1 || HandlerDeclarationCount != 1)
      CatchPlan.PreconditionsComplete = false;
  }
}

void MedLLVMEmitter::finalizeCxxContinuationPlans() {
  if (CxxContinuationPlans.empty())
    return;
  std::vector<bool> Invalid(CxxContinuationPlans.size(), false);
  for (size_t I = 0; I < CxxContinuationPlans.size(); ++I) {
    CxxContinuationFunctionPlan &Plan = CxxContinuationPlans[I];
    Invalid[I] = !Plan.PreconditionsComplete;
    Plan.Complete = false;
    for (CxxContinuationReturnBinding &Binding : Plan.Bindings) {
      Binding.Return = nullptr;
      Binding.TargetBlock = nullptr;
    }
  }

  auto MetadataIndex =
      [](const llvm::Metadata *Metadata) -> std::optional<size_t> {
    const auto *AsConstant =
        llvm::dyn_cast_or_null<llvm::ConstantAsMetadata>(Metadata);
    const auto *Integer =
        AsConstant ? llvm::dyn_cast<llvm::ConstantInt>(AsConstant->getValue())
                   : nullptr;
    if (!Integer || Integer->getValue().getActiveBits() >
                        std::numeric_limits<size_t>::digits)
      return std::nullopt;
    return static_cast<size_t>(Integer->getZExtValue());
  };

  bool UnknownMarker = false;
  for (llvm::Function &Function : *Mod)
    for (llvm::BasicBlock &Block : Function)
      for (llvm::Instruction &Instruction : Block) {
        llvm::MDNode *Marker = Instruction.getMetadata(
            language_eh_md::InternalCxxContinuationReturnAttachment);
        if (!Marker)
          continue;
        Instruction.setMetadata(
            language_eh_md::InternalCxxContinuationReturnAttachment, nullptr);

        if (Marker->getNumOperands() != 2) {
          UnknownMarker = true;
          continue;
        }
        std::optional<size_t> PlanIndex =
            MetadataIndex(Marker->getOperand(0).get());
        std::optional<size_t> BindingIndex =
            MetadataIndex(Marker->getOperand(1).get());
        if (!PlanIndex || !BindingIndex ||
            *PlanIndex >= CxxContinuationPlans.size()) {
          UnknownMarker = true;
          continue;
        }
        CxxContinuationFunctionPlan &Plan = CxxContinuationPlans[*PlanIndex];
        if (*BindingIndex >= Plan.Bindings.size()) {
          Invalid[*PlanIndex] = true;
          continue;
        }
        auto *Return = llvm::dyn_cast<llvm::ReturnInst>(&Instruction);
        CxxContinuationReturnBinding &Binding = Plan.Bindings[*BindingIndex];
        if (!Return || Binding.Return) {
          Invalid[*PlanIndex] = true;
          continue;
        }
        Binding.Return = Return;
      }
  if (UnknownMarker)
    std::fill(Invalid.begin(), Invalid.end(), true);

  std::set<const llvm::Function *> PreparedLiftedFunctions;
  for (const auto &[Key, Block] : PreparedFuncBlocks) {
    (void)Key;
    if (Block && Block->getParent())
      PreparedLiftedFunctions.insert(Block->getParent());
  }
  auto IsPreparedLiftedFunction = [&](const llvm::Function *Function) {
    return Function && !Function->isDeclaration() &&
           PreparedLiftedFunctions.count(Function);
  };
  std::map<const llvm::Function *, const CxxContinuationFunctionPlan *>
      FunctionPlanOwners;
  std::set<const llvm::Function *> ConflictingFunctionPlanOwners;
  for (const CxxContinuationFunctionPlan &Plan : CxxContinuationPlans) {
    if (!Plan.SourceFunction)
      continue;
    auto [It, Inserted] =
        FunctionPlanOwners.try_emplace(Plan.SourceFunction, &Plan);
    if (!Inserted && It->second != &Plan)
      ConflictingFunctionPlanOwners.insert(Plan.SourceFunction);
  }
  auto ReturnedBlockAddress =
      [](const llvm::Value *Value) -> const llvm::BasicBlock * {
    for (unsigned Depth = 0;
         Value &&
         Depth != ::neverd::limits::backend::kMaxReturnedBlockAddressDepth;
         ++Depth) {
      if (const auto *Address = llvm::dyn_cast<llvm::BlockAddress>(Value))
        return Address->getBasicBlock();

      unsigned Opcode = 0;
      const llvm::Value *Operand = nullptr;
      if (const auto *Expression = llvm::dyn_cast<llvm::ConstantExpr>(Value)) {
        Opcode = Expression->getOpcode();
        if (Expression->getNumOperands() == 1)
          Operand = Expression->getOperand(0);
      } else if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Value)) {
        Opcode = Cast->getOpcode();
        Operand = Cast->getOperand(0);
      }
      if (!Operand || (Opcode != llvm::Instruction::PtrToInt &&
                       Opcode != llvm::Instruction::BitCast &&
                       Opcode != llvm::Instruction::AddrSpaceCast))
        return nullptr;
      Value = Operand;
    }
    return nullptr;
  };

  for (size_t I = 0; I < CxxContinuationPlans.size(); ++I) {
    CxxContinuationFunctionPlan &Plan = CxxContinuationPlans[I];
    bool Complete = !Invalid[I] && Plan.BodyEmitted &&
                    IsPreparedLiftedFunction(Plan.SourceFunction);
    std::set<const llvm::ReturnInst *> BoundReturns;
    for (const CxxContinuationReturnBinding &Binding : Plan.Bindings)
      if (!Binding.Return || !BoundReturns.insert(Binding.Return).second)
        Complete = false;
    if (Plan.SourceFunction)
      for (const llvm::BasicBlock &Block : *Plan.SourceFunction)
        for (const llvm::Instruction &Instruction : Block)
          if (const auto *Return =
                  llvm::dyn_cast<llvm::ReturnInst>(&Instruction);
              Return && !BoundReturns.count(Return))
            Complete = false;
    if (BoundReturns.size() != Plan.Bindings.size())
      Complete = false;
    for (CxxContinuationReturnBinding &Binding : Plan.Bindings) {
      if (!Binding.Return ||
          Binding.Return->getFunction() != Plan.SourceFunction ||
          Binding.TargetVA == InvalidVA ||
          ConflictingLiftedCodeBlocks.count(Binding.TargetVA)) {
        Complete = false;
        continue;
      }
      auto Target = LiftedCodeBlocks.find(Binding.TargetVA);
      if (Target == LiftedCodeBlocks.end() || !Target->second) {
        Complete = false;
        continue;
      }
      llvm::BasicBlock *TargetBlock = Target->second;
      llvm::Function *TargetFunction = TargetBlock->getParent();
      auto TargetOwnerIt = FunctionPlanOwners.find(TargetFunction);
      const CxxContinuationFunctionPlan *TargetOwner =
          TargetOwnerIt != FunctionPlanOwners.end() ? TargetOwnerIt->second
                                                    : nullptr;
      const CxxContinuationFunctionPlan *UniqueFH3RangeOwner = nullptr;
      size_t FH3RangeOwnerCount = 0;
      for (const CxxContinuationFunctionPlan &Candidate :
           CxxContinuationPlans) {
        if (!Candidate.IsFH3RangeOwnerCandidate ||
            Binding.TargetVA <= Candidate.CodeRangeBegin ||
            Binding.TargetVA >= Candidate.CodeRangeEnd)
          continue;
        UniqueFH3RangeOwner = &Candidate;
        ++FH3RangeOwnerCount;
      }
      if (TargetFunction == Plan.SourceFunction ||
          CxxContinuationFunctionEntries.count(Binding.TargetVA) != 0 ||
          !IsPreparedLiftedFunction(TargetFunction) ||
          ConflictingFunctionPlanOwners.count(TargetFunction) || !TargetOwner ||
          FH3RangeOwnerCount != 1 || UniqueFH3RangeOwner != TargetOwner ||
          !TargetOwner->HasFH3GroupIdentity || !TargetOwner->IsSeparated ||
          TargetOwner->IsCatchFunclet ||
          TargetOwner->NativeFuncInfoVA != Plan.NativeFuncInfoVA ||
          Binding.TargetVA <= TargetOwner->CodeRangeBegin ||
          Binding.TargetVA >= TargetOwner->CodeRangeEnd ||
          ReturnedBlockAddress(Binding.Return->getReturnValue()) !=
              TargetBlock) {
        Complete = false;
        continue;
      }
      Binding.TargetBlock = TargetBlock;
    }
    if (!Complete)
      for (CxxContinuationReturnBinding &Binding : Plan.Bindings)
        Binding.TargetBlock = nullptr;
    Plan.Complete = Complete;
  }
}

//===----------------------------------------------------------------------===//
// Type conversion helpers
//===----------------------------------------------------------------------===//

llvm::Type *MedLLVMEmitter::sizeToType(uint16_t Size) {
  if (Size == 0)
    return llvm::Type::getInt64Ty(*Ctx);
  unsigned Bits = static_cast<unsigned>(Size) * 8;
  if (Bits == 0)
    return llvm::Type::getInt64Ty(*Ctx);
  return llvm::IntegerType::get(*Ctx, Bits);
}

llvm::Type *MedLLVMEmitter::mapNdtype(const TypeRef &Ty) {
  if (!Ty)
    return llvm::Type::getInt64Ty(*Ctx);
  switch (Ty->Kind) {
  case NdTypeKind::Void:
    return llvm::Type::getVoidTy(*Ctx);
  case NdTypeKind::Float:
    return Ty->Size == 2    ? llvm::Type::getHalfTy(*Ctx)
           : Ty->Size == 4  ? llvm::Type::getFloatTy(*Ctx)
           : Ty->Size == 10 ? llvm::Type::getX86_FP80Ty(*Ctx)
                            : llvm::Type::getDoubleTy(*Ctx);
  case NdTypeKind::Vector:
    return llvm::FixedVectorType::get(mapNdtype(Ty->ElemType), Ty->ArrayCount);
  case NdTypeKind::Ptr:
    return llvm::PointerType::get(*Ctx, 0);
  case NdTypeKind::Int:
  case NdTypeKind::Unknown:
  default:
    return Ty->Size > 0 ? llvm::IntegerType::get(*Ctx, Ty->Size * 8)
                        : llvm::Type::getInt64Ty(*Ctx);
  }
}

bool MedLLVMEmitter::isFrameRelativeDisplacement(uint64_t Addr,
                                                 unsigned BitWidth) const {
  if (!FrameBaseInt)
    return false;
  // Sign-interpret the low BitWidth bits of Addr.  implicitTrunc keeps a value
  // whose top bit is set (a genuine negative displacement, or an address that
  // does not fit the signed range of BitWidth) from tripping APInt's N-bit
  // signed-range assertion; getSExtValue then yields the intended signed disp.
  int64_t Disp = llvm::APInt(BitWidth, Addr, /*isSigned=*/false,
                             /*implicitTrunc=*/true)
                     .getSExtValue();
  if (Disp >= 0)
    return false;
  // When FrameSize is known, bound-check the displacement.  When it is not
  // (e.g. stack analysis missed a slot) but we still have a synthetic frame
  // alloca, accept any reasonable negative offset — bare displacements like
  // -4 must not become absolute inttoptr addresses.
  uint64_t Abs = static_cast<uint64_t>(-(Disp + 1)) + 1;
  if (!CurMedFunc || CurMedFunc->FrameSize == 0)
    return Abs <= ::neverd::limits::backend::kMaxUnknownFrameDisplacement;
  return Abs <= static_cast<uint64_t>(CurMedFunc->FrameSize) + 128;
}

llvm::Value *MedLLVMEmitter::tryFrameRelativePtr(llvm::Value *Addr,
                                                 llvm::IRBuilder<> &Builder) {
  auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Addr);
  if (!CI || !FrameBaseInt)
    return nullptr;
  uint64_t VA = CI->getZExtValue();
  int64_t Disp = llvm::APInt(CI->getBitWidth(), VA, /*isSigned=*/false,
                             /*implicitTrunc=*/true)
                     .getSExtValue();
  // In a lifted function with a synthetic alloca frame, a bare negative
  // constant address is always a stack displacement (never an absolute VA).
  if (Disp >= 0)
    return nullptr;
  if (!isFrameRelativeDisplacement(VA, CI->getBitWidth()))
    return nullptr;
  auto *FrameTy = FrameBaseInt->getType();
  llvm::Value *Off =
      llvm::ConstantInt::get(FrameTy, static_cast<uint64_t>(Disp), true);
  llvm::Value *PtrInt = Builder.CreateAdd(FrameBaseInt, Off);
  if (Addr->getType() != PtrInt->getType())
    PtrInt = Builder.CreateIntCast(PtrInt, Addr->getType(), true, "sp_cast");
  return Builder.CreateIntToPtr(PtrInt, llvm::PointerType::get(*Ctx, 0),
                                "stackptr");
}

llvm::Value *MedLLVMEmitter::getMemoryPtr(llvm::Value *Addr,
                                          llvm::Type *ValType,
                                          llvm::IRBuilder<> &Builder) {
  if (auto *StackPtr = tryFrameRelativePtr(Addr, Builder))
    return StackPtr;

  if (Img) {
    uint64_t VA = 0;
    bool HaveVA = false;

    if (auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Addr)) {
      VA = CI->getZExtValue();
      HaveVA = true;
    }

    // Trace through PtrToInt(GlobalVariable) — produced by getVar for
    // addresses that were already resolved as global data references.
    if (!HaveVA) {
      if (auto *PTI = llvm::dyn_cast<llvm::PtrToIntOperator>(Addr)) {
        if (auto *GV =
                llvm::dyn_cast<llvm::GlobalVariable>(PTI->getPointerOperand()))
          return GV;
        if (auto *CE = llvm::dyn_cast<llvm::Constant>(PTI->getPointerOperand()))
          return const_cast<llvm::Constant *>(CE);
      }
    }

    if (HaveVA && VA != 0) {
      uint16_t Hint = 0;
      if (ValType && ValType->isSized()) {
        uint64_t Bits = Mod->getDataLayout().getTypeSizeInBits(ValType);
        if (Bits > 0 && Bits <= 64 && (Bits % 8) == 0)
          Hint = static_cast<uint16_t>(Bits / 8);
      }
      if (auto *G = tryResolveGlobalData(VA, Hint))
        return G;
    }
  }
  return Builder.CreateIntToPtr(Addr, llvm::PointerType::get(*Ctx, 0),
                                "memptr");
}

//===----------------------------------------------------------------------===//
// Function emission
//===----------------------------------------------------------------------===//

llvm::Function *MedLLVMEmitter::declareFunc(const MedFunc &Func) {
  llvm::StringRef EmittedName = Func.Name;
  if (auto It = EmittedFuncNames.find(Func.Entry); It != EmittedFuncNames.end())
    EmittedName = It->second;
  if (auto *Existing = Mod->getFunction(EmittedName))
    return Existing;
  if (&Func == PortableBody)
    return declarePortableX87Function(Func);

  const auto &TRI = getTargetRegInfo(TargetArch);
  auto *Vec2I64 = llvm::FixedVectorType::get(llvm::Type::getInt64Ty(*Ctx), 2);

  // The ABI type for a value carried in a floating-point/vector register: a
  // 16-byte register (x86 XMM, AArch64 V) takes the <2 x i64> vector so the
  // body's 16-byte register model flows through and LLVM's SSE/AAPCS lowering
  // assigns it to the FP register file; an 8/4-byte register (ARM D/S) takes a
  // scalar double/float so the AAPCS-VFP lowering assigns it to D/S. A proven
  // AAPCS64 scalar also keeps its scalar type at the ABI boundary: the wide
  // physical V-register model is not a source-language vector parameter.
  auto fpAbiType = [&](uint16_t ElemSize,
                       bool WholeVector = false) -> llvm::Type * {
    if (TargetArch == Arch::AArch64 && !WholeVector &&
        (ElemSize == sizeof(float) || ElemSize == sizeof(double)))
      return ElemSize == sizeof(float) ? llvm::Type::getFloatTy(*Ctx)
                                       : llvm::Type::getDoubleTy(*Ctx);
    const uint16_t ABIWidth = TRI.FPABIRegWidth != 0
                                  ? TRI.FPABIRegWidth
                                  : static_cast<uint16_t>(TRI.VecRegStride);
    if (ABIWidth >= 16)
      return Vec2I64;
    return ElemSize <= 4 ? llvm::Type::getFloatTy(*Ctx)
                         : llvm::Type::getDoubleTy(*Ctx);
  };

  llvm::Type *RetType;
  if (Func.hasTypeInfo())
    RetType = mapNdtype(Func.ReturnType);
  else
    RetType = llvm::Type::getIntNTy(*Ctx, TRI.PointerSize * 8);

  // A scalar floating-point return carried in a vector register (x86-64 XMM0,
  // AArch64 V0, ARM D0 for the internal VFP convention) is declared with the
  // register's ABI type so LLVM's calling-convention lowering places it there;
  // the caller reads the low lane.  Architectures that model the FP return in
  // the integer return register (ARM softfp external returns) keep the scalar
  // type.
  if (Func.hasTypeInfo() && Func.ReturnType &&
      Func.ReturnType->Kind == NdTypeKind::Float &&
      TRI.isVectorReg(TRI.fpReturnModelReg())) {
    // The i386 cdecl x87 (st0) return is a scalar FP type so LLVM lowers it to
    // the x87 stack; the XMM0-vector convention keeps the 16-byte vector type.
    RetType = Func.FPReturnViaX87 ? mapNdtype(Func.ReturnType)
                                  : fpAbiType(Func.ReturnType->Size,
                                              Func.ReturnsVectorRegister);
  }

  // AArch64: a narrow integer return is materialized by a sub-register write
  // (`mov w0,wN`) which the ISA zero-extends into the full X0, so the original
  // defines all 64 bits.  A narrow `ret i32` lets the backend fold the value
  // into a 64-bit op (`add x0,...,lsr #32`) and leave the high half dirty —
  // legal under the i32 ABI but diverging from the original's zero-extended X0.
  // Widen to the GPR width so the return is explicitly zero-extended.  (x86-64
  // needs no such fix: its 32-bit writes auto-zero the upper EAX→RAX bits.)
  // A source projection can also expose the low bytes proved by type
  // inference when the rest of the register has no recovered value, or
  // forward a typed W0 result without widening the source declaration.
  if (TargetArch == Arch::AArch64 && RetType->isIntegerTy() &&
      RetType->getIntegerBitWidth() < 64 &&
      !(PreserveUnknownSourceValues &&
        ((Func.SourceParametersBound && Func.SourceTypeHint) ||
         Func.DefinedReturnBytes * 8 >= RetType->getIntegerBitWidth() ||
         (RetType->isIntegerTy(32) && forwardedAArch64WordResult(Func)))))
    RetType = llvm::Type::getInt64Ty(*Ctx);

  auto ParamIRType = [&](uint16_t Size) -> llvm::Type * {
    if (Size == 16)
      return Vec2I64;
    if (Size == 32)
      return llvm::FixedVectorType::get(llvm::Type::getInt64Ty(*Ctx), 4);
    return sizeToType(Size);
  };
  bool HaveTypes =
      Func.hasTypeInfo() && Func.TypedParams.size() == Func.Params.size();
  std::vector<llvm::Type *> ParamTypes;
  for (size_t I = 0; I < Func.Params.size(); ++I) {
    const auto &P = Func.Params[I];
    // A floating-point / vector argument register (XMM0-7, V0-7, ARM D0-7)
    // takes its register ABI type so LLVM's calling-convention lowering assigns
    // it to the FP register file; declaring it an integer would route it
    // through the integer registers instead.
    if (P.RegOff != kNoParamReg && TRI.isFPArgReg(P.RegOff, TargetFormat)) {
      if (isPowerPC(TargetArch) && HaveTypes && Func.TypedParams[I].Type &&
          Func.TypedParams[I].Type->Kind == NdTypeKind::Vector) {
        ParamTypes.push_back(mapNdtype(Func.TypedParams[I].Type));
        continue;
      }
      const auto Scalar = Func.FPParamScalarBytes.find(P.RegOff);
      // A declared Win64 placeholder has no physical vector read. Pass its
      // scalar unchanged, including when a wrapper merely forwards it.
      if (TargetArch == Arch::X64 && TargetFormat == BinaryFormat::COFF &&
          P.Id == -1 && Scalar != Func.FPParamScalarBytes.end() &&
          Scalar->second == P.Size &&
          (P.Size == sizeof(float) || P.Size == sizeof(double))) {
        ParamTypes.push_back(floatingCallElementType(*Ctx, P.Size));
        continue;
      }
      ParamTypes.push_back(
          fpAbiType((TargetArch == Arch::AArch64 || isMIPS(TargetArch)) &&
                            Scalar != Func.FPParamScalarBytes.end()
                        ? Scalar->second
                        : P.Size));
      continue;
    }
    if (HaveTypes)
      ParamTypes.push_back(mapNdtype(Func.TypedParams[I].Type));
    else
      ParamTypes.push_back(ParamIRType(P.Size));
  }

  // A small struct returned by value across multiple registers: build the LLVM
  // aggregate from the recovered field registers so the backend's calling-
  // convention lowering places each field in its return register (x86-64 SysV
  // eightbytes -> RAX/RDX/XMM0/XMM1; AArch64 non-HFA -> X0/X1, HFA -> V0..V3).
  if (TargetArch == Arch::X64 && TargetFormat == BinaryFormat::COFF &&
      !Func.IsVariadic && Func.Params.size() == 2 && Func.MultiReturn.empty()) {
    if (auto KindIt = SEHCallbackKinds.find(Func.Entry);
        KindIt != SEHCallbackKinds.end()) {
      auto *PtrTy = llvm::PointerType::get(*Ctx, 0);
      if (KindIt->second == SEHScopeKind::Filter) {
        RetType = llvm::Type::getInt32Ty(*Ctx);
        ParamTypes = {PtrTy, PtrTy};
      } else if (KindIt->second == SEHScopeKind::Finally) {
        RetType = llvm::Type::getVoidTy(*Ctx);
        ParamTypes.assign({llvm::Type::getInt8Ty(*Ctx), PtrTy});
      }
    }
  }

  if (!Func.MultiReturn.empty()) {
    std::vector<llvm::Type *> FieldTypes;
    for (const auto &RR : Func.MultiReturn) {
      uint16_t Sz = RR.Size ? RR.Size : 8;
      if (RR.IsFP && TargetArch == Arch::AArch64 &&
          Sz == kSourceAArch64Vector128Bytes)
        FieldTypes.push_back(Vec2I64);
      else if (RR.IsFP)
        FieldTypes.push_back(Sz <= 4 ? llvm::Type::getFloatTy(*Ctx)
                                     : llvm::Type::getDoubleTy(*Ctx));
      else
        FieldTypes.push_back(llvm::Type::getIntNTy(*Ctx, Sz * 8));
    }
    RetType = llvm::StructType::get(*Ctx, FieldTypes);
  }

  const bool ResumesParent =
      AnalysisRecoveryForSource && Img &&
      !med_llvm_eh::sehHandlerResumes(*Img, Func, SEHCallbackBodies).empty();
  if (ResumesParent)
    RetType = llvm::Type::getIntNTy(*Ctx, TRI.PointerSize * 8);

  const bool DispatchFrame = Img && PreserveUnknownSourceValues &&
                             !Func.SourceTypeHint && !Func.AnalystStackFrame &&
                             x64DispatchFrame(*Img, Func.Entry).has_value();
  if (DispatchFrame)
    if (const auto *Prototype =
            libc::windowsKernelPrototype(Img->getFunctionNameAt(Func.Entry))) {
      // A service bridge forwards the physical entry bank and argument slots.
      // Its internal dispatcher's inferred reads cannot shorten the documented
      // service signature, including stack arguments unused in the bridge IR.
      ParamTypes.resize(Prototype->ArgCount);
      for (size_t I = 0; I < ParamTypes.size(); ++I)
        if (!ParamTypes[I] || !ParamTypes[I]->isPointerTy())
          ParamTypes[I] = sizeToType(Prototype->ArgWidths[I]);
    }

  const auto *RecordABI = Func.SourceParametersBound && Func.SourceTypeHint &&
                                  Func.SourceTypeHint->MIPSRecords
                              ? &*Func.SourceTypeHint
                              : nullptr;
  std::vector<SourceABIParameter> Pieces;
  if (RecordABI) {
    Pieces = sourceABIParameters(*RecordABI);
    if (Pieces.size() != ParamTypes.size() || Func.IsVariadic)
      throw std::invalid_argument(
          "A MIPS record entry lost its bound parameter pieces");
    for (unsigned I = 0; I < Pieces.size(); ++I)
      ParamTypes[I] = llvmMIPSRecordPieceType(*Ctx, Pieces[I], *RecordABI);
    RetType = llvmSourceCallResultType(*Ctx, *RecordABI);
  }
  auto *FuncTy = llvm::FunctionType::get(RetType, ParamTypes, Func.IsVariadic);
  auto *LLVMFunc = llvm::Function::Create(
      FuncTy, llvm::GlobalValue::ExternalLinkage, EmittedName, Mod);
  if (ResumesParent)
    LLVMFunc->addFnAttr(windows_eh_md::HandlerResumesParent);
  // AArch64 hands result storage in X8, which the function takes as its last
  // parameter (detectIndirectResultParam): source C gives it a native entry
  // (stateAArch64IndirectResults).
  if (const uint64_t IRR = TRI.indirectResultReg();
      IRR && TargetArch == Arch::AArch64 && !Func.Params.empty() &&
      Func.Params.back().RegOff == IRR &&
      ParamTypes.size() == Func.Params.size() &&
      !(Img && isGoCode(*Img, Func.Entry)))
    LLVMFunc->addFnAttr(kAArch64IndirectResultParam,
                        std::to_string(Func.Params.size() - 1));
  if (Func.I386Regparm && !Func.IsVariadic && !Func.SourceTypeHint &&
      ParamTypes.size() == Func.Params.size())
    LLVMFunc->addFnAttr(LLVMSourceI386Regparm,
                        std::to_string(*Func.I386Regparm));
  else if (TargetArch == Arch::X86 && PreserveUnknownSourceValues && Img &&
           !Func.SourceTypeHint && !Func.AnalystStackFrame &&
           !Func.IsVariadic && ParamTypes.size() == 1 &&
           ParamTypes.front()->isIntegerTy(32) &&
           !i386LinuxECXFrame(*Img, Func.Entry, Func.Name).empty())
    LLVMFunc->addFnAttr(LLVMSourceI386ECXArgument);
  if (PreserveUnknownSourceValues && Func.SourceParametersBound &&
      Func.SourceTypeHint && Func.ReturnType &&
      Func.ReturnType->Kind == NdTypeKind::Int && Func.ReturnType->IsSigned &&
      RetType->isIntegerTy(Func.ReturnType->Size * 8))
    LLVMFunc->addFnAttr(LLVMSourceSignedResult);
  if (RecordABI)
    LLVMFunc->setAttributes(mips::recordCallAttributes(
        *Ctx, LLVMFunc->getAttributes(), *RecordABI, Pieces));
  if (sourceComplexComponentBytes(Func.ReturnType)) {
    LLVMFunc->addFnAttr(LLVMSourceComplexResult);
    if (!readLLVMSourceComplexResult(RetType, LLVMFunc->getAttributes()))
      throw std::invalid_argument("A complex source result lost its LLVM type");
  }
  if (Func.HasDeclaredMIPSIntegerResult &&
      RetType->isIntegerTy(Func.ReturnType->Size * 8))
    LLVMFunc->setAttributes(mips::integerResultAttributes(
        *Ctx, LLVMFunc->getAttributes(), Func.ReturnType->Size,
        Func.ReturnType->IsSigned, TargetArch));
  if (mips::imagePreservesDSPControl(Img))
    mips::applyDSPSourceAttributes(*LLVMFunc);
  if (mips::sourceAvoidsMSA(TargetArch, Img))
    mips::applyNoMSASourceAttributes(*LLVMFunc);
  if (Img && isMIPS(TargetArch))
    if (const auto Mode = Img->instructionModeAt(Func.Entry))
      mips::applyInstructionModeLLVMAttributes(*LLVMFunc, *Mode);
  // The physical source entry is independent of native EH admission. Assign
  // its checked stack convention before any earlier caller sees the symbol.
  if (TargetArch == Arch::X86 && TargetFormat == BinaryFormat::COFF &&
      Func.RegistrationSEHEntryPopBytes &&
      hasX86RegistrationSEHEntryContract(Func))
    if (const auto ABI = getX86RegistrationEntryABI(Func, *LLVMFunc))
      LLVMFunc->setCallingConv(*ABI);
  if (HaveTypes)
    for (auto &Argument : LLVMFunc->args())
      if (Argument.getArgNo() < Func.TypedParams.size()) {
        const auto &Type = Func.TypedParams[Argument.getArgNo()].Type;
        if (PreserveUnknownSourceValues && Func.SourceParametersBound &&
            Func.SourceTypeHint)
          writeLLVMSourceScalarParameter(Argument, Type);
        else
          writeLLVMSourcePointerParameter(Argument, Type);
      }
  if (DispatchFrame)
    LLVMFunc->setCallingConv(llvm::CallingConv::Win64);
  // Recovered parameters are ordered by independent ABI register banks, then
  // incoming stack slots. A resolved indirect call can have surplus registers
  // in either bank; retaining these boundaries prevents positional coercion
  // from feeding an integer scratch value to an FP-only function.
  if (!(TargetArch == Arch::X64 && TargetFormat == BinaryFormat::COFF)) {
    const auto IntegerRegisters = TRI.integerParamRegs(TargetFormat);
    unsigned Integers = 0, Floating = 0;
    unsigned LastBank = 0;
    bool Canonical = ParamTypes.size() == Func.Params.size();
    for (const auto &P : Func.Params) {
      unsigned Bank = 2;
      if (P.RegOff != kNoParamReg)
        Bank = TRI.isFPArgReg(P.RegOff, TargetFormat) ? 1 : 0;
      Canonical &= Bank >= LastBank;
      // Dedicated result/context registers use a separate reconstructed ABI;
      // they are not another ordinary integer argument-bank slot.
      if (Bank == 0)
        Canonical &= std::find(IntegerRegisters.begin(), IntegerRegisters.end(),
                               P.RegOff) != IntegerRegisters.end();
      LastBank = Bank;
      Integers += Bank == 0;
      Floating += Bank == 1;
    }
    if (Canonical)
      setLLVMArgumentBanks(*LLVMFunc, Integers, Floating);
  }
  // A lifted function is defined in this same module, so its address is fixed
  // at link time — mark it dso_local so a `ptrtoint @func` reference (a
  // function pointer) under the PIC relocation model is materialized by direct
  // page-relative addressing (`lea rip` / `adrp+add`) instead of a GOT load.
  // The recompiled object carries no GOT, so a GOT-indirected function pointer
  // would read unmapped memory.  Mirrors the dso_local data globals.  External
  // call targets keep default visibility (declared elsewhere, may be imports).
  LLVMFunc->setDSOLocal(true);
  if (!PortableBody && isRISCV(TargetArch)) {
    std::string Features = RISCVProfile::BaseFeature;
    if (Img) {
      const auto &P = Img->RISCV;
#define NEVERD_RISCV_EXTENSION(Member, Name, Major, MaxMinor, Emit)            \
  if (Emit)                                                                    \
    Features += ",+" Name;
#include "neverd/lift/RISCV/RISCVExtensions.def"
    }
    LLVMFunc->addFnAttr("target-features", Features);
  } else if (!PortableBody && isPowerPC(TargetArch) &&
             (RetType->isVectorTy() ||
              llvm::any_of(ParamTypes,
                           [](llvm::Type *T) { return T->isVectorTy(); }))) {
    LLVMFunc->addFnAttr("target-features", ppc::VMXFeature);
  }
  LLVMFunc->addFnAttr(llvm::Attribute::NullPointerIsValid);
  if (Func.DoesNotReturn)
    LLVMFunc->addFnAttr(llvm::Attribute::NoReturn);
  rewrite_source::setOriginalVA(*LLVMFunc, Func.Entry);
  writeSourceFrameBytes(*LLVMFunc, Func.FrameBytes);
  writeSourceImageBytes(*LLVMFunc, Func.ImageBytes);
  return LLVMFunc;
}

//===----------------------------------------------------------------------===//
// Module emission
//===----------------------------------------------------------------------===//

/// The data addresses the functions name in complete address occurrences
/// (IdentityPreservingDataAddrs).
static std::set<uint64_t>
identityPreservingDataAddresses(const std::vector<MedFunc> &Funcs,
                                const BinaryImage *Img) {
  std::set<uint64_t> Addresses;
  for (const MedFunc &Func : Funcs)
    for (const MedBlock &Block : Func.Blocks) {
      for (const MedOp &Op : Block.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isConst() &&
              (Op.Inputs[I].Provenance ==
                   ConstantAddressProvenance::DataAddress ||
               (Op.Inputs[I].Provenance == ConstantAddressProvenance::Address &&
                (!Img || !Img->isCodeAddress(Op.Inputs[I].ConstVal)))))
            Addresses.insert(Op.Inputs[I].ConstVal);
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &[Pred, Arg] : Phi.Args) {
          (void)Pred;
          if (Arg.isConst() &&
              (Arg.Provenance == ConstantAddressProvenance::DataAddress ||
               (Arg.Provenance == ConstantAddressProvenance::Address &&
                (!Img || !Img->isCodeAddress(Arg.ConstVal)))))
            Addresses.insert(Arg.ConstVal);
        }
    }
  return Addresses;
}

std::pair<bool, bool> MedLLVMEmitter::checkBodies(
    const std::vector<MedFunc> &Funcs, Arch TheArch, const BinaryImage *Img_,
    const std::vector<char> *BodyMask, const CheckedUnit *Unit) {
  // Module prepasses inspect every supplied function, including masked
  // bodies. Validate mutable storage and metadata before any such traversal,
  // then reuse the same plan during emission.
  // Filtering hides no requirement: a body the module only declares must
  // also be one whose contract its LLVM can keep, unless another module of
  // the unit writes it or the unit notes it left out
  // (setMaskedBodiesOwnedElsewhere). A refused body the module writes is
  // named (RefusedBodies), and the rest are checked before the first refusal
  // is thrown, so that a unit that leaves such bodies out can emit again
  // without them. A malformed operation fails at once.
  bool WritesMISA = false;
  bool PreserveDSPControl = mips::sourcePreservesDSPControl(TheArch, Img_);
  // The unit checked every body another module writes and read what each
  // contributes (checkUnitForShards).
  if (Unit) {
    WritesMISA = Unit->WritesMISA;
    PreserveDSPControl |= Unit->PreserveDSPControl;
  }
  for (size_t Index = 0; Index != Funcs.size(); ++Index) {
    const MedFunc &Func = Funcs[Index];
    const bool WritesBody = !BodyMask || (*BodyMask)[Index];
    if (Unit && !WritesBody && !Func.SkippedSSA)
      continue;
    ++CheckedBodies;
    const bool ChecksBody = WritesBody || !MaskedBodiesOwnedElsewhere;
    std::optional<std::string> Refusal;
    const auto Refuse = [&](std::string Reason) {
      // The first refusal in order is the one thrown.
      if (!WritesBody)
        throw std::runtime_error(RefusedBodies.empty()
                                     ? std::move(Reason)
                                     : RefusedBodies.front().Reason);
      if (!Refusal)
        Refusal = std::move(Reason);
    };
    std::optional<AArch64ImmediateMedBases> MemoryBases;
    if (TheArch == Arch::AArch64 && ChecksBody)
      MemoryBases.emplace(Func);
    if (const char *Error = validateAArch64SVEState(Func, TheArch))
      throw std::runtime_error(Error);
    if (Func.HasUnresolvedSEHFrame && !PreserveUnknownSourceValues)
      throw std::runtime_error(
          "Windows SEH source projection has an unresolved runtime stack in " +
          Func.Name);
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops) {
        if (isMedRawAnalysisOperation(Op) || isMedArchitecturalValue(Op))
          llvm::report_fatal_error(
              "raw environment requirement has no LLVM runtime contract");
        if (Op.Opcode == NdOp::INTRINSIC && !Op.Inputs.empty() &&
            Op.Inputs[0].isConst() &&
            isAArch64WritebackMemoryIntrinsic(
                static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
            (TheArch != Arch::AArch64 ||
             !aarch64WritebackMemoryMedShapeIsValid(Op)))
          throw std::runtime_error(kWritebackMalformed);
        if (Op.Opcode == NdOp::INTRINSIC && !hasValidMedIntrinsicId(Op))
          llvm::report_fatal_error(
              "intrinsic has an invalid intrinsic ID shape");
        if (Op.Opcode == NdOp::INTRINSIC) {
          const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
          WritesMISA |= riscv::isMISAUpdate(Id);
          if (mips::isDSPControlIntrinsic(Id)) {
            if (!mipsScalarMedShapeIsValid(Op, TheArch))
              throw std::invalid_argument(mips::kMalformedScalar);
            PreserveDSPControl = true;
          }
          if (mips::requiresSystemState(Id)) {
            if (!mipsScalarMedShapeIsValid(Op, TheArch))
              throw std::runtime_error(mips::kMalformedScalar);
            if (ChecksBody)
              Refuse(mips::kStatefulSourceUnsupported);
          }
          if ((Id == Intrinsic::Eret && TheArch != Arch::AArch64) ||
              !aarch64ExceptionReturnShapeIsValid(
                  Id, Op.NumInputs, Op.Output.Size, Op.IntrinsicOutputs.size()))
            throw std::runtime_error(kAArch64ExceptionReturnMalformed);
          if (Id == Intrinsic::X86FourSourceMemory &&
              ((TheArch != Arch::X86 && TheArch != Arch::X64) ||
               !x86FourSourceShapeIsValid(x86FourSourceMedShape(Op, TheArch))))
            throw std::invalid_argument(X86FourSourceMalformed);
          if (isX86CompactMemory(Id) &&
              ((TheArch != Arch::X86 && TheArch != Arch::X64) ||
               !x86CompactShapeIsValid(Id, x86CompactMedShape(Op, TheArch))))
            throw std::invalid_argument(X86CompactMalformed);
          if (const char *Reason =
                  ChecksBody ? x86NonlocalControlTransferReason(Id) : nullptr)
            Refuse(Reason);
          if (isAArch64AddressMemoryIntrinsic(Id)) {
            if (TheArch != Arch::AArch64 ||
                !aarch64AddressMemoryMedShapeIsValid(Op))
              throw std::runtime_error(kAddressMemoryMalformed);
            const auto Instruction = *aarch64AddressMemoryInstruction(
                Op.Inputs[kAddressMemoryWordOperand + 1].ConstVal);
            const auto &Base = Op.Inputs[kAddressMemoryBaseOperand + 1];
            if (ChecksBody && Img_ && !Instruction.hasRegisterIndex() &&
                !MemoryBases->supports(*Img_, Instruction, Base))
              Refuse(kAddressMemoryImmediateImageUnsupported);
            if (const char *Reason =
                    ChecksBody ? Instruction.sourceBaseFailure(
                                     Img_ != nullptr,
                                     Instruction.stackBase() && !Img_ &&
                                         MemoryBases->supportsRawSP(Base))
                               : nullptr)
              Refuse(Reason);
          }
          if (ChecksBody && isAArch64WritebackMemoryIntrinsic(Id)) {
            const auto Instruction = *aarch64WritebackMemoryInstruction(
                Op.Inputs[kWritebackWordOperand + 1].ConstVal);
            if (const char *Reason = Instruction.sourceBaseFailure(
                    Img_ != nullptr,
                    Instruction.stackBase() && !Img_ &&
                        MemoryBases->supportsRawSP(
                            Op.Inputs[kWritebackBaseOperand + 1])))
              Refuse(Reason);
            if (Img_ &&
                !MemoryBases->supports(*Img_, Instruction,
                                       Op.Inputs[kWritebackBaseOperand + 1]))
              Refuse(kAddressMemoryImmediateImageUnsupported);
          }
          if (isAArch64PAuthLoadIntrinsic(Id)) {
            if (TheArch != Arch::AArch64 ||
                !aarch64PAuthLoadMedShapeIsValid(Op))
              throw std::runtime_error(kPAuthLoadMalformed);
            const auto Instruction =
                *aarch64PAuthLoadInstruction(Op.Inputs[2].ConstVal);
            if (const char *Reason =
                    ChecksBody
                        ? Instruction.sourceBaseFailure(
                              Img_ != nullptr,
                              Instruction.stackBase() && !Img_ &&
                                  MemoryBases->supportsRawSP(Op.Inputs[1]))
                        : nullptr)
              Refuse(Reason);
          }
          if (isPortableX87Intrinsic(Id) && &Func != PortableBody)
            throw std::invalid_argument(
                "portable x87 helpers require a prepared emission entry");
          if (Id == Intrinsic::A64_PACMPending)
            throw std::runtime_error(kAArch64PAuthMalformedOperation);
          if (aarch64_sve::vectorOperation(Id) &&
              (TheArch != Arch::AArch64 || !aarch64VectorMedShapeIsValid(Op)))
            throw std::runtime_error(aarch64_sve::kMalformedVector);
          if (Id == Intrinsic::A64_SvePtrue &&
              (TheArch != Arch::AArch64 || !aarch64PtrueMedShapeIsValid(Op)))
            throw std::runtime_error(aarch64_sve::kMalformedPtrue);
          if (x87ValueInfo(Id) &&
              !x87ValueShapeIsValid(x87ValueMedShape(Op, TheArch)))
            llvm::report_fatal_error(
                "invalid x87 scalar value/status contract");
          if (isX87GuardedValueIntrinsic(Id) &&
              !x87GuardedValueShapeIsValid(
                  x87GuardedValueMedShape(Op, TheArch)))
            llvm::report_fatal_error(
                "invalid guarded x87 value/control contract");
        }
        if (ChecksBody && Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
            Op.Inputs[0].isConst() &&
            Op.Inputs[0].ConstVal == static_cast<uint64_t>(Intrinsic::X87Fxam))
          Refuse("FXAM requires a proven x87 slot tag and payload in " +
                 Func.Name);
      }
    if (Refusal) {
      RefusedBodies.push_back({Index, std::move(*Refusal)});
      continue;
    }
    if (!Func.SkippedSSA)
      continue;
    if (Img_)
      throw std::runtime_error(
          "mutable LLVM source does not support image relocation");
    std::string Error;
    auto Plan = analyzeMedMutableSource(Func, TheArch, &Error);
    if (!Plan)
      throw std::runtime_error(Error);
    MutableSourcePlans.emplace(&Func, std::move(*Plan));
  }
  if (!RefusedBodies.empty())
    throw std::runtime_error(RefusedBodies.front().Reason);
  return {WritesMISA, PreserveDSPControl};
}

// Unselected definitions still need a single declaration independent of
// which caller a shard visits first. Keep declared, floating and explicit
// aggregate ABIs out of the implicit i386 integer-pair evidence.
static std::shared_ptr<const MedLLVMEmitter::DirectCalls>
directCallShapes(const std::vector<MedFunc> &Funcs, const BinaryImage *Image) {
  auto Calls = std::make_shared<MedLLVMEmitter::DirectCalls>();
  const bool ArmKernel = Image && Image->AArch64LinuxKernel;
  const bool Kernel32 = Image && Image->Arch == Arch::X86 && Image->isELF() &&
                        isLinuxKernelTypeImage(*Image);
  for (const auto &Func : Funcs)
    for (const MedCallInfo &CI : Func.CallInfos) {
      if (CI.IsIndirect)
        continue;
      const size_t Count = CI.Args.size();
      auto [It, Inserted] = Calls->try_emplace(
          CI.TargetAddr, MedLLVMEmitter::DirectCallShape{Count, Count});
      if (!Inserted) {
        It->second.Minimum = std::min(It->second.Minimum, Count);
        It->second.Maximum = std::max(It->second.Maximum, Count);
      }
      if (ArmKernel && (Inserted || It->second.LinuxDeclaration)) {
        const auto *Signature =
            aarch64LinuxDirectDeclaration(CI, CI.TargetAddr);
        auto &Known = It->second.LinuxDeclaration;
        if (Inserted)
          Known = Signature;
        else if (Signature != Known &&
                 (!Signature || !equalSourceABIs(*Known, *Signature)))
          Known = nullptr;
      }
    }
  if (Kernel32)
    for (const auto &Func : Funcs)
      for (const auto &Block : Func.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && !Op.Dead && Op.NumInputs &&
              Op.Inputs[0].isConst() && Op.Output.Kind == MedVar::Temp &&
              Op.Output.Size == 8 && !Op.RegisterReturnFields &&
              !Op.ScalarCallSignature && !Op.SourceCallHint &&
              !Op.X87ArgumentInput)
            if (auto It = Calls->find(Op.Inputs[0].ConstVal);
                It != Calls->end())
              It->second.IntegerPair = true;
  return Calls;
}

std::shared_ptr<const MedLLVMEmitter::CheckedUnit>
MedLLVMEmitter::checkUnitForShards(const std::vector<MedFunc> &Funcs,
                                   Arch TheArch, const BinaryImage *Image) {
  if (!MaskedBodiesOwnedElsewhere)
    return nullptr;
  RefusedBodies.clear();
  MutableSourcePlans.clear();
  const std::vector<char> WritesNone(Funcs.size(), 0);
  auto Unit = std::make_shared<CheckedUnit>();
  try {
    std::tie(Unit->WritesMISA, Unit->PreserveDSPControl) =
        checkBodies(Funcs, TheArch, Image, &WritesNone, nullptr);
  } catch (const std::exception &) {
    // Each shard meets the failure in its own checks.
    return nullptr;
  }
  Unit->Funcs = &Funcs;
  Unit->Img = Image;
  Unit->TheArch = TheArch;
  Unit->Calls = directCallShapes(Funcs, Image);
  Unit->IdentityPreservingDataAddrs =
      std::make_shared<const std::set<uint64_t>>(
          identityPreservingDataAddresses(Funcs, Image));
  return Unit;
}

std::unique_ptr<llvm::Module>
MedLLVMEmitter::emit(const std::vector<MedFunc> &Funcs, llvm::LLVMContext &LCtx,
                     const std::string &ModName, Arch TheArch,
                     const std::vector<std::pair<va_t, std::string>> &Imports,
                     const BinaryImage *Img_, BinaryFormat Fmt,
                     bool MergeableGlobals_,
                     const std::vector<char> *BodyMask) {
  return emitImpl(Funcs, LCtx, ModName, TheArch, Imports, Img_, Fmt,
                  MergeableGlobals_, BodyMask, Verification::Emitter);
}

std::unique_ptr<llvm::Module> MedLLVMEmitter::emitImpl(
    const std::vector<MedFunc> &Funcs, llvm::LLVMContext &LCtx,
    const std::string &ModName, Arch TheArch,
    const std::vector<std::pair<va_t, std::string>> &Imports,
    const BinaryImage *Img_, BinaryFormat Fmt, bool MergeableGlobals_,
    const std::vector<char> *BodyMask, Verification Owner) {

  // A rejected generation must not expose RETURN bindings into an
  // earlier module, including when input validation throws.
  CxxContinuationPlans.clear();
  CxxContinuationFunctionEntries.clear();
  ActiveCxxContinuationPlan.reset();
  RefusedBodies.clear();
  if (AnalysisRecoveryForSource)
    for (const auto &F : Funcs)
      if (!F.AnalysisOnly &&
          std::any_of(F.JumpTables.begin(), F.JumpTables.end(),
                      [](const auto &T) { return T.AnalysisOnly; }))
        throw std::runtime_error(
            "Tentative dispatch requires an analysis-only function");
  if (!AnalystSourceProjection) {
    for (const auto &F : Funcs) {
      if (!AnalysisRecoveryForSource &&
          (F.AnalysisOnly ||
           std::any_of(F.JumpTables.begin(), F.JumpTables.end(),
                       [](const auto &T) { return T.AnalysisOnly; })))
        throw std::runtime_error(
            "Tentative analysis recovery cannot authorize binary output");
      if (F.AnalystStackFrame)
        throw std::runtime_error(
            "Analyst stack corrections require a private source projection");
    }
  }
  MutableSourcePlans.clear();
  MutableReturnValue.reset();
  EmittingMutableBody = false;
  MutableValueBlock = nullptr;
  MutableBlockValues.clear();
  if (BodyMask && BodyMask->size() != Funcs.size())
    return nullptr;

  // A unit whose shards share its checks is this unit only when every input
  // matches the one it checked.
  const CheckedUnit *Unit = nullptr;
  if (CheckedUnitFacts && BodyMask && MaskedBodiesOwnedElsewhere &&
      CheckedUnitFacts->Funcs == &Funcs && CheckedUnitFacts->Img == Img_ &&
      CheckedUnitFacts->TheArch == TheArch)
    Unit = CheckedUnitFacts.get();
  bool WritesMISA = false, PreserveDSPControl = false;
  std::tie(WritesMISA, PreserveDSPControl) =
      checkBodies(Funcs, TheArch, Img_, BodyMask, Unit);
  LeftOutEntries.clear();
  if (MaskedBodiesLeftOut && BodyMask)
    for (size_t Index = 0; Index != Funcs.size(); ++Index)
      if (!(*BodyMask)[Index])
        LeftOutEntries.insert(Funcs[Index].Entry);

  Ctx = &LCtx;
  auto Mod_ = std::make_unique<llvm::Module>(ModName, LCtx);
  Mod = Mod_.get();
  if (Img_ && Img_->MachOSharedCache)
    Mod_->addModuleFlag(llvm::Module::Error,
                        macho_loader::cache_load::kAnalysisFlag, 1);
  if (Img_ && (Img_->isArm64e() || !Img_->MachOAuthenticatedPointers.empty()))
    Mod_->addModuleFlag(llvm::Module::Error, kArm64eAnalysisModuleFlag, 1);
  if (PortableBody) {
    Mod_->setTargetTriple(llvm::Triple(PortableOutputTriple));
    Mod_->setDataLayout(Mod_->getTargetTriple().computeDataLayout());
  } else if (TheArch == Arch::SPU) {
    // LLVM has no SPU TargetMachine. Keep the ABI layout during IR
    // analysis without borrowing another processor's instruction set.
    Mod_->setDataLayout("E-p:32:32-i64:64-i128:128-v128:128-n32-S128");
  } else if (const char *Triple = llvmEmitTriple(TheArch, Fmt)) {
    Mod_->setTargetTriple(llvm::Triple(Triple));
    // Address folding, aggregate layout and C projection run before native
    // codegen. They need the same target layout on every architecture/format,
    // not LLVM's generic default until a TargetMachine happens to be created.
    llvm::StringRef ABI;
    if (isPowerPC64(TheArch))
      ABI = isPowerPC64ELFv1(TheArch) ? ppc_elf::ELFv1Name : ppc_elf::ELFv2Name;
    Mod_->setDataLayout(Mod_->getTargetTriple().computeDataLayout(ABI));
  }
  if (!PortableBody && isRISCV(TheArch))
    Mod_->addModuleFlag(
        llvm::Module::Error, "target-abi",
        llvm::MDString::get(LCtx,
                            hasRISCVDoubleABI(TheArch)
                                ? (isRISCV32(TheArch) ? "ilp32d" : "lp64d")
                                : (isRISCV32(TheArch) ? "ilp32" : "lp64")));
  Img = Img_;
  ImageFunctions.reset();
  ImportStorageSnapshotImage = nullptr;
  EffectiveImportStorageSlots.clear();
  ConflictingImportStorageSlots.clear();
  ExternalFunctionPointerSlots.clear();
  ensureImportStorageSnapshot();
  TargetArch = TheArch;
  TargetFormat = Fmt;
  TargetLibC = Img ? libc::libcVariantOf(*Img) : libc::libcVariantOf(Fmt);
  MergeableGlobals = MergeableGlobals_;
  UnhandledValueIntrinsicCount = 0;
  AddressProvenanceWork = {};
  FrameReloadSourceWork = {};
  GlobalDataCache.clear();
  ModuleJumpTableStorageRanges.clear();
  ModuleSuppressibleJumpTableRelocationSlots.clear();
  ModuleValueDispatchLabels.clear();
  for (const MedFunc &Func : Funcs)
    for (const JumpTable &JT : Func.JumpTables)
      if (JT.ValueDispatch)
        ModuleValueDispatchLabels.insert(JT.Targets.begin(), JT.Targets.end());
  for (const MedFunc &Func : Funcs)
    for (const JumpTable &JT : Func.JumpTables) {
      ModuleJumpTableStorageRanges.insert(ModuleJumpTableStorageRanges.end(),
                                          JT.StorageRanges.begin(),
                                          JT.StorageRanges.end());
    }
  // Decide shared image identity before any function can cache a private run.
  // Native registration frames and their preserved input helpers must share
  // the original image storage, including SEH cookies and writable globals.
  // Inspect masked bodies too, so every shard agrees on storage identity.
  PreservedRegistrationImageStorageRanges.clear();
  if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF && Img) {
    for (size_t I = 0; I != Funcs.size(); ++I) {
      const auto &Func = Funcs[I];
      if (!Func.ExceptionMetadata || !Func.RegistrationStates ||
          Func.SkippedSSA)
        continue;
      const auto Classification =
          classifyWindowsEHNativeSource(*Func.ExceptionMetadata, TheArch, Fmt,
                                        WindowsEHNativeCapability::IRLowering);
      const auto &States = *Func.RegistrationStates;
      const bool Cxx = Classification.Model ==
                       WindowsEHNativeSourceModel::X86RegistrationCxx;
      if (!Classification.canLowerNativeIR() || !States.Complete ||
          !States.RegistrationLifetimeComplete ||
          (Cxx ? !Func.RegistrationCxxEntryPopBytes ||
                     !States.CallFrameEffectsComplete ||
                     !States.CleanupFrameEffectsComplete
               : Classification.Model !=
                         WindowsEHNativeSourceModel::X86RegistrationSEH ||
                     !hasX86RegistrationSEHEntryContract(Func) ||
                     !States.CallbackStatesComplete ||
                     !States.ChainOperationsComplete))
        continue;
      auto Preserve = [&](const RegistrationCalleeFrameContract &Contract) {
        for (const auto *Ranges : {&Contract.ImageReads, &Contract.ImageWrites,
                                   &Contract.CallerPCWrites})
          for (const auto &Range : *Ranges) {
            if (!Range.isValid() || Range.End > uint64_t(UINT32_MAX) + 1)
              return false;
            PreservedRegistrationImageStorageRanges.push_back(Range);
          }
        return true;
      };
      bool Complete = true;
      for (const auto &Range : States.ImageReads) {
        if (!Range.isValid() || Range.End > uint64_t(UINT32_MAX) + 1) {
          Complete = false;
          break;
        }
        PreservedRegistrationImageStorageRanges.push_back(Range);
      }
      // Parent image writes can be in a separate writable run from every
      // preserved helper. Give all writable image storage one shared identity.
      for (const auto &Segment : Img->Segments)
        if (Segment.isWritable() && Segment.Size) {
          if (Segment.VA > UINT32_MAX ||
              Segment.Size > uint64_t(UINT32_MAX) + 1 - Segment.VA) {
            Complete = false;
            break;
          }
          PreservedRegistrationImageStorageRanges.push_back(
              {Segment.VA, Segment.VA + Segment.Size});
        }
      if (Cxx) {
        for (const auto &Contract : States.CalleeContracts)
          Complete &= Preserve(Contract);
        for (const auto &Contract : States.CleanupContracts)
          for (const auto &Call : Contract.Calls)
            Complete &= Preserve(Call.Leaf);
      }
      if (!Complete) {
        llvm::WithColor::error() << "med_llvm_emitter: malformed preserved "
                                    "registration image footprint\n";
        return nullptr;
      }
    }
    llvm::sort(PreservedRegistrationImageStorageRanges, [](const auto &Left,
                                                           const auto &Right) {
      return std::tie(Left.Begin, Left.End) < std::tie(Right.Begin, Right.End);
    });
    size_t Count = 0;
    for (const auto &Range : PreservedRegistrationImageStorageRanges) {
      if (Count && Range.Begin <=
                       PreservedRegistrationImageStorageRanges[Count - 1].End) {
        auto &Previous = PreservedRegistrationImageStorageRanges[Count - 1];
        Previous.End = std::max(Previous.End, Range.End);
      } else {
        PreservedRegistrationImageStorageRanges[Count++] = Range;
      }
    }
    PreservedRegistrationImageStorageRanges.resize(Count);
  }
  UnitDirectCalls = Unit ? Unit->Calls : directCallShapes(Funcs, Img);
  IdentityPreservingDataAddrs =
      Unit ? Unit->IdentityPreservingDataAddrs
           : std::make_shared<const std::set<uint64_t>>(
                 identityPreservingDataAddresses(Funcs, Img));
  SegmentDataGlobals.clear();
  SegmentDataBases.clear();
  WritableSegmentGlobals.clear();
  CodePtrTableGlobals.clear();
  VerifiedCodePtrRuns.clear();
  ImageFunctionSymbolsIndexed = false;
  ImageFunctionEntrySymbols.clear();
  ImageFunctionEndSymbols.clear();
  DirectDataByteGlobals.clear();
  PreparedFuncBlocks.clear();
  LiftedCodeBlocks.clear();
  SEHHandlerUnwindTargets.clear();
  EmittedFuncCodeRanges.clear();
  SEHCallbackKinds.clear();
  ConflictingLiftedCodeBlocks.clear();

  // Every lazy analysis cache below is keyed by the current MedFunc pointer.
  // A caller may reuse one emitter and place a new function vector at the same
  // address as the previous vector, so pointer equality alone is not a valid
  // cross-emit generation key.  Drop every per-function cache at the module
  // boundary before CurMedFunc can be assigned again.
  CurMedFunc = nullptr;
  StoredBasesFor = nullptr;
  StoredConstBases.clear();
  RodataSymbolsFor = nullptr;
  RodataSymbolVAs.clear();
  InductionBasesFor = nullptr;
  InductionBaseVAs.clear();
  IndexedGlobalBaseCacheFor = nullptr;
  IndexedGlobalBaseCache.clear();
  PhiRecurrenceCacheFor = nullptr;
  PhiRecurrenceCache.clear();
  SelfRecurrenceCacheFor = nullptr;
  SelfRecurrenceCache.clear();
  StableOffsetCacheFor = nullptr;
  StableOffsetCache.clear();
  ClosedFrameSlotCacheFor = nullptr;
  ClosedFrameSlotCache.clear();
  SharedBudgetFrameSlotCacheFor = nullptr;
  SharedBudgetFrameSlotCache.clear();
  BoundFrameSlotCacheFor = nullptr;
  BoundFrameSlotCache.clear();
  AffineFrameKeysFor = nullptr;
  AffineFrameKeys.clear();
  AddressFragmentTaintFor = nullptr;
  AddressFragmentTaint.clear();
  UniformAddressFragmentCacheFor = nullptr;
  UniformAddressFragmentCache.clear();
  SymbolizedWritableSegsFor = nullptr;
  SymbolizedWritableSegs.clear();
  DefPhiIndexFor = nullptr;
  DefIndex.clear();
  PhiIndex.clear();
  CallClobberIndex.clear();
  CallSiteClobberIndex.clear();
  CallOperationIndex.clear();
  CallClobberRecordsIndexed = 0;
  CodeIdentityOccurrenceCacheFor = nullptr;
  CodeIdentityOccurrenceCache.clear();
  FeasibleEdgesFor = nullptr;
  FeasibleEdgeState = FeasibleEdgeCacheState::Empty;
  FeasibleEdgeBuildSawReentrantQuery = false;
  FeasibleEdgeBuildTestHook = {};
  FeasibleEdges.clear();
  FeasibleBlocks.clear();
  PhiEdgeIndexFor = nullptr;
  PhiOwnerBlocks.clear();
  StructuralEdges.clear();
  PhiEdgeClassCache.clear();
  FrameDerivedCacheFor = nullptr;
  FrameDerivedCache.clear();
  FrameAddressCacheFor = nullptr;
  FrameAddressCache.clear();
  FrameDependencyIndexFor = nullptr;
  FrameDependencyComponents.clear();
  invalidateFrameReloadSourceCache();
  AddrPredCacheFor = nullptr;
  SlotAddressEscapesCache.clear();
  SlotMatchingKeyLoadCache.clear();
  SlotReloadUsedLocallyCache.clear();
  WritableDataSegCache.clear();
  PtrTableUniqueSegCache.clear();
  ConstClassCacheFor = nullptr;
  ConstUsedAsPointerValues.reset();
  ConstValueUsedAsIntegerCache.clear();
  FatalCodePointerResolution = false;
  FinalRegistrationFrameProofs.clear();
  llvm::scope_exit ClearFrameProofs(
      [&] { FinalRegistrationFrameProofs.clear(); });
  FatalDataPointerResolution = false;
  ImportedSymbolPlaceholders.clear();
  StringDataAddrs.clear();
  GlobalStrCounter = 0;

  EmittedFuncNames.clear();
  PEImportCNames.clear();
  ELFLinkOwners.reset();
  FuncNames.clear();

  // LowIR ownership establishes which relocation slots a recovered table may
  // suppress, but the backend can actually omit those mirror bytes only when
  // every authenticated target LOAD is still present after Med rewriting and
  // its complete SSA use closure terminates exclusively at that table's
  // INDIR_BR.  A side STORE/CALL/RETURN (or a missing/ambiguous occurrence)
  // needs the real pointer bytes.  Treat that as a veto for the whole table;
  // for shared storage, one veto dominates another dispatch's request.
  std::set<va_t> RequestedSuppression;
  std::set<va_t> VetoedSuppression;
  for (const MedFunc &Func : Funcs) {
    // Only a recovered table asks for its loads.
    if (Func.JumpTables.empty())
      continue;
    // Suppression and emission share cached address proofs. Populate the
    // complete function and import domain before the first table query,
    // even for bodies in other shards. Exact spellings come later.
    if (FuncNames.empty()) {
      for (const MedFunc &Other : Funcs)
        FuncNames.try_emplace(Other.Entry, Other.Name);
      for (const auto &[Addr, Name] : Imports)
        FuncNames.try_emplace(Addr, Name);
    }
    using LoadOccurrenceKey = std::tuple<va_t, int, uint16_t>;
    std::map<LoadOccurrenceKey, std::vector<const MedOp *>> LoadsByOccurrence;
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::LOAD && Op.OriginSeq >= 0 && Op.Output.Size != 0)
          LoadsByOccurrence[{Op.Addr, Op.OriginSeq, Op.Output.Size}].push_back(
              &Op);

    CurMedFunc = &Func;
    for (const JumpTable &JT : Func.JumpTables) {
      bool TerminalExclusive = !JT.AuthenticatedTableLoads.empty();
      for (const JumpTableOpOccurrence &Occurrence :
           JT.AuthenticatedTableLoads) {
        auto It = LoadsByOccurrence.find(
            {Occurrence.Addr, Occurrence.Seq, Occurrence.Size});
        if (It == LoadsByOccurrence.end() || It->second.size() != 1 ||
            recoveredJumpTableForLoad(*It->second.front()) != &JT) {
          TerminalExclusive = false;
          break;
        }
      }
      std::set<va_t> &Destination =
          TerminalExclusive ? RequestedSuppression : VetoedSuppression;
      Destination.insert(JT.SuppressibleRelocationSlots.begin(),
                         JT.SuppressibleRelocationSlots.end());
    }
  }
  CurMedFunc = nullptr;
  for (va_t Slot : RequestedSuppression)
    if (!VetoedSuppression.count(Slot))
      ModuleSuppressibleJumpTableRelocationSlots.insert(Slot);

  if (Fmt == BinaryFormat::COFF && Img) {
    uint32_t GuardFlags = Img->DynInfo.GuardFlags;
    if ((GuardFlags & uint32_t(llvm::COFF::GuardFlags::CF_INSTRUMENTED)) != 0)
      Mod_->addModuleFlag(llvm::Module::Warning, "cfguard", 2);
    else if ((GuardFlags &
              uint32_t(llvm::COFF::GuardFlags::CF_FUNCTION_TABLE_PRESENT)) != 0)
      Mod_->addModuleFlag(llvm::Module::Warning, "cfguard", 1);
    if ((GuardFlags &
         uint32_t(llvm::COFF::GuardFlags::EH_CONTINUATION_TABLE_PRESENT)) != 0)
      Mod_->addModuleFlag(llvm::Module::Warning, "ehcontguard", 1);
  }

  // A PE may carry its exception personality as executable code in the image,
  // so discovery legitimately lifts that address as an ordinary function.
  // Native WinEH, however, requires the canonical personality symbol to have
  // LLVM's exact variadic i32 ABI. Keep the address-backed body under its
  // stable auto name so the canonical name remains available for an external
  // ABI declaration. The COFF patcher recognizes the address alias, keeps the
  // original runtime thunk authoritative, and resolves both spellings to it.
  std::map<va_t, std::string> NativePersonalityNames;
  std::set<va_t> ConflictingPersonalityAddresses;
  if ((TheArch == Arch::X86 || TheArch == Arch::X64 || TheArch == Arch::ARM ||
       TheArch == Arch::AArch64) &&
      Fmt == BinaryFormat::COFF) {
    for (const MedFunc &F : Funcs) {
      if (!F.ExceptionMetadata || F.ExceptionMetadata->PersonalityVA == 0)
        continue;
      const ExceptionPersonality Personality = F.ExceptionMetadata->Personality;
      const bool Registration =
          TheArch == Arch::X86 &&
          (Personality == ExceptionPersonality::ExceptHandler3 ||
           Personality == ExceptionPersonality::ExceptHandler4) &&
          classifyWindowsEHNativeSource(*F.ExceptionMetadata, TheArch, Fmt,
                                        WindowsEHNativeCapability::IRLowering)
              .canLowerNativeIR();
      if (!Registration &&
          Personality != ExceptionPersonality::CSpecificHandler &&
          !((TheArch == Arch::X64 &&
             (Personality == ExceptionPersonality::CxxFrameHandler3 ||
              Personality == ExceptionPersonality::CxxFrameHandler4 ||
              Personality == ExceptionPersonality::GSHandlerCheckEH4)) ||
            (TheArch == Arch::AArch64 &&
             Personality == ExceptionPersonality::CxxFrameHandler3)))
        continue;
      if ((TheArch == Arch::ARM || TheArch == Arch::AArch64) &&
          !classifyWindowsEHNativeSource(*F.ExceptionMetadata, TheArch, Fmt,
                                         WindowsEHNativeCapability::IRLowering)
               .canLowerNativeIR())
        continue;
      const va_t Address =
          TheArch == Arch::ARM
              ? normalizeCodeAddress(F.ExceptionMetadata->PersonalityVA,
                                     TheArch, InstructionMode::Thumb)
              : F.ExceptionMetadata->PersonalityVA;
      const std::string Name = getExceptionPersonalityName(Personality);
      auto [It, Inserted] = NativePersonalityNames.emplace(Address, Name);
      if (!Inserted && It->second != Name)
        ConflictingPersonalityAddresses.insert(Address);
    }
  }

  EmittedFuncNames.clear();
  FuncNames.clear();
  PEImportCNames = Img ? peImportCNames(*Img) : std::set<std::string>{};
  const auto Declarations = PreserveUnknownSourceValues
                                ? SourceCalleeDeclarations
                                : llvm::ArrayRef<MedFunc>{};
  // Two functions can carry one name, as the local symbols of one Rust
  // generic in two codegen units of a Mach-O. Each needs its own LLVM
  // function, or the second's body and calls land in the first's: the first
  // named keeps the name, and a later one takes its entry address after it,
  // as an import's namesake does. Every shard names the same functions in
  // the same order, so all agree.
  const ObjectFunctionNames ObjectNames =
      collectObjectFunctionNames(Img, Fmt, Funcs, Declarations);
  llvm::StringMap<va_t> NameOwners;
  const auto NameFunction = [&](const MedFunc &F) {
    std::string EmittedName = F.Name;
    auto Personality = NativePersonalityNames.find(F.Entry);
    llvm::StringRef SourceName(F.Name);
    SourceName.consume_front("\01");
    std::string PersonalityObjectName;
    if (TheArch == Arch::X86 && Personality != NativePersonalityNames.end()) {
      llvm::raw_string_ostream OS(PersonalityObjectName);
      llvm::Mangler::getNameWithPrefix(OS, Personality->second,
                                       Mod_->getDataLayout());
    }
    if (Personality != NativePersonalityNames.end() &&
        !ConflictingPersonalityAddresses.count(F.Entry) &&
        (SourceName == Personality->second ||
         (!PersonalityObjectName.empty() &&
          SourceName == PersonalityObjectName)))
      EmittedName = (kAutoFuncPrefix + llvm::utohexstr(F.Entry)).str();
    else if (!ObjectNames.empty() && ObjectNames.lookup({F.Entry, F.Name}))
      EmittedName = llvm_name::fromObjectSymbol(F.Name, Fmt).str();
    // A function lifted under an import's name is not that import, which
    // keeps the name for its external declaration.  An import's stub
    // (MinGW's `calloc: jmp [__imp_calloc]`, a Mach-O `__stubs` entry) is
    // not it in any format; a call naming the import still reaches what the
    // stub calls.  A body named like an import keeps its name.
    const auto NamedLike = [&](const Import *Imp) {
      return Imp && llvm_name::fromObjectSymbol(Imp->Name, Fmt) == EmittedName;
    };
    // An ordinary IAT lookup can only find this same address or fall back
    // to the veneer lookup. Only an auxiliary IAT can name a different slot.
    if (Img && (NamedLike(Img->findImportStubAt(F.Entry)) ||
                (Img->hybridImportSlot(F.Entry) != F.Entry &&
                 NamedLike(Img->findImportAt(F.Entry)))))
      EmittedName += "_" + llvm::utohexstr(F.Entry);
    else if (auto Shadow = Img ? peImportShadowName(PEImportCNames, *Img,
                                                    F.Entry, EmittedName)
                               : std::nullopt)
      EmittedName = std::move(*Shadow);
    if (!EmittedName.empty()) {
      for (;;) {
        const auto [Owner, Named] =
            NameOwners.try_emplace(EmittedName, F.Entry);
        if (Named || Owner->second == F.Entry)
          break;
        // A real symbol can already use the address suffix. Reserve the
        // final spelling before declarations or bodies can share it.
        EmittedName += "_" + llvm::utohexstr(F.Entry);
      }
    }
    EmittedFuncNames[F.Entry] = EmittedName;
    FuncNames[F.Entry] = std::move(EmittedName);
  };
  for (const MedFunc &Function : Funcs)
    NameFunction(Function);
  std::map<va_t, const MedFunc *> OmittedDeclarations;
  for (const MedFunc &Declaration : Declarations) {
    if (!Declaration.Blocks.empty())
      throw std::invalid_argument("source callee declaration has a body");
    if (EmittedFuncNames.count(Declaration.Entry))
      continue;
    NameFunction(Declaration);
    OmittedDeclarations.emplace(Declaration.Entry, &Declaration);
  }
  for (auto &[Addr, Name] : Imports)
    FuncNames[Addr] = llvm_name::fromObjectSymbol(Name, Fmt).str();

  MIPSBarrierReservedNames.clear();
  if (isMIPS(TheArch) && llvm::any_of(Funcs, [](const MedFunc &Function) {
        return llvm::any_of(Function.Blocks, [](const MedBlock &Block) {
          return llvm::any_of(Block.Ops, [](const MedOp &Op) {
            return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                   Op.Inputs[0].isConst() &&
                   mips::isBarrier(
                       static_cast<Intrinsic>(Op.Inputs[0].ConstVal));
          });
        });
      })) {
    // Names are not helper identities. Imports and image code pointers can
    // acquire declarations after an earlier body emitted a barrier helper.
    const auto Reserve = [&](llvm::StringRef Name) {
      if (Name.starts_with(mips::BarrierHelperPrefix))
        MIPSBarrierReservedNames.insert(Name.str());
    };
    for (const auto &[Address, Name] : FuncNames)
      Reserve(Name);
    for (const auto &Function : Funcs)
      for (const auto &Call : Function.CallInfos)
        Reserve(Call.TargetName);
    if (Img) {
      for (const auto &Symbol : Img->Symbols)
        Reserve(Symbol.Name);
      for (const auto &Export : Img->Exports)
        Reserve(Export.Name);
      for (const auto &Import : Img->Imports)
        Reserve(Import.Name);
      for (const auto &Relocation : Img->Relocations)
        Reserve(Relocation.SymbolName);
    }
    for (const auto &[Address, Name] : ExternalFunctionPointerSlots)
      Reserve(Name);
    for (const auto &[Address, Slot] : EffectiveImportStorageSlots)
      Reserve(Slot.Name);
  }

  // Suppression preflight intentionally runs against the complete key domain
  // before exact emitted spellings exist. Once those spellings are installed,
  // begin a fresh frame-proof phase: no reload occurrence/result may flow from
  // preflight into body emission merely because the same MedFunc storage is
  // still current. Other feasible-edge-dependent caches key only on the stable
  // function/import address domain established before preflight, so retaining
  // them avoids repeating unrelated provenance work.
  invalidateFrameReloadSourceCache();

  // Import function declarations are deferred to the CALL handler so
  // they get the correct parameter types from the actual call site.

  bool HasSEH = false;
  for (const MedFunc &Func : Funcs) {
    if (!Func.ExceptionMetadata || !Func.ExceptionMetadata->SEH)
      continue;
    HasSEH = true;
    for (const SEHScopeRecord &Scope : Func.ExceptionMetadata->SEH->Scopes) {
      if (Scope.FilterOrFinallyVA == 0)
        continue;
      if (Scope.Kind == SEHScopeKind::Filter ||
          Scope.Kind == SEHScopeKind::Finally)
        SEHCallbackKinds.emplace(Scope.FilterOrFinallyVA, Scope.Kind);
    }
  }

  SEHCallbackBodies.clear();
  if (HasSEH)
    for (const MedFunc &Func : Funcs)
      SEHCallbackBodies.emplace(Func.Entry, &Func);

  // Pre-declare every function before emitting any body so a body can reference
  // a sibling that is emitted later — e.g. a function-pointer dispatch table
  // whose entries name leaf functions the (earlier-emitted) dispatcher
  // resolves.
  for (size_t FuncIndex = 0; FuncIndex < Funcs.size(); ++FuncIndex) {
    auto &Func = Funcs[FuncIndex];
    if (Func.Name.empty() ||
        (Func.Blocks.empty() && (!BodyMask || (*BodyMask)[FuncIndex])))
      continue;
    declareFunc(Func);
    // A body mask deliberately withholds this implementation. Its interior
    // addresses cannot be reconstructed from the declaration alone.
    if (BodyMask && !(*BodyMask)[FuncIndex])
      continue;
    auto Ranges = medFunctionCodeRanges(Func);
    if (!Ranges.empty())
      EmittedFuncCodeRanges[Func.Entry] = std::move(Ranges);
  }
  // Definitions selected for this module own their types. Omitted declarations
  // supply no implementation, interior-code range or exception contract.
  for (const auto &[Entry, Declaration] : OmittedDeclarations)
    declareFunc(*Declaration);
  initializeCxxContinuationPlans(Funcs, BodyMask);
  planSourceMsvcCxx(Funcs, BodyMask);
  SourceGoFuncValues.clear();
  SEHCallbackReadsOnlyArguments.clear();

  // PE32 registration prologues push the executable runtime handler address.
  // An import veneer may intentionally have no lifted body. Its checked EH
  // identity still supplies the exact declaration needed by that address use.
  if (TheArch == Arch::X86 && Fmt == BinaryFormat::COFF)
    for (const auto &[Address, Name] : NativePersonalityNames) {
      if (ConflictingPersonalityAddresses.count(Address) ||
          EmittedFuncNames.count(Address))
        continue;
      auto *Type =
          llvm::FunctionType::get(llvm::Type::getInt32Ty(*Ctx), {}, true);
      auto *Existing = Mod_->getFunction(Name);
      if (Mod_->getNamedValue(Name) &&
          (!Existing || !Existing->isDeclaration() ||
           Existing->getFunctionType() != Type))
        continue;
      auto *Declaration = llvm::cast<llvm::Function>(
          Mod_->getOrInsertFunction(Name, Type).getCallee());
      rewrite_source::setOriginalVA(*Declaration, Address);
      FuncNames[Address] = Name;
      if (Img && ((Name == "_except_handler4" &&
                   coff_loader::getCheckedX86EH4CookieCheck(*Img, Address)) ||
                  (Name == "_except_handler3" &&
                   coff_loader::isCheckedX86SEH3Personality(*Img, Address))))
        EmittedFuncNames[Address] = Name;
    }

  // Authenticate retained entries before body emission, including omitted
  // shard bodies. This identity does not grant a native parent EH contract.
  if (Img && TheArch == Arch::X86 && Fmt == BinaryFormat::COFF)
    for (const auto &Func : Funcs) {
      if (!Func.ExceptionMetadata || !Func.ExceptionMetadata->Registration)
        continue;
      resolveX86RegistrationHandlerReference(
          Func.ExceptionMetadata->PersonalityVA);
      declareX86RegistrationJumpRuntimes(Func);
      declareX86RegistrationLocalUnwinds(Func);
    }

  for (const MedFunc &Func : Funcs)
    SEHHandlerUnwindTargets.insert(Func.SEHHandlerUnwindTargets.begin(),
                                   Func.SEHHandlerUnwindTargets.end());

  // Build every ordinary block skeleton before emitting the first operation.
  // A code-pointer mirror requested by an early consumer can then name an
  // interior label owned by a later function.  BodyMask-omitted functions stay
  // declarations: blockaddress cannot cross shard/module boundaries.
  for (size_t I = 0; I < Funcs.size(); ++I) {
    if (BodyMask && !(*BodyMask)[I])
      continue;
    const MedFunc &Func = Funcs[I];
    if (Func.Name.empty() || Func.Blocks.empty())
      continue;
    llvm::Function *LLVMFunc = declareFunc(Func);
    for (const MedBlock &Block : Func.Blocks) {
      // The interior of a naked register-file restore is a single asm body.
      if (Func.AArch64SVEContextRestore && Block.Id != Func.Blocks.front().Id)
        continue;
      auto *BB = llvm::BasicBlock::Create(
          *Ctx, "bb_" + std::to_string(Block.Id), LLVMFunc);
      PreparedFuncBlocks[{Func.Entry, Block.Id}] = BB;
      // Where the runtime resumes the function is no code of its own.
      if (Block.Role == MedBlockRole::HandlerResume)
        continue;
      const va_t Address = medBlockCodeAddress(Block);
      auto [It, Inserted] = LiftedCodeBlocks.try_emplace(Address, BB);
      if (!Inserted && It->second != BB)
        ConflictingLiftedCodeBlocks.insert(Address);
    }
  }

  // Emit bodies only for the masked-in functions; functions the mask omits
  // stay declarations (a shard defines its slice, declares the rest so
  // cross-shard references resolve at link time).  A null mask emits all.
  for (size_t I = 0; I < Funcs.size(); ++I) {
    if (BodyMask && !(*BodyMask)[I])
      continue;
    const auto &Func = Funcs[I];
    if (Func.Name.empty())
      continue;
    // A refusal belongs to the body that made it, so that a unit can leave
    // that body out instead of every other one.
    const bool CodeRefused = std::exchange(FatalCodePointerResolution, false);
    const bool DataRefused = std::exchange(FatalDataPointerResolution, false);
    DiagnosticCapture Diagnostics;
    ActiveCxxContinuationPlan = I;
    if (!tryEmitX86NativeMemoryFunction(Func))
      emitFunc(Func);
    ActiveCxxContinuationPlan.reset();
    if (FatalCodePointerResolution || FatalDataPointerResolution)
      RefusedBodies.push_back(
          {I, llvm::StringRef(Diagnostics.text()).trim().str()});
    FatalCodePointerResolution |= CodeRefused;
    FatalDataPointerResolution |= DataRefused;
  }
  if (!finalizeImageFunctionDeclarations())
    return nullptr;
  ActiveCxxContinuationPlan.reset();
  finalizeCxxContinuationPlans();
  finalizeSourceMsvcCxx();
  SEHCallbackBodies.clear();
  // Printed C says which code a handler's local unwind resumes its parent at
  // that nothing printed in the parent leads to.
  if (AnalysisRecoveryForSource)
    for (size_t I = 0; I < Funcs.size(); ++I)
      if (!BodyMask || (*BodyMask)[I])
        noteUnreachedSEHUnwindTargets(Funcs[I], PreparedFuncBlocks);

  // Personality bodies are renamed before body emission so an eligible native
  // lowering can reserve the canonical ABI declaration. Eligibility is only
  // the first half of the transaction: a missing handler block, conflicting
  // module flag, or another atomic preflight may still reject every consumer.
  // If no emitted function actually installed the canonical personality,
  // restore the address-backed body's source name and remove an unused
  // declaration instead of leaking a speculative auto-name into analysis IR.
  for (const auto &[Address, CanonicalName] : NativePersonalityNames) {
    if (ConflictingPersonalityAddresses.count(Address))
      continue;
    bool HasInstalledUse = false;
    for (const llvm::Function &Function : *Mod_) {
      const llvm::Attribute GSWriter = Function.getFnAttribute(
          llvm::mc_rewrite::RewriteWinGSHandlerAttribute);
      HasInstalledUse |= CanonicalName == "__GSHandlerCheck_EH4" &&
                         GSWriter.isStringAttribute() &&
                         GSWriter.getValueAsString() ==
                             llvm::mc_rewrite::RewriteWinGSHandlerCxxFH4;
      if (!Function.hasPersonalityFn())
        continue;
      const auto *Personality = llvm::dyn_cast<llvm::Function>(
          Function.getPersonalityFn()->stripPointerCasts());
      HasInstalledUse |= Personality && Personality->getName() == CanonicalName;
    }
    if (HasInstalledUse)
      continue;

    const auto Source = llvm::find_if(Funcs, [&](const MedFunc &Func) {
      if (Func.Entry != Address)
        return false;
      llvm::StringRef Name(Func.Name);
      Name.consume_front("\01");
      return Name == CanonicalName;
    });
    auto Emitted = EmittedFuncNames.find(Address);
    if (Source == Funcs.end() || Emitted == EmittedFuncNames.end())
      continue;
    llvm::Function *Body = Mod_->getFunction(Emitted->second);
    if (!Body || Body->getName() == Source->Name ||
        Mod_->getNamedValue(Source->Name))
      continue;

    llvm::GlobalValue *CanonicalValue = Mod_->getNamedValue(CanonicalName);
    if (CanonicalValue && CanonicalValue != Body) {
      // The SOH-prefixed source spelling and the ordinary canonical spelling
      // lower to the same COFF object symbol.  A live declaration therefore
      // makes restoration unsafe even though it is not installed as a
      // personality.  Keep the address-backed body under its unique auto name
      // unless the colliding value is exactly a disposable function
      // declaration and is removed first.  Aliases and data objects share the
      // module symbol namespace and are never safe to overwrite here.
      auto *Canonical = llvm::dyn_cast<llvm::Function>(CanonicalValue);
      if (!Canonical || !Canonical->isDeclaration() || !Canonical->use_empty())
        continue;
      Canonical->eraseFromParent();
    }

    Body->setName(Source->Name);
    Emitted->second = Body->getName().str();
    FuncNames[Address] = Emitted->second;
  }

  // Keep source-call identity alive across all body emissions.  A Windows C++
  // function group can be split into a parent plus out-of-line catch/cleanup
  // contributions, so its module-level finalizer must be able to authenticate
  // calls from every member before committing any EH mutation.  The marker is
  // nevertheless an emitter-private implementation detail and must not escape
  // into optimized, serialized, or caller-visible IR.
  for (llvm::Function &Function : *Mod_)
    for (llvm::BasicBlock &Block : Function)
      for (llvm::Instruction &Instruction : Block) {
        Instruction.setMetadata(language_eh_md::InternalSourceCallAttachment,
                                nullptr);
        Instruction.setMetadata(
            language_eh_md::InternalCxxContinuationReturnAttachment, nullptr);
      }

  if (FatalCodePointerResolution || FatalDataPointerResolution)
    return nullptr;

  if (ReconstructAArch64SourceEntries)
    for (const MedFunc &Function : Funcs) {
      auto Name = EmittedFuncNames.find(Function.Entry);
      auto *Body = Mod_->getFunction(
          Name == EmittedFuncNames.end() ? Function.Name : Name->second);
      if (!Body || Body->isDeclaration())
        continue;
      auto Entry = reconstructDarwinAArch64Entry(*Body, Function);
      if (!Entry) {
        syncError() << llvm::toString(Entry.takeError()) << '\n';
        return nullptr;
      }
      // The declared entry takes the storage as its signature does.
      if (*Entry != Body)
        Body->removeFnAttr(kAArch64IndirectResultParam);
      if (SourceMap)
        SourceMap->Functions[Function.Entry] = *Entry;
    }

  // A body whose resolved call the module cannot reconcile is refused, as one
  // that refuses an address is: a unit that names what it leaves out emits
  // again without it.
  std::vector<ResolvedCallRefusal> CallRefusals;
  if (!normalizeResolvedLLVMCalls(*Mod_, SourceMap, AnalystSourceProjection,
                                  &CallRefusals) ||
      !validateResolvedLLVMCallSignatures(*Mod_, AnalystSourceProjection,
                                          &CallRefusals)) {
    for (ResolvedCallRefusal &Refusal : CallRefusals)
      for (size_t I = 0; I < Funcs.size(); ++I) {
        const auto Emitted = EmittedFuncNames.find(Funcs[I].Entry);
        const llvm::StringRef Name = Emitted == EmittedFuncNames.end()
                                         ? llvm::StringRef(Funcs[I].Name)
                                         : llvm::StringRef(Emitted->second);
        if ((!BodyMask || (*BodyMask)[I]) && !Name.empty() &&
            Refusal.Caller->getName() == Name) {
          RefusedBodies.push_back({I, std::move(Refusal.Reason)});
          break;
        }
      }
    return nullptr;
  }

  // AArch64 result storage in X8, as native code takes it, for source C: a
  // native entry for each function that takes it, whose calls LLVM C prints
  // through the support routine (AArch64ResultStorageC.h). A function whose
  // storage no entry can move is refused, as one whose resolved call is: a
  // unit that names what it leaves out emits again without it.
  if (AnalysisRecoveryForSource && TheArch == Arch::AArch64) {
    const auto Refusals = stateAArch64IndirectResults(*Mod_);
    for (const AArch64IndirectResultRefusal &Refusal : Refusals)
      for (size_t I = 0; I < Funcs.size(); ++I) {
        const auto Emitted = EmittedFuncNames.find(Funcs[I].Entry);
        const llvm::StringRef Name = Emitted == EmittedFuncNames.end()
                                         ? llvm::StringRef(Funcs[I].Name)
                                         : llvm::StringRef(Emitted->second);
        if ((!BodyMask || (*BodyMask)[I]) && !Name.empty() &&
            Refusal.Function == Name) {
          RefusedBodies.push_back({I, Refusal.Reason});
          break;
        }
      }
    if (!Refusals.empty())
      return nullptr;
    if (SourceMap)
      for (const MedFunc &Function : Funcs) {
        const auto Name = EmittedFuncNames.find(Function.Entry);
        auto *Entry = Mod_->getFunction(
            Name == EmittedFuncNames.end() ? Function.Name : Name->second);
        if (Entry && Entry->hasFnAttribute(kAArch64IndirectResultEntry))
          SourceMap->Functions[Function.Entry] = Entry;
      }
  }

  // Mark the producer schema independently of per-function attachments.  A
  // later pass that drops one attachment must be distinguishable from a
  // genuinely external LLVM module that never carried source EH state.
  exception_rewrite::markModule(*Mod_);
  for (llvm::Function &Function : *Mod_)
    if (!Function.isDeclaration() &&
        !Function.getMetadata(exception_rewrite::FunctionAttachment))
      exception_rewrite::setContract(
          Function, exception_rewrite::SourceState::Absent,
          exception_rewrite::LoweringState::NotRequired);

  for (auto &F : *Mod_) {
    if (F.isDeclaration())
      continue;
    for (auto &BB : F) {
      if (BB.empty() || !BB.back().isTerminator()) {
        llvm::IRBuilder<> Fix(&BB);
        if (F.getReturnType()->isVoidTy())
          Fix.CreateRetVoid();
        else
          Fix.CreateRet(llvm::ConstantInt::get(F.getReturnType(), 0));
      }
    }
  }

  // The module is one DSP state context, including ordinary sibling bodies
  // and declarations whose state operations belong to another source shard.
  // The hart can return into a sibling with C disabled. Prevent automatic
  // compression in the whole unit, including bodies emitted by other shards.
  if (WritesMISA && isRISCV(TheArch) && !PortableBody) {
    Mod_->addModuleFlag(llvm::Module::Max, riscv::MISAModuleFlag, 1);
    for (llvm::Function &Function : *Mod_)
      if (!Function.isIntrinsic()) {
        auto Features =
            Function.getFnAttribute("target-features").getValueAsString().str();
        if (!Features.empty())
          Features += ',';
        Function.addFnAttr("target-features", Features + riscv::MISAFeatures);
      }
  }
  const bool AvoidMSA = mips::sourceAvoidsMSA(TheArch, Img_);
  if (PreserveDSPControl || AvoidMSA)
    for (llvm::Function &Function : *Mod_)
      if (!Function.isIntrinsic()) {
        if (PreserveDSPControl)
          mips::applyDSPSourceAttributes(Function);
        if (AvoidMSA)
          mips::applyNoMSASourceAttributes(Function);
      }
  // Retain the diagnostic before a final frame proof can reject a module.
  // Otherwise the shard pipeline verifies it on receipt.
  if (Owner == Verification::Emitter || !FinalRegistrationFrameProofs.empty()) {
    std::string VerifyErr;
    llvm::raw_string_ostream VES(VerifyErr);
    if (llvm::verifyModule(*Mod_, &VES))
      syncWarning() << "med_llvm_emitter: verification: " << VerifyErr << "\n";
  }

  for (const auto &Proof : FinalRegistrationFrameProofs)
    if (auto Error = Proof()) {
      syncError() << "med_llvm_emitter: final registration frame rejected: "
                  << llvm::toString(std::move(Error)) << '\n';
      // Calls and runtime edges have already changed. Ordinary fallback must
      // never consume a partially committed guarded candidate.
      return nullptr;
    }

  LLVM_DEBUG(llvm::dbgs() << "med_llvm_emitter: emitted " << Funcs.size()
                          << " functions\n");
  return Mod_;
}

} // namespace neverd
