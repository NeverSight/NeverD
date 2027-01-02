//===- LLVMCFuncWriter.cpp - LLVM IR function-level rendering --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Function-level orchestration for the LLVM IR C emitter: analysis pass
/// scheduling, local variable declaration emission, block scanning, and
/// function signature rendering.  Instruction-level rendering lives in
/// LLVMCStmtWriter.cpp.
///
//===----------------------------------------------------------------------===//

#include "../CDeferredValue.h"
#include "../CExceptionSupport.h"
#include "../CFrameMemory.h"
#include "../CLogicalCondition.h"
#include "../COFFArm64RegisterLeaf.h"
#include "../COFFRegisterThunk.h"
#include "../COFFSEHFaults.h"
#include "../COFFSEHStates.h"
#include "../COFFSEHTransfer.h"
#include "../COFFWin32ContextReport.h"
#include "../COFFWin32RegistrationPrologue.h"
#include "../COFFWin32StackReport.h"
#include "../HeaderPrototype.h"
#include "../MIPS/CRecordEntry.h"
#include "../VariadicImportStub.h"
#include "../X86/Win32Cxx.h"
#include "../X86/Win32Onexit.h"
#include "../X86/WindowsStartup.h"
#include "../X86/X64DispatchFrame.h"
#include "../X86/X86GetPcThunk.h"
#include "../pass/LLVMC/LLVMCBitTests.h"
#include "../pass/LLVMC/LLVMCItaniumExceptions.h"
#include "../pass/LLVMC/LLVMCPadValueSlots.h"
#include "../render/ARM/AArch64SVEContextRestore.h"
#include "../render/X86/Win64CallStackInput.h"
#include "../render/X86/X86LinuxThunk.h"
#include "../render/X86/X86NativeFeatures.h"
#include "../render/X86/X86SystemState.h"
#include "../render/X86/X86UD0.h"
#include "LLVMCStackAllocation.h"
#include "LLVMCStorage.h"
#include "LLVMCVariableEdits.h"
#include "LLVMCWriter.h"
#include "X86/LLVMCRegistrationCallbacks.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/backend/GoSupportRoutines.h"
#include "neverd/backend/LLVMAnalysisDispatch.h"
#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/MIPS/MIPSBarrierSource.h"
#include "neverd/backend/MIPS/MIPSInstructionModeSource.h"
#include "neverd/backend/MIPS/MIPSSourceCompiler.h"
#include "neverd/backend/ParameterSites.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/Win32RuntimeStorage.h"
#include "neverd/backend/c/MsvcCallee.h"
#include "neverd/backend/c/render/AArch64/AArch64ResultStorageC.h"
#include "neverd/backend/c/render/AArch64/AArch64ReturnProtectionC.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/llvm/AArch64/LLVMAArch64ReturnProtection.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/backend/llvm/LLVMFloatingCall.h"
#include "neverd/backend/llvm/LLVMSourceCallValue.h"
#include "neverd/backend/llvm/LLVMSourceSEHFilter.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/backend/llvm/LanguageEHMetadata.h"
#include "neverd/backend/llvm/SourceFrameBytes.h"
#include "neverd/backend/llvm/SourceImageBytes.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/WindowsSEHEmulatedFrame.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/backend/llvm/X86/X64GuestEntryAsm.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/ir/med/X86/X86LinuxNativeFrame.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCRecordArguments.h"
#include "neverd/loader/ExceptionCommon.h"
#include "neverd/loader/ExceptionEncoding.h"
#include "neverd/loader/ExceptionPersonality.h"
#include "neverd/loader/ExceptionWindowsEH.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsX86.h"
#include "llvm/IR/Metadata.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/SaveAndRestore.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

/// The block \p Dest resumes the function at when it is the catch a printed-C
/// `__finally` pad unwinds to for its handler's local unwind
/// (windows_eh_md::HandlerResume), or null.
const llvm::BasicBlock *llvmcHandlerResumeTarget(const llvm::BasicBlock *Dest) {
  const auto *Switch =
      Dest ? llvm::dyn_cast<llvm::CatchSwitchInst>(Dest->getTerminator())
           : nullptr;
  if (!Switch || !Switch->getMetadata(windows_eh_md::HandlerResume) ||
      Switch->getNumHandlers() != 1)
    return nullptr;
  const auto *Ret = llvm::dyn_cast<llvm::CatchReturnInst>(
      (*Switch->handler_begin())->getTerminator());
  return Ret ? Ret->getSuccessor() : nullptr;
}

namespace {
#define C_STACK_TEXT(Name, Text) constexpr llvm::StringLiteral Name = Text;
#include "neverd/backend/c/render/CStackIntrinsic.def"

/// Whether a handler of \p Fn resumes it by its own local unwind
/// (llvmcHandlerResumeTarget): a jump out of the `__finally` that runs it.
bool handlerResumesFunction(const llvm::Function &Fn) {
  return llvm::any_of(Fn, [](const llvm::BasicBlock &BB) {
    return llvmcHandlerResumeTarget(&BB) != nullptr;
  });
}

/// Holds the frame record's place until the body has named its members.
constexpr llvm::StringLiteral kFrameRecordMarker = "/*@neverd-frame-record@*/";

/// Holds the place of the words the holds of a definition give it.
constexpr llvm::StringLiteral kHeldWordsMarker = "/*@neverd-held-words@*/";

/// Whether the C compiler for the original target lets a definition assume
/// that its callers extended a char or short argument to a full int, as Clang
/// does for AAPCS, i386, x86-64 System V, MIPS and Apple arm64 (`zeroext`).
/// Win64 and AAPCS64 make the callee extend it.
bool cCallersExtendNarrowArguments(Arch TheArch, BinaryFormat Format) {
  switch (TheArch) {
  case Arch::X86:
  case Arch::ARM:
    return true;
  case Arch::X64:
    return Format != BinaryFormat::COFF;
  case Arch::AArch64:
    return Format == BinaryFormat::MachO;
  default:
    return isMIPS(TheArch);
  }
}

/// Whether \p Signature declares main as a hosted C program's runtime calls
/// it: `int main(int argc, char **argv)`, and envp after argv where it
/// passes that too (libc::kProgramMainDeclaration).
bool declaresProgramMain(const FunctionSym &Signature) {
  const auto Int = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Int && Type->Size == 4;
  };
  const auto Strings = [](const TypeRef &Type) {
    return Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
           Type->Pointee->Kind == NdTypeKind::Ptr && Type->Pointee->Pointee &&
           Type->Pointee->Pointee->Kind == NdTypeKind::Int &&
           Type->Pointee->Pointee->Size == 1;
  };
  const auto &Params = Signature.Params;
  return Signature.Name == "main" && Int(Signature.ReturnType) &&
         (Params.size() == 2 || Params.size() == 3) && Int(Params[0].second) &&
         Strings(Params[1].second) &&
         (Params.size() == 2 || Strings(Params[2].second));
}

std::string allocaAlignment(const llvm::AllocaInst &Alloca) {
  return llvmc::storageAlignment(Alloca.getAllocatedType(),
                                 Alloca.getModule()->getDataLayout(),
                                 Alloca.getAlign());
}

bool isLifetimeOrDbgUser(const llvm::User *U) {
  if (llvm::isa<llvm::DbgInfoIntrinsic>(U))
    return true;
  const auto *CB = llvm::dyn_cast<llvm::CallBase>(U);
  if (!CB)
    return false;
  const auto IID = CB->getIntrinsicID();
  return IID == llvm::Intrinsic::lifetime_start ||
         IID == llvm::Intrinsic::lifetime_end ||
         IID == llvm::Intrinsic::donothing;
}

bool isKnownWindowsPersonality(llvm::StringRef Name) {
  Name.consume_front("#");
  return Name.contains("C_specific_handler") ||
         Name.contains("CxxFrameHandler") || Name.contains("GSHandlerCheck") ||
         Name.contains("except_handler") ||
         Name.ends_with("_personality_seh0") ||
         Name == "_GCC_specific_handler" || Name == "__gnat_personality_imp" ||
         Name == "ProcessCLRException";
}

bool isKnownWindowsPersonality(const llvm::Value *Personality) {
  llvm::SmallPtrSet<const llvm::Value *, 8> Visited;
  const llvm::Value *Current = Personality;
  while (Current) {
    Current = Current->stripPointerCasts();
    if (!Visited.insert(Current).second)
      return true;

    if (const auto *Named = llvm::dyn_cast<llvm::GlobalValue>(Current))
      if (isKnownWindowsPersonality(Named->getName()))
        return true;

    if (const auto *Alias = llvm::dyn_cast<llvm::GlobalAlias>(Current)) {
      Current = Alias->getAliasee();
      continue;
    }

    // An ifunc selects its implementation by executing arbitrary resolver
    // code.  C source cannot prove which personality it returns, so the only
    // safe executable projection is the analysis-only trap.
    if (llvm::isa<llvm::GlobalIFunc>(Current))
      return true;

    switch (llvm::classifyEHPersonality(Current)) {
    case llvm::EHPersonality::MSVC_X86SEH:
    case llvm::EHPersonality::MSVC_TableSEH:
    case llvm::EHPersonality::MSVC_CXX:
    case llvm::EHPersonality::CoreCLR:
      return true;
    default:
      return false;
    }
  }
  return false;
}

bool isWindowsEHIntrinsic(llvm::StringRef Name) {
  return Name == "llvm.eh.actions" || Name == "llvm.eh.exceptioncode" ||
         Name == "llvm.eh.recoverfp" || Name == "llvm.localescape" ||
         Name == "llvm.localrecover";
}

/// Adds the functions \p MD names, through any nodes below it, to
/// \p Functions.
void collectMetadataFunctions(
    const llvm::Metadata *MD,
    llvm::SmallPtrSetImpl<const llvm::Metadata *> &Visited,
    llvm::SmallPtrSetImpl<const llvm::Function *> &Functions) {
  if (!MD || !Visited.insert(MD).second)
    return;
  if (const auto *ValueMD = llvm::dyn_cast<llvm::ValueAsMetadata>(MD)) {
    if (const auto *Function = llvm::dyn_cast<llvm::Function>(
            ValueMD->getValue()->stripPointerCasts()))
      Functions.insert(Function);
    return;
  }
  const auto *Node = llvm::dyn_cast<llvm::MDNode>(MD);
  if (!Node)
    return;
  for (const llvm::MDOperand &Operand : Node->operands())
    collectMetadataFunctions(Operand.get(), Visited, Functions);
}

} // anonymous namespace

bool LLVMCWriter::isAnalysisOnlyFunction(const llvm::Function &Fn) const {
  if (Fn.hasFnAttribute(llvm_analysis_dispatch::FunctionAttribute))
    return true;
  // Its landing pads did not lower, and its unit cannot leave it out: the C
  // keeps the readable form. So does a Go function whose defer, panic or
  // recover flow the support library cannot state (emitSourceGo).
  if (Fn.hasFnAttribute(language_eh_md::ItaniumUnloweredAttribute) ||
      Fn.hasFnAttribute(GoSourceRefusalAttribute))
    return true;
  if (Fn.hasFnAttribute(windows_eh_md::MsvcSourceRefusal))
    return true;
  // Its Microsoft C++ tables are stated through neverd_eh_msvc_invoke
  // (emitSourceMsvcCxx): the C runs as the original does.
  if (Fn.hasFnAttribute(windows_eh_md::MsvcSourceLowered))
    return false;
  if (Fn.getMetadata(windows_eh_md::FunctionAttachment) ||
      Fn.getMetadata(windows_eh_md::NativeAttachment))
    return true;

  if (const llvm::Module *Module = Fn.getParent()) {
    if (const llvm::NamedMDNode *Table =
            Module->getNamedMetadata(windows_eh_md::FunctionTable)) {
      // Every function asks: walk the table's rows once, not once each.
      if (WindowsEHTableIndexed != Table ||
          WindowsEHTableRows != Table->getNumOperands()) {
        WindowsEHTableIndexed = Table;
        WindowsEHTableRows = Table->getNumOperands();
        WindowsEHTableFunctions.clear();
        llvm::SmallPtrSet<const llvm::Metadata *, 32> Visited;
        for (const llvm::MDNode *Row : Table->operands())
          collectMetadataFunctions(Row, Visited, WindowsEHTableFunctions);
      }
      if (WindowsEHTableFunctions.contains(&Fn))
        return true;
    }
  }

  bool HasWindowsIREvidence = false;
  for (const llvm::BasicBlock &BB : Fn) {
    for (const llvm::Instruction &Inst : BB) {
      HasWindowsIREvidence |=
          llvm::isa<llvm::CatchSwitchInst, llvm::CatchPadInst,
                    llvm::CatchReturnInst, llvm::CleanupPadInst,
                    llvm::CleanupReturnInst>(&Inst);
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
        HasWindowsIREvidence |= Call->countOperandBundlesOfType(
                                    windows_eh_md::ProvenanceBundle) != 0;
        if (const llvm::Function *Callee = Call->getCalledFunction())
          HasWindowsIREvidence |= isWindowsEHIntrinsic(Callee->getName());
      }
    }
  }
  if (HasWindowsIREvidence)
    return true;

  if (!Fn.hasPersonalityFn())
    return false;
  if (isKnownWindowsPersonality(Fn.getPersonalityFn()))
    return true;

  const llvm::Module *Module = Fn.getParent();
  return Module && !Module->getTargetTriple().empty() &&
         llvm::Triple(Module->getTargetTriple()).isOSWindows();
}

bool LLVMCWriter::isReferencedByProjection(const llvm::Function &Fn) const {
  llvm::SmallVector<const llvm::User *, 16> Worklist;
  llvm::SmallPtrSet<const llvm::User *, 32> Visited;
  for (const llvm::User *User : Fn.users())
    Worklist.push_back(User);

  while (!Worklist.empty()) {
    const llvm::User *User = Worklist.pop_back_val();
    if (!Visited.insert(User).second)
      continue;
    if (llvm::isa<llvm::Instruction>(User))
      return true;
    if (const auto *Owner = llvm::dyn_cast<llvm::Function>(User)) {
      // A personality prints as the __try syntax of the function it serves,
      // never by name: <excpt.h> declares the runtime's handler.
      if (!Owner->isDeclaration() &&
          !(Owner->hasPersonalityFn() &&
            Owner->getPersonalityFn()->stripPointerCasts() == &Fn))
        return true;
      continue;
    }
    if (llvm::isa<llvm::GlobalAlias, llvm::GlobalIFunc>(User)) {
      for (const llvm::User *Next : User->users())
        Worklist.push_back(Next);
      continue;
    }
    if (llvm::isa<llvm::GlobalValue>(User))
      return true;
    for (const llvm::User *Next : User->users())
      Worklist.push_back(Next);
  }
  return false;
}

void LLVMCWriter::scanReferencedBlocks(llvm::Function &Fn) {
  ReferencedBlocks.clear();
  ConditionChainBodies.clear();
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> FoldedArms;
  for (auto &BB : Fn) {
    const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(BB.getTerminator());
    if (!Br)
      continue;
    const llvm::BasicBlock *Then = Br->getSuccessor(0);
    const llvm::BasicBlock *Else = Br->getSuccessor(1);
    const llvm::BasicBlock *ThenJoin = straightAssignArmJoin(Then);
    const llvm::BasicBlock *ElseJoin = straightAssignArmJoin(Else);
    if (Then && Else && Then != Else && ThenJoin && ThenJoin == ElseJoin) {
      FoldedArms.insert(Then);
      FoldedArms.insert(Else);
    }
  }
  auto Note = [&](const llvm::BasicBlock *Dest) {
    if (const llvm::BasicBlock *Printed = printBranchTarget(Dest))
      ReferencedBlocks.insert(Printed);
  };
  for (auto &BB : Fn) {
    llvm::Instruction *Term = BB.getTerminator();
    if (!Term)
      continue;
    if (auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
      if (ConditionChainBodies.count(&BB) ||
          DuplicatedAssignBlocks.count(&BB) ||
          InlinedFallthroughBlocks.count(&BB))
        continue;
      const llvm::BasicBlock *Target = Br->getSuccessor(0);
      if (const llvm::BasicBlock *Pred = BB.getSinglePredecessor()) {
        if (elseBodyFallsIntoNext(Pred, &BB))
          continue;
        if (straightLineTrueArm(Pred, &BB, true)) {
          if (const auto *Out =
                  llvm::dyn_cast<llvm::UncondBrInst>(BB.getTerminator()))
            if (!joinPrintsNext(Pred, Out->getSuccessor(0)))
              Note(Out->getSuccessor(0));
          continue;
        }
        if (!FoldedArms.count(&BB) && straightLineFalseSkip(Pred, &BB)) {
          if (const auto *Out =
                  llvm::dyn_cast<llvm::UncondBrInst>(BB.getTerminator())) {
            const auto *FromBr =
                llvm::cast<llvm::CondBrInst>(Pred->getTerminator());
            const llvm::BasicBlock *Target = Out->getSuccessor(0);
            const auto *Nested =
                Target
                    ? llvm::dyn_cast<llvm::CondBrInst>(Target->getTerminator())
                    : nullptr;
            const bool InlinedCheck =
                Nested && Target->getSinglePredecessor() == &BB &&
                straightLineFalseSkip(Target, Nested->getSuccessor(1)) &&
                printBranchTarget(Nested->getSuccessor(0)) ==
                    printBranchTarget(FromBr->getSuccessor(0));
            if (!InlinedCheck && printBranchTarget(Target) !=
                                     printBranchTarget(FromBr->getSuccessor(0)))
              Note(Target);
          }
          continue;
        }
      }
      if (FoldedArms.count(&BB) || isPrintPassthrough(&BB) ||
          uncondBranchFallsIntoEHBoundary(&BB, Target) ||
          joinPrintsNext(&BB, Target))
        continue;
      if (const llvm::BasicBlock *Printed = printBranchTarget(Target))
        if (InlinedFallthroughBlocks.count(Printed) ||
            DuplicatedAssignBlocks.count(Printed))
          continue;
      Note(Target);
      continue;
    }
    if (auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Term)) {
      if (ConditionChainBodies.count(&BB) ||
          InlinedFallthroughBlocks.count(&BB))
        continue;
      std::vector<const llvm::BasicBlock *> ChainConds;
      const llvm::BasicBlock *ChainArm = nullptr;
      const llvm::BasicBlock *ChainDef = nullptr;
      const llvm::BasicBlock *ChainJoin = nullptr;
      bool ChainInvert = false;
      if (conditionChainElse(&BB, ChainConds, ChainArm, ChainDef, ChainJoin,
                             ChainInvert)) {
        for (size_t I = 1; I < ChainConds.size(); ++I)
          ConditionChainBodies.insert(ChainConds[I]);
        ConditionChainBodies.insert(ChainArm);
        ConditionChainBodies.insert(ChainDef);
        if (ChainJoin && !joinPrintsNext(&BB, ChainJoin))
          Note(ChainJoin);
        continue;
      }
      if (const llvm::BasicBlock *Pred = BB.getSinglePredecessor())
        if (andRejoinTest(Pred, &BB))
          continue;
      const llvm::BasicBlock *Then = Br->getSuccessor(0);
      const llvm::BasicBlock *Else = Br->getSuccessor(1);
      const llvm::BasicBlock *ThenJoin = straightAssignArmJoin(Then);
      const llvm::BasicBlock *ElseJoin = straightAssignArmJoin(Else);
      if (Then && Else && Then != Else && ThenJoin && ThenJoin == ElseJoin) {
        FoldedJoinArms.insert(Then);
        FoldedJoinArms.insert(Else);
        if (!joinPrintsNext(&BB, ThenJoin))
          Note(ThenJoin);
        FoldedJoinArms.erase(Then);
        FoldedJoinArms.erase(Else);
        continue;
      }
      auto NoteTrue = [&](const llvm::BasicBlock *Edge) {
        if (const llvm::BasicBlock *Body =
                straightLineTrueArm(&BB, Edge, true)) {
          if (const auto *Out =
                  llvm::dyn_cast<llvm::UncondBrInst>(Body->getTerminator())) {
            llvm::SmallVector<const llvm::BasicBlock *, 4> Chain;
            if (singleEntryUncondTail(&BB, Body, Out->getSuccessor(0), Chain)) {
              for (const llvm::BasicBlock *Tail : Chain)
                InlinedFallthroughBlocks.insert(Tail);
              if (const auto *TailOut = llvm::dyn_cast<llvm::UncondBrInst>(
                      Chain.back()->getTerminator()))
                if (!joinPrintsNext(&BB, TailOut->getSuccessor(0)))
                  Note(TailOut->getSuccessor(0));
              return;
            }
            if (!joinPrintsNext(&BB, Out->getSuccessor(0)))
              Note(Out->getSuccessor(0));
          }
          return;
        }
        const llvm::BasicBlock *Region = nullptr;
        llvm::SmallVector<const llvm::BasicBlock *, 4> TrueChain;
        llvm::SmallVector<const llvm::BasicBlock *, 4> FalseChain;
        if (singleEntryCondRegion(&BB, Edge, Region, TrueChain, FalseChain)) {
          DuplicatedAssignBlocks.insert(Region);
          for (const llvm::BasicBlock *Tail : TrueChain)
            DuplicatedAssignBlocks.insert(Tail);
          for (const llvm::BasicBlock *Tail : FalseChain)
            DuplicatedAssignBlocks.insert(Tail);
          if (const auto *TailOut = llvm::dyn_cast<llvm::UncondBrInst>(
                  TrueChain.back()->getTerminator()))
            if (!joinPrintsNext(&BB, TailOut->getSuccessor(0)))
              Note(TailOut->getSuccessor(0));
          return;
        }
        Note(Edge);
      };
      if (elseBodyFallsIntoNext(&BB, Else)) {
        NoteTrue(Then);
        continue;
      }
      if (Else && Then != Else && joinPrintsNext(&BB, Else) &&
          !edgePrintsPhiCopy(&BB, Else)) {
        if (const llvm::BasicBlock *SkipBody =
                straightLineFalseSkip(&BB, Else)) {
          llvm::SmallVector<const llvm::BasicBlock *, 4> SelConds;
          llvm::SmallVector<const llvm::BasicBlock *, 4> SelArms;
          const llvm::BasicBlock *SelDef = nullptr;
          const llvm::BasicBlock *SelJoin = nullptr;
          if (assignSelectElseIf(&BB, SkipBody, SelConds, SelArms, SelDef,
                                 SelJoin))
            continue;
          const llvm::BasicBlock *Alt = nullptr;
          const llvm::BasicBlock *Def = nullptr;
          const llvm::BasicBlock *Join = nullptr;
          if (sharedAssignElse(&BB, SkipBody, Alt, Def, Join) ||
              DuplicatedAssignBlocks.count(SkipBody)) {
            if (Alt)
              DuplicatedAssignBlocks.insert(Alt);
            if (Def)
              DuplicatedAssignBlocks.insert(Def);
            continue;
          }
          if (const auto *Out =
                  llvm::dyn_cast<llvm::UncondBrInst>(Else->getTerminator()))
            if (printBranchTarget(Out->getSuccessor(0)) !=
                printBranchTarget(Then))
              Note(Out->getSuccessor(0));
          continue;
        }
        if (const llvm::BasicBlock *And = andRejoinTest(&BB, Else)) {
          const auto *AndBr =
              llvm::cast<llvm::CondBrInst>(And->getTerminator());
          if (const llvm::BasicBlock *Body =
                  straightLineTrueArm(And, AndBr->getSuccessor(0))) {
            if (const auto *Out =
                    llvm::dyn_cast<llvm::UncondBrInst>(Body->getTerminator()))
              if (!joinPrintsNext(And, Out->getSuccessor(0)))
                Note(Out->getSuccessor(0));
          }
          continue;
        }
        NoteTrue(Then);
        continue;
      }
      NoteTrue(Then);
      if (Else && Else != Then)
        Note(Else);
      continue;
    }
    if (auto *SW = llvm::dyn_cast<llvm::SwitchInst>(Term)) {
      Note(SW->getDefaultDest());
      for (const auto &C : SW->cases())
        Note(C.getCaseSuccessor());
      continue;
    }
    if (auto *CR = llvm::dyn_cast<llvm::CatchReturnInst>(Term)) {
      Note(CR->getSuccessor());
      continue;
    }
    if (auto *Clean = llvm::dyn_cast<llvm::CleanupReturnInst>(Term)) {
      llvm::BasicBlock *Dest = Clean->getUnwindDest();
      if (Dest && !llvm::isa<llvm::CatchSwitchInst>(Dest->getTerminator()))
        Note(Dest);
    }
  }
}

void LLVMCWriter::planExpressionMaterialization(llvm::Function &Fn) {
  MaterializedExpressions.clear();
  auto Expandable = [](const llvm::Value *V) {
    const auto *I = llvm::dyn_cast<llvm::Instruction>(V);
    return I && (I->getType()->isIntegerTy() || I->getType()->isPointerTy()) &&
           llvm::isa<llvm::BinaryOperator, llvm::CastInst, llvm::ICmpInst,
                     llvm::SelectInst, llvm::GetElementPtrInst>(I);
  };
  // Price all potentially printed operands, including repeated operands and
  // definitions in later blocks. Choosing more boundaries only shrinks trees
  // already checked, so this does not require dominance-ordered block storage.
  // The bounded walk also keeps this planning linear in the instruction count.
  for (const auto &BB : Fn) {
    for (const auto &I : BB) {
      // An atomic update's result is the snapshot produced here. Expanding
      // a single-use result at its consumer can move the write past a load
      // or call, or give C permission to evaluate other operands first.
      if (llvm::isa<llvm::AtomicRMWInst, llvm::AtomicCmpXchgInst>(&I)) {
        MaterializedExpressions.insert(&I);
        continue;
      }
      if (!Expandable(&I))
        continue;
      unsigned Work = ::neverd::limits::backend::
          kLLVMCFuncWriterLLVMCWriterPlanExpressionMaterializationWork;
      auto Fits = [&](auto &&Self, const llvm::Value *V,
                      unsigned Depth) -> bool {
        if (Depth >
                ::neverd::limits::backend::
                    kLLVMCFuncWriterLLVMCWriterPlanExpressionMaterializationFitsFitsDepthLimit ||
            Work == 0)
          return false;
        --Work;
        if (!Expandable(V) || MaterializedExpressions.count(V))
          return true;
        for (const auto &Operand : llvm::cast<llvm::Instruction>(V)->operands())
          if (!Self(Self, Operand.get(), Depth + 1))
            return false;
        return true;
      };
      if (!Fits(Fits, &I, 0))
        MaterializedExpressions.insert(&I);
    }
  }
}

void LLVMCWriter::collectVectorGathers(llvm::Function &Fn) {
  VectorGathers.clear();
  llvm::DenseMap<const llvm::InsertElementInst *,
                 llvm::SmallVector<const llvm::Value *, 4>>
      Lanes;
  // Follow SSA dependencies, independent of block layout. Memoizing each
  // prefix makes the work proportional to inserts times the vector width;
  // repeated or overwritten lanes do not cause repeated chain walks.
  for (const auto &Block : Fn)
    for (const auto &Inst : Block) {
      const auto *Insert = llvm::dyn_cast<llvm::InsertElementInst>(&Inst);
      if (!Insert || !isCVectorType(Insert->getType()) || Lanes.count(Insert))
        continue;
      llvm::SmallVector<const llvm::InsertElementInst *> Pending;
      const auto *Cursor = Insert;
      while (Cursor && !Lanes.count(Cursor)) {
        Pending.push_back(Cursor);
        Cursor = llvm::dyn_cast<llvm::InsertElementInst>(Cursor->getOperand(0));
      }
      llvm::SmallVector<const llvm::Value *, 4> Elements(
          llvm::cast<llvm::FixedVectorType>(Insert->getType())
              ->getNumElements(),
          nullptr);
      if (Cursor)
        Elements = Lanes.find(Cursor)->second;
      while (!Pending.empty()) {
        const auto *Part = Pending.pop_back_val();
        const auto *Index =
            llvm::dyn_cast<llvm::ConstantInt>(Part->getOperand(2));
        if (!Index || Index->getValue().uge(Elements.size()))
          std::fill(Elements.begin(), Elements.end(), nullptr);
        else
          Elements[Index->getZExtValue()] = Part->getOperand(1);
        Lanes.try_emplace(Part, Elements);
        if (llvm::all_of(Elements, [](const llvm::Value *V) { return V; }))
          VectorGathers.try_emplace(Part, Elements);
      }
    }
}

void LLVMCWriter::markInlinable(llvm::Function &Fn) {
  Analysis.Inlinable.clear();
  InlineCache.clear();
  collectVectorGathers(Fn);
  planExpressionMaterialization(Fn);
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (const auto *Insert = llvm::dyn_cast<llvm::InsertElementInst>(&Inst);
          Insert && VectorGathers.count(Insert)) {
        Analysis.Inlinable.insert(Insert);
        continue;
      }
      if (Inst.getType()->isVoidTy() || MaterializedExpressions.count(&Inst) ||
          statedVariableType(&Inst))
        continue;
      // Freeze materializes one stable, defined choice before any folding.
      if (llvm::isa<llvm::FreezeInst>(&Inst))
        continue;
      // Bit counts and integer abs normalize source width and capture one
      // operand. Their statement lowering owns zero guards/unsigned negation.
      if (const auto *II = llvm::dyn_cast<llvm::IntrinsicInst>(&Inst);
          II && (II->getIntrinsicID() == llvm::Intrinsic::ctpop ||
                 II->getIntrinsicID() == llvm::Intrinsic::ctlz ||
                 II->getIntrinsicID() == llvm::Intrinsic::cttz ||
                 II->getIntrinsicID() == llvm::Intrinsic::abs))
        continue;
      // Updating one vector lane requires a copy followed by an assignment.
      if (llvm::isa<llvm::InsertElementInst, llvm::InsertValueInst>(&Inst))
        continue;
      // Floating-point bitcasts copy the representation, rather than
      // performing the numeric conversion used by ordinary C casts.
      if (isFloatingPointBitcast(Inst))
        continue;
      if (foldImmediate(&Inst)) {
        Analysis.Inlinable.insert(&Inst);
        continue;
      }
      // A constant field address rooted directly in an SSA pointer argument
      // has no observation to capture. Repeating its existing expression does
      // not repeat a load, move a memory access or assume that the field is
      // unchanged across calls. Keep dynamic indices and loaded bases under
      // the ordinary single-use/materialization rules.
      if (const auto *GEP = llvm::dyn_cast<llvm::GetElementPtrInst>(&Inst);
          GEP && !GEP->getType()->isVectorTy() && GEP->getNumIndices() <= 16 &&
          GEP->hasAllConstantIndices() &&
          llvm::isa<llvm::Argument>(GEP->getPointerOperand())) {
        Analysis.Inlinable.insert(&Inst);
        continue;
      }
      // Each use spells a frame byte address from the frame itself, never by
      // this name, so a statement for it would be a dead assignment.
      if (llvm::isa<llvm::BinaryOperator, llvm::GetElementPtrInst,
                    llvm::PtrToIntInst, llvm::IntToPtrInst, llvm::BitCastInst>(
              &Inst))
        if (const auto Peeled = peelPointerOffset(&Inst))
          if (const auto *Frame =
                  llvm::dyn_cast<llvm::AllocaInst>(Peeled->first))
            if (const auto *Bytes =
                    llvm::dyn_cast<llvm::ArrayType>(Frame->getAllocatedType());
                Bytes && Bytes->getElementType()->isIntegerTy(8)) {
              Analysis.Inlinable.insert(&Inst);
              continue;
            }
      if (!Inst.hasOneUse())
        continue;
      if (llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      if (llvm::isa<llvm::CallInst>(&Inst))
        continue;
      if (llvm::isa<llvm::LoadInst>(&Inst))
        continue;
      if (llvm::isa<llvm::PHINode>(&Inst))
        continue;
      if (llvm::isa<llvm::ExtractValueInst>(&Inst))
        continue;
      if (llvm::isa<llvm::CatchSwitchInst, llvm::CatchPadInst,
                    llvm::CleanupPadInst, llvm::CatchReturnInst,
                    llvm::CleanupReturnInst, llvm::InvokeInst>(&Inst))
        continue;
      if (Analysis.IntrinsicStructVals.count(&Inst))
        continue;
      Analysis.Inlinable.insert(&Inst);
    }
  }
  // A complete gather reads its scalar elements directly. Prefix inserts
  // whose every use is such an assembly need no eager statement either.
  // Keep them in the inline dependency graph so liveness still reaches all
  // scalar payloads, including their missing-state flags and call snapshots.
  llvm::SmallVector<const llvm::InsertElementInst *> Pending;
  for (const auto &[Insert, Elements] : VectorGathers)
    Pending.push_back(Insert);
  llvm::DenseMap<const llvm::InsertElementInst *, unsigned> RemainingUses;
  while (!Pending.empty()) {
    const auto *Insert = Pending.pop_back_val();
    const auto *Prefix =
        llvm::dyn_cast<llvm::InsertElementInst>(Insert->getOperand(0));
    if (!Prefix)
      continue;
    auto At = RemainingUses.try_emplace(Prefix, Prefix->getNumUses()).first;
    if (--At->second == 0 && !VectorGathers.count(Prefix)) {
      Analysis.Inlinable.insert(Prefix);
      Pending.push_back(Prefix);
    }
  }
}

namespace {

struct SlotMention {
  const llvm::AllocaInst *Slot = nullptr;
  uint64_t Off = 0;
};

void collectSlotMentions(const LLVMCWriter &Writer, const llvm::Value *V,
                         llvm::SmallVectorImpl<SlotMention> &Out,
                         llvm::SmallPtrSetImpl<const llvm::Value *> &Seen,
                         int Depth) {
  if (!V ||
      Depth > ::neverd::limits::backend::
                  kLLVMCFuncWriterCollectSlotMentionsDepthLimit ||
      !Seen.insert(V).second)
    return;
  if (const auto *AI =
          llvm::dyn_cast<llvm::AllocaInst>(V->stripPointerCasts())) {
    Out.push_back({AI, 0});
    return;
  }
  if (const auto Peeled = Writer.peelPointerOffset(V)) {
    if (const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(
            Peeled->first->stripPointerCasts())) {
      Out.push_back({AI, Peeled->second});
      return;
    }
  }
  const auto *Call = llvm::dyn_cast<llvm::CallBase>(V);
  if (!Call)
    return;
  for (const llvm::Use &Arg : Call->args())
    collectSlotMentions(Writer, Arg.get(), Out, Seen, Depth + 1);
}

bool mentionsSameSlot(llvm::ArrayRef<SlotMention> Left,
                      llvm::ArrayRef<SlotMention> Right) {
  for (const SlotMention &A : Left)
    for (const SlotMention &B : Right)
      if (A.Slot == B.Slot && A.Off == B.Off)
        return true;
  return false;
}

} // namespace

bool LLVMCWriter::sameSlotDestructorBetween(
    const llvm::CallBase &Call, const llvm::Instruction &Sink) const {
  llvm::SmallVector<SlotMention, 4> Slots;
  llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
  for (const llvm::Use &Arg : Call.args())
    collectSlotMentions(*this, Arg.get(), Slots, Seen, 0);
  if (Slots.empty())
    return false;

  auto IsSameSlotDtor = [&](const llvm::Instruction &I) {
    const auto *Other = llvm::dyn_cast<llvm::CallBase>(&I);
    if (!Other || Other == &Call)
      return false;
    const MsvcCallee *Msvc = msvcMember(printedCalleeName(*Other));
    if (!Msvc || Msvc->Kind != MsvcCalleeKind::Dtor)
      return false;
    llvm::SmallVector<SlotMention, 2> DtorSlots;
    llvm::SmallPtrSet<const llvm::Value *, 8> DtorSeen;
    for (const llvm::Use &Arg : Other->args())
      collectSlotMentions(*this, Arg.get(), DtorSlots, DtorSeen, 0);
    return mentionsSameSlot(Slots, DtorSlots);
  };

  bool After = false;
  for (const llvm::Instruction &Cur : *Call.getParent()) {
    if (&Cur == &Call) {
      After = true;
      continue;
    }
    if (!After)
      continue;
    if (&Cur == &Sink)
      return false;
    if (IsSameSlotDtor(Cur))
      return true;
  }
  return false;
}

void LLVMCWriter::markSinglePrintedUseCalls(llvm::Function &Fn) {
  if (ExplicitSEHBlockScopes)
    return;
  auto CanSinkCall = [&](const llvm::CallInst &Call,
                         const llvm::Instruction &Sink) {
    // Clang 17 cannot select a field directly from a record-valued
    // __builtin_bit_cast. Materialize the register pair before extraction.
    if (llvm::isa<llvm::ExtractValueInst>(Sink) &&
        returnsIntegerRegisterPair(Call))
      return false;
    // C does not sequence sibling operands. Moving a call to its printed use
    // must neither cross an observable operation nor change its executions.
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Blocks;
    Blocks.insert(Call.getParent());
    const llvm::Instruction *Cur = Call.getNextNode();
    unsigned Budget =
        ::neverd::limits::backend::kLLVMCFuncWriterCanSinkCallBudget;
    while (Cur && Budget--) {
      if (Cur == &Sink)
        return true;
      if (const auto *Branch = llvm::dyn_cast<llvm::UncondBrInst>(Cur)) {
        const auto *Next = Branch->getSuccessor(0);
        if (Next->getSinglePredecessor() != Cur->getParent() ||
            !Blocks.insert(Next).second)
          return false;
        Cur = &Next->front();
        continue;
      }
      if (Cur->isTerminator())
        return false;
      if (Cur->mayReadOrWriteMemory() || Cur->mayHaveSideEffects()) {
        // Register homes already removed by the source projection cannot
        // alias a call. All other reads, writes and calls remain barriers.
        const llvm::Value *Pointer = nullptr;
        if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Cur)) {
          if (Load->isSimple())
            Pointer = Load->getPointerOperand();
        } else if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(Cur)) {
          if (Store->isSimple())
            Pointer = Store->getPointerOperand();
        }
        const auto *Slot = Pointer ? asAllocaPointer(Pointer) : nullptr;
        if (!Slot || allocaAddressTaken(Slot))
          return false;
        if (instructionIsPrinted(*Cur) &&
            !(llvm::isa<llvm::StoreInst>(Cur) && !allocaHasLoad(Slot)))
          return false;
      }
      Cur = Cur->getNextNode();
    }
    return false;
  };

  for (llvm::BasicBlock &BB : Fn) {
    for (llvm::Instruction &Inst : BB) {
      auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
      if (!Call || Call->getType()->isVoidTy() || Call->use_empty() ||
          StatementCalls.count(Call))
        continue;
      // Allocation owns statement-local count/overflow/alignment operations
      // and must execute at its original position, even with one printed use.
      if (llvmc::cStackAllocation(*Call))
        continue;
      if (llvm::isa<llvm::IntrinsicInst>(Call) ||
          llvm::isa<llvm::InlineAsm>(Call->getCalledOperand()) ||
          callDoesNotReturn(*Call))
        continue;
      const std::string Name = printedCalleeName(*Call);
      if (isMsvcCxxThrowCallName(Name))
        continue;
      if (const MsvcCallee *Msvc = msvcMember(Name))
        if (Msvc->Kind == MsvcCalleeKind::Ctor)
          continue;

      llvm::SmallPtrSet<const llvm::Instruction *, 32> Seen;
      llvm::SmallPtrSet<const llvm::Instruction *, 4> Sinks;
      bool Blocked = false;
      std::function<void(const llvm::Value *)> Walk = [&](const llvm::Value
                                                              *V) {
        if (!V || Blocked)
          return;
        for (const llvm::User *U : V->users()) {
          if (Blocked)
            return;
          const auto *I = llvm::dyn_cast<llvm::Instruction>(U);
          if (!I ||
              llvm::isa<llvm::PHINode, llvm::InvokeInst, llvm::SelectInst>(I)) {
            Blocked = true;
            return;
          }
          if (!Seen.insert(I).second)
            continue;
          if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(I)) {
            if (Analysis.DeadFrameStores.count(SI))
              continue;
            if (SI->getValueOperand() == V) {
              if (const llvm::AllocaInst *Slot =
                      asAllocaPointer(SI->getPointerOperand())) {
                if (isJoinCallArgAlloca(Slot)) {
                  Blocked = true;
                  return;
                }
                // A store that is not printed is not a second use. An
                // unread copy into a typed slot otherwise blocks the
                // one printed condition.
                const bool Forward =
                    !instructionIsPrinted(*SI) ||
                    (!allocaAddressTaken(Slot) && !isJoinArmStore(SI) &&
                     !isTypedRecordCursorSlot(Slot));
                if (Forward) {
                  llvm::SmallVector<const llvm::LoadInst *, 4> Window;
                  bool After = false;
                  bool Killed = false;
                  for (const llvm::Instruction &Cur : *SI->getParent()) {
                    if (&Cur == SI) {
                      After = true;
                      continue;
                    }
                    if (!After)
                      continue;
                    if (const auto *Next =
                            llvm::dyn_cast<llvm::StoreInst>(&Cur)) {
                      if (asAllocaPointer(Next->getPointerOperand()) == Slot) {
                        Killed = true;
                        break;
                      }
                    }
                    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Cur))
                      if (asAllocaPointer(LI->getPointerOperand()) == Slot)
                        Window.push_back(LI);
                  }
                  if (!Killed) {
                    for (const llvm::User *SU : Slot->users()) {
                      const auto *LI = llvm::dyn_cast<llvm::LoadInst>(SU);
                      if (!LI || LI->getParent() == SI->getParent())
                        continue;
                      bool Sees = true;
                      for (const llvm::Instruction &Cur : *LI->getParent()) {
                        if (&Cur == LI)
                          break;
                        if (const auto *Next =
                                llvm::dyn_cast<llvm::StoreInst>(&Cur)) {
                          if (asAllocaPointer(Next->getPointerOperand()) ==
                              Slot) {
                            Sees = false;
                            break;
                          }
                        }
                      }
                      if (Sees)
                        Window.push_back(LI);
                    }
                  }
                  for (const llvm::LoadInst *LI : Window)
                    Walk(LI);
                  continue;
                }
              }
            }
          }
          if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(I)) {
            bool Used = CB->getCalledOperand() == V;
            const unsigned Limit =
                printedCallArgLimit(*CB, printedCalleeName(*CB));
            for (unsigned Arg = 0; Arg < Limit && Arg < CB->arg_size(); ++Arg)
              if (CB->getArgOperand(Arg) == V)
                Used = true;
            if (Used)
              Sinks.insert(CB);
            continue;
          }
          // C comparison operands have no evaluation order. Retain the
          // LLVM call order even when the comparison itself is inlined.
          if (llvm::isa<llvm::FCmpInst>(I)) {
            Blocked = true;
            continue;
          }
          // Tests joined by || or && leave the second out once the first
          // decides. The call runs either way.
          if (const auto *Both = llvm::dyn_cast<llvm::BinaryOperator>(I);
              Both && Both->getType()->isIntegerTy(1) &&
              Both->getOperand(1) == V) {
            Blocked = true;
            continue;
          }
          if (llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::LoadInst>(I) ||
              Analysis.Inlinable.count(I)) {
            Walk(I);
            continue;
          }
          // A projected void return does not print its machine return value.
          // Keep the call as a statement instead of sinking it into a use
          // that the return writer deliberately omits.
          if (ReturnsNoValue && llvm::isa<llvm::ReturnInst>(I))
            continue;
          Sinks.insert(I);
        }
      };
      Walk(Call);
      if (!Blocked && Sinks.size() == 1 &&
          CanSinkCall(*Call, **Sinks.begin()) &&
          !sameSlotDestructorBetween(*Call, **Sinks.begin()))
        Analysis.Inlinable.insert(Call);
    }
  }
}

bool LLVMCWriter::functionHasWindowsEHPads(const llvm::Function &Fn) const {
  for (const llvm::BasicBlock &BB : Fn) {
    const llvm::Instruction *Term = BB.getTerminator();
    if (Term && llvm::isa<llvm::CatchSwitchInst, llvm::CatchReturnInst,
                          llvm::CleanupReturnInst>(Term))
      return true;
    for (const llvm::Instruction &Inst : BB)
      if (llvm::isa<llvm::CatchPadInst, llvm::CleanupPadInst>(&Inst))
        return true;
  }
  return false;
}

namespace {

bool isEHTokenNone(const llvm::Value *V) {
  return !V || llvm::isa<llvm::ConstantTokenNone>(V);
}

const llvm::CatchPadInst *firstCatchPad(const llvm::CatchSwitchInst &CS) {
  if (CS.getNumHandlers() == 0)
    return nullptr;
  const llvm::BasicBlock *PadBB = *CS.handler_begin();
  if (!PadBB)
    return nullptr;
  for (const llvm::Instruction &Inst : *PadBB)
    if (!llvm::isa<llvm::PHINode>(&Inst))
      return llvm::dyn_cast<llvm::CatchPadInst>(&Inst);
  return nullptr;
}

bool cleanupBelongsToSwitch(const llvm::CleanupPadInst &Pad,
                            const llvm::CatchSwitchInst &CS) {
  const llvm::Value *Parent = Pad.getParentPad();
  if (Parent == &CS)
    return true;
  if (const auto *Catch = firstCatchPad(CS); Catch && Parent == Catch)
    return true;
  return false;
}

const llvm::BasicBlock *catchRetDest(const llvm::CatchSwitchInst &CS) {
  if (const auto *Pad = firstCatchPad(CS))
    for (const llvm::User *User : Pad->users())
      if (const auto *Ret = llvm::dyn_cast<llvm::CatchReturnInst>(User))
        return Ret->getSuccessor();
  if (CS.getNumHandlers() != 0)
    return *CS.handler_begin();
  return nullptr;
}

void collectNormalReachable(
    const llvm::Function &Fn,
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> &Out) {
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work;
  Work.push_back(&Fn.getEntryBlock());
  Out.insert(&Fn.getEntryBlock());
  while (!Work.empty()) {
    const llvm::BasicBlock *BB = Work.pop_back_val();
    const llvm::Instruction *Term = BB->getTerminator();
    if (!Term)
      continue;
    if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
      const llvm::BasicBlock *Normal = Invoke->getNormalDest();
      if (Normal && Out.insert(Normal).second)
        Work.push_back(Normal);
      continue;
    }
    if (llvm::isa<llvm::CatchSwitchInst, llvm::CatchReturnInst,
                  llvm::CleanupReturnInst>(Term))
      continue;
    for (unsigned I = 0, N = Term->getNumSuccessors(); I < N; ++I) {
      const llvm::BasicBlock *Succ = Term->getSuccessor(I);
      if (Succ && Out.insert(Succ).second)
        Work.push_back(Succ);
    }
  }
}

bool isCatchPadBlock(const llvm::BasicBlock &BB) {
  for (const llvm::Instruction &Inst : BB)
    if (!llvm::isa<llvm::PHINode>(&Inst))
      return llvm::isa<llvm::CatchPadInst>(&Inst);
  return false;
}

bool isEHDispatchOrPad(const llvm::BasicBlock &BB) {
  if (llvm::isa<llvm::CatchSwitchInst>(BB.getTerminator()))
    return true;
  return isCatchPadBlock(BB);
}

bool hasCleanupPad(const llvm::BasicBlock &BB) {
  for (const llvm::Instruction &Inst : BB)
    if (llvm::isa<llvm::CleanupPadInst>(&Inst))
      return true;
  return false;
}

/// The blocks \p Start leads to before the \p Normal flow, as a clause prints
/// them: \p Start, which the clause enters, and the others as the function
/// lays them out.
void collectUntilNormal(
    const llvm::BasicBlock *Start,
    const llvm::SmallPtrSet<const llvm::BasicBlock *, 16> &Normal,
    std::vector<const llvm::BasicBlock *> &Out) {
  if (!Start || Normal.contains(Start))
    return;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
  llvm::SmallVector<const llvm::BasicBlock *, 8> Work;
  Work.push_back(Start);
  Seen.insert(Start);
  while (!Work.empty()) {
    const llvm::BasicBlock *BB = Work.pop_back_val();
    const llvm::Instruction *Term = BB->getTerminator();
    if (!Term)
      continue;
    for (unsigned I = 0, N = Term->getNumSuccessors(); I < N; ++I) {
      const llvm::BasicBlock *Succ = Term->getSuccessor(I);
      if (!Succ || Normal.contains(Succ) || isEHDispatchOrPad(*Succ) ||
          (Succ != Start && hasCleanupPad(*Succ)) || !Seen.insert(Succ).second)
        continue;
      Work.push_back(Succ);
    }
  }
  Out.push_back(Start);
  for (const llvm::BasicBlock &BB : *Start->getParent())
    if (&BB != Start && Seen.contains(&BB))
      Out.push_back(&BB);
}

bool isNamedPointerDisplay(const TypeRef &Ty) {
  return Ty && Ty->Kind == NdTypeKind::Ptr && Ty->Pointee &&
         Ty->Pointee->Kind == NdTypeKind::Struct &&
         !Ty->Pointee->SourceName.empty() && !Ty->Pointee->IsEnum;
}

bool isNamedRecordDisplay(const TypeRef &Ty) {
  return Ty && Ty->Kind == NdTypeKind::Struct && !Ty->IsEnum &&
         !Ty->SourceName.empty();
}

bool hasDisplayField(const TypeRef &Ty, int64_t Off, llvm::StringRef Name) {
  if (!Ty || Ty->FieldDisplayOffsets.size() != Ty->FieldDisplayNames.size())
    return false;
  for (size_t I = 0; I < Ty->FieldDisplayOffsets.size(); ++I) {
    if (Ty->FieldDisplayOffsets[I] == Off && Ty->FieldDisplayNames[I] == Name)
      return true;
  }
  return false;
}

bool isArgListRecord(const TypeRef &Ty) {
  return isNamedRecordDisplay(Ty) &&
         (Ty->SourceName == "ArgList" || (hasDisplayField(Ty, 0, "types_") &&
                                          hasDisplayField(Ty, 8, "values_")));
}

/// The type debug information states for argument \p Index of a call to
/// \p FS, whose hidden result address has a place of its own; null for none.
TypeRef debugCallArgType(const FunctionSym &FS, unsigned Index,
                         const CEmitterOptions &Opts) {
  if (!FS.takesParamsInOrder())
    return {};
  const bool Indirect =
      isMsvcIndirectReturn(FS.ReturnType, Opts.TheArch, Opts.Format);
  const bool Member =
      Indirect && !FS.Params.empty() && FS.Params[0].first == "this";
  TypeRef Sret;
  if (Indirect)
    if (TypeRef Record = msvcIndirectReturnRecordType(
            FS.ReturnType, Opts.TheArch, Opts.Format))
      Sret = NdType::makePtr(Record);
  TypeRef Arg;
  if (Member) {
    if (Index == 0)
      Arg = FS.Params[0].second;
    else if (Index == 1)
      Arg = Sret;
    else if (Index - 1 < FS.Params.size())
      Arg = FS.Params[Index - 1].second;
  } else if (Indirect) {
    if (Index == 0)
      Arg = Sret;
    else if (Index - 1 < FS.Params.size())
      Arg = FS.Params[Index - 1].second;
  } else if (Index < FS.Params.size()) {
    Arg = FS.Params[Index].second;
  }
  return Arg;
}

TypeRef debugCallArgPointer(const FunctionSym &FS, unsigned Index,
                            const CEmitterOptions &Opts) {
  const TypeRef Arg = debugCallArgType(FS, Index, Opts);
  return isNamedPointerDisplay(Arg) ? Arg : TypeRef{};
}

/// Whether the SEH range that unwinds to \p PadBlock can leave other than at
/// its end marker. A lexical try spans the blocks laid out from its begin
/// marker to its end marker, and C counts a return or a jump out of it as an
/// abnormal termination, as it does an exception. Nested handlers print
/// inside the try, so the normal code they return to counts as well.
bool sehRangeLeavesEarly(const llvm::Function &Fn,
                         const llvm::BasicBlock *PadBlock) {
  auto Marker = [&](const llvm::BasicBlock &BB,
                    llvm::Intrinsic::ID ID) -> const llvm::InvokeInst * {
    const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator());
    const llvm::Function *Callee =
        Invoke ? Invoke->getCalledFunction() : nullptr;
    return Callee && Callee->getIntrinsicID() == ID &&
                   Invoke->getUnwindDest() == PadBlock
               ? Invoke
               : nullptr;
  };
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Span, Seen;
  // Each block with whether it belongs to a nested handler funclet.
  llvm::SmallVector<std::pair<const llvm::BasicBlock *, bool>, 16> Work;
  bool Inside = false;
  for (const llvm::BasicBlock &BB : Fn) {
    if (const auto *Begin = Marker(BB, llvm::Intrinsic::seh_try_begin)) {
      Work.emplace_back(Begin->getNormalDest(), false);
      Inside = true;
      continue;
    }
    if (Inside)
      Span.insert(&BB);
    if (Marker(BB, llvm::Intrinsic::seh_try_end))
      Inside = false;
  }
  while (!Work.empty()) {
    const auto [BB, Funclet] = Work.pop_back_val();
    if (BB == PadBlock || !Seen.insert(BB).second)
      continue;
    if (!Funclet && !Span.count(BB))
      return true;
    const llvm::Instruction *Term = BB->getTerminator();
    if (!Funclet && Marker(*BB, llvm::Intrinsic::seh_try_end))
      continue;
    if (llvm::isa<llvm::ReturnInst>(Term))
      return true;
    const bool ToNormal = llvm::isa<llvm::CatchReturnInst>(Term);
    for (const llvm::BasicBlock *Succ : llvm::successors(BB))
      Work.emplace_back(Succ, !ToNormal && (Funclet || Succ->isEHPad()));
  }
  return false;
}

/// Whether \p BB ends in the begin (or end) marker of the SEH range that
/// unwinds to \p PadBlock.
bool isSEHRangeMarker(const llvm::BasicBlock &BB,
                      const llvm::BasicBlock *PadBlock,
                      llvm::Intrinsic::ID ID) {
  const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator());
  const llvm::Function *Callee = Invoke ? Invoke->getCalledFunction() : nullptr;
  return Callee && Callee->getIntrinsicID() == ID &&
         Invoke->getUnwindDest() == PadBlock;
}

/// The blocks of the SEH range that unwinds to \p PadBlock: what its begin
/// markers reach along normal edges up to its end markers.
llvm::SmallPtrSet<const llvm::BasicBlock *, 16>
sehRangeBlocks(const llvm::Function &Fn, const llvm::BasicBlock *PadBlock) {
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Range;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work;
  for (const llvm::BasicBlock &BB : Fn)
    if (isSEHRangeMarker(BB, PadBlock, llvm::Intrinsic::seh_try_begin))
      Work.push_back(
          llvm::cast<llvm::InvokeInst>(BB.getTerminator())->getNormalDest());
  while (!Work.empty()) {
    const llvm::BasicBlock *BB = Work.pop_back_val();
    if (BB->isEHPad() || !Range.insert(BB).second ||
        isSEHRangeMarker(*BB, PadBlock, llvm::Intrinsic::seh_try_end))
      continue;
    const llvm::Instruction *Term = BB->getTerminator();
    if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
      Work.push_back(Invoke->getNormalDest());
      continue;
    }
    for (const llvm::BasicBlock *Succ : llvm::successors(BB))
      Work.push_back(Succ);
  }
  return Range;
}

/// The lexical span of the SEH range that unwinds to \p PadBlock: the blocks
/// laid out after a begin marker up to and including the next end marker.
llvm::SmallPtrSet<const llvm::BasicBlock *, 16>
sehRangeSpan(const llvm::Function &Fn, const llvm::BasicBlock *PadBlock) {
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Span;
  bool Inside = false;
  for (const llvm::BasicBlock &BB : Fn) {
    if (isSEHRangeMarker(BB, PadBlock, llvm::Intrinsic::seh_try_begin)) {
      Inside = true;
      continue;
    }
    if (Inside)
      Span.insert(&BB);
    if (isSEHRangeMarker(BB, PadBlock, llvm::Intrinsic::seh_try_end))
      Inside = false;
  }
  return Span;
}

/// Whether a block of the SEH range that unwinds to \p PadBlock is laid out
/// outside its lexical span, as an optimizer may move one behind the end
/// marker. The lexical form would print that block outside the __try that
/// guards it. What the range's end goes on to is no such block: a range that
/// leaves early reaches it as well, and has its own checks.
bool sehRangeLaidOutApart(const llvm::Function &Fn,
                          const llvm::BasicBlock *PadBlock) {
  const auto Span = sehRangeSpan(Fn, PadBlock);
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> After;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work;
  for (const llvm::BasicBlock &BB : Fn)
    if (isSEHRangeMarker(BB, PadBlock, llvm::Intrinsic::seh_try_end))
      Work.push_back(
          llvm::cast<llvm::InvokeInst>(BB.getTerminator())->getNormalDest());
  while (!Work.empty()) {
    const llvm::BasicBlock *BB = Work.pop_back_val();
    if (BB->isEHPad() || !After.insert(BB).second ||
        isSEHRangeMarker(*BB, PadBlock, llvm::Intrinsic::seh_try_begin))
      continue;
    if (const auto *Invoke =
            llvm::dyn_cast<llvm::InvokeInst>(BB->getTerminator())) {
      Work.push_back(Invoke->getNormalDest());
      continue;
    }
    llvm::append_range(Work, llvm::successors(BB));
  }
  return llvm::any_of(sehRangeBlocks(Fn, PadBlock),
                      [&](const llvm::BasicBlock *BB) {
                        return !Span.count(BB) && !After.count(BB);
                      });
}

/// Whether the lexical span of the SEH range that unwinds to \p PadBlock, the
/// blocks laid out from its begin marker to its end marker, holds a block of
/// another range or of no range that code outside the __try enters. The
/// lexical form would print that block inside the __try, and C forbids a jump
/// into a __try. A block of the range itself enters only through a begin
/// marker; another entry breaks the marker protocol, which the lexical form
/// refuses on its own.
bool sehRangeEnteredFromOutside(const llvm::Function &Fn,
                                const llvm::BasicBlock *PadBlock) {
  const auto Span = sehRangeSpan(Fn, PadBlock);
  const auto Range = sehRangeBlocks(Fn, PadBlock);
  // What only this range's handler leads to prints in its clause wherever it
  // is laid out, outside the __try.
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> WithoutHandler;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work{&Fn.getEntryBlock()};
  while (!Work.empty()) {
    const llvm::BasicBlock *BB = Work.pop_back_val();
    if (BB != PadBlock && WithoutHandler.insert(BB).second)
      llvm::append_range(Work, llvm::successors(BB));
  }
  // Pads and the handler blocks the dispatcher enters print in their clauses,
  // not the try, and an unwind edge enters only a pad.
  for (const llvm::BasicBlock *BB : Span) {
    if (BB->isEHPad() || Range.count(BB) || !WithoutHandler.count(BB))
      continue;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
      const auto *Invoke =
          llvm::dyn_cast<llvm::InvokeInst>(Pred->getTerminator());
      if ((!Span.count(Pred) || !WithoutHandler.count(Pred)) &&
          !Pred->isEHPad() && !(Invoke && Invoke->getUnwindDest() == BB))
        return true;
    }
  }
  return false;
}

/// Whether the handler of the __except whose dispatch is \p ExceptPad runs
/// into the SEH range that unwinds to \p Other. The lexical form prints a
/// handler as the code its clause collects, so that range would print twice,
/// once unprotected.
bool sehHandlerEntersRange(const llvm::Function &Fn,
                           const llvm::BasicBlock *ExceptPad,
                           const llvm::BasicBlock *Other) {
  const auto *Switch =
      llvm::dyn_cast<llvm::CatchSwitchInst>(ExceptPad->getTerminator());
  const llvm::BasicBlock *Handler = Switch ? catchRetDest(*Switch) : nullptr;
  if (!Handler)
    return false;
  const auto Range = sehRangeBlocks(Fn, Other);
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work{Handler};
  while (!Work.empty()) {
    const llvm::BasicBlock *BB = Work.pop_back_val();
    if (BB->isEHPad() || !Seen.insert(BB).second)
      continue;
    if (Range.count(BB) ||
        isSEHRangeMarker(*BB, Other, llvm::Intrinsic::seh_try_begin))
      return true;
    const llvm::Instruction *Term = BB->getTerminator();
    if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
      Work.push_back(Invoke->getNormalDest());
      continue;
    }
    for (const llvm::BasicBlock *Succ : llvm::successors(BB))
      Work.push_back(Succ);
  }
  return false;
}

/// Whether the SEH ranges that unwind to \p First and \p Second nest as the
/// lexical form prints them: each over the blocks laid out between its
/// markers, each __except handler as the code its clause collects. Spans that
/// overlap need ranges that nest, and no handler may run into the other
/// range: a finally the except's handler runs is a range of its own.
bool sehRangesNestAsLaidOut(const llvm::Function &Fn,
                            const llvm::BasicBlock *First,
                            const llvm::BasicBlock *Second) {
  if (sehHandlerEntersRange(Fn, First, Second) ||
      sehHandlerEntersRange(Fn, Second, First))
    return false;
  const auto FirstSpan = sehRangeSpan(Fn, First);
  const auto SecondSpan = sehRangeSpan(Fn, Second);
  if (llvm::none_of(FirstSpan, [&](const llvm::BasicBlock *BB) {
        return SecondSpan.count(BB) != 0;
      }))
    return true;
  const auto FirstRange = sehRangeBlocks(Fn, First);
  const auto SecondRange = sehRangeBlocks(Fn, Second);
  auto Within = [](const auto &Inner, const auto &Outer) {
    return llvm::all_of(Inner, [&](const llvm::BasicBlock *BB) {
      return Outer.count(BB) != 0;
    });
  };
  return Within(FirstRange, SecondRange) || Within(SecondRange, FirstRange);
}

} // namespace

std::vector<LLVMCWriter::EHWrapClause>
LLVMCWriter::collectWindowsEHWraps(const llvm::Function &Fn) {
  std::vector<const llvm::CatchSwitchInst *> Switches;
  std::vector<const llvm::CleanupPadInst *> Cleanups;
  for (const llvm::BasicBlock &BB : Fn) {
    if (const auto *CS =
            llvm::dyn_cast<llvm::CatchSwitchInst>(BB.getTerminator());
        CS && !llvmcHandlerResumeTarget(&BB))
      Switches.push_back(CS);
    for (const llvm::Instruction &Inst : BB)
      if (const auto *Pad = llvm::dyn_cast<llvm::CleanupPadInst>(&Inst))
        Cleanups.push_back(Pad);
  }

  const bool Cxx = functionIsCxxEH(Fn);
  auto Except = [&](const llvm::CatchSwitchInst &CS) {
    EHWrapClause Clause;
    Clause.Switch = &CS;
    if (Cxx) {
      Clause.Kind = EHWrapClause::Kind::CxxCatch;
      if (const auto *Pad = firstCatchPad(CS))
        Clause.Clause = windowsCxxCatchType(*Pad);
      else
        Clause.Clause = "...";
    } else {
      Clause.Kind = EHWrapClause::Kind::SEHExcept;
      Clause.Clause = windowsEHFilterExpr(CS);
    }
    return Clause;
  };
  auto Finally = [&](const llvm::CleanupPadInst *Pad = nullptr) {
    EHWrapClause Clause;
    Clause.Cleanup = Pad;
    Clause.Kind =
        Cxx ? EHWrapClause::Kind::CxxCleanup : EHWrapClause::Kind::SEHFinally;
    return Clause;
  };
  auto AttachBodies = [&](std::vector<EHWrapClause> Wraps) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Normal;
    collectNormalReachable(Fn, Normal);
    for (EHWrapClause &Wrap : Wraps) {
      if (Wrap.Switch)
        if (const llvm::BasicBlock *Start = catchRetDest(*Wrap.Switch))
          collectUntilNormal(Start, Normal, Wrap.Body);
      if (Wrap.Cleanup)
        collectUntilNormal(Wrap.Cleanup->getParent(), Normal, Wrap.Body);
    }
    return Wraps;
  };

  std::vector<const llvm::CatchSwitchInst *> RootSwitches;
  for (const auto *CS : Switches)
    if (isEHTokenNone(CS->getParentPad()))
      RootSwitches.push_back(CS);
  std::vector<const llvm::CleanupPadInst *> RootCleanups;
  for (const auto *Pad : Cleanups)
    if (isEHTokenNone(Pad->getParentPad()))
      RootCleanups.push_back(Pad);

  // Nested C++ pads emitted with token-none parents: one cleanup per try,
  // plus a root cleanup for actions below every try.  The list is outermost
  // first so each inner funclet closes before the enclosing catch.
  if (Cxx && !Switches.empty() && !Cleanups.empty()) {
    bool Shape = true;
    for (const llvm::CatchSwitchInst *CS : Switches)
      Shape = Shape && isEHTokenNone(CS->getParentPad());
    for (const llvm::CleanupPadInst *Pad : Cleanups)
      Shape = Shape && isEHTokenNone(Pad->getParentPad());
    const llvm::CleanupPadInst *RootPad = nullptr;
    std::map<const llvm::BasicBlock *, const llvm::CleanupPadInst *> LocalOf;
    if (Shape) {
      for (const llvm::CleanupPadInst *Pad : Cleanups) {
        const auto *Ret = llvm::dyn_cast<llvm::CleanupReturnInst>(
            Pad->getParent()->getTerminator());
        const llvm::BasicBlock *Dest = Ret ? Ret->getUnwindDest() : nullptr;
        if (!Ret) {
          Shape = false;
          break;
        }
        if (!Dest) {
          if (RootPad) {
            Shape = false;
            break;
          }
          RootPad = Pad;
          continue;
        }
        if (!llvm::isa<llvm::CatchSwitchInst>(Dest->getTerminator()) ||
            LocalOf.count(Dest) != 0) {
          Shape = false;
          break;
        }
        LocalOf.emplace(Dest, Pad);
      }
    }
    const llvm::BasicBlock *RootBB = RootPad ? RootPad->getParent() : nullptr;
    int Outermost = 0;
    if (Shape) {
      for (const llvm::CatchSwitchInst *CS : Switches)
        if (CS->getUnwindDest() == RootBB)
          ++Outermost;
      if (Outermost != 1 ||
          LocalOf.size() + (RootPad ? 1u : 0u) != Cleanups.size())
        Shape = false;
    }
    if (Shape) {
      llvm::SmallPtrSet<const llvm::CatchSwitchInst *, 8> Seen;
      std::vector<EHWrapClause> Nested;
      if (RootPad)
        Nested.push_back(Finally(RootPad));
      std::function<bool(const llvm::CatchSwitchInst *)> Walk =
          [&](const llvm::CatchSwitchInst *CS) -> bool {
        if (!Seen.insert(CS).second)
          return false;
        Nested.push_back(Except(*CS));
        const llvm::BasicBlock *Block = CS->getParent();
        auto It = LocalOf.find(Block);
        const llvm::BasicBlock *Entry = Block;
        if (It != LocalOf.end()) {
          Nested.push_back(Finally(It->second));
          Entry = It->second->getParent();
        }
        for (const llvm::CatchSwitchInst *Child : Switches) {
          if (Child->getUnwindDest() != Entry)
            continue;
          if (!Walk(Child))
            return false;
        }
        return true;
      };
      bool Walked = false;
      for (const llvm::CatchSwitchInst *CS : Switches) {
        if (CS->getUnwindDest() != RootBB)
          continue;
        Walked = true;
        if (!Walk(CS))
          Shape = false;
      }
      if (Shape && Walked && Seen.size() == Switches.size())
        return AttachBodies(std::move(Nested));
    }
  }
  if (Cxx && Switches.size() == 1 && Cleanups.size() == 2 &&
      isEHTokenNone(Switches.front()->getParentPad())) {
    const llvm::BasicBlock *OuterDest = Switches.front()->getUnwindDest();
    const llvm::CleanupPadInst *Outer = nullptr;
    const llvm::CleanupPadInst *Inner = nullptr;
    bool Paired = OuterDest != nullptr;
    for (const llvm::CleanupPadInst *Pad : Cleanups) {
      if (!Paired || !isEHTokenNone(Pad->getParentPad())) {
        Paired = false;
        break;
      }
      if (Pad->getParent() == OuterDest)
        Outer = Pad;
      else if (!Inner)
        Inner = Pad;
      else
        Paired = false;
    }
    if (Paired && Outer && Inner)
      return AttachBodies(
          {Finally(Outer), Except(*Switches.front()), Finally(Inner)});
  }
  if (Switches.size() == 1 && Cleanups.size() == 1) {
    const auto *CS = Switches.front();
    const auto *Pad = Cleanups.front();
    if (isEHTokenNone(CS->getParentPad()) && isEHTokenNone(Pad->getParentPad()))
      return AttachBodies({Except(*CS), Finally(Pad)});
    if (isEHTokenNone(CS->getParentPad()) && cleanupBelongsToSwitch(*Pad, *CS))
      return AttachBodies({Except(*CS), Finally(Pad)});
    if (isEHTokenNone(Pad->getParentPad()) && CS->getParentPad() == Pad)
      return AttachBodies({Finally(Pad), Except(*CS)});
  }
  if (RootSwitches.size() == 1 && RootCleanups.empty() && Switches.size() == 1)
    return AttachBodies({Except(*RootSwitches.front())});
  if (RootSwitches.empty() && RootCleanups.size() == 1 && Cleanups.size() == 1)
    return AttachBodies({Finally(RootCleanups.front())});

  if (Switches.empty() && Cleanups.empty())
    return {};
  EHWrapClause Fallback;
  if (Cxx) {
    Fallback.Kind = EHWrapClause::Kind::CxxCatch;
    Fallback.Clause = "...";
  } else {
    Fallback.Kind = EHWrapClause::Kind::SEHExcept;
    Fallback.Clause = "EXCEPTION_EXECUTE_HANDLER";
  }
  return AttachBodies({Fallback});
}

void LLVMCWriter::writeSEHTryOpen(const llvm::BasicBlock *Dispatch,
                                  int Indent) {
  emitIndent(Indent);
  OS << "__try {\n";
  if (!Dispatch || !HeldDispatches.contains(Dispatch))
    return;
  PrintedHolds.insert(Dispatch);
  emitIndent(Indent + 1);
  OS << c_stub::SEHHold;
}

void LLVMCWriter::writeEHWrapOpen(const EHWrapClause &Clause, int Indent) {
  switch (Clause.Kind) {
  case EHWrapClause::Kind::SEHExcept:
  case EHWrapClause::Kind::SEHFinally:
    writeSEHTryOpen(Clause.Switch ? Clause.Switch->getParent() : nullptr,
                    Indent);
    break;
  case EHWrapClause::Kind::CxxCatch:
  case EHWrapClause::Kind::CxxCleanup:
    emitIndent(Indent);
    OS << "try {\n";
    break;
  }
}

void LLVMCWriter::writeBlockLabel(const llvm::BasicBlock &BB, int Indent) {
  if (ReferencedBlocks.count(&BB))
    OS << blockLabel(&BB) << ":\n";
  else
    DeferredBlockLabels.try_emplace(&BB, OS.stream().tell());
  if (SEHLandings.count(&BB))
    c_stub::writeSEHStateReset(OS.stream(), Indent);
}

bool LLVMCWriter::writesNoBlock(const llvm::BasicBlock &BB) {
  if (FoldedJoinArms.count(&BB) || InlinedFallthroughBlocks.count(&BB) ||
      ConditionChainBodies.count(&BB) || DuplicatedAssignBlocks.count(&BB))
    return true;
  if (!BB.getParent() || &BB == &BB.getParent()->getEntryBlock())
    return false;
  return (isPrintPassthrough(&BB) &&
          !EHPrintedPassthroughHandlers.count(&BB)) ||
         backEdgeCallBeforeHeader(&BB);
}

void LLVMCWriter::writeBasicBlock(const llvm::BasicBlock &BB, int Indent) {
  if (writesNoBlock(BB))
    return;
  // A no-return call suppresses only its own block's terminator. The
  // enclosing guard can still emit a return on the opposite edge after
  // recursively printing this block.
  llvm::SaveAndRestore<bool> InBlock(AfterCxxThrow, false);
  const llvm::BasicBlock *LoopLatch = nullptr;
  const llvm::BasicBlock *LoopExit = nullptr;
  const llvm::BasicBlock *LoopBody = nullptr;
  const llvm::AllocaInst *LoopSlot = nullptr;
  if (cursorForLoop(&BB, LoopLatch, LoopExit, LoopBody, LoopSlot)) {
    writeCursorFor(&BB, LoopLatch, LoopExit, LoopBody, LoopSlot, Indent);
    return;
  }
  const llvm::BasicBlock *SplitLatch = nullptr;
  const llvm::BasicBlock *SplitStep = nullptr;
  const llvm::AllocaInst *SplitSlot = nullptr;
  if (splitPhiCursorLoop(&BB, SplitLatch, SplitStep, SplitSlot)) {
    writeSplitPhiCursorFor(&BB, SplitLatch, SplitStep, SplitSlot, Indent);
    return;
  }
  {
    std::map<const llvm::Value *, std::string> Keep;
    for (const llvm::Instruction &Inst : BB) {
      const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
      if (!Phi)
        break;
      if (auto It = KnownImmediates.find(Phi); It != KnownImmediates.end())
        Keep[Phi] = It->second;
    }
    KnownImmediates.swap(Keep);
    AllocaImmediates.clear();
    AllocaLastValues.clear();
  }
  writeBlockLabel(BB, Indent);
  for (const llvm::Instruction &Inst : BB) {
    if (llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    writeInstruction(const_cast<llvm::Instruction &>(Inst), Indent);
  }
}

/// Whether \p BB does nothing but return, so that code which has no jump to it
/// in C can return itself.
static bool returnsOnly(const llvm::BasicBlock *BB) {
  return BB && llvm::isa<llvm::ReturnInst>(BB->getTerminator()) &&
         llvm::all_of(*BB, [](const llvm::Instruction &Inst) {
           return llvm::isa<llvm::PHINode, llvm::ReturnInst>(Inst);
         });
}

void LLVMCWriter::writeEHWrapClose(const EHWrapClause &Clause, int Indent) {
  auto WriteBody = [&]() {
    // Catch-pad tokens describe the structured handler, but values produced
    // in that pad (notably the exception code) still execute on handler entry.
    // Body starts at catchret's destination, so emit the pad's value producers
    // here before any handler use instead of dropping them with the token.
    const llvm::BasicBlock *Pad = nullptr;
    if (Clause.Switch)
      if (const auto *Catch = firstCatchPad(*Clause.Switch)) {
        Pad = Catch->getParent();
        for (const llvm::Instruction &Inst : *Pad) {
          if (llvm::isa<llvm::CatchPadInst, llvm::CatchReturnInst>(Inst))
            continue;
          writeInstruction(const_cast<llvm::Instruction &>(Inst), Indent + 1);
        }
      }
    // The catch's own edge selects values as any other does. A handler that
    // normal code reaches too is no part of the clause, which jumps there.
    if (const auto Jump = EHRangeHandlerJumps.find(Pad);
        Pad && Jump != EHRangeHandlerJumps.end()) {
      const llvm::BasicBlock *Resume =
          printBranchTarget(catchRetDest(*Clause.Switch));
      const bool Returns = Jump->second && returnsOnly(Resume);
      writeGoto(Pad, catchRetDest(*Clause.Switch), Indent + 1,
                Jump->second && !Returns);
      if (Returns)
        writeInstruction(
            *const_cast<llvm::Instruction *>(Resume->getTerminator()),
            Indent + 1);
      return;
    }
    if (Pad && !Clause.Body.empty())
      writePhiCopies(Pad, Clause.Body.front(), Indent + 1);
    if (Clause.Body.empty()) {
      emitIndent(Indent + 1);
      OS << "/* recovered handler labels remain in the protected body */\n";
      return;
    }
    // A first block that only jumps prints nothing; the clause prints its
    // jump.
    if (const auto Jump = EHRangeHandlerJumps.find(Clause.Body.front());
        Jump != EHRangeHandlerJumps.end() &&
        isPrintPassthrough(Clause.Body.front()))
      writeGoto(Jump->first, Jump->first->getTerminator()->getSuccessor(0),
                Indent + 1, Jump->second);
    for (const llvm::BasicBlock *BB : Clause.Body)
      writeBasicBlock(*BB, Indent + 1);
  };
  if (Clause.Kind == EHWrapClause::Kind::SEHFinally &&
      !WrappedFinallyNormalExit.empty()) {
    emitIndent(Indent + 1);
    OS << WrappedFinallyNormalExit << " = 1;\n";
  }
  emitIndent(Indent);
  switch (Clause.Kind) {
  case EHWrapClause::Kind::SEHExcept:
    OS << "} __except (" << Clause.Clause << ") {\n";
    WriteBody();
    emitIndent(Indent);
    OS << "}\n";
    break;
  case EHWrapClause::Kind::SEHFinally: {
    // A cleanup pad runs only while an exception unwinds the try. A C
    // __finally also runs when the try falls through, where the source path
    // already holds its own copy of the termination code. A range try leaves
    // only by falling through or by an exception, which
    // renderFunctionProjection checks, so AbnormalTermination() tells the two
    // apart. A try around every block also returns, and its returns set the
    // normal-exit flag.
    OS << "} __finally {\n";
    emitIndent(Indent + 1);
    if (WrappedFinallyNormalExit.empty())
      OS << "if (AbnormalTermination()) {\n";
    else
      OS << "if (!" << WrappedFinallyNormalExit << ") {\n";
    // Unwinding to the caller is implicit at the end of a structured finally.
    // An explicit return here would suppress unwinding and skip continuation.
    const bool AlreadyOmitted = OmitCleanupRetTo.count(nullptr);
    OmitCleanupRetTo.insert(nullptr);
    {
      llvm::SaveAndRestore<bool> Inside(InLexicalFinally, true);
      const auto LastWritten = llvm::find_if(
          llvm::reverse(Clause.Body),
          [&](const llvm::BasicBlock *BB) { return !writesNoBlock(*BB); });
      llvm::SaveAndRestore<const llvm::BasicBlock *> Last(
          LexicalFinallyLast,
          LastWritten == Clause.Body.rend() ? nullptr : *LastWritten);
      llvm::SaveAndRestore<std::string> End(LexicalFinallyEnd, std::string());
      ++Indent;
      WriteBody();
      --Indent;
      if (!LexicalFinallyEnd.empty())
        OS << LexicalFinallyEnd << ":;\n";
    }
    if (!AlreadyOmitted)
      OmitCleanupRetTo.erase(nullptr);
    emitIndent(Indent + 1);
    OS << "}\n";
    emitIndent(Indent);
    OS << "}\n";
    break;
  }
  case EHWrapClause::Kind::CxxCatch:
    OS << "} catch (" << Clause.Clause << ") {\n";
    WriteBody();
    emitIndent(Indent);
    OS << "}\n";
    break;
  case EHWrapClause::Kind::CxxCleanup:
    // As in HighC, a cleanup runs on the exceptional edge only. A plain
    // block following a try is neither a handler nor valid C++.
    OS << "} /* unwind cleanup */ catch (...) {\n";
    {
      llvm::SaveAndRestore<bool> Cleanup(InCxxCleanup, true);
      WriteBody();
    }
    emitIndent(Indent);
    OS << "}\n";
    break;
  }
}

bool LLVMCWriter::functionIsCxxEH(const llvm::Function &Fn) const {
  if (!Fn.hasPersonalityFn())
    return false;
  switch (llvm::classifyEHPersonality(Fn.getPersonalityFn())) {
  case llvm::EHPersonality::MSVC_CXX:
    return true;
  default:
    break;
  }
  if (const auto *GV = llvm::dyn_cast<llvm::GlobalValue>(
          Fn.getPersonalityFn()->stripPointerCasts())) {
    llvm::StringRef Name = GV->getName();
    return Name.contains("CxxFrameHandler") || Name.contains("CxxFrame");
  }
  return false;
}

bool LLVMCWriter::functionNeedsAnalysisOnlyEHWrap(
    const llvm::Function &Fn) const {
  auto LanguageEHName = [](llvm::StringRef Name) {
    Name.consume_front("#");
    return Name.contains("CxxFrame") || Name.contains("C_specific_handler") ||
           Name.contains("except_handler");
  };
  if (functionIsCxxEH(Fn))
    return true;
  if (Fn.hasPersonalityFn()) {
    if (const auto *GV = llvm::dyn_cast<llvm::GlobalValue>(
            Fn.getPersonalityFn()->stripPointerCasts())) {
      if (LanguageEHName(GV->getName()))
        return true;
    }
  }
  const llvm::MDNode *Payload =
      Fn.getMetadata(windows_eh_md::FunctionAttachment);
  if (!Payload)
    Payload = Fn.getMetadata(windows_eh_md::NativeAttachment);
  if (Payload && windows_eh_md::PersonalityName < Payload->getNumOperands()) {
    if (const auto *Name = llvm::dyn_cast<llvm::MDString>(
            Payload->getOperand(windows_eh_md::PersonalityName)))
      if (LanguageEHName(Name->getString()))
        return true;
  }
  return false;
}

namespace {

std::optional<uint64_t> ehAnnotationUInt(const llvm::MDNode &Node,
                                         unsigned Index, unsigned Width) {
  if (Index >= Node.getNumOperands())
    return std::nullopt;
  const auto *Constant = llvm::dyn_cast_if_present<llvm::ConstantAsMetadata>(
      Node.getOperand(Index));
  const auto *Int =
      Constant ? llvm::dyn_cast<llvm::ConstantInt>(Constant->getValue())
               : nullptr;
  if (!Int || Int->getBitWidth() != Width || Width > 64)
    return std::nullopt;
  return Int->getZExtValue();
}

std::optional<int64_t> ehAnnotationSInt(const llvm::MDNode &Node,
                                        unsigned Index, unsigned Width) {
  if (!ehAnnotationUInt(Node, Index, Width))
    return std::nullopt;
  const auto *Constant =
      llvm::cast<llvm::ConstantAsMetadata>(Node.getOperand(Index));
  return llvm::cast<llvm::ConstantInt>(Constant->getValue())->getSExtValue();
}

std::optional<llvm::StringRef> ehAnnotationString(const llvm::MDNode &Node,
                                                  unsigned Index) {
  if (Index >= Node.getNumOperands())
    return std::nullopt;
  const auto *Text =
      llvm::dyn_cast_if_present<llvm::MDString>(Node.getOperand(Index));
  if (!Text)
    return std::nullopt;
  return Text->getString();
}

const llvm::MDNode *ehAnnotationNode(const llvm::MDNode &Node, unsigned Index) {
  if (Index >= Node.getNumOperands())
    return nullptr;
  return llvm::dyn_cast_if_present<llvm::MDNode>(Node.getOperand(Index));
}

/// Whether \p Fn's exception metadata carries a `__C_specific_handler` scope
/// table and no C++ tables, whatever routine the unwind data names as the
/// language handler: `__GSHandlerCheck_SEH` checks a stack cookie and then
/// gives the same table to `__C_specific_handler`.
bool carriesSEHScopeTable(const llvm::Function &Fn) {
  const llvm::MDNode *Payload =
      Fn.getMetadata(windows_eh_md::FunctionAttachment);
  if (!Payload)
    Payload = Fn.getMetadata(windows_eh_md::NativeAttachment);
  if (!Payload)
    return false;
  const llvm::MDNode *Scopes =
      ehAnnotationNode(*Payload, windows_eh_md::SEHScopes);
  // An image without C++ tables still encodes their header, empty.
  const llvm::MDNode *Cxx =
      ehAnnotationNode(*Payload, windows_eh_md::CxxHeader);
  return Scopes && Scopes->getNumOperands() != 0 &&
         (!Cxx || Cxx->getNumOperands() == 0);
}

bool ehAnnotationUIntFields(
    const llvm::MDNode &Node,
    std::initializer_list<std::pair<unsigned, unsigned>> Fields) {
  for (auto [Index, Width] : Fields)
    if (!ehAnnotationUInt(Node, Index, Width))
      return false;
  return true;
}

bool ehAnnotationCountRows(const llvm::MDNode &Node, size_t &Rows) {
  if (Node.getNumOperands() >
      ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows - Rows)
    return false;
  Rows += Node.getNumOperands();
  return true;
}

bool ehAnnotationUnwindOperation(const llvm::MDNode &Row) {
  return Row.getNumOperands() == windows_eh_md::UnwindOperationOperandCount &&
         ehAnnotationUIntFields(
             Row, {{windows_eh_md::UnwindOpKind, 8},
                   {windows_eh_md::UnwindOpCodeOffset, 32},
                   {windows_eh_md::UnwindOpInfo, 8},
                   {windows_eh_md::UnwindOpSlotCount, 8},
                   {windows_eh_md::UnwindOpRegister, 16},
                   {windows_eh_md::UnwindOpStackOffset, 64},
                   {windows_eh_md::UnwindOpRegisterClass, 8},
                   {windows_eh_md::UnwindOpRegisterMask, 32},
                   {windows_eh_md::UnwindOpInstructionSize, 8}}) &&
         ehAnnotationString(Row, windows_eh_md::UnwindOpOperandBytes);
}

bool ehAnnotationUnwindOperations(const llvm::MDNode &Operations,
                                  size_t &Rows) {
  if (!ehAnnotationCountRows(Operations, Rows))
    return false;
  for (const llvm::MDOperand &Operand : Operations.operands()) {
    const auto *Row = llvm::dyn_cast_if_present<llvm::MDNode>(Operand.get());
    if (!Row || !ehAnnotationUnwindOperation(*Row))
      return false;
  }
  return true;
}

bool ehAnnotationOptionalSInt32(const llvm::MDNode &Node) {
  return Node.getNumOperands() == 0 ||
         (Node.getNumOperands() == 1 && ehAnnotationSInt(Node, 0, 32));
}

const char *ehAnnotationUnrenderedShape(const llvm::MDNode &UnwindOperations,
                                        const llvm::MDNode &Epilogs,
                                        const llvm::MDNode &PrimaryIndex,
                                        const llvm::MDNode &ChainedRange,
                                        const llvm::MDNode &Registration) {
  size_t Rows = 0;
  if (!ehAnnotationUnwindOperations(UnwindOperations, Rows))
    return "unwind operations";
  if (!ehAnnotationCountRows(Epilogs, Rows))
    return "epilog row limit";
  for (const llvm::MDOperand &Operand : Epilogs.operands()) {
    const auto *Row = llvm::dyn_cast_if_present<llvm::MDNode>(Operand.get());
    if (!Row || Row->getNumOperands() != windows_eh_md::EpilogOperandCount ||
        !ehAnnotationUIntFields(
            *Row, {{windows_eh_md::EpilogStartOffset, 64},
                   {windows_eh_md::EpilogFlags, 8},
                   {windows_eh_md::EpilogFirstOperationOffset, 32},
                   {windows_eh_md::EpilogLastInstructionOffset, 32}}))
      return "epilog row";
    const auto *Operations =
        ehAnnotationNode(*Row, windows_eh_md::EpilogOperations);
    if (!Operations || !ehAnnotationUnwindOperations(*Operations, Rows))
      return "epilog operations";
  }
  if (PrimaryIndex.getNumOperands() > 1 ||
      (PrimaryIndex.getNumOperands() == 1 &&
       !ehAnnotationUInt(PrimaryIndex, 0, 64)))
    return "primary index";
  if (ChainedRange.getNumOperands() != 0 &&
      (ChainedRange.getNumOperands() != 2 ||
       !ehAnnotationUIntFields(ChainedRange, {{0, 64}, {1, 64}})))
    return "chained primary range";
  if (Registration.getNumOperands() == 0)
    return nullptr;
  if (Registration.getNumOperands() !=
          windows_eh_md::RegistrationOperandCount ||
      !ehAnnotationUIntFields(
          Registration, {{windows_eh_md::RegistrationHandlerVA, 64},
                         {windows_eh_md::RegistrationScopeTableVA, 64},
                         {windows_eh_md::RegistrationHasSecurityCookies, 1},
                         {windows_eh_md::RegistrationGSCookieOffset, 32},
                         {windows_eh_md::RegistrationGSCookieXOROffset, 32},
                         {windows_eh_md::RegistrationEHCookieOffset, 32},
                         {windows_eh_md::RegistrationEHCookieXOROffset, 32},
                         {windows_eh_md::RegistrationScopeTableMagic, 32},
                         {windows_eh_md::RegistrationChainInstallVA, 64},
                         {windows_eh_md::RegistrationChainRemoveVA, 64}}))
    return "registration row";
  for (unsigned Index : {windows_eh_md::RegistrationTryLevelOffset,
                         windows_eh_md::RegistrationSeededTryLevel,
                         windows_eh_md::RegistrationRecordOffset}) {
    const auto *Value = ehAnnotationNode(Registration, Index);
    if (!Value || !ehAnnotationOptionalSInt32(*Value))
      return "registration optional value";
  }
  const auto *RealignedFrame =
      ehAnnotationNode(Registration, windows_eh_md::RegistrationRealignedFrame);
  if (!RealignedFrame ||
      (RealignedFrame->getNumOperands() != 0 &&
       (RealignedFrame->getNumOperands() !=
            windows_eh_md::RegistrationRealignedFrameOperandCount ||
        !ehAnnotationUIntFields(
            *RealignedFrame,
            {{windows_eh_md::RegistrationFrameBaseRegister, 8},
             {windows_eh_md::RegistrationFrameDefinitionVA, 64},
             {windows_eh_md::RegistrationFrameAlignment, 32},
             {windows_eh_md::RegistrationFrameAllocationBytes, 32},
             {windows_eh_md::RegistrationFrameBaseOffset, 32},
             {windows_eh_md::RegistrationFrameSavedParentOffset, 32}}))))
    return "registration realigned frame";
  const auto *Stores =
      ehAnnotationNode(Registration, windows_eh_md::RegistrationTryLevelStores);
  const auto *Scopes =
      ehAnnotationNode(Registration, windows_eh_md::RegistrationScopes);
  if (!Stores || !Scopes || !ehAnnotationCountRows(*Stores, Rows) ||
      !ehAnnotationCountRows(*Scopes, Rows))
    return "registration row limit";
  for (const llvm::MDOperand &Operand : Stores->operands()) {
    const auto *Row = llvm::dyn_cast_if_present<llvm::MDNode>(Operand.get());
    if (!Row ||
        Row->getNumOperands() !=
            windows_eh_md::RegistrationTryLevelStoreOperandCount ||
        !ehAnnotationUIntFields(*Row,
                                {{windows_eh_md::RegistrationStoreVA, 64},
                                 {windows_eh_md::RegistrationStoreEndVA, 64},
                                 {windows_eh_md::RegistrationStoreLevel, 32},
                                 {windows_eh_md::RegistrationStoreWidth, 8}}))
      return "registration store";
    const auto Width =
        ehAnnotationUInt(*Row, windows_eh_md::RegistrationStoreWidth, 8);
    if (*Width != 1 && *Width != 2 && *Width != 4)
      return "registration store width";
  }
  for (const llvm::MDOperand &Operand : Scopes->operands()) {
    const auto *Row = llvm::dyn_cast_if_present<llvm::MDNode>(Operand.get());
    if (!Row ||
        Row->getNumOperands() != windows_eh_md::RegistrationScopeOperandCount ||
        !ehAnnotationUIntFields(
            *Row, {{windows_eh_md::RegistrationScopeEnclosingLevel, 32},
                   {windows_eh_md::RegistrationScopeFilterVA, 64},
                   {windows_eh_md::RegistrationScopeHandlerVA, 64},
                   {windows_eh_md::RegistrationScopeIsFinally, 1}}))
      return "registration scope";
  }
  return nullptr;
}

bool ehAnnotationStatus(llvm::StringRef Status) {
  return Status ==
             getExceptionParseStatusName(ExceptionParseStatus::Complete) ||
         Status == getExceptionParseStatusName(ExceptionParseStatus::Partial) ||
         Status == getExceptionParseStatusName(ExceptionParseStatus::Malformed);
}

bool ehAnnotationEncoding(llvm::StringRef Encoding) {
  for (unsigned Value = 0;
       Value <= static_cast<unsigned>(ExceptionEncoding::ARMEHABIGeneric);
       ++Value)
    if (Encoding ==
        getExceptionEncodingName(static_cast<ExceptionEncoding>(Value)))
      return true;
  return false;
}

bool ehAnnotationPersonality(llvm::StringRef Personality) {
  for (unsigned Value = 0;
       Value <= static_cast<unsigned>(ExceptionPersonality::GSHandlerCheck);
       ++Value)
    if (Personality ==
        getExceptionPersonalityName(static_cast<ExceptionPersonality>(Value)))
      return true;
  return false;
}

std::string ehAnnotationCommentText(llvm::StringRef Input) {
  std::string Output;
  Output.reserve(Input.size());
  for (size_t I = 0; I < Input.size(); ++I) {
    const unsigned char Ch = Input[I];
    if (Ch == '*' && I + 1 < Input.size() && Input[I + 1] == '/') {
      Output += "* /";
      ++I;
    } else if (Ch < 0x20 || Ch == 0x7f) {
      Output += '?';
    } else {
      Output += static_cast<char>(Ch);
    }
  }
  return Output;
}

} // namespace

void LLVMCWriter::writeExceptionAnnotation(const llvm::Function &Fn) {
  if (!Opts.EmitComments)
    return;
  const llvm::MDNode *Payload =
      Fn.getMetadata(windows_eh_md::FunctionAttachment);
  if (!Payload)
    return;
  auto Invalid = [&](const char *Reason) {
    OS << "/* neverd.exception: metadata-invalid (" << Reason << ") */\n";
  };
  if (Payload->getNumOperands() != windows_eh_md::OperandCount) {
    Invalid("function shape");
    return;
  }
  const auto Version = ehAnnotationUInt(*Payload, windows_eh_md::Version, 32);
  if (!Version) {
    Invalid("schema version type");
    return;
  }
  if (*Version != windows_eh_md::SchemaVersion) {
    OS << "/* neverd.exception: unsupported metadata schema version "
       << *Version << " */\n";
    return;
  }
  if (!ehAnnotationUIntFields(*Payload,
                              {{windows_eh_md::RuntimeKind, 8},
                               {windows_eh_md::CodeBegin, 64},
                               {windows_eh_md::CodeEnd, 64},
                               {windows_eh_md::RuntimeFunctionRVA, 32},
                               {windows_eh_md::UnwindInfoRVA, 32},
                               {windows_eh_md::UnwindInfoVA, 64},
                               {windows_eh_md::UnwindVersion, 8},
                               {windows_eh_md::UnwindFlags, 8},
                               {windows_eh_md::PrologueSize, 32},
                               {windows_eh_md::FrameRegister, 16},
                               {windows_eh_md::FrameOffset, 32},
                               {windows_eh_md::PackedUnwindData, 32},
                               {windows_eh_md::PersonalityVA, 64},
                               {windows_eh_md::HandlerDataVA, 64},
                               {windows_eh_md::ChainedUnwindInfoRVA, 32},
                               {windows_eh_md::CanRegenerate, 1}})) {
    Invalid("function field type");
    return;
  }
  const auto Status = ehAnnotationString(*Payload, windows_eh_md::ParseStatus);
  const auto Encoding = ehAnnotationString(*Payload, windows_eh_md::Encoding);
  const auto PersonalityKind =
      ehAnnotationString(*Payload, windows_eh_md::Personality);
  const auto Personality =
      ehAnnotationString(*Payload, windows_eh_md::PersonalityName);
  if (!Status || !ehAnnotationStatus(*Status) || !Encoding ||
      !ehAnnotationEncoding(*Encoding) || !PersonalityKind ||
      !ehAnnotationPersonality(*PersonalityKind) || !Personality ||
      Personality->size() > ::neverd::limits::backend::
                                kLLVMCFuncWriterMaxEHAnnotationStringChars ||
      !ehAnnotationString(*Payload, windows_eh_md::NativeUnwindBytes)) {
    Invalid("function string field");
    return;
  }
  const uint64_t CodeBegin =
      *ehAnnotationUInt(*Payload, windows_eh_md::CodeBegin, 64);
  const uint64_t CodeEnd =
      *ehAnnotationUInt(*Payload, windows_eh_md::CodeEnd, 64);
  if (CodeEnd < CodeBegin) {
    Invalid("function code range");
    return;
  }

  const llvm::MDNode *SEH =
      ehAnnotationNode(*Payload, windows_eh_md::SEHScopes);
  const llvm::MDNode *CxxHeader =
      ehAnnotationNode(*Payload, windows_eh_md::CxxHeader);
  const llvm::MDNode *CxxUnwind =
      ehAnnotationNode(*Payload, windows_eh_md::CxxUnwindMap);
  const llvm::MDNode *CxxTry =
      ehAnnotationNode(*Payload, windows_eh_md::CxxTryMap);
  const llvm::MDNode *CxxIP =
      ehAnnotationNode(*Payload, windows_eh_md::CxxIPMap);
  const llvm::MDNode *GS = ehAnnotationNode(*Payload, windows_eh_md::GSCookie);
  const llvm::MDNode *Diagnostics =
      ehAnnotationNode(*Payload, windows_eh_md::Diagnostics);
  const llvm::MDNode *UnwindOperations =
      ehAnnotationNode(*Payload, windows_eh_md::UnwindOperations);
  const llvm::MDNode *Epilogs =
      ehAnnotationNode(*Payload, windows_eh_md::Epilogs);
  const llvm::MDNode *PrimaryIndex =
      ehAnnotationNode(*Payload, windows_eh_md::PrimaryFunctionIndex);
  const llvm::MDNode *ChainedRange =
      ehAnnotationNode(*Payload, windows_eh_md::ChainedPrimaryRange);
  const llvm::MDNode *Registration =
      ehAnnotationNode(*Payload, windows_eh_md::Registration);
  if (!SEH || !CxxHeader || !CxxUnwind || !CxxTry || !CxxIP || !GS ||
      !Diagnostics || !UnwindOperations || !Epilogs || !PrimaryIndex ||
      !ChainedRange || !Registration) {
    Invalid("function nested field type");
    return;
  }
  if (const char *Reason = ehAnnotationUnrenderedShape(
          *UnwindOperations, *Epilogs, *PrimaryIndex, *ChainedRange,
          *Registration)) {
    Invalid(Reason);
    return;
  }
  if (SEH->getNumOperands() >
          ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows ||
      CxxUnwind->getNumOperands() >
          ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows ||
      CxxTry->getNumOperands() >
          ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows ||
      CxxIP->getNumOperands() >
          ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows ||
      Diagnostics->getNumOperands() >
          ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows) {
    Invalid("annotation row limit");
    return;
  }

  std::string Details;
  llvm::raw_string_ostream DetailOS(Details);
  size_t Rows = 0;
  auto WithinBudget = [&]() {
    DetailOS.flush();
    return ++Rows <=
               ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows &&
           Details.size() <=
               ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationChars;
  };
  if (Registration->getNumOperands()) {
    const auto *Frame = ehAnnotationNode(
        *Registration, windows_eh_md::RegistrationRealignedFrame);
    if (Frame->getNumOperands()) {
      const auto Base = *ehAnnotationUInt(
          *Frame, windows_eh_md::RegistrationFrameBaseRegister, 8);
      DetailOS << " * registration.frame: base=";
      if (Base == 6)
        DetailOS << "esi";
      else if (Base == 4)
        DetailOS << "esp";
      else
        DetailOS << "x86-register-" << Base;
      DetailOS << ", definition=0x"
               << llvm::utohexstr(*ehAnnotationUInt(
                      *Frame, windows_eh_md::RegistrationFrameDefinitionVA, 64))
               << ", alignment="
               << *ehAnnotationUInt(
                      *Frame, windows_eh_md::RegistrationFrameAlignment, 32)
               << ", allocation="
               << *ehAnnotationUInt(
                      *Frame, windows_eh_md::RegistrationFrameAllocationBytes,
                      32)
               << ", establisher_offset="
               << int32_t(*ehAnnotationUInt(
                      *Frame, windows_eh_md::RegistrationFrameBaseOffset, 32));
      if (Base == 4)
        DetailOS << ", entry_frame=ebp";
      else
        DetailOS << ", saved_parent_offset="
                 << int32_t(*ehAnnotationUInt(
                        *Frame,
                        windows_eh_md::RegistrationFrameSavedParentOffset, 32));
      DetailOS << "\n";
      if (!WithinBudget()) {
        Invalid("annotation size limit");
        return;
      }
    }
  }
  for (unsigned I = 0; I < SEH->getNumOperands(); ++I) {
    const auto *Row =
        llvm::dyn_cast_if_present<llvm::MDNode>(SEH->getOperand(I));
    if (!Row || Row->getNumOperands() != windows_eh_md::SEHScopeOperandCount ||
        !ehAnnotationUIntFields(
            *Row, {{windows_eh_md::SEHScopeGuardBegin, 64},
                   {windows_eh_md::SEHScopeGuardEnd, 64},
                   {windows_eh_md::SEHScopeKindValue, 8},
                   {windows_eh_md::SEHScopeFilterOrFinallyVA, 64},
                   {windows_eh_md::SEHScopeNormalizedFilterVA, 64},
                   {windows_eh_md::SEHScopeHandlerVA, 64},
                   {windows_eh_md::SEHScopeContinuationVA, 64}})) {
      Invalid("seh.scope row");
      return;
    }
    const auto ScopeStatus =
        ehAnnotationString(*Row, windows_eh_md::SEHScopeParseStatus);
    const uint64_t Kind =
        *ehAnnotationUInt(*Row, windows_eh_md::SEHScopeKindValue, 8);
    const uint64_t GuardBegin =
        *ehAnnotationUInt(*Row, windows_eh_md::SEHScopeGuardBegin, 64);
    const uint64_t GuardEnd =
        *ehAnnotationUInt(*Row, windows_eh_md::SEHScopeGuardEnd, 64);
    if (!ScopeStatus || !ehAnnotationStatus(*ScopeStatus) ||
        Kind > static_cast<uint64_t>(SEHScopeKind::Finally)) {
      Invalid("seh.scope value");
      return;
    }
    if (GuardEnd < GuardBegin) {
      Invalid("seh.scope range");
      return;
    }
    const char *KindName =
        Kind == static_cast<uint64_t>(SEHScopeKind::Finally)    ? "finally"
        : Kind == static_cast<uint64_t>(SEHScopeKind::CatchAll) ? "except-all"
                                                                : "filter";
    DetailOS << " * seh.scope[" << I << "]: " << KindName << " [0x"
             << llvm::utohexstr(GuardBegin) << ", 0x"
             << llvm::utohexstr(GuardEnd) << ")";
    auto PrintVA = [&](unsigned Index, const char *Label) {
      if (uint64_t VA = *ehAnnotationUInt(*Row, Index, 64))
        DetailOS << " " << Label << "=0x" << llvm::utohexstr(VA);
    };
    PrintVA(windows_eh_md::SEHScopeFilterOrFinallyVA, "filter_or_finally");
    PrintVA(windows_eh_md::SEHScopeNormalizedFilterVA, "normalized_filter");
    PrintVA(windows_eh_md::SEHScopeHandlerVA, "handler");
    PrintVA(windows_eh_md::SEHScopeContinuationVA, "continuation");
    DetailOS << ", status=" << *ScopeStatus << "\n";
    if (!WithinBudget()) {
      Invalid("annotation size limit");
      return;
    }
  }

  if (CxxHeader->getNumOperands() == 0) {
    if (CxxUnwind->getNumOperands() || CxxTry->getNumOperands() ||
        CxxIP->getNumOperands()) {
      Invalid("cxx maps without header");
      return;
    }
  } else {
    if (CxxHeader->getNumOperands() != windows_eh_md::CxxHeaderOperandCount ||
        !ehAnnotationUIntFields(
            *CxxHeader, {{windows_eh_md::CxxNativeEncoding, 8},
                         {windows_eh_md::CxxMagic, 32},
                         {windows_eh_md::CxxFlags, 32},
                         {windows_eh_md::CxxMaxState, 32},
                         {windows_eh_md::CxxUnwindHelpOffset, 32},
                         {windows_eh_md::CxxESTypeListVA, 64},
                         {windows_eh_md::CxxBBTFlags, 32},
                         {windows_eh_md::CxxFrameOffset, 32},
                         {windows_eh_md::CxxIsCatchFunclet, 1},
                         {windows_eh_md::CxxIsSeparated, 1},
                         {windows_eh_md::CxxIsSynchronous, 1},
                         {windows_eh_md::CxxIsNoExcept, 1},
                         {windows_eh_md::CxxVersion, 8},
                         {windows_eh_md::CxxHasDynamicStackAlignment, 1},
                         {windows_eh_md::CxxNativeFuncInfoVA, 64}}) ||
        !ehAnnotationNode(*CxxHeader, windows_eh_md::CxxExceptionSpecTypes)) {
      Invalid("cxx header row");
      return;
    }
    const auto *SpecTypes =
        ehAnnotationNode(*CxxHeader, windows_eh_md::CxxExceptionSpecTypes);
    size_t SpecRows = 0;
    if (!ehAnnotationCountRows(*SpecTypes, SpecRows)) {
      Invalid("cxx exception spec row limit");
      return;
    }
    for (const llvm::MDOperand &Operand : SpecTypes->operands()) {
      const auto *Row = llvm::dyn_cast_if_present<llvm::MDNode>(Operand.get());
      if (!Row ||
          Row->getNumOperands() !=
              windows_eh_md::CxxExceptionSpecOperandCount ||
          !ehAnnotationUIntFields(
              *Row, {{windows_eh_md::CxxExceptionSpecAdjectives, 32},
                     {windows_eh_md::CxxExceptionSpecTypeDescriptorVA, 64}})) {
        Invalid("cxx exception spec row");
        return;
      }
    }
    const uint64_t Format =
        *ehAnnotationUInt(*CxxHeader, windows_eh_md::CxxNativeEncoding, 8);
    if (Format > static_cast<uint64_t>(CxxExceptionInfo::Encoding::FH4)) {
      Invalid("cxx format value");
      return;
    }
    DetailOS << " * cxx.format=" << (Format ? "fh4" : "fh3") << ", states="
             << *ehAnnotationUInt(*CxxHeader, windows_eh_md::CxxMaxState, 32)
             << ", try_blocks=" << CxxTry->getNumOperands()
             << ", ip_states=" << CxxIP->getNumOperands() << "\n";
    if (!WithinBudget()) {
      Invalid("annotation size limit");
      return;
    }
    for (unsigned I = 0; I < CxxUnwind->getNumOperands(); ++I) {
      const auto *Row =
          llvm::dyn_cast_if_present<llvm::MDNode>(CxxUnwind->getOperand(I));
      if (!Row ||
          Row->getNumOperands() != windows_eh_md::CxxUnwindOperandCount ||
          !ehAnnotationUIntFields(
              *Row, {{windows_eh_md::CxxUnwindToState, 32},
                     {windows_eh_md::CxxUnwindActionVA, 64},
                     {windows_eh_md::CxxUnwindKind, 8},
                     {windows_eh_md::CxxUnwindObjectOffset, 32}})) {
        Invalid("cxx.unwind row");
        return;
      }
      const uint64_t Kind =
          *ehAnnotationUInt(*Row, windows_eh_md::CxxUnwindKind, 8);
      if (Kind >
          static_cast<uint64_t>(
              CxxUnwindAction::ActionKind::DestructorWithObjectPointer)) {
        Invalid("cxx.unwind kind");
        return;
      }
      DetailOS << " * cxx.unwind[" << I << "]: to_state="
               << *ehAnnotationSInt(*Row, windows_eh_md::CxxUnwindToState, 32)
               << ", kind="
               << getCxxUnwindActionKindName(
                      static_cast<CxxUnwindAction::ActionKind>(Kind));
      if (uint64_t Action =
              *ehAnnotationUInt(*Row, windows_eh_md::CxxUnwindActionVA, 64))
        DetailOS << ", action=0x" << llvm::utohexstr(Action);
      if (int64_t Offset =
              *ehAnnotationSInt(*Row, windows_eh_md::CxxUnwindObjectOffset, 32))
        DetailOS << ", object_offset=" << Offset;
      DetailOS << "\n";
      if (!WithinBudget()) {
        Invalid("annotation size limit");
        return;
      }
    }
    for (unsigned I = 0; I < CxxTry->getNumOperands(); ++I) {
      const auto *Row =
          llvm::dyn_cast_if_present<llvm::MDNode>(CxxTry->getOperand(I));
      if (!Row || Row->getNumOperands() != windows_eh_md::CxxTryOperandCount ||
          !ehAnnotationUIntFields(*Row, {{windows_eh_md::CxxTryLow, 32},
                                         {windows_eh_md::CxxTryHigh, 32},
                                         {windows_eh_md::CxxCatchHigh, 32}})) {
        Invalid("cxx.try row");
        return;
      }
      const llvm::MDNode *Handlers =
          ehAnnotationNode(*Row, windows_eh_md::CxxTryHandlers);
      if (!Handlers ||
          Handlers->getNumOperands() >
              ::neverd::limits::backend::kLLVMCFuncWriterMaxEHAnnotationRows) {
        Invalid("cxx.try handlers");
        return;
      }
      CxxTryBlock StateRange;
      StateRange.TryLow = static_cast<int32_t>(
          *ehAnnotationSInt(*Row, windows_eh_md::CxxTryLow, 32));
      StateRange.TryHigh = static_cast<int32_t>(
          *ehAnnotationSInt(*Row, windows_eh_md::CxxTryHigh, 32));
      StateRange.CatchHigh = static_cast<int32_t>(
          *ehAnnotationSInt(*Row, windows_eh_md::CxxCatchHigh, 32));
      if (!StateRange.hasValidStateRange(static_cast<uint32_t>(
              *ehAnnotationUInt(*CxxHeader, windows_eh_md::CxxMaxState, 32)))) {
        Invalid("cxx.try state range");
        return;
      }
      DetailOS << " * cxx.try[" << I << "]: states=" << StateRange.TryLow
               << ".." << StateRange.TryHigh
               << ", catch_high=" << StateRange.CatchHigh
               << ", handlers=" << Handlers->getNumOperands() << "\n";
      if (!WithinBudget()) {
        Invalid("annotation size limit");
        return;
      }
      for (unsigned J = 0; J < Handlers->getNumOperands(); ++J) {
        const auto *Catch =
            llvm::dyn_cast_if_present<llvm::MDNode>(Handlers->getOperand(J));
        if (!Catch ||
            Catch->getNumOperands() != windows_eh_md::CxxCatchOperandCount ||
            !ehAnnotationUIntFields(
                *Catch, {{windows_eh_md::CxxCatchAdjectives, 32},
                         {windows_eh_md::CxxCatchTypeDescriptorVA, 64},
                         {windows_eh_md::CxxCatchObjectOffset, 32},
                         {windows_eh_md::CxxCatchHandlerVA, 64},
                         {windows_eh_md::CxxCatchParentFrameOffset, 32}})) {
          Invalid("cxx.catch row");
          return;
        }
        const llvm::MDNode *Continuations =
            ehAnnotationNode(*Catch, windows_eh_md::CxxCatchContinuations);
        if (!Continuations || Continuations->getNumOperands() >
                                  ::neverd::limits::backend::
                                      kLLVMCFuncWriterMaxEHAnnotationRows) {
          Invalid("cxx.catch continuations");
          return;
        }
        DetailOS << " *   catch[" << J << "]: type=0x"
                 << llvm::utohexstr(*ehAnnotationUInt(
                        *Catch, windows_eh_md::CxxCatchTypeDescriptorVA, 64))
                 << ", handler=0x"
                 << llvm::utohexstr(*ehAnnotationUInt(
                        *Catch, windows_eh_md::CxxCatchHandlerVA, 64))
                 << ", adjectives=0x"
                 << llvm::utohexstr(*ehAnnotationUInt(
                        *Catch, windows_eh_md::CxxCatchAdjectives, 32))
                 << ", object_offset="
                 << *ehAnnotationSInt(*Catch,
                                      windows_eh_md::CxxCatchObjectOffset, 32)
                 << ", parent_frame_offset="
                 << *ehAnnotationSInt(
                        *Catch, windows_eh_md::CxxCatchParentFrameOffset, 32);
        if (Continuations->getNumOperands()) {
          DetailOS << ", continuations=";
          for (unsigned K = 0; K < Continuations->getNumOperands(); ++K) {
            const auto VA = ehAnnotationUInt(*Continuations, K, 64);
            if (!VA) {
              Invalid("cxx.catch continuation value");
              return;
            }
            DetailOS << (K ? "," : "") << "0x" << llvm::utohexstr(*VA);
          }
        }
        DetailOS << "\n";
        if (!WithinBudget()) {
          Invalid("annotation size limit");
          return;
        }
      }
    }
    for (unsigned I = 0; I < CxxIP->getNumOperands(); ++I) {
      const auto *Row =
          llvm::dyn_cast_if_present<llvm::MDNode>(CxxIP->getOperand(I));
      if (!Row || Row->getNumOperands() != windows_eh_md::CxxIPOperandCount ||
          !ehAnnotationUIntFields(*Row,
                                  {{windows_eh_md::CxxIPVA, 64},
                                   {windows_eh_md::CxxIPStateValue, 32}})) {
        Invalid("cxx.ip_state row");
        return;
      }
      DetailOS << " * cxx.ip_state[" << I << "]: ip=0x"
               << llvm::utohexstr(
                      *ehAnnotationUInt(*Row, windows_eh_md::CxxIPVA, 64))
               << ", state="
               << *ehAnnotationSInt(*Row, windows_eh_md::CxxIPStateValue, 32)
               << "\n";
      if (!WithinBudget()) {
        Invalid("annotation size limit");
        return;
      }
    }
  }

  if (GS->getNumOperands()) {
    if (GS->getNumOperands() != windows_eh_md::GSCookieOperandCount ||
        !ehAnnotationUIntFields(
            *GS, {{windows_eh_md::GSCookieOffset, 32},
                  {windows_eh_md::GSCookieHasExceptionHandler, 1},
                  {windows_eh_md::GSCookieHasUnwindHandler, 1},
                  {windows_eh_md::GSCookieHasAlignment, 1},
                  {windows_eh_md::GSCookieAlignmentBaseOffset, 32},
                  {windows_eh_md::GSCookieAlignment, 32}})) {
      Invalid("gs.cookie row");
      return;
    }
    const auto GSStatus =
        ehAnnotationString(*GS, windows_eh_md::GSCookieParseStatus);
    if (!GSStatus || !ehAnnotationStatus(*GSStatus) ||
        !ehAnnotationString(*GS, windows_eh_md::GSCookiePayload)) {
      Invalid("gs.cookie string field");
      return;
    }
    DetailOS << " * gs.cookie_offset="
             << *ehAnnotationSInt(*GS, windows_eh_md::GSCookieOffset, 32)
             << ", ehandler="
             << *ehAnnotationUInt(*GS,
                                  windows_eh_md::GSCookieHasExceptionHandler, 1)
             << ", uhandler="
             << *ehAnnotationUInt(*GS, windows_eh_md::GSCookieHasUnwindHandler,
                                  1);
    if (*ehAnnotationUInt(*GS, windows_eh_md::GSCookieHasAlignment, 1))
      DetailOS << ", alignment_base="
               << *ehAnnotationSInt(
                      *GS, windows_eh_md::GSCookieAlignmentBaseOffset, 32)
               << ", alignment="
               << *ehAnnotationUInt(*GS, windows_eh_md::GSCookieAlignment, 32);
    DetailOS << ", status=" << *GSStatus << "\n";
    if (!WithinBudget()) {
      Invalid("annotation size limit");
      return;
    }
  }
  for (unsigned I = 0; I < Diagnostics->getNumOperands(); ++I) {
    const auto Diagnostic = ehAnnotationString(*Diagnostics, I);
    if (!Diagnostic || Diagnostic->size() >
                           ::neverd::limits::backend::
                               kLLVMCFuncWriterMaxEHAnnotationStringChars) {
      Invalid("diagnostic string field");
      return;
    }
    DetailOS << " * diagnostic: " << ehAnnotationCommentText(*Diagnostic)
             << "\n";
    if (!WithinBudget()) {
      Invalid("annotation size limit");
      return;
    }
  }

  OS << "/* neverd.exception: encoding=" << *Encoding << ", status=" << *Status
     << ", personality=" << ehAnnotationCommentText(*Personality) << "\n";
  OS << " * code=[0x" << llvm::utohexstr(CodeBegin) << ", 0x"
     << llvm::utohexstr(CodeEnd) << ")";
  if (uint64_t Unwind =
          *ehAnnotationUInt(*Payload, windows_eh_md::UnwindInfoVA, 64))
    OS << ", unwind=0x" << llvm::utohexstr(Unwind);
  if (Details.empty()) {
    OS << " */\n";
  } else {
    OS << "\n" << Details << " */\n";
  }
}

bool LLVMCWriter::isUnknownCopyInst(const llvm::Instruction &Inst) const {
  if (llvm_source_unknown::isValue(&Inst))
    return true;
  if (isCallClobberName(Inst.getName()))
    return true;
  if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst)) {
    if (Phi->getNumIncomingValues() == 0)
      return false;
    for (const llvm::Value *Inc : Phi->incoming_values()) {
      if (isUnknownPlaceholder(Inc) || isCallClobberValue(Inc) ||
          OmittedUnknowns.count(Inc))
        continue;
      return false;
    }
    return true;
  }
  if (Inst.getNumOperands() != 1)
    return false;
  if (!llvm::isa<llvm::CastInst>(Inst) && !llvm::isa<llvm::FreezeInst>(Inst))
    return false;
  const llvm::Value *Op = Inst.getOperand(0);
  return isUnknownPlaceholder(Op) || OmittedUnknowns.count(Op);
}

bool LLVMCWriter::allocaAddressTaken(const llvm::AllocaInst *AI) const {
  // Keep an explicitly associated storage lifetime materialized. Reusing the
  // conservative address-observed path avoids folding the user's local away.
  if (AI && AI->getMetadata("neverd.source.association"))
    return true;
  if (!AI)
    return false;
  if (auto It = AllocaAddressTakenCache.find(AI);
      It != AllocaAddressTakenCache.end())
    return It->second;
  std::set<const llvm::Value *> Seen;
  std::function<bool(const llvm::Value *)> Escapes =
      [&](const llvm::Value *V) -> bool {
    if (!V || !Seen.insert(V).second)
      return false;
    for (const llvm::User *U : V->users()) {
      if (llvm::isa<llvm::LoadInst>(U))
        continue;
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U)) {
        if (SI->getValueOperand() == V)
          return true;
        if (SI->getPointerOperand()->stripPointerCasts() ==
            V->stripPointerCasts())
          continue;
        return true;
      }
      if (llvm::isa<llvm::GetElementPtrInst, llvm::BitCastInst,
                    llvm::AddrSpaceCastInst>(U)) {
        if (Escapes(U))
          return true;
        continue;
      }
      return true;
    }
    return false;
  };
  const bool Result = Escapes(AI);
  AllocaAddressTakenCache.insert({AI, Result});
  return Result;
}

bool LLVMCWriter::usersAreDeadCopies(const llvm::Value *V) const {
  if (!V)
    return true;
  std::set<const llvm::Value *> Seen;
  llvm::SmallVector<const llvm::Value *, 16> Pending{V};
  unsigned Work = ::neverd::limits::backend::
      kLLVMCFuncWriterLLVMCWriterUsersAreDeadCopiesWork;
  // Materialized casts can still have long chains of cast users. Bound both
  // stack use and repeated liveness queries; exhaustion keeps extra source
  // temporaries rather than justifying the omission of an unvisited use.
  while (!Pending.empty()) {
    const llvm::Value *Cur = Pending.pop_back_val();
    if (!Cur || !Seen.insert(Cur).second)
      continue;
    for (const llvm::User *U : Cur->users()) {
      if (Work == 0)
        return false;
      --Work;
      const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
      if (!UI)
        return false;
      if (OmittedUnknowns.count(UI) || OmittedInlined.count(UI))
        continue;
      // An inlined address expression still consumes its operands when its
      // load or store is printed. Follow the expression to its actual use.
      if (Analysis.Inlinable.count(UI) ||
          llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::PHINode>(UI)) {
        Pending.push_back(UI);
        continue;
      }
      return false;
    }
  }
  return true;
}

bool LLVMCWriter::usersOnlySeeImmediate(const llvm::Value *V) const {
  if (!V)
    return true;
  std::set<const llvm::Value *> Seen;
  std::function<bool(const llvm::Value *)> Only =
      [&](const llvm::Value *Cur) -> bool {
    if (!Cur || !Seen.insert(Cur).second)
      return true;
    for (const llvm::User *U : Cur->users()) {
      const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
      if (!UI)
        return false;
      if (OmittedUnknowns.count(UI) || OmittedInlined.count(UI))
        continue;
      if (llvm::isa<llvm::CallBase>(UI)) {
        if (foldImmediate(Cur))
          continue;
        return false;
      }
      if (llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::PHINode>(UI)) {
        if (!Only(UI))
          return false;
        continue;
      }
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(UI)) {
        if (const llvm::AllocaInst *Slot =
                asAllocaPointer(SI->getPointerOperand())) {
          if (!allocaAddressTaken(Slot))
            continue;
        }
        return false;
      }
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(UI)) {
        if (foldImmediate(LI) || asAllocaPointer(LI->getPointerOperand()))
          continue;
        return false;
      }
      return false;
    }
    return true;
  };
  return Only(V);
}

void LLVMCWriter::collectOmittedInlinedImmediates(llvm::Function &Fn) {
  OmittedInlined.clear();
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst)) {
        if (allocaAddressTaken(AI))
          continue;
        bool AllImm = true;
        bool HasStore = false;
        std::optional<std::string> Common;
        for (const llvm::User *U : AI->users()) {
          if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U)) {
            HasStore = true;
            auto Imm = foldImmediate(SI->getValueOperand());
            if (!Imm) {
              AllImm = false;
              continue;
            }
            if (!Common)
              Common = std::move(Imm);
            else if (*Common != *Imm)
              AllImm = false;
            continue;
          }
          if (llvm::isa<llvm::LoadInst>(U) || isLifetimeOrDbgUser(U))
            continue;
          AllImm = false;
        }
        if (!AllImm || !HasStore || !Common)
          continue;
        if (llvm::any_of(AI->users(), [&](const llvm::User *U) {
              const auto *Load = llvm::dyn_cast<llvm::LoadInst>(U);
              return Load && !allocaLoadHasReachingStore(Load);
            }))
          continue;
        OmittedAllocaImmediates[AI] = *Common;
        AllocaImmediates[AI] = *Common;
        OmittedInlined.insert(AI);
        for (const llvm::User *U : AI->users())
          if (const auto *I = llvm::dyn_cast<llvm::Instruction>(U))
            OmittedInlined.insert(I);
      }
    }
  }
  bool Grew = true;
  unsigned Guard = 0;
  while (
      Grew &&
      Guard++ <
          ::neverd::limits::backend::
              kLLVMCFuncWriterLLVMCWriterCollectOmittedInlinedImmediatesGuardLimit) {
    Grew = false;
    for (auto &BB : Fn) {
      for (auto &Inst : BB) {
        if (OmittedInlined.count(&Inst) || Inst.use_empty())
          continue;
        if (!foldImmediate(&Inst))
          continue;
        if (!usersOnlySeeImmediate(&Inst))
          continue;
        OmittedInlined.insert(&Inst);
        Grew = true;
      }
    }
  }
}

void LLVMCWriter::collectOmittedUnknowns(llvm::Function &Fn) {
  OmittedUnknowns.clear();
  for (auto &BB : Fn)
    for (auto &Inst : BB)
      if (isCallClobberName(Inst.getName()))
        OmittedUnknowns.insert(&Inst);
  bool Grew = true;
  unsigned Guard = 0;
  while (Grew &&
         Guard++ <
             ::neverd::limits::backend::
                 kLLVMCFuncWriterLLVMCWriterCollectOmittedUnknownsGuardLimit) {
    Grew = false;
    for (auto &BB : Fn) {
      for (auto &Inst : BB) {
        if (OmittedUnknowns.count(&Inst) || !isUnknownCopyInst(Inst))
          continue;
        bool Live = false;
        for (const llvm::User *U : Inst.users()) {
          const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
          if (!UI) {
            Live = true;
            break;
          }
          if (OmittedUnknowns.count(UI) || isUnknownCopyInst(*UI) ||
              usersAreDeadCopies(UI))
            continue;
          Live = true;
          break;
        }
        if (!Live) {
          OmittedUnknowns.insert(&Inst);
          Grew = true;
        }
      }
    }
  }
}

std::optional<unsigned>
LLVMCWriter::deferredUnknownLowBit(const llvm::Value *Value) {
  // LLVM undef/freeze retains its own refinement contract. Only the source
  // marker denotes missing machine state that must fail when observed.
  unsigned ObservedBits = Value->getType()->getIntegerBitWidth();
  while (const auto *Inst = llvm::dyn_cast<llvm::Instruction>(Value)) {
    if (isCallClobberValue(Value))
      return 0;
    if (const auto *Source = deferredScalarSource(*Inst))
      Value = Source;
    else if (llvm::isa<llvm::FreezeInst>(Inst))
      Value = Inst->getOperand(0);
    else
      break;
    ObservedBits =
        std::min(ObservedBits, Value->getType()->getIntegerBitWidth());
  }
  if (llvm_source_unknown::isValue(Value) || isCallClobberValue(Value))
    return 0;
  const auto *Or = llvm::dyn_cast<llvm::BinaryOperator>(Value);
  // Masking out low bits of an unavailable register does not read its
  // remaining bits. Keep that suffix unavailable until an actual use.
  if (Or && Or->getOpcode() == llvm::Instruction::And)
    for (unsigned I = 0; I != 2; ++I) {
      const auto *Mask = llvm::dyn_cast<llvm::ConstantInt>(Or->getOperand(I));
      const llvm::Value *Unknown = Or->getOperand(1 - I);
      if (Mask && (llvm_source_unknown::isValue(Unknown) ||
                   isCallClobberValue(Unknown))) {
        const unsigned LowBits = Mask->getValue().countr_zero();
        return ObservedBits > LowBits ? std::optional<unsigned>(LowBits)
                                      : std::nullopt;
      }
    }
  // Recognize a disjoint concatenation of an incoming argument's bits and
  // an opaque high suffix. It is a transport of an unavailable whole value,
  // not an observation at the PHI edge or an instruction before a later use.
  if (const auto *Low = llvmc::incomingArgumentPrefix(Value)) {
    const unsigned LowBits = Low->getSrcTy()->getIntegerBitWidth();
    return ObservedBits > LowBits ? std::optional<unsigned>(LowBits)
                                  : std::nullopt;
  }
  return std::nullopt;
}

bool LLVMCWriter::isDeferredUnknownInput(const llvm::Value *Value) {
  // A call-clobbered carrier has the same missing-state contract as a source
  // marker when valueStr observes it. PHI transport must defer that failure
  // too, including cycles longer than an optional dead-copy query can prove.
  return deferredUnknownLowBit(Value).has_value();
}

const llvm::Value *
LLVMCWriter::deferredScalarSource(const llvm::Instruction &Inst) {
  if (llvm::isa<llvm::TruncInst, llvm::ZExtInst, llvm::SExtInst>(Inst))
    return Inst.getOperand(0);
  // XOR changes bit values while preserving exactly which bits are available.
  if (Inst.getOpcode() == llvm::Instruction::Xor &&
      Inst.getType()->isIntegerTy())
    for (unsigned I : {0u, 1u})
      if (llvm::isa<llvm::ConstantInt>(Inst.getOperand(I)))
        return Inst.getOperand(1 - I);
  return nullptr;
}

void LLVMCWriter::collectDeferredUnknowns(llvm::Function &Fn) {
  std::vector<CValueTransfer<const llvm::Value *>> Transfers;
  for (auto &Block : Fn)
    for (auto &Inst : Block) {
      if (!Inst.getType()->isIntegerTy())
        continue;
      if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst)) {
        for (const llvm::Value *Incoming : Phi->incoming_values())
          Transfers.push_back(
              {Phi, Incoming, isDeferredUnknownInput(Incoming)});
      } else if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(&Inst)) {
        for (const llvm::Value *Arm :
             {Select->getTrueValue(), Select->getFalseValue()})
          Transfers.push_back({Select, Arm, isDeferredUnknownInput(Arm)});
      } else if (const auto *Source = deferredScalarSource(Inst)) {
        // An XOR returned immediately already observes its operand here. Keep
        // the XOR around the checked operand, including its diagnostic value.
        if (Inst.getOpcode() == llvm::Instruction::Xor && Inst.hasOneUse()) {
          const auto *Ret =
              llvm::dyn_cast<llvm::ReturnInst>(*Inst.user_begin());
          if (Ret && Ret == Inst.getNextNode())
            continue;
        }
        // A low slice which excludes the missing suffix has no dependency
        // on the whole carrier's availability flag.
        if (llvm::isa<llvm::TruncInst>(&Inst))
          if (auto FirstUnknown = deferredUnknownLowBit(Inst.getOperand(0));
              FirstUnknown &&
              Inst.getType()->getIntegerBitWidth() <= *FirstUnknown)
            continue;
        Transfers.push_back({&Inst, Source, isDeferredUnknownInput(&Inst)});
      } else if ((Inst.getOpcode() == llvm::Instruction::Or ||
                  Inst.getOpcode() == llvm::Instruction::And) &&
                 isDeferredUnknownInput(&Inst))
        Transfers.push_back({&Inst, std::nullopt, true});
    }
  const auto Deferred = deferredCValues(Transfers);
  for (auto &Block : Fn)
    for (auto &Inst : Block) {
      if (!Deferred.count(&Inst) || Inst.use_empty())
        continue;
      // An always-missing transport feeding only other missing transports
      // or PHI unknown arms has no reader of its flag or payload. Those
      // assignments set the destination flag directly to unknown.
      if (isDeferredUnknownInput(&Inst) &&
          llvm::all_of(Inst.users(), [&](const llvm::User *User) {
            const auto *Use = llvm::dyn_cast<llvm::Instruction>(User);
            return Use && Deferred.count(Use) &&
                   (llvm::isa<llvm::PHINode>(Use) ||
                    isDeferredUnknownInput(Use));
          })) {
        OmittedUnknowns.insert(&Inst);
        continue;
      }
      DeferredUnknownFlags.emplace(&Inst, freshVar(getName(&Inst) + "_known"));
      Analysis.Inlinable.erase(&Inst);
      OmittedInlined.erase(&Inst);
      OmittedUnknowns.erase(&Inst);
    }
  // Keep the closed set of transports that reach a real reader. A broad
  // dispatch may feed a register back to the same PHI hundreds of times.
  // Exhausting the bounded copy walk on those edges would emit transfers
  // from loads that have no printed use. Visit the deferred edges once
  // backwards instead; only uses outside the set need a copy walk.
  llvm::SmallPtrSet<const llvm::Value *, 16> Live;
  llvm::SmallVector<const llvm::Instruction *, 16> Pending;
  // Name queries in phiPrintedAsJoinCallArg must follow function order.
  // Decide against one unchanged omission state, not pointer-map order.
  for (const auto &Block : Fn)
    for (const auto &Inst : Block) {
      if (!DeferredUnknownFlags.count(&Inst) ||
          Analysis.DeadFrameStores.count(&Inst))
        continue;
      const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
      const bool Internal = llvm::all_of(Inst.users(), [&](const auto *U) {
        return DeferredUnknownFlags.count(U) || OmittedUnknowns.count(U) ||
               OmittedInlined.count(U);
      });
      if ((Internal || usersAreDeadCopies(&Inst)) &&
          (!Phi || !phiPrintedAsJoinCallArg(Phi)))
        continue;
      Live.insert(&Inst);
      Pending.push_back(&Inst);
    }
  while (!Pending.empty())
    for (const llvm::Value *Operand : Pending.pop_back_val()->operands())
      if (DeferredUnknownFlags.count(Operand) && Live.insert(Operand).second)
        Pending.push_back(llvm::cast<llvm::Instruction>(Operand));
  // Remove both the flag and payload. Otherwise an unobserved partial
  // concatenation evaluates its missing suffix as ordinary arithmetic.
  std::erase_if(DeferredUnknownFlags, [&](const auto &Binding) {
    if (Live.contains(Binding.first))
      return false;
    OmittedUnknowns.insert(Binding.first);
    return true;
  });
  // Earlier display analysis can have cached expressions before availability
  // was known. Their observations must be rendered with the new guards.
  if (!DeferredUnknownFlags.empty())
    InlineCache.clear();
}

/// A parameter can occupy its ABI position without reading any bits.
/// Only the exact definition of an ordinary, direct call proves this.
static bool ignoresIntegerOperand(const llvm::Use &Use,
                                  const llvm::Function &Fn) {
  const auto *Call = llvm::dyn_cast<llvm::CallInst>(Use.getUser());
  if (!Call || Call->getFunction() != &Fn || !Call->isArgOperand(&Use) ||
      Call->hasOperandBundles() || Call->isMustTailCall())
    return false;
  const auto *Callee = Call->getCalledFunction();
  const unsigned Index = Call->getArgOperandNo(&Use);
  return Callee && Callee->hasExactDefinition() && !Callee->isInterposable() &&
         Index < Callee->arg_size() && Callee->getArg(Index)->use_empty() &&
         Callee->getArg(Index)->getType() == Use.get()->getType() &&
         !Call->getAttributes().hasParamAttrs(Index) &&
         !Callee->getAttributes().hasParamAttrs(Index);
}

/// Whether the reader \p Use names observes every bit of a \p Width-bit
/// value in \p Fn as observedBitsOf follows readers: one it does not follow
/// (a call, a store, a compare, another function's), a selection's
/// condition, or a shift by an amount that is not a constant below the width.
static bool observesEveryBit(const llvm::Use &Use, const llvm::Function &Fn,
                             unsigned Width) {
  const auto *User = llvm::dyn_cast<llvm::Instruction>(Use.getUser());
  if (!User || User->getFunction() != &Fn || !User->getType()->isIntegerTy())
    return true;
  switch (User->getOpcode()) {
  case llvm::Instruction::Trunc:
  case llvm::Instruction::ZExt:
  case llvm::Instruction::And:
  case llvm::Instruction::Or:
  case llvm::Instruction::Xor:
  case llvm::Instruction::PHI:
  case llvm::Instruction::Add:
  case llvm::Instruction::Sub:
  case llvm::Instruction::Mul:
    return false;
  case llvm::Instruction::Select:
    return Use.getOperandNo() == 0;
  case llvm::Instruction::Shl:
  case llvm::Instruction::LShr: {
    const auto *Amount =
        Use.getOperandNo() == 0
            ? llvm::dyn_cast<llvm::ConstantInt>(User->getOperand(1))
            : nullptr;
    return !Amount || Amount->getValue().uge(Width);
  }
  default:
    return true;
  }
}

/// What \p Reader keeps of the \p Width-bit operand it reads through \p Use
/// when its own readers observe \p Kept: a truncation the low bits, a mask
/// the bits it keeps, a constant shift the bits it moves into \p Kept, a
/// carry those up to the highest of \p Kept, and the others all of \p Kept.
/// \p Use is one observesEveryBit follows.
static llvm::APInt keptOperandBits(const llvm::Instruction &Reader,
                                   const llvm::Use &Use,
                                   const llvm::APInt &Kept, unsigned Width) {
  const unsigned Operand = Use.getOperandNo();
  const auto *Other =
      Reader.getNumOperands() == 2
          ? llvm::dyn_cast<llvm::ConstantInt>(Reader.getOperand(1 - Operand))
          : nullptr;
  switch (Reader.getOpcode()) {
  case llvm::Instruction::Trunc:
    return Kept.zext(Width);
  case llvm::Instruction::ZExt:
    return Kept.trunc(Width);
  case llvm::Instruction::And:
    return Other ? Kept & Other->getValue() : Kept;
  case llvm::Instruction::Shl:
  case llvm::Instruction::LShr: {
    const unsigned Shift = Other->getZExtValue();
    return Reader.getOpcode() == llvm::Instruction::Shl ? Kept.lshr(Shift)
                                                        : Kept.shl(Shift);
  }
  case llvm::Instruction::Add:
  case llvm::Instruction::Sub:
  case llvm::Instruction::Mul:
    return llvm::APInt::getLowBitsSet(Width, Kept.getActiveBits());
  default: // Or, Xor, a PHI, a selection's arm.
    return Kept;
  }
}

namespace {

/// A chain of joins can outlive the bit walk without ever reaching a
/// reader. Mark from actual readers back to PHI operands, once on demand
/// for all roots in this function. A cycle alone is not a read.
struct JoinReaders {
  const llvm::PHINode *ReadInFull = nullptr;
  std::optional<llvm::SmallPtrSet<const llvm::PHINode *, 32>> Live;

  bool reachesReader(const llvm::PHINode &Join) {
    if (!Live) {
      Live.emplace();
      llvm::SmallVector<const llvm::PHINode *, 32> Work;
      auto Mark = [&](const llvm::PHINode *P) {
        if (Live->insert(P).second)
          Work.push_back(P);
      };
      for (const auto &Block : *Join.getFunction())
        for (const auto &P : Block.phis()) {
          if (!P.getType()->isIntegerTy())
            continue;
          if (&P == ReadInFull || llvm::any_of(P.users(), [](const auto *U) {
                return !llvm::isa<llvm::PHINode>(U);
              }))
            Mark(&P);
        }
      while (!Work.empty())
        for (const auto &V : Work.pop_back_val()->incoming_values())
          if (const auto *P = llvm::dyn_cast<llvm::PHINode>(V.get()))
            Mark(P);
    }
    return Live->contains(&Join);
  }
};

} // namespace

/// The bits of \p Root its readers in \p Fn observe, by what each keeps of
/// it (keptOperandBits). Every bit of a value one of whose readers is not
/// followed (a call, a store, a compare), of the implicit join read, and of
/// one at the depth limit unless only unread joins remain. The answer
/// is the least fixed point over the values within reach: values that only
/// feed each other around a join observe nothing more, so a dead copy of
/// missing state through a partial-register merge is not a read. Observed
/// bits only grow, so the walk ends once every bit of \p Root is observed.
static llvm::APInt observedBitsOf(const llvm::Instruction &Root,
                                  JoinReaders &Readers) {
  const auto &Fn = *Root.getFunction();
  constexpr unsigned Depth =
      limits::backend::kLLVMCObservedMissingStateReaderDepth;
  // Each value within reach of Root, in order of first reach, with its
  // distance from Root and the bits its readers are known to observe so far.
  // Each is an integer instruction of Fn: a reader that is not one observes
  // every bit, and readers of such a value are not followed.
  struct Reach {
    unsigned Distance;
    llvm::APInt Bits;
  };
  llvm::MapVector<const llvm::Instruction *, Reach> Observed;
  // Values whose observed bits grew, so the values they read observe more.
  llvm::SmallVector<const llvm::Instruction *, 16> Grown;
  Observed.insert(
      {&Root, {0, llvm::APInt::getZero(Root.getType()->getIntegerBitWidth())}});
  for (size_t I = 0; I < Observed.size(); ++I) {
    const llvm::Instruction *V = (Observed.begin() + I)->first;
    const unsigned Distance = (Observed.begin() + I)->second.Distance;
    const unsigned Width = V->getType()->getIntegerBitWidth();
    if (Distance >= Depth) {
      const auto *Phi = llvm::dyn_cast<llvm::PHINode>(V);
      if (Phi && !Readers.reachesReader(*Phi))
        continue;
    }
    if (Distance >= Depth || V == Readers.ReadInFull ||
        llvm::any_of(V->uses(), [&](const llvm::Use &Use) {
          return !ignoresIntegerOperand(Use, Fn) &&
                 observesEveryBit(Use, Fn, Width);
        })) {
      if (V == &Root)
        return llvm::APInt::getAllOnes(Width);
      (Observed.begin() + I)->second.Bits.setAllBits();
      Grown.push_back(V);
    } else {
      for (const llvm::Use &Use : V->uses()) {
        if (ignoresIntegerOperand(Use, Fn))
          continue;
        const auto *Reader = llvm::cast<llvm::Instruction>(Use.getUser());
        Observed.insert(
            {Reader,
             {Distance + 1,
              llvm::APInt::getZero(Reader->getType()->getIntegerBitWidth())}});
      }
    }
    while (!Grown.empty()) {
      const llvm::Instruction *Reader = Grown.pop_back_val();
      const llvm::APInt Kept = Observed.find(Reader)->second.Bits;
      for (const llvm::Use &Use : Reader->operands()) {
        const auto *Operand = llvm::dyn_cast<llvm::Instruction>(Use.get());
        const auto It = Operand ? Observed.find(Operand) : Observed.end();
        if (It == Observed.end() || It->second.Bits.isAllOnes() ||
            ignoresIntegerOperand(Use, Fn))
          continue;
        // A reader that observes every bit makes the operand observe every
        // bit when its own turn comes.
        const unsigned OperandWidth = It->second.Bits.getBitWidth();
        if (observesEveryBit(Use, Fn, OperandWidth))
          continue;
        llvm::APInt Next =
            It->second.Bits | keptOperandBits(*Reader, Use, Kept, OperandWidth);
        if (Next == It->second.Bits)
          continue;
        if (Operand == &Root && Next.isAllOnes())
          return Next;
        It->second.Bits = std::move(Next);
        Grown.push_back(Operand);
      }
    }
  }
  return Observed.find(&Root)->second.Bits;
}

void LLVMCWriter::collectObservedKnownBits(llvm::Function &Fn) {
  ObservedKnownBits.clear();
  JoinReaders Readers;
  const llvm::DataLayout &Layout = Fn.getParent()->getDataLayout();
  for (const llvm::BasicBlock &Block : Fn)
    for (const llvm::Instruction &Inst : Block) {
      if (!Inst.getType()->isIntegerTy() || Inst.use_empty() ||
          (!DeferredUnknownFlags.count(&Inst) &&
           !(llvm_source_unknown::isValue(&Inst) &&
             llvm::cast<llvm::CallInst>(Inst).arg_empty())))
        continue;
      const llvm::APInt Observed = observedBitsOf(Inst, Readers);
      const llvm::KnownBits Known = llvm::computeKnownBits(&Inst, Layout);
      if ((Observed & ~(Known.Zero | Known.One)).isZero())
        ObservedKnownBits.emplace(&Inst, Known.One & Observed);
    }
  // Expressions cached before this was known spelled the guard.
  if (!ObservedKnownBits.empty())
    InlineCache.clear();
}

void LLVMCWriter::checkJoinCallRead(const llvm::PHINode &Phi) {
  if (ObservedKnownBits.empty() || !CheckedJoinCallReads.insert(&Phi).second)
    return;
  const bool Guarded = DeferredUnknownFlags.count(&Phi);
  JoinReaders Readers;
  Readers.ReadInFull = &Phi;
  const llvm::Function &Fn = *Phi.getFunction();
  const llvm::DataLayout &Layout = Fn.getParent()->getDataLayout();
  for (const auto &[Value, Printed] : ObservedKnownBits) {
    // The join's own read keeps its guard. Behind that guard, state that is
    // never available leaves the join's flag unset wherever it arrives.
    if (Value == &Phi || (Guarded && !DeferredUnknownFlags.count(Value)))
      continue;
    const auto &Root = llvm::cast<llvm::Instruction>(*Value);
    const llvm::APInt Observed = observedBitsOf(Root, Readers);
    const llvm::KnownBits Known = llvm::computeKnownBits(&Root, Layout);
    if ((Observed & ~(Known.Zero | Known.One)).isZero() &&
        (Known.One & Observed) == Printed)
      continue;
    throw std::runtime_error(
        "a call reads missing machine state through a join no reader names");
  }
}

bool LLVMCWriter::precedesInLayout(const llvm::BasicBlock *Earlier,
                                   const llvm::BasicBlock *Later) const {
  if (!Earlier || !Later || Earlier->getParent() != Later->getParent())
    return false;
  const auto A = BlockLayout.find(Earlier);
  const auto B = BlockLayout.find(Later);
  return A != BlockLayout.end() && B != BlockLayout.end() &&
         A->second < B->second;
}

void LLVMCWriter::setupFunction(llvm::Function &Fn) {
  CurrentFunction = &Fn;
  FileScopeNames.reset();
  DeferredUnknownFlags.clear();
  ObservedKnownBits.clear();
  CheckedJoinCallReads.clear();
  ReadingDeferredPayload = false;
  LastObservedStore = nullptr;
  AvailabilityFlow.reset();
  AvailabilityPoints.clear();
  PointerParams.clear();
  PointerReturnType.clear();
  IndirectResultParam = nullptr;
  UseScalarExpressionTypes = false;
  RawMemoryUpdates.clear();
  RawMemoryUpdateInputs.clear();
  RawMemoryExpressionLoads.clear();
  PrintfLoadTypes.clear();
  ArgumentFlow = {};
  ScopedScalarNames.clear();
  Dominators.recalculate(Fn);
  UnconditionalCycleBlocks.clear();
  BlockLayout.clear();
  BlockLayout.reserve(Fn.size());
  size_t BlockPosition = 0;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Completed;
  for (const auto &Block : Fn) {
    BlockLayout[&Block] = BlockPosition++;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Path;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Active;
    const llvm::BasicBlock *Current = &Block;
    while (Current && !Completed.count(Current) &&
           Active.insert(Current).second) {
      Path.push_back(Current);
      const auto *Branch =
          llvm::dyn_cast<llvm::UncondBrInst>(Current->getTerminator());
      Current = Branch ? Branch->getSuccessor(0) : nullptr;
    }
    if (Current && Active.count(Current))
      UnconditionalCycleBlocks.insert(llvm::find(Path, Current), Path.end());
    Completed.insert(Path.begin(), Path.end());
  }
  NextVar = 0;
  ValNames.clear();
  UsedNames.clear();
  CapturedX87StatusCalls.clear();
  SEHParentFrameName.clear();
  BlockLabels.clear();
  DeferredBlockLabels.clear();
  SEHLandings.clear();
  ReferencedBlocks.clear();
  AddressLabelBlocks.clear();
  KnownImmediates.clear();
  AllocaImmediates.clear();
  UnknownPlaceholderCache.clear();
  LocalLoadValuesFor = nullptr;
  LocalLoadValues.clear();
  LocalReachingValues.clear();
  ExactLocalLoadSlots.clear();
  InitializedAllocaLoads.clear();
  CrossBlockLoadValues.clear();
  KilledEntryZeroCache.clear();
  AllocaAddressTakenCache.clear();
  AllocaUses.clear();
  FieldStoreCandidates.clear();
  UniqueImmediateUsers.clear();
  AllocaLastValues.clear();
  AllocaHomeValues.clear();
  UniqueHomes.clear();
  JoinCallArgAllocas.clear();
  JoinArmBlocks.clear();
  FoldedJoinArms.clear();
  InlinedFallthroughBlocks.clear();
  ConditionChainBodies.clear();
  DuplicatedAssignBlocks.clear();
  SelectUseText.clear();
  ForwardedFieldArgs.clear();
  FoldedLocalNames.clear();
  OmittedAllocaImmediates.clear();
  OmittedLeftoverNarrow.clear();
  LeftoverSiblingFill.clear();
  DebugFn.reset();
  DebugPositional = true;
  DebugThisRecord = nullptr;
  DebugThisArg = nullptr;
  ParamDebugTypes.clear();
  ArgDebugBindings.clear();
  ArgDebugNames.clear();
  DebugArgsBound = false;
  FunctionEntry.reset();
  SourceValueIds.clear();
  unsigned SourceValueIndex = 0;
  if (Opts.SourceMap ||
      (Opts.VariableTypes && !Opts.VariableTypes->Locals.empty())) {
    for (const auto &Argument : Fn.args())
      SourceValueIds[&Argument] =
          "argument:" + std::to_string(Argument.getArgNo());
    for (const auto &Block : Fn)
      for (const auto &Instruction : Block)
        SourceValueIds[&Instruction] =
            llvmc::sourceValueId(Instruction, SourceValueIndex++);
  }
  SyntheticFrame = nullptr;
  FrameBaseOffset = 0;
  FrameSlots.clear();
  SlotReadAtUses.clear();
  forgetReadCrossings();
  FrameRecord = false;
  IndirectFrameRecord = false;
  FrameRecordName.clear();
  FrameRecordBounds.reset();
  FrameArgumentRecords.clear();
  HandedObjects.clear();
  OverlappingFrameAccessOffsets.clear();
  FrameAccessExtents.clear();
  FrameScalarWidths.clear();
  FrameDebugCache.clear();
  ThisHomes.clear();
  ValueTypes.clear();
  AllocaTypes.clear();
  ValueTexts.clear();
  AllocaTexts.clear();
  EHTryDepth = 0;
  EHBoundaryBlocks.clear();
  EHSkippedMainBlocks.clear();
  EHMainBlock = nullptr;
  EHInvokeNormalGotos.clear();
  EHPrintedPassthroughHandlers.clear();
  EHRangeHandlerJumps.clear();
  EHClausePlaces.clear();
  UnassignedCallResults.clear();
  EHMovedContinuationBlocks.clear();
  EHFallthroughLabelCandidates.clear();
  OmitCleanupRetTo.clear();
  WrappedFinallyNormalExit.clear();
  PhiTailSlot = nullptr;
  PhiTailIncoming = nullptr;

  if (auto VAOr = rewrite_source::getOriginalVA(Fn)) {
    if (*VAOr)
      FunctionEntry = static_cast<va_t>(**VAOr);
  }
  if (Dbg && FunctionEntry) {
    if (auto FS = Dbg->resolveFunction(*FunctionEntry);
        FS && FS->enteredAt(*FunctionEntry)) {
      DebugFn = std::move(*FS);
      // The declaration names the arguments by position.  An i386 function
      // declared to take every argument on the stack takes no register: one
      // recovered anyway, such as an ECX a call passes on, comes before the
      // stack arguments and moves every name after it.  Where more arguments
      // were recovered than declared, none is named.
      DebugPositional = DebugFn->takesParamsInOrder() &&
                        (Opts.TheArch != Arch::X86 ||
                         (DebugFn->CallConv != DebugCallConv::Cdecl &&
                          DebugFn->CallConv != DebugCallConv::Stdcall &&
                          DebugFn->CallConv != DebugCallConv::Unknown) ||
                         Fn.arg_size() <= DebugFn->Params.size());
      bindDebugArguments(Fn);
      // The record the first parameter points to is reached through the
      // argument that holds that pointer, where the convention put it.  A
      // record whose bytes arrive in registers has no address there.
      llvm::Argument *FirstAddress = nullptr;
      if (DebugArgsBound) {
        TypeRef First;
        if (!DebugFn->Params.empty())
          First = DebugFn->Params[0].second;
        for (llvm::Argument &Arg : Fn.args()) {
          const DebugParamBinding &B = ArgDebugBindings[Arg.getArgNo()];
          if (B.Index == 0 && B.Whole && First &&
              First->Kind == NdTypeKind::Ptr)
            FirstAddress = &Arg;
        }
      } else if (DebugPositional) {
        const unsigned Position = debugResultArgument() == 0;
        if (Position < Fn.arg_size())
          FirstAddress = Fn.getArg(Position);
      }
      if (FirstAddress && !DebugFn->Params.empty() &&
          DebugFn->Params[0].second) {
        // One pointer reaches a record. Behind a pointer to such a pointer
        // lies the pointer, not the record's first member.
        TypeRef Rec = DebugFn->Params[0].second;
        if (Rec->Kind == NdTypeKind::Ptr)
          Rec = Rec->Pointee;
        if (Rec && Rec->Kind == NdTypeKind::Struct &&
            !Rec->SourceName.empty()) {
          DebugThisRecord = Rec;
          DebugThisArg = FirstAddress;
        }
      }
    }
  }
  {
    // Analyses cache rendered parameter views before the signature is printed.
    // Allocate their final identifiers once, before any expression can use
    // them.
    const int Sret = debugResultArgument();
    CProjectionIdentifierAllocator ParameterIdentifiers;
    if (!Opts.PreserveLLVMFunctionTypes && !Fn.arg_empty()) {
      // Use the pointer types the definition actually names. A debug
      // pointer left as the machine's void* introduces no typedef.
      const auto ReserveTypes = [&](const llvm::Function &Function) {
        const auto &Types = definitionSourceTypes(Function);
        reserveParameterTypeNames(ParameterIdentifiers, Types.Result.Type);
        for (const auto &Param : Types.Parameters)
          reserveParameterTypeNames(ParameterIdentifiers, Param.Type);
      };
      ReserveTypes(Fn);
      if (DebugFn)
        for (const auto &Param : DebugFn->Params) {
          const auto &Type = Param.second;
          if (Type && (Type->IsEnum || (Opts.RecordDefinitions &&
                                        Type->Kind == NdTypeKind::Int)))
            reserveParameterTypeNames(ParameterIdentifiers, Type);
        }
      // An argument passed as a machine word can be cast to a typedef
      // named only in the callee's declaration. A parameter of this
      // function is in scope for that cast, too.
      for (const auto &Inst : llvm::instructions(Fn)) {
        const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
        if (!Call || Call->isInlineAsm())
          continue;
        if (const auto *Import = sourceImportCallee(*Call)) {
          reserveParameterTypeNames(ParameterIdentifiers, *Import);
          continue;
        }
        if (const auto *Callee = Call->getCalledFunction();
            Callee && !Callee->isIntrinsic())
          ReserveTypes(*Callee);
        if (auto Signature = debugCallee(*Call))
          reserveParameterTypeNames(ParameterIdentifiers, *Signature);
      }
    }
    unsigned ParamIdx = 0;
    for (llvm::Argument &Arg : Fn.args()) {
      std::string Raw;
      if (static_cast<int>(ParamIdx) == Sret) {
        Raw = DebugArgsBound ? ArgDebugNames[ParamIdx] : "result";
        ParamDebugTypes[&Arg] = NdType::makePtr(msvcIndirectReturnRecordType(
            DebugFn->ReturnType, Opts.TheArch, Opts.Format));
      } else if (DebugArgsBound || (DebugFn && DebugPositional)) {
        if (DebugArgsBound)
          Raw = ArgDebugNames[ParamIdx];
        if (const auto Binding = debugParamBindingOf(ParamIdx)) {
          if (!DebugArgsBound)
            Raw = DebugFn->Params[Binding->Index].first;
          if (TypeRef Type = heldParamType(*DebugFn, *Binding, Dbg))
            ParamDebugTypes[&Arg] = std::move(Type);
        }
      }
      if (Raw.empty() && Arg.hasName())
        Raw = Arg.getName().str();
      if (Raw.empty())
        Raw = "arg" + std::to_string(ParamIdx);
      auto Name = ParameterIdentifiers.allocate(Raw, "nd_arg");
      ValNames[&Arg] = Name;
      UsedNames.insert(Name);
      ++ParamIdx;
    }
  }

  // Reuse the frame scan. Settle domains before the block or inlining
  // plans can cache any rendered producer text.
  llvm::SmallVector<const llvm::CallBase *, 8> Calls;
  discoverFrameAndCalls(Fn, Calls);
  if (!Calls.empty())
    collectArgumentDomains(Calls);

  scanReferencedBlocks(Fn);
  analyzeIntrinsicStructs(Analysis, Fn);
  // The dedicated CPU arrays and their extract users share the same identity
  // as all other locals. Bind it before analysis can cache an indexed view.
  for (auto &BB : Fn)
    for (auto &Inst : BB)
      if (auto Entry = Analysis.IntrinsicStructNames.find(&Inst);
          Entry != Analysis.IntrinsicStructNames.end()) {
        auto Name = Entry->second;
        if (!UsedNames.insert(Name).second)
          Name = freshVar(Name);
        ValNames[&Inst] = Name;
        Entry->second = std::move(Name);
      }
  markInlinable(Fn);
  // A call's loader identity is independent of any debug name. For an
  // indirect call the load, not the enclosing function, names the IAT slot.
  auto Borrow = [&](const llvm::CallBase &Call, unsigned Operand) -> uint64_t {
    // Before scalarization the same transfer can be an LLVM memory
    // intrinsic, with a length operand rather than a loader identity.
    if (const auto *MI = llvm::dyn_cast<llvm::MemIntrinsic>(&Call)) {
      const auto ID = MI->getIntrinsicID();
      if ((ID != llvm::Intrinsic::memset && ID != llvm::Intrinsic::memcpy &&
           ID != llvm::Intrinsic::memmove) ||
          MI->isVolatile() ||
          Operand >= (ID == llvm::Intrinsic::memset ? 1u : 2u) ||
          Call.getArgOperand(Operand)->getType()->getPointerAddressSpace())
        return 0;
      const auto *Count = llvm::dyn_cast<llvm::ConstantInt>(MI->getLength());
      return Count && Count->getBitWidth() <= 64 ? Count->getZExtValue() : 0;
    }
    if (!Img || !Call.use_empty() ||
        (Call.arg_size() != 2 && Call.arg_size() != 3))
      return 0;
    std::optional<va_t> Address;
    if (const auto *Callee = Call.getCalledFunction()) {
      if (!Callee->isDeclaration())
        return 0;
      auto VA = rewrite_source::getOriginalVA(*Callee);
      if (!VA) {
        llvm::consumeError(VA.takeError());
        return 0;
      }
      Address = *VA;
    } else {
      const llvm::Value *Target = Call.getCalledOperand()->stripPointerCasts();
      if (const auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(Target))
        Target = Cast->getOperand(0);
      if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Target);
          Load && !Load->getPointerAddressSpace() &&
          llvmAccessSize(Load->getType()) == Img->getPointerSize())
        Address = imageDataVA(Load->getPointerOperand());
    }
    // After promotion the operand may be the external symbol itself.
    // It must still match the one bound at this particular call site.
    if (!Address)
      Address = getLLVMImportSlot(Call);
    if (!Address)
      return 0;
    const unsigned Count =
        importBytePointerCount(*Img, *Address, Call.arg_size());
    if (Operand >= Count)
      return 0;
    if (const auto FS = debugCallee(Call); FS && isUserFunctionDeclaration(*FS))
      return 0;
    const auto *Length =
        llvm::dyn_cast<llvm::Constant>(Call.getArgOperand(Call.arg_size() - 1));
    if (!Length)
      return 0;
    // Unoptimized IR can hold an integer in a layout-dependent expression
    // such as ptrtoint(inttoptr(8)). Use the printer's guarded LLVM fold.
    const auto *Bytes =
        llvm::dyn_cast<llvm::ConstantInt>(foldConstantExpr(Length));
    return Bytes && Bytes->getBitWidth() <= 64 ? Bytes->getZExtValue() : 0;
  };
  // Analyst names still describe views of the original frame. Preserve its
  // alias/storage facts even when retaining every named store for display.
  analyzeDeadFrameStores(Analysis, Fn, Borrow);

  const bool HasFrameEdits =
      Opts.FrameVariables && !Opts.FrameVariables->empty();
  if (!HasFrameEdits) {
    analyzeStoreForwarding(Analysis, Fn);
  } else {
    Analysis.DeadFrameAllocas.clear();
    Analysis.DeadFrameStores.clear();
  }

  std::map<uint64_t, uint64_t> BorrowedBytes;
  bool OnlyByteTransfers = true;
  // A frame address passed on can reach any byte of the object it leads to.
  // The debug type of the local there tells its extent. A parameter `T *` does
  // not: it takes the first of many as well, and is an object of its own only
  // where it fills its region of the frame. Named C locals would hide the
  // other bytes from the consumer, so an unbounded escape keeps one backing
  // array.
  if (SyntheticFrame) {
    const auto SizeOf = [](const TypeRef &Type) -> uint64_t {
      return Type ? Type->Size : 0;
    };
    // The type of the one local the address at a frame offset can mean. Where
    // another ends there, it may be the address past that one.
    auto DebugObject = [&](int64_t Offset) -> TypeRef {
      if (Offset < 0)
        return nullptr;
      const int64_t Disp = frameDisplacement(static_cast<uint64_t>(Offset));
      TypeRef Type = debugTypeAt(Disp);
      if (!SizeOf(Type) ||
          (!FramePieces.empty() &&
           Type->Size > frameRegionAt(static_cast<uint64_t>(Offset))))
        return nullptr;
      if (FramePieces.empty())
        for (uint64_t Before = 1;
             Before <= limits::backend::kLLVMCExprWriterMaxInterior; ++Before)
          if (SizeOf(debugTypeAt(Disp - static_cast<int64_t>(Before))) ==
              Before)
            return nullptr;
      return Type;
    };
    // A parameter has one type: a debug-typed local passed in the same
    // position of the same callee states it for every call.
    std::map<std::tuple<const llvm::Value *, unsigned, uint64_t>, TypeRef>
        TypedParameters;
    for (const auto &Escape : Analysis.FrameEscapes)
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(Escape.User);
          Call && Escape.UnresolvedFrames.empty() &&
          Escape.Locations.size() == 1 &&
          Escape.Locations.begin()->first == SyntheticFrame)
        if (TypeRef Type = DebugObject(Escape.Locations.begin()->second)) {
          const uint64_t Size = Type->Size;
          TypedParameters.try_emplace(
              {Call->getCalledOperand()->stripPointerCasts(), Escape.Operand,
               Size},
              std::move(Type));
        }
    auto Bounded = [&](const LLVMCAnalysisState::FrameAddressEscape &Escape,
                       int64_t Offset) {
      if (llvm::isa<llvm::CatchPadInst>(Escape.User))
        return false;
      // The local the debug information describes there, or else what the
      // callee takes, where that is all the frame holds there.
      TypeRef Object = DebugObject(Offset);
      const uint64_t Region =
          Offset < 0 ? 0 : frameRegionAt(static_cast<uint64_t>(Offset));
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(Escape.User)) {
        // A debug local at the frame address does not bound the slots
        // accessed by the Microsoft C++ runtime and its funclets.
        const llvm::Function *Callee = Call->getCalledFunction();
        if (Fn.hasFnAttribute(windows_eh_md::MsvcSourceLowered) && Callee &&
            (Callee->getName() == "neverd_eh_msvc_invoke" ||
             Callee->getName() == "neverd_eh_msvc_invoke_gs") &&
            Escape.Operand == windows_eh_md::MsvcSourceInvokeFrameOperand)
          return false;
        if (Escape.BorrowedBytes) {
          const auto &Location = *Escape.Locations.begin();
          if (Offset < 0 || Analysis.RawFrameLocations.count(Location))
            return false;
          auto &Bytes = BorrowedBytes[static_cast<uint64_t>(Offset)];
          Bytes = std::max(Bytes, Escape.BorrowedBytes);
          return true;
        }
        const TypeRef Expected = expectedCallArgType(*Call, Escape.Operand);
        const TypeRef Taken = Expected ? Expected->Pointee : nullptr;
        // Another of the function's scopes may keep more in these bytes than
        // the local that has a type there.
        if (SizeOf(Taken) > SizeOf(Object))
          Object = Taken->Size == Region ? Taken : nullptr;
        if (!Object && Region)
          if (const auto Known = TypedParameters.find(
                  {Call->getCalledOperand()->stripPointerCasts(),
                   Escape.Operand, Region});
              Known != TypedParameters.end())
            Object = Known->second;
      }
      if (!Object)
        return false;
      TypeRef &Known = HandedObjects[static_cast<uint64_t>(Offset)];
      if (SizeOf(Known) < Object->Size)
        Known = std::move(Object);
      return true;
    };
    for (const auto &Escape : Analysis.FrameEscapes) {
      bool Unbounded = Escape.UnresolvedFrames.count(SyntheticFrame) != 0;
      for (const auto &[Frame, Offset] : Escape.Locations) {
        if (Frame == SyntheticFrame && !Escape.BorrowedBytes)
          OnlyByteTransfers = false;
        Unbounded |= Frame == SyntheticFrame && !Bounded(Escape, Offset);
      }
      if (Unbounded) {
        Analysis.RawFrameAllocas.insert(SyntheticFrame);
        break;
      }
    }
    // An address this printer spells from the scalar that carries the frame's
    // reaches the frame's bytes: a slot named as a local of its own would hold
    // other ones.
    for (const auto &[Address, Frames] : Analysis.CarriedFrameAddresses) {
      if (Analysis.RawFrameAllocas.count(SyntheticFrame))
        break;
      if (!Frames.count(SyntheticFrame))
        continue;
      const auto Peeled = peelPointerOffset(Address);
      if (!Peeled || Peeled->first != SyntheticFrame)
        Analysis.RawFrameAllocas.insert(SyntheticFrame);
    }
  }

  // A byte update and a qword read at the same address share storage. Naming
  // only the narrow store would allocate a byte local, then make the wider
  // access run past it. Likewise, an interior byte cannot be split from its
  // containing word. Collect extents before any synthesized names are cached.
  std::vector<std::pair<uint64_t, uint64_t>> FrameAccesses;
  for (const auto &BB : Fn) {
    for (const auto &Inst : BB) {
      const llvm::Value *Pointer = nullptr;
      uint16_t Size = 0;
      if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
        Pointer = Load->getPointerOperand();
        Size = llvmAccessSize(Load->getType());
      } else if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
        if (!BorrowedBytes.empty() && Analysis.DeadFrameStores.count(Store))
          continue;
        Pointer = Store->getPointerOperand();
        Size = llvmAccessSize(Store->getValueOperand()->getType());
      }
      if (!Pointer || !Size)
        continue;
      const auto Peeled = peelPointerOffset(Pointer);
      if (!Peeled || Peeled->first != SyntheticFrame)
        continue;
      const uint64_t Offset = Peeled->second;
      if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst))
        OnlyByteTransfers &=
            Load->isSimple() && Load->getType()->isIntegerTy(Size * 8);
      else if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst))
        OnlyByteTransfers &=
            Store->isSimple() &&
            Store->getValueOperand()->getType()->isIntegerTy(Size * 8);
      if (Offset > std::numeric_limits<uint64_t>::max() - Size) {
        OverlappingFrameAccessOffsets.insert(Offset);
        continue;
      }
      FrameAccesses.emplace_back(Offset, Offset + Size);
    }
  }
  std::sort(FrameAccesses.begin(), FrameAccesses.end());
  FrameAccesses.erase(std::unique(FrameAccesses.begin(), FrameAccesses.end()),
                      FrameAccesses.end());
  FrameAccessExtents = FrameAccesses;
  if (SyntheticFrame && !Analysis.RawFrameAllocas.count(SyntheticFrame)) {
    if (!HandedObjects.empty())
      placeAnalystVariables();
    // Debug types describe views, not the extent of the machine storage. An
    // access that runs past a local, or into one, cannot use locals that are
    // declared separately: even a memcpy would overrun them. Keep one byte
    // backing allocation for the frame so calls, overlapping views and wide
    // copies still share all bytes.
    if (!llvm::all_of(FrameAccesses, [&](const auto &Access) {
          return keepsToOneObject(Access.first, Access.second);
        }))
      Analysis.RawFrameAllocas.insert(SyntheticFrame);
  }
  if (!BorrowedBytes.empty() &&
      !Analysis.RawFrameAllocas.count(SyntheticFrame) &&
      !hasOnlyBoundedFrameAccesses(Analysis, *SyntheticFrame))
    Analysis.RawFrameAllocas.insert(SyntheticFrame);
  // LLVM may replace a short constant fill with a narrow store. If all
  // accesses to a private word start at the same address, its widest
  // actual access supplies the storage, not the first access printed.
  const bool PlainFrame = OnlyByteTransfers && SyntheticFrame &&
                          !Fn.hasPersonalityFn() && !HasFrameEdits &&
                          FrameSlots.empty() &&
                          !Analysis.RawFrameAllocas.count(SyntheticFrame) &&
                          Analysis.RawFrameLocations.empty();
  std::optional<bool> DirectFrame;
  for (size_t First = 0; First < FrameAccesses.size();) {
    size_t End = First + 1;
    uint64_t Limit = FrameAccesses[First].second;
    while (End < FrameAccesses.size() && FrameAccesses[End].first < Limit) {
      Limit = std::max(Limit, FrameAccesses[End].second);
      ++End;
    }
    if (End - First > 1 && PlainFrame && Analysis.FrameEscapes.empty() &&
        frameDisplacement(Limit - 1) < 0 &&
        FrameAccesses[End - 1].first == FrameAccesses[First].first &&
        Limit - FrameAccesses[First].first <= 8) {
      const auto Start = FrameAccesses[First].first;
      const auto Disp = frameDisplacement(Start);
      const bool Scalar = llvm::all_of(
          llvm::ArrayRef(FrameAccesses).slice(First, End - First),
          [&](const auto &Access) {
            return frameScalarHoldsBytes(Disp, Access.second - Start, 1);
          });
      if (Scalar && !debugFrameVariable(Disp)) {
        if (!DirectFrame)
          DirectFrame = hasOnlyBoundedFrameAccesses(Analysis, *SyntheticFrame);
        if (*DirectFrame) {
          FrameScalarWidths[Start] = static_cast<uint16_t>(Limit - Start);
          First = End;
          continue;
        }
      }
    }
    if (End - First > 1)
      for (size_t I = First; I < End; ++I)
        OverlappingFrameAccessOffsets.insert(FrameAccesses[I].first);
    First = End;
  }
  // An independent access gives the width of a member. Whether that
  // member can stand alone is a separate question: a wider transfer
  // needs the backing record, not a wider scalar or an anonymous frame.
  const bool CanCompact = PlainFrame && OverlappingFrameAccessOffsets.empty();
  for (const auto &[Offset, Bytes] : BorrowedBytes) {
    const auto It = std::lower_bound(FrameAccesses.begin(), FrameAccesses.end(),
                                     std::pair{Offset, uint64_t{0}});
    const uint64_t Size = It != FrameAccesses.end() && It->first == Offset
                              ? It->second - Offset
                              : 0;
    const bool Scalar =
        !OverlappingFrameAccessOffsets.count(Offset) &&
        frameScalarHoldsBytes(frameDisplacement(Offset), Size, Size);
    if (Scalar)
      FrameScalarWidths[Offset] = static_cast<uint16_t>(Size);
    if (!Scalar || Bytes > Size)
      Analysis.RawFrameAllocas.insert(SyntheticFrame);
  }
  // An unoptimized caller can reload a separate spill across a transfer
  // even after LLVM folds the transfer into a narrow store. Either scalar
  // proof above confines the whole frame. Do not leave just those spills
  // on the original allocation alongside the named operands.
  if (CanCompact && !FrameScalarWidths.empty() &&
      !Analysis.RawFrameAllocas.count(SyntheticFrame))
    for (const auto &[Start, End] : FrameAccesses) {
      const auto Disp = frameDisplacement(Start);
      if (Disp + static_cast<int64_t>(End - Start) > 0 ||
          FrameScalarWidths.count(Start))
        continue;
      if (frameScalarHoldsBytes(Disp, End - Start, End - Start) &&
          !debugFrameVariable(Disp))
        FrameScalarWidths[Start] = static_cast<uint16_t>(End - Start);
    }
  if (CanCompact && !BorrowedBytes.empty() &&
      Analysis.RawFrameAllocas.count(SyntheticFrame)) {
    BorrowedFrameSpan Span;
    size_t Accounted = 0;
    const bool Complete = llvm::all_of(FrameAccesses, [&](const auto &Access) {
      const auto [Start, End] = Access;
      const auto Borrow = BorrowedBytes.find(Start);
      Accounted += Borrow != BorrowedBytes.end();
      const int64_t Disp = frameDisplacement(Start);
      return Disp + static_cast<int64_t>(End - Start) <= 0 &&
             Span.add(Disp, End - Start,
                      Borrow == BorrowedBytes.end() ? 0 : Borrow->second);
    });
    if (Complete && Span.complete() && Accounted == BorrowedBytes.size()) {
      FrameRecordBounds = {FrameAccesses.front().first,
                           FrameAccesses.back().second};
      for (const auto &[Start, End] : FrameAccesses)
        FrameScalarWidths[Start] = static_cast<uint16_t>(End - Start);
    }
  }
  if (SyntheticFrame && !Analysis.RawFrameAllocas.count(SyntheticFrame) &&
      !separateFrameObjects())
    Analysis.RawFrameAllocas.insert(SyntheticFrame);
  // A frame that must stay one object still names its slots: as members of
  // one record laid out exactly like the frame bytes.
  if (SyntheticFrame && Analysis.RawFrameAllocas.count(SyntheticFrame) &&
      llvm::isa<llvm::ArrayType>(SyntheticFrame->getAllocatedType())) {
    FrameRecord = true;
    FrameRecordName = getName(SyntheticFrame);
    // Partial discoveries during a failed split of an opaque or
    // overlapping frame do not establish types for its members.
    if (!CanCompact)
      FrameScalarWidths.clear();
    else if (!FrameRecordBounds)
      placeFrameTransfers(BorrowedBytes);
    HandedObjects.clear();
    if (HasFrameEdits)
      placeAnalystVariables();
    else
      collectFrameArgumentRecords(Fn);
  }
  ReturnsNoValue = analyzeVoidReturn(Analysis, Fn);
  InferredVoid = !Opts.PreserveLLVMFunctionTypes && ReturnsNoValue;

  if (ReturnsNoValue)
    analyzeVoidDeadChain(Analysis, Fn);
}

std::optional<DebugParamBindings>
LLVMCWriter::debugArgumentBindings(const llvm::Function &Fn,
                                   const FunctionSym &Signature) const {
  // Where each argument arrives, as the lifted function records it; an
  // argument of no recorded place binds by position, as an integer prefix.
  const auto Recorded = parameter_sites::getParameterSites(Fn);
  std::vector<RecoveredParamSite> Sites;
  for (const llvm::Argument &Arg : Fn.args()) {
    RecoveredParamSite Site;
    if (Recorded) {
      Site.RegOff = (*Recorded)[Arg.getArgNo()].RegOff;
      Site.MedIndex = static_cast<int>((*Recorded)[Arg.getArgNo()].MedIndex);
    }
    if (Arg.getType()->isSized())
      Site.Bytes = static_cast<uint16_t>(
          Fn.getDataLayout().getTypeStoreSize(Arg.getType()));
    Sites.push_back(Site);
  }
  // An MSVC indirect result keeps its arguments' positions, as HighC binds
  // them, where the lift recovered the declaration's parameters and the
  // result pointer; other arguments bind where each arrives.
  if (!Opts.PreserveLLVMFunctionTypes &&
      isMsvcIndirectReturn(Signature.ReturnType, Opts.TheArch, Opts.Format)) {
    if (Fn.arg_size() == Signature.Params.size() + 1)
      return std::nullopt;
    return bindMsvcIndirectResultParams(Opts.TheArch, Opts.Format, Signature,
                                        Sites, Dbg);
  }
  return bindDebugParams(Opts.TheArch, Opts.Format, Signature, Sites, Dbg,
                         mips::instructionModeFromLLVM(Fn));
}

void LLVMCWriter::bindDebugArguments(const llvm::Function &Fn) {
  ArgDebugBindings.clear();
  ArgDebugNames.clear();
  DebugArgsBound = false;
  if (!DebugFn)
    return;
  auto Bound = debugArgumentBindings(Fn, *DebugFn);
  if (!Bound)
    return;
  ArgDebugBindings = std::move(Bound->Params);
  DebugArgsBound = true;
  // A piece's name, `result` or a source name can meet another argument's;
  // every argument keeps its machine name then.
  std::set<std::string> Spelled;
  for (const DebugParamBinding &Binding : ArgDebugBindings) {
    ArgDebugNames.push_back(debugParamName(*DebugFn, Binding, Dbg));
    if (!ArgDebugNames.back().empty() &&
        !Spelled.insert(ArgDebugNames.back()).second) {
      ArgDebugNames.assign(ArgDebugBindings.size(), {});
      break;
    }
  }
}

std::string
LLVMCWriter::SourcePointerType::declaration(llvm::StringRef Name) const {
  if (!Alias.empty())
    return Name.empty() ? Alias : Alias + " " + Name.str();
  return declarationToC(Type, Name);
}

/// Which argument is the hidden pointer to the record a Microsoft function of
/// \p Signature returns, and -1 for none: where \p Bindings place it
/// (bindMsvcIndirectResultParams), or by its position without them, after a
/// method's object and first otherwise.
static int
resultArgument(const CEmitterOptions &Opts, const FunctionSym &Signature,
               std::optional<llvm::ArrayRef<DebugParamBinding>> Bindings) {
  if (Opts.PreserveLLVMFunctionTypes ||
      !isMsvcIndirectReturn(Signature.ReturnType, Opts.TheArch, Opts.Format))
    return -1;
  if (!Bindings)
    return !Signature.Params.empty() && Signature.Params[0].first == "this";
  const auto Result = llvm::find_if(
      *Bindings, [](const DebugParamBinding &B) { return B.Result; });
  return Result == Bindings->end()
             ? -1
             : static_cast<int>(Result - Bindings->begin());
}

/// Which of \p Signature's parameters the argument \p Arg is, its value or
/// the address of a copy of it: as \p Bindings place it, or by its position
/// beside the pointer to the result without them.
static std::optional<DebugParamBinding>
wholeDebugParameter(const CEmitterOptions &Opts, const FunctionSym &Signature,
                    std::optional<llvm::ArrayRef<DebugParamBinding>> Bindings,
                    unsigned Arg) {
  if (Bindings) {
    if (Arg >= Bindings->size())
      return {};
    const DebugParamBinding &Binding = (*Bindings)[Arg];
    if ((!Binding.Whole && !Binding.Indirect) || Binding.Index < 0 ||
        static_cast<size_t>(Binding.Index) >= Signature.Params.size())
      return {};
    return Binding;
  }
  const int Result = resultArgument(Opts, Signature, Bindings);
  if (static_cast<int>(Arg) == Result)
    return {};
  const size_t Source =
      Result >= 0 && static_cast<int>(Arg) > Result ? Arg - 1 : Arg;
  if (Source >= Signature.Params.size())
    return {};
  const bool Address = passesAddressOfCopy(Opts.TheArch, Opts.Format,
                                           Signature.Params[Source].second);
  return DebugParamBinding{static_cast<int>(Source), 0, !Address, Address};
}

const LLVMCWriter::DefinitionSourceTypes &
LLVMCWriter::definitionSourceTypes(const llvm::Function &Fn) const {
  auto [It, Inserted] = DefinitionTypesByFunction.try_emplace(&Fn);
  auto &Types = It->second;
  if (!Inserted || Opts.PreserveLLVMFunctionTypes)
    return Types;
  if (Fn.isDeclaration()) {
    for (const auto &Argument : Fn.args()) {
      if (!Argument.getType()->isPointerTy())
        continue;
      if (auto Type = readLLVMSourcePointerParameter(Argument)) {
        Types.Parameters.resize(Fn.arg_size());
        Types.Parameters[Argument.getArgNo()].Type = std::move(Type);
      }
    }
    return Types;
  }
  const bool Selected = SelectedFunctions.contains(Fn);
  // setupFunction admits a definition's signature only at its original entry.
  // Symbol-name fallback is for external declarations, not this projection.
  auto Entry = rewrite_source::getOriginalVA(Fn);
  if (!Entry) {
    llvm::consumeError(Entry.takeError());
    return Types;
  }
  // An object's first function sits at address zero, an entry like any.
  if (!*Entry)
    return Types;
  std::optional<FunctionSym> Signature =
      Dbg ? Dbg->resolveFunction(static_cast<va_t>(**Entry)) : std::nullopt;
  if (Signature && !Signature->enteredAt(static_cast<va_t>(**Entry)))
    Signature.reset();
  if (!Signature) {
    if (!Selected)
      return Types;
    Types.Parameters.resize(Fn.arg_size());
    for (const auto &Argument : Fn.args())
      Types.Parameters[Argument.getArgNo()].Type =
          readLLVMSourcePointerParameter(Argument);
    return Types;
  }
  const bool Indirect =
      isMsvcIndirectReturn(Signature->ReturnType, Opts.TheArch, Opts.Format);
  const auto Bindings = debugArgumentBindings(Fn, *Signature);
  std::optional<llvm::ArrayRef<DebugParamBinding>> Bound;
  if (Bindings)
    Bound.emplace(Bindings->Params);
  const int Sret = resultArgument(Opts, *Signature, Bound);
  const auto SameWidth = [&](const TypeRef &Type, llvm::Type *Held) {
    if (!Opts.RecordDefinitions || !Type || Type->Kind != NdTypeKind::Ptr ||
        !Type->Pointee || !Type->Size)
      return false;
    // Source pointers can already be LLVM pointers after parameter recovery.
    // Their default address space must still have the declared source width.
    return Held->isIntegerTy(Type->Size * 8u) ||
           (Held->isPointerTy() && Held->getPointerAddressSpace() == 0 &&
            Fn.getDataLayout().getPointerSize() == Type->Size);
  };
  const auto Project = [&](TypeRef Type, llvm::Type *Held) {
    SourcePointerType Result;
    Result.Type = std::move(Type);
    if (SameWidth(Result.Type, Held) && !Result.Type->TypedefName.empty())
      Result.Alias = cNamedTypeSpelling(Result.Type->TypedefName);
    return Result;
  };
  const bool ProgramMain = !Indirect && declaresProgramMain(*Signature);
  if (Selected)
    Types.Parameters.resize(Fn.arg_size());
  const bool NarrowArguments =
      Bindings && !Fn.isVarArg() &&
      Fn.getCallingConv() == llvm::CallingConv::C &&
      getTargetRegInfo(Opts.TheArch).PointerSize == sizeof(uint64_t) &&
      !Fn.hasFnAttribute("neverd.x64_dispatch_frame") && !Fn.hasAddressTaken();
  for (const llvm::Argument &Arg : Fn.args()) {
    if (static_cast<int>(Arg.getArgNo()) == Sret) {
      if (!Selected)
        continue;
      if (const auto *Record = msvcIndirectReturnRecord(
              Signature->ReturnType, Opts.TheArch, Opts.Format))
        if (!cNamedTypeSpelling(Record->SourceName).empty())
          Types.Parameters[Arg.getArgNo()] = Project(
              NdType::makePtr(NdType::makeNamedRecord(
                  cNamedTypeSpelling(Record->SourceName), Record->Size)),
              Arg.getType());
      continue;
    }
    const auto Binding =
        wholeDebugParameter(Opts, *Signature, Bound, Arg.getArgNo());
    if (!Binding)
      continue;
    const TypeRef Type = heldParamType(*Signature, *Binding, Dbg);
    // A physical AArch64 body consumes the argument register inside basic
    // asm. No LLVM truncation remains to establish the declared w-register
    // width. Keep that whole source parameter on both declaration paths.
    const bool PhysicalWord =
        Type && Type->Kind == NdTypeKind::Int && Type->Size == 4 &&
        Arg.getType()->isIntegerTy(64) && Arg.use_empty() &&
        Fn.hasFnAttribute(AArch64SVEContextRestoreAttribute);
    if (PhysicalWord ||
        (NarrowArguments && Type && canNarrowIntegerParameter(Arg, *Type)))
      Types.NarrowIntegers.emplace(Arg.getArgNo(),
                                   NdType::makeInt(Type->Size, Type->IsSigned));
    if (!Selected || !Type || Type->Kind != NdTypeKind::Ptr || !Type->Pointee)
      continue;
    const bool Record = Type->Pointee->Kind == NdTypeKind::Struct &&
                        !Type->Pointee->SourceName.empty() &&
                        !cNamedTypeSpelling(Type->Pointee->SourceName).empty();
    // A pointer C cannot spell, as one to a record its debug information
    // names by a typedef alone and describes only by its size here, keeps
    // the machine's type, as the result does: spelling it failed the whole
    // function.
    if ((ProgramMain || Record || SameWidth(Type, Arg.getType())) &&
        hasCSpelling(Type))
      Types.Parameters[Arg.getArgNo()] = Project(Type, Arg.getType());
  }
  if (!Selected)
    return Types;
  if (Indirect) {
    if (Sret >= 0 && static_cast<size_t>(Sret) < Types.Parameters.size())
      Types.Result = Types.Parameters[Sret];
  } else if (SameWidth(Signature->ReturnType, Fn.getReturnType()) &&
             hasCSpelling(Signature->ReturnType))
    Types.Result = Project(Signature->ReturnType, Fn.getReturnType());
  return Types;
}

std::string LLVMCWriter::debugArgumentName(const llvm::Argument &Arg) const {
  if (!DebugFn)
    return {};
  if (DebugArgsBound)
    return Arg.getArgNo() < ArgDebugNames.size() ? ArgDebugNames[Arg.getArgNo()]
                                                 : std::string();
  const auto Binding = debugParamBindingOf(Arg.getArgNo());
  return Binding ? DebugFn->Params[Binding->Index].first : std::string();
}

std::optional<llvm::ArrayRef<DebugParamBinding>>
LLVMCWriter::boundDebugArguments() const {
  if (!DebugArgsBound)
    return std::nullopt;
  return llvm::ArrayRef<DebugParamBinding>(ArgDebugBindings);
}

int LLVMCWriter::debugResultArgument() const {
  return DebugFn ? resultArgument(Opts, *DebugFn, boundDebugArguments()) : -1;
}

std::optional<DebugParamBinding>
LLVMCWriter::debugParamBindingOf(unsigned ArgNo) const {
  if (!DebugFn)
    return std::nullopt;
  return wholeDebugParameter(Opts, *DebugFn, boundDebugArguments(), ArgNo);
}

std::optional<FunctionSym>
LLVMCWriter::debugFunction(const llvm::Function &Callee) const {
  if (!Dbg)
    return std::nullopt;
  // A jump into another part of a function in parts calls no function the
  // declaration describes (FunctionSym::enteredAt).
  const auto EnteredAt = [&](va_t Address) -> std::optional<FunctionSym> {
    std::optional<FunctionSym> FS = Dbg->resolveCallee(Address);
    if (FS && !FS->enteredAt(Address))
      FS.reset();
    return FS;
  };
  if (auto VAOr = rewrite_source::getOriginalVA(Callee)) {
    if (*VAOr)
      if (auto FS = EnteredAt(static_cast<va_t>(**VAOr)))
        return FS;
  }
  if (auto Slot = parseNdCodePtrSymbol(Callee.getName()))
    if (auto FS = EnteredAt(*Slot))
      return FS;
  llvm::StringRef Hex = Callee.getName();
  if (Hex.consume_front(kAutoFuncPrefix) ||
      Hex.consume_front(kAutoFuncPrefixEVM)) {
    uint64_t Addr = 0;
    if (!Hex.empty() && !Hex.getAsInteger(16, Addr) && Addr)
      if (auto FS = EnteredAt(static_cast<va_t>(Addr)))
        return FS;
  }
  return std::nullopt;
}

bool LLVMCWriter::userDeclaresRoutine(llvm::StringRef CName) const {
  return !CName.empty() && userPrototype(Dbg, CName).has_value();
}

bool LLVMCWriter::calleeReturnsNothing(const llvm::CallBase &Call) const {
  const llvm::Function *Callee = Call.getCalledFunction();
  if (!Callee || Callee->isIntrinsic() || Call.getType()->isVoidTy() ||
      Opts.PreserveLLVMFunctionTypes)
    return false;
  if (Callee->getReturnType()->isVoidTy())
    return true;
  // A definition prints its settled result (setupFunction's InferredVoid);
  // another the unit only declares keeps the type its LLVM declaration has.
  if (Callee->isDeclaration() || !SelectedFunctions.contains(*Callee) ||
      !llvm_value_provenance::returnsNoValue(*Callee))
    return false;
  const std::optional<FunctionSym> Debug = debugFunction(*Callee);
  return !Debug ||
         !isMsvcIndirectReturn(Debug->ReturnType, Opts.TheArch, Opts.Format);
}

std::optional<FunctionSym>
LLVMCWriter::debugCallee(const llvm::CallBase &Call) const {
  if (!Dbg)
    return std::nullopt;
  if (const auto *Callee = Call.getCalledFunction())
    if (auto FS = debugFunction(*Callee))
      return FS;
  if (auto Slot = imageDataVA(Call.getCalledOperand()))
    if (auto FS = Dbg->resolveCallee(*Slot))
      return FS;
  return std::nullopt;
}

/// Whether each parameter of \p FS is one word or one floating value, so
/// that its calls pass one value for each. A fat pointer two registers carry,
/// as Rust's `Box<dyn Any>`, is two, and its count of parameters no count of
/// what its calls pass, as HighC reads a signature only where it is
/// positional (positionalDebugSignature). Windows x64 passes every
/// parameter in one slot, a record of another size than 1, 2, 4 or 8 bytes
/// by reference.
static bool oneValuePerParameter(const FunctionSym &FS, Arch TheArch,
                                 BinaryFormat Format) {
  if (TheArch == Arch::X64 && Format == BinaryFormat::COFF)
    return true;
  const uint16_t Word = getTargetRegInfo(TheArch).PointerSize;
  return llvm::all_of(FS.Params, [&](const auto &Param) {
    const TypeRef &Type = Param.second;
    return Type && Type->Size <= Word &&
           (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr ||
            Type->Kind == NdTypeKind::Float ||
            (Type->Kind == NdTypeKind::Struct && Type->IsEnum));
  });
}

std::optional<LLVMCWriter::PrototypeParameters>
LLVMCWriter::prototypeParameters(const llvm::Function &Callee) const {
  // printedCallArgLimit's prototype case: parameters, and a result returned
  // through a hidden pointer counted unless a member's `this` precedes it.
  // A callee the lift declared variadic, as calls that pass more registers
  // than a prototype declares make it, still takes what its calls pass: no
  // fewer than its fixed parameters.
  const std::optional<FunctionSym> FS = debugFunction(Callee);
  if (!FS || FS->Params.empty() || !FS->PlatformConvention)
    return std::nullopt;
  if (!oneValuePerParameter(*FS, Opts.TheArch, Opts.Format))
    return std::nullopt;
  const bool Indirect =
      isMsvcIndirectReturn(FS->ReturnType, Opts.TheArch, Opts.Format);
  if (Indirect && FS->Params.front().first == "this")
    return std::nullopt;
  const size_t Limit = FS->Params.size() + (Indirect ? 1 : 0);
  const auto *Type = Callee.getFunctionType();
  // A declaration can have a concrete register type for each argument of
  // the lifted call. The source still takes the unnamed arguments at an
  // ellipsis. Do not move that boundary into a definition's parameters or
  // invent named arguments the machine declaration lacks.
  if (FS->IsVariadic &&
      (!Callee.isDeclaration() || Opts.PreserveLLVMFunctionTypes ||
       Limit > Type->getNumParams()))
    return std::nullopt;
  return PrototypeParameters{
      static_cast<unsigned>(std::min<size_t>(Limit, Type->getNumParams())),
      FS->IsVariadic || Type->isVarArg()};
}

bool LLVMCWriter::looksLikeHiddenSretOperand(const llvm::Value *Arg) const {
  if (!Arg)
    return false;
  const llvm::Value *Inner = peelIntegerView(Arg);
  if (!Inner)
    Inner = Arg;
  if (Inner->getType()->isPointerTy())
    return true;
  if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Inner))
    return !CI->isZero();
  if (imageDataVA(Inner))
    return true;
  if (const auto Peeled = peelPointerOffset(Inner);
      Peeled && Peeled->first == SyntheticFrame)
    return true;
  return asAllocaPointer(Inner) != nullptr;
}

std::string LLVMCWriter::printedCalleeName(const llvm::CallBase &Call) const {
  if (const auto *Callee = Call.getCalledFunction()) {
    const std::string Raw = Callee->getName().str();
    if (const char *CN = llvmIntrinsicToCName(Raw.c_str()))
      return CN;
    return functionIdentifier(*Callee);
  }
  return resolveImportCalleeName(Call.getCalledOperand());
}

const LLVMCWriter::AllocaUseFacts &
LLVMCWriter::allocaUseFacts(const llvm::AllocaInst *Slot) const {
  assert(Slot);
  auto [It, Added] = AllocaUses.try_emplace(Slot);
  if (Added)
    for (const llvm::User *User : Slot->users()) {
      if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(User)) {
        It->second.Loads.push_back(Load);
        It->second.OnlyNonvolatileStores = false;
        continue;
      }
      const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User);
      if (!Store || Store->getPointerOperand() != Slot)
        It->second.OnlyDirectMemoryUsers = false;
      if (!isLifetimeOrDbgUser(User) &&
          (!Store || Store->getPointerOperand() != Slot ||
           Store->isVolatile() || Store->isAtomic()))
        It->second.OnlyNonvolatileStores = false;
    }
  return It->second;
}

bool LLVMCWriter::valueFeedsPrintedUse(const llvm::Value *V) {
  if (!V)
    return false;
  // Check the current users before following copies. A later store can
  // be first in the use list even when another use already prints the
  // value. Keep the search local to this query as omissions can change.
  llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
  llvm::SmallPtrSet<const llvm::AllocaInst *, 16> WalkedHomes;
  llvm::SmallVector<const llvm::Value *, 16> Pending;
  const auto Enqueue = [&](const llvm::Value *Next) {
    if (Seen.insert(Next).second)
      Pending.push_back(Next);
  };
  Enqueue(V);
  while (!Pending.empty()) {
    const auto *Cur = Pending.pop_back_val();
    for (const llvm::User *U : Cur->users()) {
      const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
      if (!UI)
        return true;
      // Return contracts are settled before either C projection. The machine
      // IR keeps the return register, but a void source return does not read
      // it. Use that shared fact even before setupFunction, when admitting a
      // header's void prototype; other uses, including stores, stay live.
      if (llvm::isa<llvm::ReturnInst>(UI) &&
          llvm_value_provenance::returnsNoValue(*UI->getFunction()))
        continue;
      if (OmittedUnknowns.count(UI) || OmittedInlined.count(UI))
        continue;
      if (llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::PHINode,
                    llvm::SelectInst>(UI)) {
        Enqueue(UI);
        continue;
      }
      if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(UI)) {
        if (CB->getCalledOperand() == Cur)
          return true;
        const unsigned Limit = printedCallArgLimit(*CB, printedCalleeName(*CB));
        for (unsigned I = 0; I < CB->arg_size(); ++I) {
          if (CB->getArgOperand(I) != Cur || I >= Limit)
            continue;
          if (!JoinCallArgAllocas.empty()) {
            if (const llvm::AllocaInst *Join =
                    joinAllocaForCallArg(CB->getArgOperand(I), *CB)) {
              const llvm::Value *Peeled = Cur;
              std::set<const llvm::Value *> PeelSeen;
              while (Peeled && PeelSeen.insert(Peeled).second) {
                if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Peeled)) {
                  Peeled = Fr->getOperand(0);
                  continue;
                }
                if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Peeled)) {
                  Peeled = Cast->getOperand(0);
                  continue;
                }
                break;
              }
              const llvm::AllocaInst *Home = nullptr;
              if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Peeled))
                Home = asAllocaPointer(LI->getPointerOperand());
              if (Home && Home != Join)
                continue;
            }
          }
          return true;
        }
        continue;
      }
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(UI)) {
        if (SI->getValueOperand() != Cur)
          return true;
        const llvm::AllocaInst *Dest = asAllocaPointer(SI->getPointerOperand());
        // A typed cursor may still be a register copy sink.  Type inference
        // does not make a slot observable when every use only writes it.
        const auto *Uses = Dest ? &allocaUseFacts(Dest) : nullptr;
        if (Uses && Uses->OnlyNonvolatileStores)
          continue;
        if (!Dest || allocaAddressTaken(Dest) || isJoinCallArgAlloca(Dest) ||
            isThisFieldValueHome(Dest) || isFrameFieldValueHome(Dest) ||
            isTypedRecordCursorSlot(Dest))
          return true;
        if (WalkedHomes.insert(Dest).second)
          for (const auto *LI : Uses->Loads)
            Enqueue(LI);
        continue;
      }
      return true;
    }
  }
  return false;
}

bool LLVMCWriter::loadOnlyUsedAsCallArgs(const llvm::Value *V) const {
  if (!V || V->use_empty())
    return false;
  std::set<const llvm::Value *> Seen;
  std::function<bool(const llvm::Value *)> Only =
      [&](const llvm::Value *Cur) -> bool {
    if (!Cur || !Seen.insert(Cur).second)
      return true;
    if (Cur->use_empty())
      return false;
    for (const llvm::User *U : Cur->users()) {
      const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
      if (!UI)
        return false;
      if (OmittedUnknowns.count(UI) || OmittedInlined.count(UI))
        continue;
      if (llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::PHINode,
                    llvm::SelectInst>(UI)) {
        if (!Only(UI))
          return false;
        continue;
      }
      if (llvm::isa<llvm::CallBase>(UI))
        continue;
      return false;
    }
    return true;
  };
  return Only(V);
}

bool LLVMCWriter::isResultParamValue(const llvm::Value *V) const {
  if (!V)
    return false;
  const llvm::Value *Inner = peelIntegerView(V);
  if (!Inner)
    Inner = V;
  auto NamedResult = [&](const llvm::Value *Cur) {
    auto It = ValNames.find(Cur);
    return llvm::isa<llvm::Argument>(Cur) && It != ValNames.end() &&
           It->second == "result";
  };
  if (NamedResult(V) || NamedResult(Inner))
    return true;
  if (!DebugFn || DebugFn->Params.size() < 2 ||
      DebugFn->Params[1].first != "result")
    return false;
  const llvm::Function *Fn = nullptr;
  if (const auto *A = llvm::dyn_cast<llvm::Argument>(Inner))
    Fn = A->getParent();
  else if (const auto *I = llvm::dyn_cast<llvm::Instruction>(Inner))
    Fn = I->getFunction();
  return Fn && Fn->arg_size() > 1 && Inner == Fn->getArg(1);
}

unsigned LLVMCWriter::printedCallArgLimit(const llvm::CallBase &Call,
                                          llvm::StringRef CalleeName) const {
  const unsigned Have = Call.arg_size();
  // These calls consume their physical LLVM operands. A by-value record may
  // occupy several operands for a single declared C parameter.
  if (Call.isInlineAsm() || Call.hasFnAttr(LLVMMIPSRecordCall) ||
      Call.hasFnAttr(LLVMStatedArguments) ||
      Call.getMetadata("neverd.source.analyst-call"))
    return Have;
  const MsvcCallee *Msvc = msvcMember(CalleeName);
  auto Clamp = [&](size_t Limit) {
    return static_cast<unsigned>(std::min(Limit, static_cast<size_t>(Have)));
  };
  // A constructor or destructor passes the parameters its symbol states,
  // whatever they look like: C runs the call, which needs them.
  unsigned Declared = 0;
  if (Msvc && (Msvc->Kind == MsvcCalleeKind::Ctor ||
               Msvc->Kind == MsvcCalleeKind::Dtor))
    if (const llvm::Function *Callee = Call.getCalledFunction())
      if (const auto Symbol = FunctionSpellings.find(Callee);
          Symbol != FunctionSpellings.end())
        if (const std::optional<unsigned> Count =
                msvcMemberArgCount(Symbol->second.Symbol))
          Declared = Clamp(*Count);
  if (Msvc && Msvc->Kind == MsvcCalleeKind::Format && Have >= 2) {
    if (auto VA = imageDataVA(Call.getArgOperand(1))) {
      if (auto Lit = stringLiteralAt(Img, Dbg, *VA, /*AllowEmpty=*/false,
                                     Relocations, &SymbolSizes)) {
        llvm::StringRef Body = *Lit;
        if (Body.consume_front("L"))
          Body.consume_front("\"");
        Body.consume_back("\"");
        unsigned Slots = 0;
        for (size_t I = 0; I < Body.size(); ++I) {
          if (Body[I] != '%')
            continue;
          if (I + 1 < Body.size() && Body[I + 1] == '%') {
            ++I;
            continue;
          }
          ++Slots;
          for (++I; I < Body.size(); ++I) {
            const char C = Body[I];
            if (C == '*')
              ++Slots;
            if (llvm::StringRef("diouxXfFeEgGaAcspn").contains(C))
              break;
          }
        }
        return Clamp(static_cast<size_t>(2 + Slots));
      }
    }
  }
  // A call through a typed member that points to a function passes the
  // parameters its type declares: on x86 a word the caller pushed to make
  // room on the stack is none.
  if (const std::optional<unsigned> Params = typedSlotParamCount(Call))
    return Clamp(*Params);
  auto UnknownAt = [&](size_t I) {
    llvm::Value *Arg = Call.getArgOperand(static_cast<unsigned>(I));
    return isUnknownPlaceholder(Arg) || OmittedUnknowns.count(Arg);
  };
  auto KeepExtra = [&](size_t I) {
    if (I == 0)
      return true;
    llvm::Value *Arg = Call.getArgOperand(static_cast<unsigned>(I));
    if (!Arg)
      return false;
    if (Arg->getType()->isPointerTy())
      return true;
    if (llvm::isa<llvm::ConstantInt>(Arg))
      return true;
    if (imageDataVA(Arg))
      return true;
    // Copy/string ctors pass the source as an integer address (`lea rdx`).
    // That is not an LLVM pointer and not a constant, so CtorDrop was
    // treating `&name` / the name/value join as a leftover clobber.
    if (Msvc && Msvc->Kind == MsvcCalleeKind::Ctor && I == 1) {
      std::set<const llvm::Value *> Seen;
      auto addressShaped = [&](auto &&self, const llvm::Value *V,
                               int Depth) -> bool {
        if (!V ||
            Depth >
                ::neverd::limits::backend::
                    kLLVMCFuncWriterLLVMCWriterPrintedCallArgLimitKeepExtraAddressShapedDepthLimit ||
            !Seen.insert(V).second)
          return false;
        if (llvm::isa<llvm::CallBase>(V))
          return true;
        if (const auto Peeled = peelPointerOffset(V)) {
          if (Peeled->first == DebugThisArg || Peeled->first == SyntheticFrame)
            return true;
        }
        const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V);
        if (!LI)
          return false;
        const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand());
        if (!Slot)
          return false;
        for (const llvm::User *U : Slot->users()) {
          const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
          if (!SI || SI->getPointerOperand() != Slot)
            continue;
          if (self(self, SI->getValueOperand(), Depth + 1))
            return true;
        }
        return false;
      };
      if (addressShaped(addressShaped, Arg, 0))
        return true;
    }
    return false;
  };
  // A routine the runtime's tables type takes the parameters the unit
  // declares for it.
  if (const LibraryCallee Library = libraryCallee(Call);
      Library.Prototype && !Library.Prototype->Variadic)
    return Clamp(Library.Prototype->ParamCount);
  if (auto FS = debugCallee(Call)) {
    // A signature not of the platform's C convention does not locate the
    // arguments, as HighC's positionalDebugSignature holds: Go's DWARF lists
    // a generic shape instance's receiver and parameters but not the
    // dictionary its calls pass after the receiver
    // (`HashTrieMap[go.shape...].initSlow(ht)`, which reads it in RBX).
    // Microsoft members keep the arity their synthetic prototype gives.
    if (FS->IsVariadic || (!FS->PlatformConvention && !Msvc))
      return Have;
    if (const auto Library = libraryCallee(Call);
        Library && Library.Name == FS->Name)
      if (const auto Layout = recordCallArguments(Call, *FS))
        return Clamp(Layout->Positions);
    // If the record declaration could not be projected, the fallback still
    // passes the recovered machine operands. Its source arity may be smaller,
    // as it is where a parameter takes two values (prototypeParameters).
    if (c_library::standaloneIntegerRecord(*FS, Opts) ||
        !oneValuePerParameter(*FS, Opts.TheArch, Opts.Format))
      return Have;
    // What the debug information says the call passes is all passed, whatever
    // it looks like.
    if (passesStatedArguments(Dbg, *FS, Have))
      return Have;
    // A pointer-encoded class return may be a real RAX pointer rather than
    // an indirect result. With no debug parameters, live integer machine
    // arguments do not establish a hidden result address.
    if (Have != 0 && !Msvc && FS->Params.empty() &&
        isMsvcPointerEncodedClassReturn(FS->ReturnType, Opts.TheArch,
                                        Opts.Format) &&
        !looksLikeHiddenSretOperand(Call.getArgOperand(0)))
      return 0;
    const bool Indirect =
        isMsvcIndirectReturn(FS->ReturnType, Opts.TheArch, Opts.Format);
    const bool Member =
        Indirect && !FS->Params.empty() && FS->Params[0].first == "this";
    size_t Limit = 0;
    if (Member)
      Limit = FS->Params.empty() ? 1 : FS->Params.size() + 1;
    else if (Indirect)
      Limit = FS->Params.size() + 1;
    else
      Limit = FS->Params.size();
    if (Limit == 0 && Msvc && Msvc->Kind == MsvcCalleeKind::Dtor)
      Limit = Msvc->MaxArgs;
    if (Limit > 0) {
      if (Msvc && Msvc->ArityKind == MsvcArityKind::Keep)
        return Have;
      // Ctor overloads share one C stem. Keep recovered wchar/copy extras
      // the same way MSVC CtorDrop does; do not cap them to a 1-param
      // default-ctor FunctionSym. The parameters the debug signature states
      // after `this`, as Derived::Derived(int)'s int, are passed whatever
      // they look like.
      if (Msvc && Msvc->ArityKind == MsvcArityKind::CtorDrop)
        return std::max(Declared, static_cast<unsigned>(msvcPrintedArgLimit(
                                      *Msvc, Have, UnknownAt, KeepExtra)));
      if (Indirect && Member) {
        const unsigned SretIdx = 1;
        if (SretIdx < Have &&
            !looksLikeHiddenSretOperand(Call.getArgOperand(SretIdx)))
          --Limit;
      }
      const unsigned Clamped = Clamp(Limit);
      if (Msvc && Msvc->ArityKind == MsvcArityKind::Fixed)
        return std::min(Clamped, Msvc->MaxArgs);
      return Clamped;
    }
  }
  if (Msvc)
    return std::max(Declared, static_cast<unsigned>(msvcPrintedArgLimit(
                                  *Msvc, Have, UnknownAt, KeepExtra)));
  // A distinct image routine already has its own declaration. Its
  // undecorated link name cannot give it the host library's arity.
  const auto *Callee = Call.getCalledFunction();
  if (Callee && HeaderRoutineCopies.count(Callee))
    return Have;
  // The arity tables know symbols; a C++ callee's C name is its stem.
  const unsigned WordBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
  auto Arity = libc::libcArityForSymbol(Callee ? Callee->getName() : CalleeName,
                                        libcVariant(), WordBytes);
  if (!Arity)
    Arity = libc::libcArity(CalleeName.str(), libcVariant(), WordBytes);
  if (Arity && Arity->FpArgs == 0 && Arity->IntArgs >= 0)
    return Clamp(static_cast<size_t>(Arity->IntArgs));
  if (!Call.getCalledFunction()) {
    unsigned Lim = Have;
    while (Lim > 1 && isTrailingLiveInCopy(Call.getArgOperand(Lim - 1)))
      --Lim;
    return Lim;
  }
  return Have;
}

bool LLVMCWriter::isTrailingLiveInCopy(const llvm::Value *V) const {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (llvm::isa<llvm::Constant>(V) || llvm::isa<llvm::CallBase>(V) ||
        llvm::isa<llvm::BinaryOperator>(V))
      return false;
    if (isUnknownPlaceholder(V))
      return true;
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      V = Cast->getOperand(0);
      continue;
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        if (OmittedAllocaImmediates.count(Home) || AllocaImmediates.count(Home))
          return false;
        if (const llvm::Value *Prev = allocaStoredValueBefore(LI);
            Prev && Prev != V) {
          V = Prev;
          continue;
        }
        return true;
      }
      return false;
    }
    return false;
  }
  return false;
}

bool LLVMCWriter::groupedFloatingCall(const llvm::CallBase &Call,
                                      const FunctionSym &Function) const {
  const auto Floating =
      libc::floatingCallArguments(Function, Opts.TheArch, Opts.Format);
  return Floating && !Floating->ParameterElements.empty() &&
         Call.getFunctionType() ==
             floatingCallType(Call.getContext(), *Floating);
}

std::optional<libc::RecordCallArguments>
LLVMCWriter::recordCallArguments(const llvm::CallBase &Call,
                                 const FunctionSym &Function) const {
  auto Layout = libc::recordCallArguments(Function, Opts.TheArch, Opts.Format,
                                          libcVariant());
  if (!Layout || Layout->FloatingResult || groupedFloatingCall(Call, Function))
    return Layout;
  for (const auto &Parameter : Layout->Parameters)
    for (const auto &Piece : Parameter.Pieces)
      if (Piece.Floating)
        return Layout;
  auto Bound =
      bindLLVMIntegerCallArguments(Call, *Layout, Opts.TheArch, Opts.Format);
  if (!Bound)
    throw std::runtime_error("The record call operands do not cover the "
                             "declared locations for " +
                             Function.Name);
  static_cast<IntegerCallArguments &>(*Layout) = std::move(*Bound);
  return Layout;
}

TypeRef LLVMCWriter::expectedCallArgType(const llvm::CallBase &Call,
                                         unsigned Index) const {
  if (Call.hasFnAttr(LLVMMIPSRecordCall)) {
    const auto Type = mipsRecordScalarOperand(Call, Index);
    return isNamedPointerDisplay(Type) ? Type : TypeRef{};
  }
  // The source-import table already proved this exact call's complete scalar
  // signature. Use the same binding for frame objects and call conversions.
  if (const auto *Source = sourceImportCallee(Call))
    if (TypeRef Ty = (debugCallArgPointer(*Source, Index, Opts)))
      return Ty;
  if (auto FS = debugCallee(Call)) {
    if (const auto Layout = recordCallArguments(Call, *FS);
        Layout && !groupedFloatingCall(Call, *FS)) {
      const auto Scalar =
          libc::recordCallScalarParameter(*FS, *Layout, Index, libcVariant());
      if (!Scalar)
        return {};
      Index = *Scalar;
    }
    // A special member's own rule below only guesses what this states: a
    // constructor's second argument may be an integer.
    if (const TypeRef Stated = debugCallArgType(*FS, Index, Opts))
      return isNamedPointerDisplay(Stated) ? Stated : TypeRef{};
  }
  std::string Name;
  if (const auto *Callee = Call.getCalledFunction()) {
    const std::string Raw = Callee->getName().str();
    if (const char *CN = llvmIntrinsicToCName(Raw.c_str()))
      Name = CN;
    else
      Name = functionIdentifier(*Callee);
  } else {
    Name = resolveImportCalleeName(Call.getCalledOperand());
  }
  if (Name.empty())
    return {};
  if (const MsvcCallee *Msvc = msvcMember(Name)) {
    if (Index == 0 || msvcTypesCallArgAsPointer(*Msvc, Index) ||
        (Msvc->Kind == MsvcCalleeKind::Ctor && Index == 1)) {
      TypeRef Ty = (msvcSyntheticThis(Name, *Msvc));
      if (isNamedPointerDisplay(Ty))
        return Ty;
    }
  }
  return {};
}

void LLVMCWriter::collectTypedHomes(llvm::Function &Fn) {
  AllocaLastValues.clear();
  AllocaImmediates.clear();

  auto applyCallSlotType = [&](llvm::Value *Arg, const TypeRef &Expected) {
    if (!isNamedPointerDisplay(Expected))
      return;
    const auto Peeled = peelPointerOffset(Arg);
    if (!Peeled || Peeled->first != SyntheticFrame)
      return;
    auto It = FrameSlots.find(Peeled->second);
    if (It == FrameSlots.end() || It->second.Name.empty())
      return;
    TypeRef Next = Expected->Pointee;
    if (!Next)
      return;
    if (Dbg)
      Dbg->completeType(Next);
    if (!It->second.CallType ||
        Next->FieldDisplayNames.size() >=
            It->second.CallType->FieldDisplayNames.size())
      It->second.CallType = Next;
    // A debug symbol's type states the object's extent; the prototype's
    // pointee may be one element of it.
    if (It->second.DebugType ||
        (It->second.Type && It->second.Type->FieldDisplayNames.size() >
                                Next->FieldDisplayNames.size()))
      return;
    It->second.Type = std::move(Next);
  };
  auto frameSlotOff = [&](const llvm::Value *V) -> std::optional<uint64_t> {
    // These queries only propagate types between existing frame slots.
    // A later argument can still synthesize the first slot before its query.
    if (FrameSlots.empty())
      return std::nullopt;
    llvm::SmallPtrSet<const llvm::Value *, 8> Seen;
    while (V && Seen.insert(V).second) {
      if (const auto Peeled = peelPointerOffset(V);
          Peeled && Peeled->first == SyntheticFrame)
        return Peeled->second;
      const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V);
      if (!LI)
        return std::nullopt;
      if (const auto Peeled = peelPointerOffset(LI->getPointerOperand());
          Peeled && Peeled->first == SyntheticFrame)
        return Peeled->second;
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        auto It = AllocaHomeValues.find(Home);
        if (It != AllocaHomeValues.end() && It->second && It->second != V) {
          V = It->second;
          continue;
        }
      }
      return std::nullopt;
    }
    return std::nullopt;
  };
  auto findOwnerSlot = [&](uint64_t Off) -> NamedFrameSlot * {
    auto It = FrameSlots.find(Off);
    if (It != FrameSlots.end())
      return &It->second;
    for (auto &Slot : FrameSlots) {
      uint16_t Size = Slot.second.Type && Slot.second.Type->Size
                          ? Slot.second.Type->Size
                          : 0;
      if (!Size && Slot.second.CallType)
        Size = Slot.second.CallType->Size;
      if (Size < 8 || Slot.first > Off ||
          Off >= Slot.first + static_cast<uint64_t>(Size))
        continue;
      return &Slot.second;
    }
    return nullptr;
  };
  auto applyCallTypeOnly = [&](uint64_t Off, const TypeRef &Next) {
    if (!isArgListRecord(Next))
      return;
    NamedFrameSlot *Slot = findOwnerSlot(Off);
    if (!Slot || Slot->Name.empty())
      return;
    if (Dbg)
      Dbg->completeType(Next);
    if (!Slot->CallType || Next->FieldDisplayNames.size() >=
                               Slot->CallType->FieldDisplayNames.size())
      Slot->CallType = Next;
    if (!Slot->DebugType && !isNamedRecordDisplay(Slot->Type))
      Slot->Type = Next;
  };
  auto argListOf = [&](const NamedFrameSlot &Slot) -> TypeRef {
    if (isArgListRecord(Slot.CallType))
      return Slot.CallType;
    if (isArgListRecord(Slot.Type))
      return Slot.Type;
    return {};
  };
  auto calleeDisplayName = [&](const llvm::CallBase &Call) -> std::string {
    if (const auto *Callee = Call.getCalledFunction()) {
      const std::string Raw = Callee->getName().str();
      if (const char *CN = llvmIntrinsicToCName(Raw.c_str()))
        return CN;
      return functionIdentifier(*Callee);
    }
    return resolveImportCalleeName(Call.getCalledOperand());
  };

  // Type propagation needs several ordered passes, but it never changes the
  // instructions. Keep each pass in function order without scanning unrelated
  // instructions again.
  llvm::SmallVector<llvm::StoreInst *> Stores;
  llvm::SmallVector<llvm::LoadInst *> Loads;
  llvm::SmallVector<const llvm::CastInst *> Casts;
  llvm::SmallVector<llvm::CallBase *> Calls;
  std::set<va_t> StoredImageAddrs;
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
        Stores.push_back(SI);
        if (auto VA = imageDataVA(SI->getPointerOperand()))
          StoredImageAddrs.insert(*VA);
      }
    }
  }
  const uint16_t PtrWidth = (Img && Img->Bits == Bitness::Bits32) ? 4u : 8u;

  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
        Loads.push_back(LI);
        if (!LI->isSimple() ||
            isLLVMX86SegmentedAddressSpace(LI->getPointerAddressSpace())) {
          ValueTexts[LI] = getName(LI);
          continue;
        }
        // A read store forwarding proved reads one stored value is that
        // value: forwarding drops the slot's stores, so naming the slot would
        // read a variable nothing assigns.
        if (Analysis.ForwardedLoads.count(LI)) {
          if (auto Acc = frameSlotAccess(LI->getPointerOperand(),
                                         llvmAccessSize(LI->getType()),
                                         /*AddressOf=*/false,
                                         /*Synthesize=*/false,
                                         /*Overlay=*/false, LI->getType()))
            ValueTypes[LI] = Acc->Type;
          continue;
        }
        const uint16_t Size = llvmAccessSize(LI->getType());
        if (auto Acc = typedLoadAccess(*LI)) {
          ValueTypes[LI] = Acc->Type;
          if (!readCrossesItsStore(*LI))
            ValueTexts[LI] = Acc->Text;
        } else if (auto Acc =
                       frameSlotAccess(LI->getPointerOperand(), Size,
                                       /*AddressOf=*/false,
                                       /*Synthesize=*/Size >= 16,
                                       /*Overlay=*/false, LI->getType())) {
          ValueTypes[LI] = Acc->Type;
          if (slotReadAtUses(*LI))
            ValueTexts[LI] = Acc->Text;
        } else if (auto Acc = typedIndexAccess(LI->getPointerOperand())) {
          ValueTypes[LI] = Acc->Type;
          if (!readCrossesItsStore(*LI))
            ValueTexts[LI] = Acc->Text;
        } else if (const llvm::AllocaInst *Slot =
                       asAllocaPointer(LI->getPointerOperand())) {
          if (auto It = AllocaTypes.find(Slot); It != AllocaTypes.end()) {
            ValueTypes[LI] = It->second;
            if (!isTypedRecordCursorSlot(Slot)) {
              if (auto Text = AllocaTexts.find(Slot); Text != AllocaTexts.end())
                ValueTexts[LI] = Text->second;
            }
          }
        } else if (auto VA = imageDataVA(LI->getPointerOperand());
                   VA && Size == PtrWidth && !StoredImageAddrs.count(*VA) &&
                   !foldReadonlyScalar(*VA, Size) &&
                   !imageByteArrayBacking(LI->getPointerOperand(), Size)) {
          // A header's object has the header's type, not the load's: it is
          // read through its address.
          if (std::string Image = imageDataCName(LI->getPointerOperand());
              !Image.empty() && !synthesizedImageObject(*VA) &&
              !headerDeclaresObject(Image))
            ValueTexts[LI] = std::move(Image);
        }
        continue;
      }
      if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(&Inst)) {
        if (llvm::isa<llvm::TruncInst, llvm::ZExtInst, llvm::SExtInst>(&Inst))
          continue;
        Casts.push_back(Cast);
        if (auto Text = ValueTexts.find(Inst.getOperand(0));
            Text != ValueTexts.end() && !Text->second.empty())
          if (std::string Converted = castOfText(*Cast, Text->second);
              !Converted.empty())
            ValueTexts[&Inst] = std::move(Converted);
        continue;
      }
      if (auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
        if (const llvm::AllocaInst *Slot =
                asAllocaPointer(SI->getPointerOperand())) {
          const llvm::Value *Stored = SI->getValueOperand();
          noteAllocaStore(Slot, Stored);
          if (foldImmediate(Stored))
            continue;
          if (auto It = AllocaHomeValues.find(Slot);
              It != AllocaHomeValues.end()) {
            if (It->second != Stored)
              UniqueHomes.erase(Slot);
          } else
            UniqueHomes.insert(Slot);
          AllocaHomeValues[Slot] = Stored;
        } else {
          const uint16_t Size =
              llvmAccessSize(SI->getValueOperand()->getType());
          const bool Wide = Size >= 16 && !Analysis.DeadFrameStores.count(SI);
          (void)frameSlotAccess(SI->getPointerOperand(), Size,
                                /*AddressOf=*/false, /*Synthesize=*/Wide,
                                /*Overlay=*/false,
                                SI->getValueOperand()->getType());
        }
      }
      if (auto *CB = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
        Calls.push_back(CB);
        const std::string Name = calleeDisplayName(*CB);
        const unsigned Limit = printedCallArgLimit(*CB, Name);
        TypeRef Packed;
        for (unsigned I = 0, E = CB->arg_size(); I < E; ++I) {
          llvm::Value *Arg = CB->getArgOperand(I);
          if (auto Acc = frameSlotAccess(Arg, 0, /*AddressOf=*/true,
                                         /*Synthesize=*/true)) {
            (void)Acc;
            // A deep stack cursor may already be split into a named
            // expression. Its uses still read that name, not the field.
            if (auto *AI = llvm::dyn_cast<llvm::Instruction>(Arg);
                AI && !MaterializedExpressions.count(AI))
              Analysis.Inlinable.insert(AI);
          }
          if (I < Limit) {
            TypeRef Expected = expectedCallArgType(*CB, I);
            applyCallSlotType(Arg, Expected);
            if (Expected && isArgListRecord(Expected->Pointee))
              Packed = Expected->Pointee;
          }
          if (auto Off = frameSlotOff(Arg)) {
            auto It = FrameSlots.find(*Off);
            if (It != FrameSlots.end())
              if (TypeRef Src = argListOf(It->second))
                Packed = Src;
          }
        }
        if (Packed)
          for (unsigned I = Limit, E = CB->arg_size(); I < E; ++I)
            if (auto Off = frameSlotOff(CB->getArgOperand(I)))
              applyCallTypeOnly(*Off, Packed);
      }
    }
  }

  auto NamedStructPtr = [](const TypeRef &Ty) {
    return Ty && Ty->Kind == NdTypeKind::Ptr && Ty->Pointee &&
           Ty->Pointee->Kind == NdTypeKind::Struct &&
           !Ty->Pointee->SourceName.empty() && !Ty->Pointee->IsEnum;
  };
  bool Changed = true;
  for (int Guard = 0;
       Changed &&
       Guard < ::neverd::limits::backend::
                   kLLVMCFuncWriterLLVMCWriterCollectTypedHomesGuardLimit;
       ++Guard) {
    Changed = false;
    // An address peels through the homes and texts known so far.
    forgetReadCrossings();
    for (auto *SI : Stores) {
      const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
      if (!Slot)
        continue;
      TypeRef Ty = typeOfValue(SI->getValueOperand());
      if (const auto *LI =
              llvm::dyn_cast<llvm::LoadInst>(SI->getValueOperand())) {
        if (const llvm::AllocaInst *Src =
                asAllocaPointer(LI->getPointerOperand())) {
          if (auto SrcTy = AllocaTypes.find(Src);
              SrcTy != AllocaTypes.end() && NamedStructPtr(SrcTy->second))
            Ty = SrcTy->second;
        }
      }
      if (!NamedStructPtr(Ty))
        continue;
      auto It = AllocaTypes.find(Slot);
      if (It != AllocaTypes.end() && NamedStructPtr(It->second))
        continue;
      AllocaTypes[Slot] = Ty;
      Changed = true;
    }
    for (auto *LI : Loads) {
      // A forwarded read is the value forwarding gives it (above).
      if (!LI->isSimple() || Analysis.ForwardedLoads.count(LI))
        continue;
      const uint16_t Size = llvmAccessSize(LI->getType());
      if (auto Acc = typedLoadAccess(*LI)) {
        // A read a store to its member follows has no text: its temporary
        // names its value. The store can come to light only now, through
        // a home an earlier round did not know.
        const std::string Text =
            readCrossesItsStore(*LI) ? std::string() : Acc->Text;
        if (ValueTexts[LI] != Text) {
          ValueTypes[LI] = Acc->Type;
          ValueTexts[LI] = Text;
          Changed = true;
        }
        continue;
      }
      if (ValueTexts.count(LI) && !ValueTexts[LI].empty())
        continue;
      if (auto Acc = frameSlotAccess(LI->getPointerOperand(), Size,
                                     /*AddressOf=*/false,
                                     /*Synthesize=*/Size >= 16,
                                     /*Overlay=*/false, LI->getType())) {
        ValueTypes[LI] = Acc->Type;
        if (slotReadAtUses(*LI)) {
          ValueTexts[LI] = Acc->Text;
          Changed = true;
        }
        continue;
      }
      if (auto Acc = typedIndexAccess(LI->getPointerOperand())) {
        ValueTypes[LI] = Acc->Type;
        if (!readCrossesItsStore(*LI)) {
          ValueTexts[LI] = Acc->Text;
          Changed = true;
        }
        continue;
      }
      const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand());
      if (!Slot)
        continue;
      if (auto Text = AllocaTexts.find(Slot);
          Text != AllocaTexts.end() && !Text->second.empty()) {
        ValueTexts[LI] = Text->second;
        Changed = true;
      }
    }
  }
  for (const auto *Cast : Casts) {
    if (auto Text = ValueTexts.find(Cast->getOperand(0));
        Text != ValueTexts.end() && !Text->second.empty())
      if (std::string Converted = castOfText(*Cast, Text->second);
          !Converted.empty())
        ValueTexts[Cast] = std::move(Converted);
  }

  std::set<uint64_t> TakenArgListOffs;
  for (auto *SI : Stores) {
    const auto Dest = peelPointerOffset(SI->getPointerOperand());
    if (!Dest || Dest->first != SyntheticFrame)
      continue;
    const auto SrcOff = frameSlotOff(SI->getValueOperand());
    if (!SrcOff)
      continue;
    NamedFrameSlot *Owner = findOwnerSlot(Dest->second);
    if (!Owner)
      continue;
    const uint64_t Rel =
        Dest->second >= Owner->Off ? Dest->second - Owner->Off : 0;
    TypeRef Src = argListOf(*Owner);
    if (!Src || (!hasDisplayField(Src, static_cast<int64_t>(Rel), "values_") &&
                 !hasDisplayField(Owner->CallType, static_cast<int64_t>(Rel),
                                  "values_")))
      continue;
    applyCallTypeOnly(*SrcOff, Src);
    if (NamedFrameSlot *Taken = findOwnerSlot(*SrcOff)) {
      Taken->AddressTaken = true;
      TakenArgListOffs.insert(Taken->Off);
    }
  }
  for (auto *SI : Stores) {
    if (llvmAccessSize(SI->getValueOperand()->getType()) < 16)
      continue;
    const auto Dest = peelPointerOffset(SI->getPointerOperand());
    if (!Dest || Dest->first != SyntheticFrame)
      continue;
    const auto SrcOff = frameSlotOff(SI->getValueOperand());
    if (!SrcOff || *SrcOff == Dest->second)
      continue;
    auto DestIt = FrameSlots.find(Dest->second);
    auto SrcIt = FrameSlots.find(*SrcOff);
    if (DestIt == FrameSlots.end() || SrcIt == FrameSlots.end() ||
        DestIt->second.Name.empty())
      continue;
    TypeRef SrcTy = isNamedRecordDisplay(SrcIt->second.Type)
                        ? SrcIt->second.Type
                        : SrcIt->second.CallType;
    if (!isNamedRecordDisplay(SrcTy))
      continue;
    if (!DestIt->second.DebugType && !isNamedRecordDisplay(DestIt->second.Type))
      DestIt->second.Type = SrcTy;
    TypeRef SrcCall = argListOf(SrcIt->second);
    if (!SrcCall && isArgListRecord(SrcTy))
      SrcCall = SrcTy;
    if (SrcCall && (!DestIt->second.CallType ||
                    SrcCall->FieldDisplayNames.size() >=
                        DestIt->second.CallType->FieldDisplayNames.size()))
      DestIt->second.CallType = SrcCall;
  }
  for (uint64_t Taken : TakenArgListOffs) {
    auto TakenIt = FrameSlots.find(Taken);
    if (TakenIt == FrameSlots.end())
      continue;
    TypeRef Src = argListOf(TakenIt->second);
    if (!Src)
      continue;
    uint16_t Size = TakenIt->second.Type && TakenIt->second.Type->Size
                        ? TakenIt->second.Type->Size
                        : (Src->Size ? Src->Size : 16);
    if (Size < 8)
      continue;
    const uint64_t Sibling = Taken + Size;
    auto SibIt = FrameSlots.find(Sibling);
    if (SibIt == FrameSlots.end() || SibIt->second.Name.empty() ||
        SibIt->second.AddressTaken)
      continue;
    if (!SibIt->second.DebugType &&
        (!isNamedRecordDisplay(SibIt->second.Type) ||
         (SibIt->second.Type->SourceName != Src->SourceName &&
          SibIt->second.Type->Size == Src->Size))) {
      SibIt->second.Type = Src;
      SibIt->second.CallType = Src;
    }
  }
  std::map<std::pair<std::string, unsigned>, std::vector<uint64_t>> Groups;
  for (auto *CB : Calls) {
    const std::string Name = calleeDisplayName(*CB);
    if (Name.empty())
      continue;
    for (unsigned I = 0, E = CB->arg_size(); I < E; ++I) {
      const auto Peeled = peelPointerOffset(CB->getArgOperand(I));
      if (!Peeled || Peeled->first != SyntheticFrame)
        continue;
      Groups[{Name, I}].push_back(Peeled->second);
    }
  }
  for (auto &[_, Offs] : Groups) {
    TypeRef Donor;
    for (uint64_t Off : Offs) {
      auto It = FrameSlots.find(Off);
      if (It == FrameSlots.end() || !It->second.Type)
        continue;
      if (It->second.Type->Kind == NdTypeKind::Struct &&
          It->second.Type->SourceName == "CStringT") {
        Donor = It->second.Type;
        break;
      }
    }
    if (!Donor)
      continue;
    for (uint64_t Off : Offs) {
      auto It = FrameSlots.find(Off);
      if (It == FrameSlots.end() || It->second.Name.empty() || It->second.Type)
        continue;
      It->second.Type = Donor;
    }
  }

  llvm::SmallPtrSet<const llvm::AllocaInst *, 8> JoinDefaults;
  for (const auto *SI : Stores) {
    const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
    if (!Slot || !JoinDefaults.insert(Slot).second)
      continue;
    if (!joinFieldDefaultText(Slot))
      continue;
    UniqueHomes.erase(Slot);
    AllocaHomeValues.erase(Slot);
    AllocaTexts.erase(Slot);
    for (const llvm::User *U : Slot->users()) {
      const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U);
      if (!LI)
        continue;
      ValueTexts.erase(LI);
      Analysis.Inlinable.erase(LI);
      for (const llvm::User *LU : LI->users()) {
        const auto *Cast = llvm::dyn_cast<llvm::CastInst>(LU);
        if (!Cast)
          continue;
        ValueTexts.erase(Cast);
        Analysis.Inlinable.erase(Cast);
      }
    }
  }

  collectLeftoverNarrowCallStores(Fn);
  AllocaLastValues.clear();
  AllocaImmediates.clear();
  markComposedPrints(Fn);
  markRedundantPhiCopies(Fn);
  omitSingleCopyCursorTemp(Fn);
  markIndirectCalleeChains(Fn);
  JoinCallArgAllocas.clear();
  JoinArmBlocks.clear();
  llvm::SmallVector<std::pair<const llvm::CallBase *, const llvm::AllocaInst *>,
                    8>
      FieldJoins;
  for (const auto *CB : Calls) {
    const unsigned Limit = printedCallArgLimit(*CB, printedCalleeName(*CB));
    for (unsigned I = 0; I < Limit; ++I) {
      if (const llvm::AllocaInst *Slot =
              joinAllocaForCallArg(CB->getArgOperand(I), *CB)) {
        JoinCallArgAllocas.insert(Slot);
        FieldJoins.emplace_back(CB, Slot);
        for (const llvm::BasicBlock *Pred : llvm::predecessors(CB->getParent()))
          JoinArmBlocks[Slot].insert(Pred);
      }
    }
  }
  forwardDeadNullFieldArg(FieldJoins);
}

bool LLVMCWriter::isRedundantFlagAnd(const llvm::Instruction &Inst) const {
  const auto *BO = llvm::dyn_cast<llvm::BinaryOperator>(&Inst);
  if (!BO || BO->getOpcode() != llvm::Instruction::And)
    return false;
  const llvm::Value *LHS = BO->getOperand(0);
  const llvm::Value *RHS = BO->getOperand(1);
  if (LHS == RHS)
    return true;
  auto LT = ValueTexts.find(LHS);
  auto RT = ValueTexts.find(RHS);
  return LT != ValueTexts.end() && RT != ValueTexts.end() &&
         !LT->second.empty() && LT->second == RT->second;
}

bool LLVMCWriter::usersOnlyFeedInlinable(const llvm::Value *V) const {
  if (!V || V->use_empty())
    return false;
  for (const llvm::User *U : V->users()) {
    const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
    if (!UI)
      return false;
    if (Analysis.Inlinable.count(UI) || OmittedUnknowns.count(UI) ||
        OmittedInlined.count(UI))
      continue;
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(UI)) {
      if (auto Text = ValueTexts.find(LI);
          Text != ValueTexts.end() && !Text->second.empty())
        continue;
      return false;
    }
    if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(UI)) {
      const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
      if (Slot && !allocaAddressTaken(Slot))
        continue;
      return false;
    }
    return false;
  }
  return true;
}

/// Whether \p Inst computes a value from its operands alone that C can compute
/// again in every statement that reads it.
static bool composesFromOperands(const llvm::Instruction &Inst) {
  if (llvm::isa<llvm::CastInst>(&Inst))
    return true;
  const auto *Operation = llvm::dyn_cast<llvm::BinaryOperator>(&Inst);
  if (!Operation)
    return false;
  switch (Operation->getOpcode()) {
  case llvm::Instruction::Add:
  case llvm::Instruction::Sub:
  case llvm::Instruction::Mul:
  case llvm::Instruction::Shl:
  case llvm::Instruction::UDiv:
  case llvm::Instruction::SDiv:
  case llvm::Instruction::URem:
  case llvm::Instruction::SRem:
  case llvm::Instruction::And:
  case llvm::Instruction::Or:
  case llvm::Instruction::Xor:
    return true;
  default:
    return false;
  }
}

bool LLVMCWriter::mayPrintComposed(const llvm::Instruction &Inst) const {
  if (MaterializedExpressions.count(&Inst))
    return false;
  // These compose whoever reads them: a comparison, a remainder, a cast that
  // prints as its operand's text, and `x & x`.
  if (llvm::isa<llvm::ICmpInst>(&Inst))
    return true;
  if (!composesFromOperands(Inst))
    return false;
  if (llvm::isa<llvm::CastInst>(&Inst)) {
    if (!llvm::isa<llvm::TruncInst, llvm::ZExtInst, llvm::SExtInst>(&Inst))
      return true;
  } else if (Inst.getOpcode() == llvm::Instruction::URem ||
             Inst.getOpcode() == llvm::Instruction::SRem ||
             (Inst.getOpcode() == llvm::Instruction::And &&
              !llvm::isa<llvm::Constant>(Inst.getOperand(1)))) {
    return true;
  }
  // The others compose where each user does, or stores the value to a local.
  return llvm::all_of(Inst.users(), [&](const llvm::User *User) {
    const auto *Use = llvm::dyn_cast<llvm::Instruction>(User);
    if (!Use)
      return false;
    if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(Use)) {
      const auto *Home = asAllocaPointer(Store->getPointerOperand());
      return Home && !allocaAddressTaken(Home);
    }
    return Analysis.Inlinable.count(Use) || OmittedUnknowns.count(Use) ||
           OmittedInlined.count(Use) ||
           llvm::isa<llvm::LoadInst, llvm::ICmpInst>(Use) ||
           composesFromOperands(*Use);
  });
}

void LLVMCWriter::markComposedPrints(llvm::Function &Fn) {
  auto Mark = [&](const llvm::Instruction &Inst) {
    return !MaterializedExpressions.count(&Inst) &&
           Analysis.Inlinable.insert(&Inst).second;
  };
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (Inst.getType()->isVoidTy() || llvm::isa<llvm::FreezeInst>(&Inst) ||
          isFloatingPointBitcast(Inst))
        continue;
      if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst))
        if (!Load->isSimple() ||
            isLLVMX86SegmentedAddressSpace(Load->getPointerAddressSpace()))
          continue;
      if (auto Text = ValueTexts.find(&Inst);
          Text != ValueTexts.end() && !Text->second.empty())
        Mark(Inst);
      if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(&Inst)) {
        if (llvm::isa<llvm::TruncInst, llvm::ZExtInst, llvm::SExtInst>(&Inst))
          continue;
        if (auto Text = ValueTexts.find(Inst.getOperand(0));
            Text != ValueTexts.end() && !Text->second.empty())
          if (std::string Converted = castOfText(*Cast, Text->second);
              !Converted.empty()) {
            ValueTexts[&Inst] = std::move(Converted);
            Mark(Inst);
          }
      }
      if (isComposedRemValue(&Inst) || isRedundantFlagAnd(Inst) ||
          (llvm::isa<llvm::ICmpInst>(&Inst) && !Inst.use_empty()))
        Mark(Inst);
    }
  }
  bool Changed = true;
  while (Changed) {
    Changed = false;
    for (auto &BB : Fn) {
      for (auto &Inst : BB) {
        if (Inst.getType()->isVoidTy() || Analysis.Inlinable.count(&Inst) ||
            isFloatingPointBitcast(Inst))
          continue;
        if (composesFromOperands(Inst) && usersOnlyFeedInlinable(&Inst))
          Changed |= Mark(Inst);
      }
    }
  }
}

std::string LLVMCWriter::composedReprintText(const llvm::Value *V) {
  std::set<const llvm::Value *> Seen;
  std::function<std::string(const llvm::Value *)> Rec =
      [&](const llvm::Value *Cur) -> std::string {
    if (!Cur || !Seen.insert(Cur).second)
      return {};
    if (MaterializedExpressions.count(Cur))
      return getName(Cur);
    if (auto Text = ValueTexts.find(Cur);
        Text != ValueTexts.end() && !Text->second.empty())
      return Text->second;
    if (const auto *Arg = llvm::dyn_cast<llvm::Argument>(Cur)) {
      if (auto It = ValNames.find(Arg); It != ValNames.end())
        return It->second;
      if (std::string Name = debugArgumentName(*Arg); !Name.empty())
        return Name;
      if (DebugThisArg == Arg)
        return "this";
      return {};
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Cur)) {
      // Statement emission materializes casts outside the inlinable set.
      // Reprinting their operands would leave that assignment unread and
      // bypass the same named boundary for every later use.
      if (!Analysis.Inlinable.count(Cast))
        return getName(Cast);
      const std::string Text = Rec(Cast->getOperand(0));
      if (Text.empty())
        return {};
      return castStr(Cast->getOpcode(), Text, Cast->getSrcTy(),
                     Cast->getDestTy());
    }
    if (llvm::isa<llvm::FreezeInst>(Cur))
      return getName(Cur);
    if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(Cur)) {
      if (Phi->getNumIncomingValues() == 0)
        return {};
      std::string Common;
      for (const llvm::Value *Inc : Phi->incoming_values()) {
        const std::string Text = Rec(Inc);
        if (Text.empty())
          return {};
        if (Common.empty())
          Common = Text;
        else if (Common != Text)
          return {};
      }
      return Common;
    }
    const llvm::AllocaInst *Slot = llvm::dyn_cast<llvm::AllocaInst>(Cur);
    if (!Slot)
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Cur))
        Slot = asAllocaPointer(LI->getPointerOperand());
    if (Slot && isTypedRecordCursorSlot(Slot)) {
      if (auto Text = AllocaTexts.find(Slot);
          Text != AllocaTexts.end() && !Text->second.empty() &&
          (isThisFieldValueHome(Slot) || !cursorSlotIsObserved(Slot)))
        return Text->second;
      if (cursorSlotIsObserved(Slot) && !isThisFieldValueHome(Slot))
        return getName(Slot);
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Cur)) {
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(LI->getPointerOperand())) {
        if (!joinFieldDefaultText(Home))
          if (const auto *Stored = allocaStoredValueBefore(LI))
            return Rec(Stored);
        if (ThisHomes.count(Home) && DebugThisArg)
          return Rec(DebugThisArg);
      }
    }
    return {};
  };
  return Rec(V);
}

const llvm::LoadInst *LLVMCWriter::reprintedRead(const llvm::Value *V) const {
  llvm::SmallPtrSet<const llvm::Value *, 8> Seen;
  while (V && Seen.insert(V).second && !MaterializedExpressions.count(V)) {
    if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(V)) {
      // Every way gives one text (markRedundantPhiCopies).
      V = Phi->getNumIncomingValues() ? Phi->getIncomingValue(0) : nullptr;
      continue;
    }
    const auto *Load = llvm::dyn_cast<llvm::LoadInst>(V);
    if (!Load)
      return nullptr;
    if (const auto Text = ValueTexts.find(Load);
        Text != ValueTexts.end() && !Text->second.empty())
      return Load;
    V = allocaStoredValueBefore(Load);
  }
  return nullptr;
}

void LLVMCWriter::forwardDeadNullFieldArg(
    llvm::ArrayRef<std::pair<const llvm::CallBase *, const llvm::AllocaInst *>>
        Uses) {
  ForwardedFieldArgs.clear();
  if (Uses.empty())
    return;
  auto ZeroStore = [&](const llvm::Value *Stored) {
    auto Imm = foldImmediate(Stored);
    return Imm && *Imm == "0";
  };
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Dead;
  const llvm::Function *Fn = Uses.front().first->getFunction();
  if (!Fn)
    return;
  for (const llvm::BasicBlock &BB : *Fn) {
    const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(BB.getTerminator());
    if (!Br)
      continue;
    const llvm::BasicBlock *Taken = impliedPointerSuccessor(Br);
    if (!Taken)
      continue;
    const llvm::BasicBlock *Other = Taken == Br->getSuccessor(0)
                                        ? Br->getSuccessor(1)
                                        : Br->getSuccessor(0);
    const llvm::BasicBlock *Cur = Other;
    const llvm::BasicBlock *Pred = Br->getParent();
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    llvm::SmallVector<const llvm::BasicBlock *, 4> Chain;
    bool Ok = true;
    bool Stored = false;
    while (Cur && Seen.insert(Cur).second) {
      if (Cur != Other && Cur->getSinglePredecessor() != Pred) {
        Ok = false;
        break;
      }
      for (const llvm::Instruction &Inst : *Cur) {
        if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
          continue;
        if (llvm::isa<llvm::LoadInst, llvm::CastInst, llvm::FreezeInst,
                      llvm::ICmpInst, llvm::BinaryOperator>(&Inst))
          continue;
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
        const llvm::AllocaInst *Slot =
            SI ? asAllocaPointer(SI->getPointerOperand()) : nullptr;
        if (Slot && ZeroStore(SI->getValueOperand())) {
          Stored = true;
          continue;
        }
        Ok = false;
        break;
      }
      if (!Ok)
        break;
      Chain.push_back(Cur);
      const auto *Go = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
      if (!Go)
        break;
      const llvm::BasicBlock *Next = Go->getSuccessor(0);
      if (!Next || Next == Cur || Next->getSinglePredecessor() != Cur)
        break;
      Pred = Cur;
      Cur = Next;
    }
    if (Ok && Stored)
      for (const llvm::BasicBlock *Block : Chain)
        Dead.insert(Block);
  }

  auto OneCall = [&](const llvm::AllocaInst *Slot,
                     const llvm::CallBase *Expect) {
    llvm::SmallVector<const llvm::Value *, 8> Work;
    llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
    for (const llvm::User *U : Slot->users())
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U))
        Work.push_back(LI);
    const llvm::CallBase *Found = nullptr;
    while (!Work.empty()) {
      const llvm::Value *V = Work.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      for (const llvm::User *U : V->users()) {
        if (isLifetimeOrDbgUser(U))
          continue;
        if (llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::ICmpInst,
                      llvm::BinaryOperator>(U)) {
          Work.push_back(llvm::cast<llvm::Value>(U));
          continue;
        }
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
        if (SI && SI->getValueOperand() == V) {
          const llvm::AllocaInst *Dest =
              asAllocaPointer(SI->getPointerOperand());
          if (!Dest || Dest == Slot || allocaAddressTaken(Dest) ||
              isTypedRecordCursorSlot(Dest))
            return false;
          for (const llvm::User *DU : Dest->users())
            if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(DU))
              Work.push_back(LI);
          continue;
        }
        const auto *CB = llvm::dyn_cast<llvm::CallBase>(U);
        if (!CB || CB != Expect)
          return false;
        if (Found && Found != CB)
          return false;
        Found = CB;
      }
    }
    return Found == Expect;
  };

  // In the order of the calls: reading a slot's text names what it reads,
  // and names take numbers as they are first read.
  llvm::MapVector<const llvm::AllocaInst *, const llvm::CallBase *> CallOf;
  for (const auto &Use : Uses) {
    if (!Use.first || !Use.second)
      continue;
    auto [It, Inserted] = CallOf.insert({Use.second, Use.first});
    if (!Inserted && It->second != Use.first)
      It->second = nullptr;
  }
  for (const auto &Entry : CallOf) {
    const llvm::AllocaInst *Slot = Entry.first;
    const llvm::CallBase *Call = Entry.second;
    if (!Call || allocaAddressTaken(Slot) || isTypedRecordCursorSlot(Slot))
      continue;
    if (!OneCall(Slot, Call))
      continue;
    std::string Text;
    bool Field = false;
    bool Pointer = false;
    bool Bad = false;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(Call->getParent())) {
      const llvm::Value *Last = nullptr;
      for (const llvm::Instruction &Inst : *Pred) {
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
        if (!SI || asAllocaPointer(SI->getPointerOperand()) != Slot)
          continue;
        Last = SI->getValueOperand();
      }
      if (Dead.count(Pred)) {
        if (Last && !ZeroStore(Last))
          Bad = true;
        continue;
      }
      if (!Last || ZeroStore(Last)) {
        Bad = true;
        continue;
      }
      TypeRef Type;
      const std::string Next = ultimateComposedText(Last, &Type);
      if (Next.empty() || Next.find("->") == std::string::npos ||
          (Field && Next != Text)) {
        Bad = true;
        continue;
      }
      Text = Next;
      Field = true;
      Pointer |= Type && Type->Kind == NdTypeKind::Ptr;
    }
    if (!Bad && Field)
      ForwardedFieldArgs.emplace(Slot, ForwardedField{Text, Pointer});
  }
}

void LLVMCWriter::omitSingleCopyCursorTemp(llvm::Function &Fn) {
  for (const llvm::BasicBlock &BB : Fn) {
    for (const llvm::Instruction &Inst : BB) {
      const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst);
      if (!AI || allocaAddressTaken(AI))
        continue;
      const llvm::StoreInst *Def = nullptr;
      bool Bad = false;
      const llvm::AllocaInst *CopyDest = nullptr;
      for (const llvm::User *U : AI->users()) {
        if (isLifetimeOrDbgUser(U))
          continue;
        if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U)) {
          if (LI->getPointerOperand() != AI &&
              asAllocaPointer(LI->getPointerOperand()) != AI) {
            Bad = true;
            break;
          }
          for (const llvm::User *LU : LI->users()) {
            if (llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::ICmpInst,
                          llvm::BinaryOperator>(LU))
              continue;
            const auto *SI = llvm::dyn_cast<llvm::StoreInst>(LU);
            const llvm::AllocaInst *Dest =
                SI && SI->getValueOperand() == LI
                    ? asAllocaPointer(SI->getPointerOperand())
                    : nullptr;
            if (!Dest || Dest == AI) {
              Bad = true;
              break;
            }
            if (CopyDest && CopyDest != Dest) {
              Bad = true;
              break;
            }
            CopyDest = Dest;
          }
          if (Bad)
            break;
          continue;
        }
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
        if (!SI || asAllocaPointer(SI->getPointerOperand()) != AI) {
          Bad = true;
          break;
        }
        const llvm::Value *Stored = SI->getValueOperand();
        if (foldImmediate(Stored))
          continue;
        if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Stored))
          if (asAllocaPointer(LI->getPointerOperand()) == AI)
            continue;
        if (Def) {
          Bad = true;
          break;
        }
        Def = SI;
      }
      if (Bad || !Def || !CopyDest)
        continue;
      const std::string Text = ultimateComposedText(Def->getValueOperand());
      if (Text.empty() || (Text.find('[') == std::string::npos &&
                           Text.find("->") == std::string::npos &&
                           Text.find('(') == std::string::npos))
        continue;
      OmittedInlined.insert(AI);
    }
  }
}

void LLVMCWriter::markRedundantPhiCopies(llvm::Function &Fn) {
  bool Changed = true;
  unsigned Guard = 0;
  while (Changed &&
         Guard++ <
             ::neverd::limits::backend::
                 kLLVMCFuncWriterLLVMCWriterMarkRedundantPhiCopiesGuardLimit) {
    Changed = false;
    for (auto &BB : Fn) {
      for (auto &Inst : BB) {
        const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
        if (!Phi || Analysis.Inlinable.count(Phi) ||
            Phi->getNumIncomingValues() == 0)
          continue;
        std::string Common;
        bool Same = true;
        for (const llvm::Value *Inc : Phi->incoming_values()) {
          const std::string Text = composedReprintText(Inc);
          if (Text.empty()) {
            Same = false;
            break;
          }
          if (Common.empty())
            Common = Text;
          else if (Common != Text) {
            Same = false;
            break;
          }
        }
        if (!Same || Common.empty())
          continue;
        ValueTexts[Phi] = Common;
        Analysis.Inlinable.insert(Phi);
        Changed = true;
      }
    }
  }
}

bool LLVMCWriter::isNamedParamValue(const llvm::Value *V) const {
  std::set<const llvm::Value *> Seen;
  while (V && Seen.insert(V).second) {
    if (llvm::isa<llvm::Argument>(V))
      return true;
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V)) {
      V = Cast->getOperand(0);
      continue;
    }
    if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(V)) {
      V = Fr->getOperand(0);
      continue;
    }
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(V)) {
      const llvm::AllocaInst *Slot = asAllocaPointer(LI->getPointerOperand());
      if (const llvm::Value *Stored = allocaStoredValueBefore(LI)) {
        V = Stored;
        continue;
      }
      if (Slot && ThisHomes.count(Slot) && DebugThisArg) {
        V = DebugThisArg;
        continue;
      }
    }
    break;
  }
  return false;
}

bool LLVMCWriter::allocaHomeIsNamedParam(const llvm::AllocaInst *Slot) const {
  if (!Slot || !UniqueHomes.count(Slot))
    return false;
  auto Home = AllocaHomeValues.find(Slot);
  return Home != AllocaHomeValues.end() && isNamedParamValue(Home->second);
}

bool LLVMCWriter::allocaOnlyHoldsImmediates(
    const llvm::AllocaInst *Slot) const {
  if (!Slot || allocaAddressTaken(Slot))
    return false;
  bool HasStore = false;
  for (const llvm::User *U : Slot->users()) {
    if (llvm::isa<llvm::LoadInst>(U) || isLifetimeOrDbgUser(U))
      continue;
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
    if (!SI || !foldImmediate(SI->getValueOperand()))
      return false;
    HasStore = true;
  }
  return HasStore;
}

bool LLVMCWriter::isKilledEntryZeroStore(const llvm::StoreInst *Store,
                                         const llvm::AllocaInst *Slot) const {
  if (!Store || !Slot ||
      Store->getParent() != &Slot->getFunction()->getEntryBlock() ||
      Store->getPointerOperand() != Slot || Store->isVolatile() ||
      Store->isAtomic() || allocaAddressTaken(Slot))
    return false;
  const auto *Zero = llvm::dyn_cast<llvm::Constant>(Store->getValueOperand());
  if (!Zero || !Zero->isNullValue() ||
      Store->getValueOperand()->getType() != Slot->getAllocatedType())
    return false;
  if (auto It = KilledEntryZeroCache.find(Store);
      It != KilledEntryZeroCache.end())
    return It->second;
  auto Remember = [&](bool Result) {
    KilledEntryZeroCache.insert({Store, Result});
    return Result;
  };
  for (const llvm::User *U : Slot->users()) {
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U)) {
      if (LI->getPointerOperand() == Slot)
        continue;
    } else if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U)) {
      if (SI->getPointerOperand() == Slot)
        continue;
    } else if (isLifetimeOrDbgUser(U)) {
      continue;
    }
    return Remember(false);
  }

  // Follow the value written by this store, stopping each path at a complete
  // overwrite. A load on any bypass path keeps the entry zero observable.
  llvm::SmallVector<const llvm::BasicBlock *, 8> Pending;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Visited;
  enum class ScanResult { Open, Killed, Read };
  auto Scan = [&](const llvm::Instruction *Start) -> ScanResult {
    for (const llvm::Instruction *I = Start; I; I = I->getNextNode()) {
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(I)) {
        if (LI->getPointerOperand() == Slot)
          return ScanResult::Read;
      } else if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(I)) {
        if (SI->getPointerOperand() == Slot) {
          if (SI->getValueOperand()->getType() != Slot->getAllocatedType())
            return ScanResult::Read;
          return ScanResult::Killed;
        }
      }
    }
    return ScanResult::Open;
  };
  const llvm::Instruction *Start = Store->getNextNode();
  const ScanResult First = Scan(Start);
  if (First == ScanResult::Read)
    return Remember(false);
  if (First == ScanResult::Killed)
    return Remember(true);
  for (const llvm::BasicBlock *Succ : llvm::successors(Store->getParent()))
    Pending.push_back(Succ);
  while (!Pending.empty()) {
    const llvm::BasicBlock *BB = Pending.pop_back_val();
    if (!Visited.insert(BB).second)
      continue;
    const ScanResult Result = Scan(&BB->front());
    if (Result == ScanResult::Read)
      return Remember(false);
    if (Result == ScanResult::Killed)
      continue;
    for (const llvm::BasicBlock *Succ : llvm::successors(BB))
      Pending.push_back(Succ);
  }
  return Remember(true);
}

std::optional<std::string>
LLVMCWriter::uniqueAllocaImmediate(const llvm::AllocaInst *Slot) const {
  if (!Slot || allocaAddressTaken(Slot))
    return std::nullopt;

  // foldImmediate follows loads back to their alloca, then comes back here
  // for every store.  Keep one result per slot for this walk: a chain of
  // copied homes otherwise rescans all of its predecessors at every branch.
  // An active slot is a cycle, so it cannot establish one unique constant.
  struct ImmediateWalk {
    const LLVMCWriter *Owner = nullptr;
    unsigned Depth = 0;
    llvm::SmallPtrSet<const llvm::AllocaInst *, 32> Active;
    llvm::DenseMap<const llvm::AllocaInst *, std::optional<std::string>> Memo;
  };
  static thread_local ImmediateWalk Walk;
  if (Walk.Depth == 0) {
    Walk.Owner = this;
    Walk.Active.clear();
    Walk.Memo.clear();
  } else if (Walk.Owner != this) {
    return std::nullopt;
  }
  if (auto It = Walk.Memo.find(Slot); It != Walk.Memo.end())
    return It->second;
  if (!Walk.Active.insert(Slot).second)
    return std::nullopt;
  ++Walk.Depth;

  auto Users = UniqueImmediateUsers.find(Slot);
  if (Users == UniqueImmediateUsers.end()) {
    llvm::SmallVector<ImmediateUser, 2> Entries;
    for (const llvm::User *U : Slot->users()) {
      if (llvm::isa<llvm::LoadInst>(U) || isLifetimeOrDbgUser(U))
        continue;
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
      bool IsSelfCopy = false;
      if (SI) {
        const llvm::Value *Val = SI->getValueOperand();
        llvm::SmallPtrSet<const llvm::Value *, 8> Seen;
        while (Val && Seen.insert(Val).second) {
          if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Val)) {
            Val = Fr->getOperand(0);
            continue;
          }
          break;
        }
        if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Val))
          IsSelfCopy = asAllocaPointer(LI->getPointerOperand()) == Slot;
      }
      Entries.push_back({SI, IsSelfCopy});
      if (!SI)
        break;
    }
    Users = UniqueImmediateUsers.insert({Slot, std::move(Entries)}).first;
  }

  auto Collect = [&]() -> std::optional<std::string> {
    std::optional<std::string> Common;
    bool HasStore = false;
    for (const ImmediateUser &Entry : Users->second) {
      const auto *SI = Entry.Store;
      if (!SI)
        return std::nullopt;
      // A store of this slot's own load is a copy, not another value.
      if (Entry.IsSelfCopy || isKilledEntryZeroStore(SI, Slot))
        continue;
      auto Imm = foldImmediate(SI->getValueOperand());
      if (!Imm)
        return std::nullopt;
      if (!Common)
        Common = std::move(Imm);
      else if (*Common != *Imm)
        return std::nullopt;
      HasStore = true;
    }
    if (!HasStore)
      return std::nullopt;
    return Common;
  };
  auto Result = Collect();
  Walk.Active.erase(Slot);
  Walk.Memo.insert({Slot, Result});
  if (--Walk.Depth == 0) {
    Walk.Owner = nullptr;
    Walk.Active.clear();
    Walk.Memo.clear();
  }
  return Result;
}

bool LLVMCWriter::allocaLoadsComposeImmediate(
    const llvm::AllocaInst *Slot) const {
  // Return/compare users may compose a constant directly only when every
  // store supplies that same constant. A conditional overwrite of an entry
  // zero still leaves the zero visible on its bypass edge.
  if (!Slot || !uniqueAllocaImmediate(Slot))
    return false;
  std::function<bool(const llvm::Value *)> Compose =
      [&](const llvm::Value *Cur) -> bool {
    if (!Cur)
      return true;
    for (const llvm::User *U : Cur->users()) {
      const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
      if (!UI)
        return false;
      if (Analysis.Inlinable.count(UI) || OmittedUnknowns.count(UI) ||
          OmittedInlined.count(UI))
        continue;
      if (llvm::isa<llvm::ReturnInst, llvm::ICmpInst, llvm::CondBrInst,
                    llvm::SelectInst>(UI))
        continue;
      if (llvm::isa<llvm::CastInst, llvm::FreezeInst>(UI)) {
        if (!Compose(UI))
          return false;
        continue;
      }
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(UI)) {
        const llvm::AllocaInst *Dest = asAllocaPointer(SI->getPointerOperand());
        if (Dest && !allocaAddressTaken(Dest))
          continue;
      }
      return false;
    }
    return true;
  };
  for (const llvm::User *U : Slot->users()) {
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U);
    if (!LI)
      continue;
    if (!Compose(LI))
      return false;
  }
  return true;
}

bool LLVMCWriter::isDeadImmediateInit(const llvm::AllocaInst *Slot,
                                      const llvm::Value *Stored) const {
  if (!Slot || !Stored || allocaAddressTaken(Slot) || !foldImmediate(Stored))
    return false;
  auto Home = AllocaHomeValues.find(Slot);
  if (Home == AllocaHomeValues.end() || !Home->second)
    return false;
  return !foldImmediate(Home->second);
}

bool LLVMCWriter::storedTypedMemberLoad(const llvm::Value *Stored) const {
  const llvm::Value *Src = Stored;
  llvm::SmallPtrSet<const llvm::Value *, 32> Seen;
  while (Src && Seen.insert(Src).second) {
    if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Src)) {
      Src = Fr->getOperand(0);
      continue;
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Src)) {
      Src = Cast->getOperand(0);
      continue;
    }
    break;
  }
  const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Src);
  if (!LI)
    return false;
  const uint16_t Size = llvmAccessSize(LI->getType());
  if (typedLoadAccess(*LI))
    return true;
  // A slot read where the load is prints as its temporary.
  return slotReadAtUses(*LI) &&
         frameSlotAccess(LI->getPointerOperand(), Size, /*AddressOf=*/false,
                         /*Synthesize=*/false, /*Overlay=*/false, LI->getType())
             .has_value();
}

std::optional<std::string>
LLVMCWriter::joinFieldDefaultText(const llvm::AllocaInst *Slot) const {
  if (!Slot)
    return std::nullopt;
  auto [Candidate, Added] = FieldStoreCandidates.try_emplace(Slot);
  if (Added) {
    unsigned Work = limits::backend::kLLVMCFieldDefaultShapeWork;
    const llvm::BasicBlock *FirstStore = nullptr;
    bool SeparateStores = false;
    for (const llvm::User *User : Slot->users()) {
      if (!Work)
        return std::nullopt;
      --Work;
      const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User);
      if (!Store || !Store->getParent())
        continue;
      if (!FirstStore)
        FirstStore = Store->getParent();
      else if (FirstStore != Store->getParent())
        SeparateStores = true;
      if (Store->getPointerOperand() != Slot)
        continue;
      const llvm::Value *Value = Store->getValueOperand();
      llvm::SmallPtrSet<const llvm::Value *, 8> Seen;
      while (Seen.insert(Value).second) {
        if (!Work)
          return std::nullopt;
        --Work;
        if (const auto *Freeze = llvm::dyn_cast<llvm::FreezeInst>(Value))
          Value = Freeze->getOperand(0);
        else if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Value))
          Value = Cast->getOperand(0);
        else
          break;
      }
      if (llvm::isa<llvm::LoadInst>(Value))
        Candidate->second.Stores.push_back(Store);
    }
    // A field and its nonzero default must come from disjoint blocks.
    // Count every store user that could enter the immediate scan below
    // before following any chain of earlier loads through their homes.
    if (!SeparateStores)
      Candidate->second.Stores.clear();
    Candidate->second.Complete = true;
  }
  // Numeric recurrences cannot be field/default joins. Reject them before
  // folding every store again at each of their thousands of cross-block uses.
  if (!Candidate->second.Complete || Candidate->second.Stores.empty())
    return std::nullopt;
  // Field recognition loads the cursor home, which asks whether this slot
  // is a join default. A nested question is not itself that default.
  thread_local int Depth = 0;
  if (Depth)
    return std::nullopt;
  struct DepthGuard {
    int &Depth;
    explicit DepthGuard(int &Depth) : Depth(Depth) { ++Depth; }
    ~DepthGuard() { --Depth; }
  } Guard(Depth);
  if (allocaAddressTaken(Slot) || isTypedRecordCursorSlot(Slot) ||
      isThisFieldValueHome(Slot) || isFrameFieldValueHome(Slot))
    return std::nullopt;
  if (llvm::isa<llvm::ArrayType>(Slot->getAllocatedType()))
    return std::nullopt;
  unsigned Remaining = limits::backend::kLLVMCFieldDefaultQueryWork;
  bool Exhausted = false;
  const auto Charge = [&]() {
    if (!Remaining) {
      Exhausted = true;
      return false;
    }
    --Remaining;
    return true;
  };
  auto FieldStore = [&](const llvm::Value *Stored) {
    const llvm::Value *Src = Stored;
    llvm::SmallPtrSet<const llvm::Value *, 8> Seen;
    while (Src && Seen.insert(Src).second) {
      if (!Charge())
        return false;
      if (storedTypedMemberLoad(Src))
        return true;
      if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Src)) {
        Src = Fr->getOperand(0);
        continue;
      }
      if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Src)) {
        Src = Cast->getOperand(0);
        continue;
      }
      const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Src);
      if (!LI)
        return false;
      auto Text = ValueTexts.find(LI);
      if (Text != ValueTexts.end() &&
          Text->second.find("->") != std::string::npos)
        return true;
      if (auto Peeled = peelPointerOffset(LI->getPointerOperand());
          Peeled && Peeled->second != 0)
        return true;
      // The field address is spilled (`add` stored, then inttoptr/load).
      // peelPointerOffset stops on that slot when it looks like the cursor
      // itself, so the +field offset is only on the slot's home.
      const llvm::Value *Addr = LI->getPointerOperand();
      llvm::SmallPtrSet<const llvm::Value *, 8> AddrSeen;
      while (Addr && AddrSeen.insert(Addr).second) {
        if (!Charge())
          return false;
        if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Addr)) {
          Addr = Fr->getOperand(0);
          continue;
        }
        if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Addr)) {
          Addr = Cast->getOperand(0);
          continue;
        }
        break;
      }
      if (const auto *AddrLI = llvm::dyn_cast<llvm::LoadInst>(Addr)) {
        if (const llvm::AllocaInst *AddrSlot =
                asAllocaPointer(AddrLI->getPointerOperand())) {
          // `cursor+field` folds to a plain integer when the cursor load
          // looks like zero, so that store never becomes AllocaHomeValues.
          // The store instruction still carries the add.
          for (const llvm::User *AU : AddrSlot->users()) {
            if (!Charge())
              return false;
            const auto *ASI = llvm::dyn_cast<llvm::StoreInst>(AU);
            if (!ASI || asAllocaPointer(ASI->getPointerOperand()) != AddrSlot)
              continue;
            if (auto Peeled = peelPointerOffset(ASI->getValueOperand());
                Peeled && Peeled->second != 0 &&
                isTypedRecordCursorValue(Peeled->first))
              return true;
          }
        }
      }
      const llvm::AllocaInst *Home = asAllocaPointer(LI->getPointerOperand());
      auto HomeVal =
          Home ? AllocaHomeValues.find(Home) : AllocaHomeValues.end();
      if (HomeVal == AllocaHomeValues.end() || !HomeVal->second ||
          HomeVal->second == Src)
        return false;
      if (auto Peeled = peelPointerOffset(HomeVal->second);
          Peeled && Peeled->second != 0 &&
          isTypedRecordCursorValue(Peeled->first))
        return true;
      Src = HomeVal->second;
    }
    return false;
  };
  std::optional<std::string> ImmText;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> ImmBlocks;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> FieldBlocks;
  llvm::SmallPtrSet<const llvm::StoreInst *, 8> FieldStores;
  for (const auto *Store : Candidate->second.Stores)
    if (Store->getParent() && FieldStore(Store->getValueOperand())) {
      FieldStores.insert(Store);
      FieldBlocks.insert(Store->getParent());
    }
  // A parameter copied through an alloca is syntactically a load, but not
  // a record-field arm. Establish at least one actual field before spending
  // constant-fold work on the other (possibly thousands of) stores.
  if (Exhausted || FieldStores.empty())
    return std::nullopt;
  for (const llvm::User *U : Slot->users()) {
    if (!Charge())
      return std::nullopt;
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
    if (!SI || !SI->getParent())
      continue;
    const llvm::Value *Stored = SI->getValueOperand();
    if (FieldStores.count(SI)) {
      continue;
    }
    auto Imm = foldImmediate(Stored);
    if (!Imm || *Imm == "0")
      continue;
    if (ImmText && *ImmText != *Imm)
      return std::nullopt;
    ImmText = std::move(*Imm);
    ImmBlocks.insert(SI->getParent());
  }
  if (!ImmText || FieldBlocks.empty() || ImmBlocks.empty())
    return std::nullopt;
  for (const llvm::BasicBlock *BB : FieldBlocks)
    if (ImmBlocks.count(BB))
      return std::nullopt;
  for (const llvm::BasicBlock *Start : FieldBlocks) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Work{Start};
    while (!Work.empty()) {
      if (!Charge())
        return std::nullopt;
      const llvm::BasicBlock *Cur = Work.pop_back_val();
      if (!Cur || !Seen.insert(Cur).second)
        continue;
      if (Cur != Start && ImmBlocks.count(Cur))
        return std::nullopt;
      for (const llvm::BasicBlock *Succ : llvm::successors(Cur)) {
        if (!Charge())
          return std::nullopt;
        Work.push_back(Succ);
      }
    }
  }
  return ImmText;
}

bool LLVMCWriter::isJoinFieldVsImmediateHome(
    const llvm::AllocaInst *Slot) const {
  return joinFieldDefaultText(Slot).has_value();
}

bool LLVMCWriter::isJoinCallArgAlloca(const llvm::AllocaInst *Slot) const {
  return Slot && JoinCallArgAllocas.count(Slot);
}

bool LLVMCWriter::isJoinArmStored(const llvm::AllocaInst *Slot,
                                  const llvm::Value *Stored) const {
  if (!Slot || !Stored)
    return false;
  auto Blocks = JoinArmBlocks.find(Slot);
  if (Blocks == JoinArmBlocks.end())
    return false;
  for (const llvm::BasicBlock *BB : Blocks->second) {
    const llvm::Value *Last = nullptr;
    for (const llvm::Instruction &Inst : *BB) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI || asAllocaPointer(SI->getPointerOperand()) != Slot)
        continue;
      Last = SI->getValueOperand();
    }
    if (Last == Stored)
      return true;
  }
  return false;
}

bool LLVMCWriter::isJoinArmStore(const llvm::StoreInst *SI) {
  if (!SI)
    return false;
  const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
  return isJoinArmStored(Slot, SI->getValueOperand());
}

bool LLVMCWriter::allocaStoreIsHidden(const llvm::AllocaInst *Slot,
                                      const llvm::Value *Stored) {
  if (!Slot || !Stored)
    return true;
  // A real load which retained its SSA snapshot still reads this storage.
  // A printable/inlinable RHS is not permission to discard its assignment.
  if (allocaHasPrintedLoad(Slot))
    return false;
  if (std::optional<std::string> Def = joinFieldDefaultText(Slot)) {
    if (auto Imm = foldImmediate(Stored); Imm && *Imm == *Def)
      return true;
    // Only an observed slot prints the field over the default. A parallel
    // copy that nothing reads stays hidden, so it is not an undeclared name.
    if (allocaHasPrintedLoad(Slot))
      return false;
  }
  if (isJoinArmStored(Slot, Stored))
    return false;
  const bool ExceptionalJoin = Slot->getFunction()->hasPersonalityFn();
  if (ExceptionalJoin) {
    const llvm::BasicBlock *FirstStoreBlock = nullptr;
    bool HasSeparateStoreBlocks = false;
    for (const llvm::User *U : Slot->users()) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
      if (!SI || SI->getPointerOperand() != Slot)
        continue;
      if (FirstStoreBlock && FirstStoreBlock != SI->getParent()) {
        HasSeparateStoreBlocks = true;
        break;
      }
      FirstStoreBlock = SI->getParent();
    }
    if (HasSeparateStoreBlocks) {
      for (const llvm::User *U : Slot->users())
        if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U))
          if (llvm::pred_size(LI->getParent()) > 1 && valueFeedsPrintedUse(LI))
            return false;
    }
  }
  // Reg2mem also uses an alloca for a value selected by control flow.  A
  // path-local immediate does not make another predecessor's store dead: the
  // load after the join still observes whichever value reached it.
  if (ExceptionalJoin && allocaOnlyHoldsImmediates(Slot) &&
      !uniqueAllocaImmediate(Slot)) {
    for (const llvm::User *U : Slot->users())
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U))
        if (valueFeedsPrintedUse(LI))
          return false;
  }
  if (OmittedInlined.count(Slot))
    return true;
  if (allocaAddressTaken(Slot))
    return false;
  const llvm::Value *Src = Stored;
  std::set<const llvm::Value *> Seen;
  while (Src && Seen.insert(Src).second) {
    if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Src)) {
      Src = Fr->getOperand(0);
      continue;
    }
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Src)) {
      Src = Cast->getOperand(0);
      continue;
    }
    break;
  }
  if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(Src)) {
    if (!CB->getType()->isVoidTy() && !isCallClobberValue(CB) &&
        !isUnusedCallClobber(*CB))
      return true;
  }
  if (!UniqueHomes.count(Slot) && !isTypedRecordCursorSlot(Slot) &&
      storedTypedMemberLoad(Src))
    return false;
  if (!isTypedRecordCursorSlot(Slot)) {
    if (const auto *I = llvm::dyn_cast<llvm::Instruction>(Src)) {
      if (Analysis.Inlinable.count(I))
        return true;
    }
    if (auto Text = ValueTexts.find(Src);
        Text != ValueTexts.end() && !Text->second.empty())
      return true;
  }
  if (!allocaHasLoad(Slot) || imageDataVA(Stored) ||
      isComposedRemValue(Stored) ||
      (foldImmediate(Stored) && UniqueHomes.count(Slot) &&
       allocaOnlyHoldsImmediates(Slot)) ||
      (llvm::isa<llvm::Instruction>(Stored) && foldImmediate(Stored) &&
       usersOnlySeeImmediate(Stored) &&
       (!ExceptionalJoin || !allocaHasPrintedLoad(Slot))) ||
      allocaHomeIsNamedParam(Slot) || isThisFieldAddress(Stored) ||
      isThisFieldValueHome(Slot) ||
      (allocaOnlyHoldsImmediates(Slot) && allocaLoadsComposeImmediate(Slot)) ||
      isDeadImmediateInit(Slot, Stored) ||
      (!isJoinCallArgAlloca(Slot) && !isTypedRecordCursorSlot(Slot) &&
       !allocaHasPrintedLoad(Slot)) ||
      (isTypedRecordCursorSlot(Slot) && !cursorSlotIsObserved(Slot)) ||
      (!isTypedRecordCursorSlot(Slot) &&
       ((llvm::isa<llvm::Instruction>(Stored) &&
         Analysis.Inlinable.count(llvm::cast<llvm::Instruction>(Stored))) ||
        (ValueTexts.count(Stored) &&
         !ValueTexts.find(Stored)->second.empty()))))
    return true;
  return false;
}

bool LLVMCWriter::instructionIsPrinted(const llvm::Instruction &Inst) {
  // A materialized FS/GS name refers to the read, it does not replace it.
  // As for volatile/atomic reads, the defining statement keeps its block
  // even when no ordinary instructions precede the branch.
  if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst))
    if (!Load->isSimple() ||
        isLLVMX86SegmentedAddressSpace(Load->getPointerAddressSpace()))
      return !isImportCalleeOnlyLoad(Load);
  if (llvm::isa<llvm::DbgInfoIntrinsic, llvm::AllocaInst, llvm::PHINode,
                llvm::CatchPadInst, llvm::CleanupPadInst,
                llvm::CatchSwitchInst>(&Inst))
    return false;
  if (const auto *Freeze = llvm::dyn_cast<llvm::FreezeInst>(&Inst))
    return !Freeze->use_empty() && !isCallClobberValue(Freeze);
  if (Analysis.Inlinable.count(&Inst) ||
      Analysis.DeadFrameStores.count(&Inst) || isUnusedCallClobber(Inst) ||
      isImportCalleeOnlyCast(Inst))
    return false;
  if ((llvm::isa<llvm::CastInst, llvm::FreezeInst>(&Inst) ||
       isUnknownCopyInst(Inst)) &&
      usersAreDeadCopies(&Inst))
    return false;
  if (auto Imm = foldImmediate(&Inst)) {
    (void)Imm;
    if (!Inst.use_empty() || imageDataVA(&Inst))
      return false;
    if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
      if (imageDataVA(LI->getPointerOperand()) || foldImmediate(LI))
        return false;
    }
  }
  if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
    if (isImportCalleeOnlyLoad(LI) || computedAllocaLoadIsForwarded(LI) ||
        ((typedLoadAccess(*LI) || typedIndexAccess(LI->getPointerOperand())) &&
         !readCrossesItsStore(*LI)) ||
        isTypedRecordCursorSlot(asAllocaPointer(LI->getPointerOperand())) ||
        isJoinCallArgAlloca(asAllocaPointer(LI->getPointerOperand())) ||
        joinFieldDefaultText(asAllocaPointer(LI->getPointerOperand())))
      return false;
    if (!valueFeedsPrintedUse(LI))
      return false;
    if (auto Text = ValueTexts.find(LI);
        Text != ValueTexts.end() && !Text->second.empty())
      return false;
    return true;
  }
  if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
    if (const llvm::AllocaInst *Slot =
            asAllocaPointer(SI->getPointerOperand())) {
      if (isKilledEntryZeroStore(SI, Slot))
        return false;
      if (std::optional<std::string> Def = joinFieldDefaultText(Slot)) {
        if (auto Imm = foldImmediate(SI->getValueOperand());
            Imm && *Imm == *Def)
          return false;
      }
      if (isJoinArmStore(SI))
        return true;
      return !allocaStoreIsHidden(Slot, SI->getValueOperand());
    }
    return true;
  }
  return true;
}

bool LLVMCWriter::isPrintPassthrough(const llvm::BasicBlock *BB) {
  if (!BB || UnconditionalCycleBlocks.count(BB))
    return false;
  const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
  if (!Br || Br->getNumSuccessors() != 1)
    return false;
  for (const llvm::Instruction &Inst : *BB) {
    if (&Inst == Br)
      continue;
    if (instructionIsPrinted(Inst))
      return false;
  }
  return true;
}

const llvm::BasicBlock *
LLVMCWriter::printBranchTarget(const llvm::BasicBlock *To) {
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
  while (To && isPrintPassthrough(To) && Seen.insert(To).second)
    To = To->getTerminator()->getSuccessor(0);
  return To;
}

const llvm::BasicBlock *
LLVMCWriter::straightAssignArmJoin(const llvm::BasicBlock *Arm) const {
  if (!Arm || !Arm->getSinglePredecessor())
    return nullptr;
  const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Arm->getTerminator());
  if (!Br || Br->getSuccessor(0) == Arm)
    return nullptr;
  bool SawStore = false;
  for (const llvm::Instruction &Inst : *Arm) {
    if (&Inst == Arm->getTerminator())
      break;
    if (llvm::isa<llvm::PHINode>(Inst))
      return nullptr;
    if (llvm::isa<llvm::StoreInst>(Inst)) {
      SawStore = true;
      continue;
    }
    if (llvm::isa<llvm::LoadInst, llvm::CastInst, llvm::GetElementPtrInst,
                  llvm::FreezeInst, llvm::BinaryOperator, llvm::CmpInst,
                  llvm::SelectInst>(Inst))
      continue;
    return nullptr;
  }
  if (!SawStore)
    return nullptr;
  return Br->getSuccessor(0);
}

bool LLVMCWriter::joinPrintsNext(const llvm::BasicBlock *From,
                                 const llvm::BasicBlock *Join) {
  if (!From || !Join || !From->getParent())
    return false;
  // A handler printed before the normal continuation may have been
  // adjacent to its destination only in the original block order.
  if (!EHRangeHandlerJumps.empty() && EHRangeHandlerJumps.count(From))
    return false;
  // A bridge that only branches is not printed, so the else target after
  // that bridge is still the next statement.
  const llvm::BasicBlock *Printed = printBranchTarget(Join);
  if (!Printed)
    return false;
  // A continuation moved out of a protected scope no longer follows the
  // same LLVM block in the C listing. Its incoming edge must leave the scope
  // explicitly, including a handler that resumes at a later continuation.
  if (EHMovedContinuationBlocks.count(Printed) &&
      !EHMovedContinuationBlocks.count(From)) {
    // A range handler is already outside the try. Its last branch
    // can reach the continuation that prints right after the clause.
    const auto Place = EHClausePlaces.find(From);
    const auto *Branch =
        llvm::dyn_cast<llvm::UncondBrInst>(From->getTerminator());
    if (Place == EHClausePlaces.end() || !Branch ||
        Branch->getSuccessor(0) != Printed || Join != Printed ||
        Place->second.first->Kind != EHWrapClause::Kind::SEHExcept ||
        Place->second.first->Follower != Printed)
      return false;
  }
  const llvm::Function *Fn = From->getParent();
  auto Prints = [&](const llvm::BasicBlock &BB) {
    if (&BB != &Fn->getEntryBlock() && llvm::pred_empty(&BB))
      return false;
    return !writesNoBlock(BB) && !isPrintPassthrough(&BB) &&
           !isEHDispatchOrPad(BB) && !hasCleanupPad(BB);
  };
  // The first block after From that prints, of those Within admits.
  auto NextPrinted = [&](auto Within) -> const llvm::BasicBlock * {
    // Earlier blocks cannot print next; start at the queried position so
    // late guards do not repeatedly traverse the function's complete prefix.
    for (auto It = std::next(From->getIterator()), End = Fn->end(); It != End;
         ++It)
      if (Within(&*It) && Prints(*It))
        return &*It;
    return nullptr;
  };
  // Inside a conditional's braces only that region's blocks print, in
  // function order. At the end of a skip region a goto can follow the
  // closing brace. A different successor needs its own transfer even if
  // it is adjacent to the last block in LLVM's layout.
  if (BracedRegion.Blocks && BracedRegion.Blocks->contains(From)) {
    if (const llvm::BasicBlock *Next =
            NextPrinted([&](const llvm::BasicBlock *BB) {
              return BracedRegion.Blocks->contains(BB);
            }))
      return Next == Printed;
    if (BracedRegion.Skip && BracedRegion.Skip != Printed)
      return false;
  }
  // A clause's blocks print one after another behind its try, whatever the
  // function lays out between them, and then the statement ends.
  if (const auto Place = EHClausePlaces.find(From);
      Place != EHClausePlaces.end()) {
    const auto &[Clause, Index] = Place->second;
    for (const llvm::BasicBlock *BB : llvm::drop_begin(Clause->Body, Index + 1))
      if (Prints(*BB))
        return BB == Printed;
    return Clause->Follower == Printed;
  }
  return NextPrinted([](const llvm::BasicBlock *) { return true; }) == Printed;
}

const llvm::BasicBlock *
LLVMCWriter::elseBodyFallsIntoNext(const llvm::BasicBlock *From,
                                   const llvm::BasicBlock *Else) {
  if (!From || !Else || From == Else || !From->getParent() ||
      Else->getParent() != From->getParent())
    return nullptr;
  if (Else->getSinglePredecessor() != From)
    return nullptr;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(1) != Else)
    return nullptr;
  if (Else->isLandingPad() || isPrintPassthrough(Else) ||
      FoldedJoinArms.count(Else) || isCatchPadBlock(*Else) ||
      hasCleanupPad(*Else) ||
      llvm::isa<llvm::CatchSwitchInst>(Else->getTerminator()))
    return nullptr;
  for (const llvm::Instruction &Inst : *Else)
    if (llvm::isa<llvm::PHINode>(&Inst))
      return nullptr;
  const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Else->getTerminator());
  if (!Br || Br->getSuccessor(0) == Else)
    return nullptr;
  if (!precedesInLayout(From, Else))
    return nullptr;
  if (joinPrintsNext(From, Else))
    return nullptr;
  if (!joinPrintsNext(From, Br->getSuccessor(0)))
    return nullptr;
  return Else;
}

const llvm::BasicBlock *
LLVMCWriter::straightLineTrueArm(const llvm::BasicBlock *From,
                                 const llvm::BasicBlock *Then,
                                 bool InlineAssignArm) {
  if (!From || !Then || From == Then || !From->getParent() ||
      Then->getParent() != From->getParent())
    return nullptr;
  if (Then->getSinglePredecessor() != From)
    return nullptr;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(0) != Then)
    return nullptr;
  const llvm::BasicBlock *Pred = From;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Hops;
  while (isPrintPassthrough(Then)) {
    if (Then->isLandingPad() || FoldedJoinArms.count(Then) ||
        isCatchPadBlock(*Then) || hasCleanupPad(*Then) ||
        !Hops.insert(Then).second || Then->getSinglePredecessor() != Pred)
      return nullptr;
    const auto *HopBr = llvm::cast<llvm::UncondBrInst>(Then->getTerminator());
    if (!HopBr->getSuccessor(0) || HopBr->getSuccessor(0) == Then)
      return nullptr;
    Pred = Then;
    Then = HopBr->getSuccessor(0);
    if (!Then || Then->getParent() != From->getParent())
      return nullptr;
  }
  if (Then == From || Then->getSinglePredecessor() != Pred ||
      Then == FromBr->getSuccessor(1))
    return nullptr;
  if (Then->isLandingPad() || isPrintPassthrough(Then) ||
      FoldedJoinArms.count(Then) || isCatchPadBlock(*Then) ||
      hasCleanupPad(*Then))
    return nullptr;
  for (const llvm::Instruction &Inst : *Then)
    if (llvm::isa<llvm::PHINode>(&Inst))
      return nullptr;
  const llvm::Instruction *Term = Then->getTerminator();
  if (const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
    if (!Br->getSuccessor(0) || Br->getSuccessor(0) == Then)
      return nullptr;
  } else if (!llvm::isa<llvm::ReturnInst>(Term) &&
             !llvm::isa<llvm::UnreachableInst>(Term)) {
    return nullptr;
  }
  if (!precedesInLayout(From, Then))
    return nullptr;
  // The block that already prints next stays in place so the false edge can
  // fall into it.
  if (joinPrintsNext(From, Then))
    return nullptr;
  if (const llvm::BasicBlock *Join = straightAssignArmJoin(Then)) {
    // Callers that only ask "is this already inside the if?" still treat a
    // store arm as uninlined, so a false-skip keeps that arm outside.
    if (!InlineAssignArm)
      return nullptr;
    const llvm::BasicBlock *Else = FromBr->getSuccessor(1);
    // Both arms of an assign diamond are printed by that fold.
    if (Else && straightAssignArmJoin(Else) == Join)
      return nullptr;
    // Falling into the join would also run the other edge's statements.
    // A cursor-loop exit is past the for, so the arm still prints inside
    // the test and breaks.
    if (joinPrintsNext(From, Join) && !cursorForExitsAt(Join))
      return nullptr;
    if (Else && straightLineFalseSkip(From, Else))
      return nullptr;
  }
  return Then;
}

bool LLVMCWriter::singleEntryUncondTail(
    const llvm::BasicBlock *From, const llvm::BasicBlock *Arm,
    const llvm::BasicBlock *Edge,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Chain) {
  Chain.clear();
  if (!From || !Arm || !Edge || !From->getParent() ||
      Arm->getParent() != From->getParent() ||
      Edge->getParent() != From->getParent())
    return false;
  auto OtherEntry = [&](const llvm::BasicBlock *Join,
                        const llvm::BasicBlock *Coming) {
    if (!Join || Join == Coming)
      return false;
    for (const llvm::BasicBlock *JoinPred : llvm::predecessors(Join))
      if (JoinPred != Coming)
        return true;
    return false;
  };
  const llvm::BasicBlock *Pred = Arm;
  const llvm::BasicBlock *Cur = Edge;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
  for (int Step = 0;
       Step < ::neverd::limits::backend::
                  kLLVMCFuncWriterLLVMCWriterSingleEntryUncondTailStepLimit &&
       Cur;
       ++Step) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 4> Hops;
    while (Cur && isPrintPassthrough(Cur)) {
      if (Cur->isLandingPad() || FoldedJoinArms.count(Cur) ||
          isCatchPadBlock(*Cur) || hasCleanupPad(*Cur) ||
          !Hops.insert(Cur).second || Cur->getSinglePredecessor() != Pred)
        return false;
      const auto *Hop =
          llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
      if (!Hop || !Hop->getSuccessor(0) || Hop->getSuccessor(0) == Cur)
        return false;
      Pred = Cur;
      Cur = Hop->getSuccessor(0);
    }
    if (!Cur || Cur == Arm || Cur == From || !Seen.insert(Cur).second)
      return false;
    const llvm::BasicBlock *JoinNow = printBranchTarget(Cur);
    if (JoinNow && JoinNow != Cur && OtherEntry(JoinNow, Pred))
      return !Chain.empty();
    // Scan records a cond-region chain before print. Membership in
    // DuplicatedAssignBlocks must not hide that same chain.
    if (Cur->getSinglePredecessor() != Pred || Cur->isLandingPad() ||
        isPrintPassthrough(Cur) || FoldedJoinArms.count(Cur) ||
        isCatchPadBlock(*Cur) || hasCleanupPad(*Cur)) {
      if (!Chain.empty() && OtherEntry(printBranchTarget(Cur), Pred))
        return true;
      Chain.clear();
      return false;
    }
    for (const llvm::Instruction &Inst : *Cur)
      if (llvm::isa<llvm::PHINode>(Inst)) {
        Chain.clear();
        return false;
      }
    const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
    if (!Br || !Br->getSuccessor(0) || Br->getSuccessor(0) == Cur ||
        edgePrintsPhiCopy(Pred, Cur) ||
        edgePrintsPhiCopy(Cur, Br->getSuccessor(0))) {
      Chain.clear();
      return false;
    }
    bool Printed = false;
    for (const llvm::Instruction &Inst : *Cur) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(Inst))
        continue;
      if (instructionIsPrinted(Inst))
        Printed = true;
    }
    if (!Printed || !precedesInLayout(From, Cur)) {
      Chain.clear();
      return false;
    }
    Chain.push_back(Cur);
    const llvm::BasicBlock *Join = printBranchTarget(Br->getSuccessor(0));
    if (OtherEntry(Join, Cur))
      return true;
    Pred = Cur;
    Cur = Br->getSuccessor(0);
  }
  Chain.clear();
  return false;
}

bool LLVMCWriter::singleEntryCondRegion(
    const llvm::BasicBlock *From, const llvm::BasicBlock *Edge,
    const llvm::BasicBlock *&Region,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &TrueChain,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &FalseChain) {
  Region = nullptr;
  TrueChain.clear();
  FalseChain.clear();
  if (!From || !Edge || Edge == From || !From->getParent() ||
      Edge->getParent() != From->getParent())
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(0) != Edge)
    return false;
  const llvm::BasicBlock *Pred = From;
  const llvm::BasicBlock *Cur = Edge;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 4> Hops;
  while (Cur && isPrintPassthrough(Cur)) {
    if (!Hops.insert(Cur).second || Cur->getSinglePredecessor() != Pred)
      return false;
    const auto *Hop = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
    if (!Hop || !Hop->getSuccessor(0) || Hop->getSuccessor(0) == Cur)
      return false;
    Pred = Cur;
    Cur = Hop->getSuccessor(0);
  }
  if (!Cur || Cur->getSinglePredecessor() != Pred || Cur->isLandingPad() ||
      isCatchPadBlock(*Cur) || hasCleanupPad(*Cur) || FoldedJoinArms.count(Cur))
    return false;
  const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Cur->getTerminator());
  if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
    return false;
  for (const llvm::Instruction &Inst : *Cur)
    if (llvm::isa<llvm::PHINode>(Inst))
      return false;
  if (joinPrintsNext(From, Cur) || edgePrintsPhiCopy(Pred, Cur))
    return false;
  if (!singleEntryUncondTail(From, Cur, Br->getSuccessor(0), TrueChain) ||
      !singleEntryUncondTail(From, Cur, Br->getSuccessor(1), FalseChain))
    return false;
  const auto *TrueBr =
      llvm::dyn_cast<llvm::UncondBrInst>(TrueChain.back()->getTerminator());
  const auto *FalseBr =
      llvm::dyn_cast<llvm::UncondBrInst>(FalseChain.back()->getTerminator());
  if (!TrueBr || !FalseBr ||
      printBranchTarget(TrueBr->getSuccessor(0)) !=
          printBranchTarget(FalseBr->getSuccessor(0)))
    return false;
  // What is laid out before the branch has printed there, with a label.
  if (!precedesInLayout(From, Cur) ||
      !llvm::all_of(
          llvm::concat<const llvm::BasicBlock *>(TrueChain, FalseChain),
          [&](const llvm::BasicBlock *BB) {
            return precedesInLayout(From, BB);
          }))
    return false;
  Region = Cur;
  return true;
}

bool LLVMCWriter::cursorForLoop(const llvm::BasicBlock *Header,
                                const llvm::BasicBlock *&Latch,
                                const llvm::BasicBlock *&Exit,
                                const llvm::BasicBlock *&Body,
                                const llvm::AllocaInst *&Slot) {
  Latch = nullptr;
  Exit = nullptr;
  Body = nullptr;
  Slot = nullptr;
  if (!Header || !Header->getParent())
    return false;
  const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Header->getTerminator());
  if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
    return false;
  // This printer replaces the header with its condition expression. Keep the
  // complete block when it contains effects or materialized value producers.
  for (const llvm::Instruction &Inst : *Header)
    if (!Inst.isTerminator() && instructionIsPrinted(Inst))
      return false;
  auto ReachesBlock = [&](const llvm::BasicBlock *Start,
                          const llvm::BasicBlock *Target) {
    if (!Start || !Target)
      return false;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Work{Start};
    while (!Work.empty()) {
      const llvm::BasicBlock *Cur = Work.pop_back_val();
      if (!Cur || Cur == Header || !Seen.insert(Cur).second)
        continue;
      if (Cur == Target)
        return true;
      for (const llvm::BasicBlock *Succ : llvm::successors(Cur))
        Work.push_back(Succ);
    }
    return false;
  };
  const llvm::BasicBlock *Back = nullptr;
  int Preds = 0;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Header)) {
    ++Preds;
    bool FromLoop = false;
    for (const llvm::BasicBlock *Succ : llvm::successors(Header))
      if (ReachesBlock(Succ, Pred))
        FromLoop = true;
    if (!FromLoop)
      continue;
    if (Back)
      return false;
    Back = Pred;
  }
  if (Preds != 2 || !Back)
    return false;
  const llvm::StoreInst *CursorStore = nullptr;
  for (const llvm::Instruction &Inst : *Back) {
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
    if (!SI)
      continue;
    const auto *A = asAllocaPointer(SI->getPointerOperand());
    if (!A)
      continue;
    Slot = A;
    CursorStore = SI;
  }
  if (!Slot || !CursorStore)
    return false;
  bool LoadsSlot = false;
  for (const llvm::Instruction &Inst : *Header) {
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst);
    if (LI && asAllocaPointer(LI->getPointerOperand()) == Slot)
      LoadsSlot = true;
  }
  if (!LoadsSlot)
    return false;
  auto Reaches = [&](const llvm::Value *From, const llvm::Value *Target) {
    llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
    llvm::SmallVector<const llvm::Value *, 8> Work{From};
    while (!Work.empty()) {
      const llvm::Value *Cur = Work.pop_back_val();
      if (!Cur || !Seen.insert(Cur).second)
        continue;
      if (Cur == Target)
        return true;
      for (const llvm::User *U : Cur->users())
        Work.push_back(U);
    }
    return false;
  };
  for (const llvm::Instruction &Inst : *Back) {
    if (&Inst == CursorStore || Inst.isTerminator())
      continue;
    if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
      if (instructionIsPrinted(Inst) &&
          asAllocaPointer(SI->getPointerOperand()) != Slot)
        return false;
      continue;
    }
    if (llvm::isa<llvm::CallBase>(Inst) && !Reaches(&Inst, CursorStore))
      return false;
  }
  const bool TrueHits = ReachesBlock(Br->getSuccessor(0), Back);
  const bool FalseHits = ReachesBlock(Br->getSuccessor(1), Back);
  if (TrueHits == FalseHits)
    return false;
  Body = TrueHits ? Br->getSuccessor(0) : Br->getSuccessor(1);
  Exit = TrueHits ? Br->getSuccessor(1) : Br->getSuccessor(0);
  Latch = Back;
  return Body && Exit && Body != Latch && Exit != Latch;
}

std::string LLVMCWriter::cursorFieldIncText(const llvm::BasicBlock *BB,
                                            const llvm::Instruction *Stop) {
  if (!BB)
    return {};
  // Field peels walk address temps. Replay this block's stores so a later
  // detection pass sees the same pointer as the statement printer.
  const auto SavedLast = AllocaLastValues;
  AllocaLastValues.clear();
  std::string Field;
  for (const llvm::Instruction &Inst : *BB) {
    if (&Inst == Stop)
      break;
    if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
      if (const llvm::AllocaInst *Home =
              asAllocaPointer(SI->getPointerOperand()))
        AllocaLastValues[Home] = SI->getValueOperand();
    }
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst);
    if (!LI)
      continue;
    if (auto Acc = typedLoadAccess(*LI);
        Acc && Acc->Text.find("->") != std::string::npos) {
      Field = Acc->Text;
      continue;
    }
    if (auto Text = ValueTexts.find(LI);
        Text != ValueTexts.end() &&
        Text->second.find("->") != std::string::npos)
      Field = Text->second;
  }
  AllocaLastValues = SavedLast;
  return Field;
}

void LLVMCWriter::writeCursorFor(const llvm::BasicBlock *Header,
                                 const llvm::BasicBlock *Latch,
                                 const llvm::BasicBlock *Exit,
                                 const llvm::BasicBlock *Body,
                                 const llvm::AllocaInst *Slot, int Indent) {
  writeBlockLabel(*Header, Indent);
  const auto *Br = llvm::cast<llvm::CondBrInst>(Header->getTerminator());
  const auto SavedLast = AllocaLastValues;
  const auto SavedImm = AllocaImmediates;
  AllocaLastValues.clear();
  AllocaImmediates.clear();
  for (const llvm::Instruction &Inst : *Header) {
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
    if (!SI || SI->getParent() != Header)
      continue;
    if (const llvm::AllocaInst *Home = asAllocaPointer(SI->getPointerOperand()))
      AllocaLastValues[Home] = SI->getValueOperand();
  }
  std::string Cond = condStr(Br->getCondition());
  const llvm::StoreInst *CursorStore = nullptr;
  for (const llvm::Instruction &Inst : *Latch) {
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
    if (!SI || asAllocaPointer(SI->getPointerOperand()) != Slot)
      continue;
    CursorStore = SI;
  }
  AllocaLastValues.clear();
  for (const llvm::Instruction &Inst : *Latch) {
    if (&Inst == CursorStore)
      break;
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
    if (!SI)
      continue;
    if (const llvm::AllocaInst *Home = asAllocaPointer(SI->getPointerOperand()))
      AllocaLastValues[Home] = SI->getValueOperand();
  }
  std::string Rhs =
      CursorStore ? valueStr(CursorStore->getValueOperand()) : std::string();
  auto IncText = [](const std::string &Text) {
    return Text.find('(') != std::string::npos ||
           Text.find("->") != std::string::npos;
  };
  // A copied next-pointer load names the cursor slot. The field load that
  // produced it is earlier in the latch.
  if (CursorStore && !IncText(Rhs)) {
    if (std::string Field = cursorFieldIncText(Latch, CursorStore);
        IncText(Field))
      Rhs = std::move(Field);
    else if (std::string Walk =
                 ultimateComposedText(CursorStore->getValueOperand());
             IncText(Walk))
      Rhs = std::move(Walk);
  }
  const std::string Lhs = getName(const_cast<llvm::AllocaInst *>(Slot));
  AllocaLastValues = SavedLast;
  AllocaImmediates = SavedImm;
  const bool ExitOnTrue =
      printBranchTarget(Br->getSuccessor(0)) == printBranchTarget(Exit);
  std::string ForCond = Cond;
  if (ExitOnTrue) {
    if (Cond.size() >= 3 && Cond[0] == '!' && Cond[1] == '(' &&
        Cond.back() == ')')
      ForCond = Cond.substr(2, Cond.size() - 3);
    else if (!Cond.empty())
      ForCond = "!(" + Cond + ")";
  }
  if (ForCond.empty()) {
    for (const llvm::Instruction &Inst : *Header)
      if (!llvm::isa<llvm::AllocaInst>(Inst))
        writeInstruction(const_cast<llvm::Instruction &>(Inst), Indent);
    return;
  }
  const bool IncExpr = !Lhs.empty() && !Rhs.empty() &&
                       (Rhs.find('(') != std::string::npos ||
                        Rhs.find("->") != std::string::npos);
  emitIndent(Indent);
  if (IncExpr)
    OS << "for (; " << ForCond << "; " << Lhs << " = " << Rhs << ") {\n";
  else
    OS << "for (; " << ForCond << ";) {\n";
  writeBasicBlock(*Body, Indent + 1);
  if (!IncExpr) {
    for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Latch)) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      writeInstruction(Inst, Indent + 1);
    }
  }
  InlinedFallthroughBlocks.insert(Body);
  InlinedFallthroughBlocks.insert(Latch);
  emitIndent(Indent);
  OS << "}\n";
  writeGoto(Header, Exit, Indent, !joinPrintsNext(Header, Exit));
}

namespace {
struct CursorForContinue {
  const llvm::BasicBlock *Header = nullptr;
  const llvm::BasicBlock *Latch = nullptr;
  const llvm::BasicBlock *Step = nullptr;
  const llvm::BasicBlock *Exit = nullptr;
  int Depth = 0;
};
CursorForContinue &cursorForContinue() {
  static CursorForContinue State;
  return State;
}
} // namespace

bool LLVMCWriter::cursorCopyLatch(const llvm::BasicBlock *BB) {
  if (!BB || !BB->getParent())
    return false;
  const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
  if (!Br || !Br->getSuccessor(0) || Br->getSuccessor(0) == BB)
    return false;
  const llvm::BasicBlock *Succ = Br->getSuccessor(0);
  const llvm::BasicBlock *Pred = BB->getSinglePredecessor();
  if (!Pred)
    return false;
  // Most blocks do not copy a cursor at all. Establish that local shape
  // before walking a potentially large cyclic CFG for each candidate.
  const llvm::AllocaInst *Slot = nullptr;
  const llvm::StoreInst *Store = nullptr;
  for (const llvm::Instruction &Inst : *BB) {
    if (&Inst == Br)
      continue;
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
    if (!SI)
      continue;
    const llvm::AllocaInst *Home = asAllocaPointer(SI->getPointerOperand());
    if (!Home)
      continue;
    if (Slot)
      return false;
    Slot = Home;
    Store = SI;
  }
  if (!Slot || !Store || !llvm::isa<llvm::LoadInst>(Store->getValueOperand()))
    return false;
  bool ReadsSlot = false;
  for (const llvm::Instruction &Inst : *Succ) {
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst);
    if (LI && asAllocaPointer(LI->getPointerOperand()) == Slot) {
      ReadsSlot = true;
      break;
    }
  }
  if (!ReadsSlot)
    return false;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
  llvm::SmallVector<const llvm::BasicBlock *, 8> Work{Succ};
  while (!Work.empty()) {
    const llvm::BasicBlock *Cur = Work.pop_back_val();
    if (!Cur || !Seen.insert(Cur).second)
      continue;
    if (Cur == Pred)
      return true;
    if (Cur == BB)
      continue;
    for (const llvm::BasicBlock *Next : llvm::successors(Cur))
      Work.push_back(Next);
  }
  return false;
}

bool LLVMCWriter::splitPhiCursorLoop(const llvm::BasicBlock *Header,
                                     const llvm::BasicBlock *&Latch,
                                     const llvm::BasicBlock *&Step,
                                     const llvm::AllocaInst *&Slot) {
  Latch = nullptr;
  Step = nullptr;
  Slot = nullptr;
  if (!Header || !Header->hasNPredecessors(2))
    return false;
  const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Header->getTerminator());
  if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
    return false;
  const llvm::BasicBlock *Back = nullptr;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Header)) {
    if (cursorCopyLatch(Pred) &&
        Pred->getTerminator()->getSuccessor(0) == Header)
      Back = Pred;
  }
  if (!Back)
    return false;
  auto Reaches = [&](const llvm::BasicBlock *Start,
                     const llvm::BasicBlock *Target) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Work{Start};
    while (!Work.empty()) {
      const llvm::BasicBlock *Cur = Work.pop_back_val();
      if (!Cur || Cur == Header || !Seen.insert(Cur).second)
        continue;
      if (Cur == Target)
        return true;
      for (const llvm::BasicBlock *Succ : llvm::successors(Cur))
        Work.push_back(Succ);
    }
    return false;
  };
  if (!Reaches(Br->getSuccessor(0), Back) ||
      !Reaches(Br->getSuccessor(1), Back))
    return false;
  const llvm::AllocaInst *Found = nullptr;
  for (const llvm::Instruction &Inst : *Back) {
    const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
    if (!SI)
      continue;
    if (const llvm::AllocaInst *Home = asAllocaPointer(SI->getPointerOperand()))
      Found = Home;
  }
  const llvm::BasicBlock *NextBB = Back->getSinglePredecessor();
  if (!Found || !NextBB)
    return false;
  if (cursorFieldIncText(NextBB, nullptr).empty())
    return false;
  Latch = Back;
  Step = NextBB;
  Slot = Found;
  return true;
}

void LLVMCWriter::writeSplitPhiCursorFor(const llvm::BasicBlock *Header,
                                         const llvm::BasicBlock *Latch,
                                         const llvm::BasicBlock *Step,
                                         const llvm::AllocaInst *Slot,
                                         int Indent) {
  const std::string Inc = cursorFieldIncText(Step, nullptr);
  if (Inc.empty() || !Slot)
    return;
  const std::string Name = getName(const_cast<llvm::AllocaInst *>(Slot));
  emitIndent(Indent);
  OS << "for (; " << Name << "; " << Name << " = " << Inc << ") {\n";
  CursorForContinue &State = cursorForContinue();
  const llvm::BasicBlock *SavedHeader = State.Header;
  const llvm::BasicBlock *SavedLatch = State.Latch;
  const llvm::BasicBlock *SavedStep = State.Step;
  const llvm::BasicBlock *SavedExit = State.Exit;
  const int SavedDepth = State.Depth;
  State.Header = Header;
  State.Latch = Latch;
  State.Step = Step;
  State.Exit = nullptr;
  ++State.Depth;
  InlinedFallthroughBlocks.insert(Latch);
  InlinedFallthroughBlocks.insert(Step);
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Region;
  llvm::SmallVector<const llvm::BasicBlock *, 8> Work{Header};
  while (!Work.empty()) {
    const llvm::BasicBlock *Cur = Work.pop_back_val();
    if (!Cur || Cur == Latch || Cur == Step || !Region.insert(Cur).second)
      continue;
    for (const llvm::BasicBlock *Succ : llvm::successors(Cur))
      Work.push_back(Succ);
  }
  // A block also reached from outside the loop is the shared exit (the
  // format tail). Leave it after the for so the hit arm can branch to it.
  bool Dropped = true;
  while (Dropped) {
    Dropped = false;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Kill;
    for (const llvm::BasicBlock *BB : Region) {
      if (BB == Header)
        continue;
      for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
        if (!Pred || Pred == Header || Pred == Latch || Pred == Step ||
            Region.count(Pred))
          continue;
        Kill.push_back(BB);
        break;
      }
    }
    for (const llvm::BasicBlock *BB : Kill) {
      Region.erase(BB);
      Dropped = true;
    }
  }
  const llvm::BasicBlock *LoopExit = nullptr;
  bool SplitExit = false;
  for (const llvm::BasicBlock *BB : Region) {
    for (const llvm::BasicBlock *Succ : llvm::successors(BB)) {
      if (!Succ || Succ == Latch || Succ == Step || Region.count(Succ))
        continue;
      const llvm::BasicBlock *Target = printBranchTarget(Succ);
      if (!Target || Target == Latch || Target == Step || Region.count(Target))
        continue;
      if (!LoopExit)
        LoopExit = Target;
      else if (LoopExit != Target)
        SplitExit = true;
    }
  }
  bool ExitFollows = LoopExit && !SplitExit;
  if (ExitFollows) {
    bool SeenHeader = false;
    for (const llvm::BasicBlock &BB : *Header->getParent()) {
      if (&BB == Header) {
        SeenHeader = true;
        continue;
      }
      if (!SeenHeader)
        continue;
      if (&BB == LoopExit)
        break;
      if (Region.count(&BB) || &BB == Latch || &BB == Step ||
          isPrintPassthrough(&BB) || InlinedFallthroughBlocks.count(&BB) ||
          FoldedJoinArms.count(&BB))
        continue;
      ExitFollows = false;
      break;
    }
  }
  State.Exit = ExitFollows ? LoopExit : nullptr;
  for (const llvm::BasicBlock &BB : *Header->getParent()) {
    if (!Region.count(&BB))
      continue;
    if (&BB == Header) {
      for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Header)) {
        if (llvm::isa<llvm::AllocaInst>(&Inst))
          continue;
        writeInstruction(Inst, Indent + 1);
      }
    } else {
      writeBasicBlock(BB, Indent + 1);
    }
    InlinedFallthroughBlocks.insert(&BB);
  }
  State.Header = SavedHeader;
  State.Latch = SavedLatch;
  State.Step = SavedStep;
  State.Exit = SavedExit;
  State.Depth = SavedDepth;
  emitIndent(Indent);
  OS << "}\n";
}

bool LLVMCWriter::assignSelectElseIf(
    const llvm::BasicBlock *From, const llvm::BasicBlock *FirstArm,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Conds,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Arms,
    const llvm::BasicBlock *&Default, const llvm::BasicBlock *&Join) {
  Conds.clear();
  Arms.clear();
  Default = nullptr;
  Join = nullptr;
  auto AssignTo = [&](const llvm::BasicBlock *BB,
                      const llvm::BasicBlock *Want) {
    if (!BB || !Want || BB == Want || BB->isLandingPad() ||
        isCatchPadBlock(*BB) || hasCleanupPad(*BB))
      return false;
    const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
    if (!Br || !Br->getSuccessor(0) || Br->getSuccessor(0) == BB ||
        printBranchTarget(Br->getSuccessor(0)) != Want ||
        edgePrintsPhiCopy(BB, Br->getSuccessor(0)))
      return false;
    bool SawStore = false;
    bool Printed = false;
    for (const llvm::Instruction &Inst : *BB) {
      if (&Inst == Br)
        break;
      if (llvm::isa<llvm::PHINode>(Inst))
        return false;
      if (llvm::isa<llvm::StoreInst>(Inst)) {
        SawStore = true;
        if (instructionIsPrinted(Inst))
          Printed = true;
        continue;
      }
      if (llvm::isa<llvm::LoadInst, llvm::CastInst, llvm::GetElementPtrInst,
                    llvm::FreezeInst, llvm::BinaryOperator, llvm::CmpInst,
                    llvm::SelectInst>(Inst)) {
        if (instructionIsPrinted(Inst))
          Printed = true;
        continue;
      }
      return false;
    }
    return SawStore && Printed;
  };
  if (!From || !FirstArm || !From->getParent() ||
      FirstArm->getParent() != From->getParent())
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(0) == FromBr->getSuccessor(1))
    return false;
  const llvm::BasicBlock *Cont = printBranchTarget(FromBr->getSuccessor(0));
  const auto *FirstBr =
      llvm::dyn_cast<llvm::UncondBrInst>(FirstArm->getTerminator());
  if (!Cont || !FirstBr || !FirstBr->getSuccessor(0))
    return false;
  Join = printBranchTarget(FirstBr->getSuccessor(0));
  if (!Join || Join == FirstArm || Join == From || !AssignTo(FirstArm, Join))
    return false;
  Conds.push_back(From);
  Arms.push_back(FirstArm);
  const llvm::BasicBlock *Prev = From;
  for (int Step = 0;
       Step < ::neverd::limits::backend::
                  kLLVMCFuncWriterLLVMCWriterAssignSelectElseIfStepLimit &&
       Cont;
       ++Step) {
    if (Cont->getSinglePredecessor() != Prev || Cont->isLandingPad() ||
        isCatchPadBlock(*Cont) || hasCleanupPad(*Cont))
      return false;
    const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Cont->getTerminator());
    if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
      return false;
    if (edgePrintsPhiCopy(Cont, Br->getSuccessor(0)) ||
        edgePrintsPhiCopy(Cont, Br->getSuccessor(1)))
      return false;
    const llvm::BasicBlock *Arm =
        straightLineTrueArm(Cont, Br->getSuccessor(0), true);
    if (!Arm || !AssignTo(Arm, Join) || conditionNeedsStatements(Cont))
      return false;
    Conds.push_back(Cont);
    Arms.push_back(Arm);
    const llvm::BasicBlock *FalseT = printBranchTarget(Br->getSuccessor(1));
    if (FalseT && AssignTo(FalseT, Join) && FalseT != Arm && FalseT != Join) {
      Default = FalseT;
      return Conds.size() >= 2;
    }
    if (!FalseT || FalseT->getSinglePredecessor() != Cont)
      return false;
    Prev = Cont;
    Cont = FalseT;
  }
  return false;
}

// A later operand of && / || or an unbraced "else if" has no place to
// evaluate a materialized condition. This includes calls and inline asm,
// even if the branch is the only consumer of the result.
bool LLVMCWriter::conditionNeedsStatements(const llvm::BasicBlock *BB) {
  return llvm::any_of(*BB, [&](const llvm::Instruction &I) {
    return !I.isTerminator() && instructionIsPrinted(I);
  });
}

bool LLVMCWriter::blockOnlyFeedsBranch(const llvm::BasicBlock *BB) {
  if (!BB || !BB->getTerminator())
    return false;
  const llvm::Instruction *Term = BB->getTerminator();
  llvm::SmallPtrSet<const llvm::Instruction *, 16> Seen;
  unsigned Remaining = limits::backend::kLLVMCBranchFeedQueryWork;
  for (const llvm::Instruction &Inst : *BB) {
    if (&Inst == Term || llvm::isa<llvm::AllocaInst>(Inst))
      continue;
    std::function<bool(const llvm::Instruction *)> Feeds =
        [&](const llvm::Instruction *I) -> bool {
      if (!I || I == Term)
        return true;
      if (I->getParent() != BB)
        return false;
      if (!Seen.insert(I).second)
        return true;
      if (!Remaining)
        return false;
      --Remaining;
      if (I->use_empty())
        return !instructionIsPrinted(*I);
      for (const llvm::User *U : I->users()) {
        if (!Remaining)
          return false;
        --Remaining;
        const auto *UI = llvm::dyn_cast<llvm::Instruction>(U);
        if (!UI || !Feeds(UI))
          return false;
      }
      return true;
    };
    if (!Feeds(&Inst))
      return false;
  }
  return true;
}

bool LLVMCWriter::conditionChainElse(
    const llvm::BasicBlock *From, std::vector<const llvm::BasicBlock *> &Conds,
    const llvm::BasicBlock *&Arm, const llvm::BasicBlock *&Def,
    const llvm::BasicBlock *&Join, bool &InvertCond) {
  auto Attempt = [&](bool ContinueOnFalse) -> bool {
    Conds.clear();
    Arm = nullptr;
    Def = nullptr;
    Join = nullptr;
    InvertCond = ContinueOnFalse;
    if (!From || !From->getParent())
      return false;
    const llvm::BasicBlock *Cur = From;
    const llvm::BasicBlock *Prev = nullptr;
    const llvm::BasicBlock *Default = nullptr;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    while (
        Cur && Seen.insert(Cur).second &&
        Conds.size() <
            ::neverd::limits::backend::kLLVMCFuncWriterAttemptCondsSizeLimit) {
      // A test laid out before the first has printed there.
      if (Prev &&
          (Cur->getSinglePredecessor() != Prev || !precedesInLayout(From, Cur)))
        return false;
      if (Cur->isLandingPad() || isCatchPadBlock(*Cur) || hasCleanupPad(*Cur))
        return false;
      const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Cur->getTerminator());
      if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
        return false;
      if (!blockOnlyFeedsBranch(Cur) || (Prev && conditionNeedsStatements(Cur)))
        return false;
      const unsigned ContIdx = ContinueOnFalse ? 1 : 0;
      const unsigned DefIdx = ContinueOnFalse ? 0 : 1;
      const llvm::BasicBlock *ContEdge = Br->getSuccessor(ContIdx);
      const llvm::BasicBlock *DefT =
          printBranchTarget(Br->getSuccessor(DefIdx));
      if (!ContEdge || !DefT || DefT == ContEdge)
        return false;
      if (edgePrintsPhiCopy(Cur, Br->getSuccessor(0)) ||
          edgePrintsPhiCopy(Cur, Br->getSuccessor(1)))
        return false;
      if (!Default)
        Default = DefT;
      else if (DefT != Default)
        return false;
      Conds.push_back(Cur);
      // The arm may be the next block. These other edges go to Default.
      const llvm::BasicBlock *Body = nullptr;
      if (ContEdge->getSinglePredecessor() == Cur &&
          !ContEdge->isLandingPad() && !isPrintPassthrough(ContEdge) &&
          !FoldedJoinArms.count(ContEdge) && !isCatchPadBlock(*ContEdge) &&
          !hasCleanupPad(*ContEdge)) {
        bool Phi = false;
        bool Printed = false;
        for (const llvm::Instruction &Inst : *ContEdge) {
          if (llvm::isa<llvm::PHINode>(Inst))
            Phi = true;
          else if (!Inst.isTerminator() && instructionIsPrinted(Inst))
            Printed = true;
        }
        const auto *Out =
            llvm::dyn_cast<llvm::UncondBrInst>(ContEdge->getTerminator());
        if (!Phi && Printed && precedesInLayout(Cur, ContEdge) && Out &&
            Out->getSuccessor(0) && Out->getSuccessor(0) != ContEdge &&
            !edgePrintsPhiCopy(ContEdge, Out->getSuccessor(0)))
          Body = ContEdge;
      }
      if (Body) {
        const auto *Out = llvm::cast<llvm::UncondBrInst>(Body->getTerminator());
        Arm = Body;
        Join = printBranchTarget(Out->getSuccessor(0));
        break;
      }
      const llvm::BasicBlock *Next = printBranchTarget(ContEdge);
      if (!Next || Next == Cur ||
          !llvm::isa<llvm::CondBrInst>(Next->getTerminator()))
        return false;
      Prev = Cur;
      Cur = Next;
    }
    if (!Arm || !Default || !Join || Conds.size() < 2 || Default == Join ||
        Default == Arm || Join == Arm)
      return false;
    if (Default->isLandingPad() || isCatchPadBlock(*Default) ||
        hasCleanupPad(*Default))
      return false;
    const auto *DefBr =
        llvm::dyn_cast<llvm::UncondBrInst>(Default->getTerminator());
    if (!DefBr || printBranchTarget(DefBr->getSuccessor(0)) != Join)
      return false;
    if (edgePrintsPhiCopy(Default, DefBr->getSuccessor(0)))
      return false;
    bool DefPrints = false;
    for (const llvm::Instruction &Inst : *Default) {
      if (Inst.isTerminator())
        continue;
      if (instructionIsPrinted(Inst))
        DefPrints = true;
    }
    if (!DefPrints)
      return false;
    bool ArmPrints = false;
    for (const llvm::Instruction &Inst : *Arm) {
      if (Inst.isTerminator())
        continue;
      if (instructionIsPrinted(Inst))
        ArmPrints = true;
    }
    if (!ArmPrints)
      return false;
    auto FromChain = [&](const llvm::BasicBlock *Pred) {
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Hop;
      while (Pred && Hop.insert(Pred).second) {
        if (llvm::is_contained(Conds, Pred))
          return true;
        if (!isPrintPassthrough(Pred))
          return false;
        Pred = Pred->getSinglePredecessor();
      }
      return false;
    };
    unsigned Preds = 0;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(Default)) {
      ++Preds;
      if (!FromChain(Pred))
        return false;
    }
    if (Preds == 0)
      return false;
    if (!precedesInLayout(From, Default))
      return false;
    Def = Default;
    return true;
  };
  return Attempt(false) || Attempt(true);
}

bool LLVMCWriter::sharedAssignElse(const llvm::BasicBlock *From,
                                   const llvm::BasicBlock *Body,
                                   const llvm::BasicBlock *&Alt,
                                   const llvm::BasicBlock *&Def,
                                   const llvm::BasicBlock *&Join) {
  Alt = nullptr;
  Def = nullptr;
  Join = nullptr;
  if (!From || !Body || From == Body)
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  const auto *Inner = llvm::dyn_cast<llvm::CondBrInst>(Body->getTerminator());
  if (!FromBr || !Inner || FromBr->getSuccessor(0) == FromBr->getSuccessor(1) ||
      Inner->getSuccessor(0) == Inner->getSuccessor(1))
    return false;
  Alt = straightLineFalseSkip(Body, Inner->getSuccessor(1));
  if (!Alt)
    return false;
  Def = printBranchTarget(Inner->getSuccessor(0));
  if (!Def || Def == Alt || Def == Body || Def == From ||
      Def != printBranchTarget(FromBr->getSuccessor(0)))
    return false;
  auto AssignJoin =
      [&](const llvm::BasicBlock *Arm) -> const llvm::BasicBlock * {
    if (!Arm || Arm->isLandingPad() || isCatchPadBlock(*Arm) ||
        hasCleanupPad(*Arm))
      return nullptr;
    const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Arm->getTerminator());
    if (!Br || !Br->getSuccessor(0) || Br->getSuccessor(0) == Arm)
      return nullptr;
    bool SawStore = false;
    bool Printed = false;
    for (const llvm::Instruction &Inst : *Arm) {
      if (&Inst == Arm->getTerminator())
        break;
      if (llvm::isa<llvm::PHINode>(Inst))
        return nullptr;
      if (llvm::isa<llvm::StoreInst>(Inst)) {
        SawStore = true;
        if (instructionIsPrinted(Inst))
          Printed = true;
        continue;
      }
      if (llvm::isa<llvm::LoadInst, llvm::CastInst, llvm::GetElementPtrInst,
                    llvm::FreezeInst, llvm::BinaryOperator, llvm::CmpInst,
                    llvm::SelectInst>(Inst)) {
        if (instructionIsPrinted(Inst))
          Printed = true;
        continue;
      }
      return nullptr;
    }
    if (!SawStore || !Printed)
      return nullptr;
    return Br->getSuccessor(0);
  };
  const llvm::BasicBlock *DefJoin = AssignJoin(Def);
  const llvm::BasicBlock *AltJoin = AssignJoin(Alt);
  if (!DefJoin || DefJoin != AltJoin)
    return false;
  auto UsesBlock = [](const llvm::BasicBlock *Arm,
                      const llvm::BasicBlock *Home) {
    if (!Arm || !Home)
      return false;
    for (const llvm::Instruction &Inst : *Arm)
      for (const llvm::Use &Op : Inst.operands()) {
        const auto *Origin = llvm::dyn_cast<llvm::Instruction>(Op.get());
        if (Origin && Origin->getParent() == Home)
          return true;
      }
    return false;
  };
  if (UsesBlock(Def, Body) || UsesBlock(Def, Alt))
    return false;
  if (edgePrintsPhiCopy(From, FromBr->getSuccessor(0)) ||
      edgePrintsPhiCopy(Body, Inner->getSuccessor(0)) ||
      edgePrintsPhiCopy(Body, Inner->getSuccessor(1)) ||
      edgePrintsPhiCopy(Def, DefJoin) || edgePrintsPhiCopy(Alt, AltJoin))
    return false;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Origins;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
  llvm::SmallVector<const llvm::BasicBlock *, 8> Work;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Def))
    Work.push_back(Pred);
  while (!Work.empty()) {
    const llvm::BasicBlock *Cur = Work.pop_back_val();
    if (!Cur || !Seen.insert(Cur).second)
      continue;
    if (Cur == From || Cur == Body) {
      Origins.insert(Cur);
      continue;
    }
    const auto *Hop = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
    bool Call = false;
    if (Hop) {
      for (const llvm::Instruction &Inst : *Cur)
        if (llvm::isa<llvm::CallBase>(Inst)) {
          Call = true;
          break;
        }
    }
    if (Hop && !Call) {
      bool Any = false;
      for (const llvm::BasicBlock *Pred : llvm::predecessors(Cur)) {
        Any = true;
        Work.push_back(Pred);
      }
      if (!Any)
        Origins.insert(Cur);
      continue;
    }
    Origins.insert(Cur);
  }
  if (Origins.size() != 2 || !Origins.count(From) || !Origins.count(Body))
    return false;
  Join = DefJoin;
  return true;
}

const llvm::BasicBlock *
LLVMCWriter::straightLineFalseSkip(const llvm::BasicBlock *From,
                                   const llvm::BasicBlock *Else) {
  if (!From || !Else || From == Else || !From->getParent() ||
      Else->getParent() != From->getParent())
    return nullptr;
  if (Else->getSinglePredecessor() != From)
    return nullptr;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(1) != Else)
    return nullptr;
  const llvm::BasicBlock *Then = FromBr->getSuccessor(0);
  if (!Then || Then == Else)
    return nullptr;
  // An empty branch is not printed. The body is the block it falls into
  // when that block has no other entry.
  const llvm::BasicBlock *Pred = From;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Hops;
  while (isPrintPassthrough(Else)) {
    if (!Hops.insert(Else).second || Else->getSinglePredecessor() != Pred)
      return nullptr;
    const auto *Hop = llvm::cast<llvm::UncondBrInst>(Else->getTerminator());
    Pred = Else;
    Else = Hop->getSuccessor(0);
    if (!Else || Else == Pred)
      return nullptr;
  }
  if (Else->getSinglePredecessor() != Pred)
    return nullptr;
  if (Else->isLandingPad() || FoldedJoinArms.count(Else) ||
      isCatchPadBlock(*Else) || hasCleanupPad(*Else) ||
      llvm::isa<llvm::CatchSwitchInst>(Else->getTerminator()))
    return nullptr;
  for (const llvm::Instruction &Inst : *Else)
    if (llvm::isa<llvm::PHINode>(&Inst))
      return nullptr;
  const llvm::Instruction *Term = Else->getTerminator();
  const auto *InnerBr = llvm::dyn_cast<llvm::CondBrInst>(Term);
  if (const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
    if (!Br->getSuccessor(0) || Br->getSuccessor(0) == Else)
      return nullptr;
  } else if (InnerBr) {
    if (InnerBr->getSuccessor(0) == InnerBr->getSuccessor(1))
      return nullptr;
  } else if (!llvm::isa<llvm::ReturnInst>(Term)) {
    return nullptr;
  }
  if (!precedesInLayout(From, Else))
    return nullptr;
  // A nested branch whose false edge is this skip target still belongs
  // inside the inverted if. Its straight true arm is not the next block.
  if (InnerBr &&
      printBranchTarget(InnerBr->getSuccessor(1)) == printBranchTarget(Then)) {
    // A condition-only successor is one conjunction, not a nested if.
    if (andRejoinTest(From, Else))
      return nullptr;
    const llvm::BasicBlock *Arm = InnerBr->getSuccessor(0);
    if (!straightLineTrueArm(Else, Arm) || !joinPrintsNext(From, Else))
      return nullptr;
    if (edgePrintsPhiCopy(From, Else) || edgePrintsPhiCopy(From, Then) ||
        edgePrintsPhiCopy(Else, Arm) ||
        edgePrintsPhiCopy(Else, InnerBr->getSuccessor(1)))
      return nullptr;
    if (straightLineTrueArm(From, Then))
      return nullptr;
    FoldedJoinArms.insert(Else);
    FoldedJoinArms.insert(Arm);
    const bool NextIsThen = joinPrintsNext(From, Then);
    FoldedJoinArms.erase(Else);
    FoldedJoinArms.erase(Arm);
    if (!NextIsThen)
      return nullptr;
    return Else;
  }
  // This body is already a skip of the same target. Print it inside.
  if (InnerBr &&
      printBranchTarget(InnerBr->getSuccessor(0)) == printBranchTarget(Then) &&
      straightLineFalseSkip(Else, InnerBr->getSuccessor(1)) &&
      !andRejoinTest(From, Else) && joinPrintsNext(From, Else) &&
      !edgePrintsPhiCopy(From, Else) && !edgePrintsPhiCopy(From, Then) &&
      !edgePrintsPhiCopy(Else, InnerBr->getSuccessor(0)) &&
      !edgePrintsPhiCopy(Else, InnerBr->getSuccessor(1)) &&
      !straightLineTrueArm(From, Then))
    return Else;
  // Work, then an unconditional branch into a skip of this same target.
  if (const auto *Bridge = llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
    const llvm::BasicBlock *Check = Bridge->getSuccessor(0);
    const auto *CheckBr =
        Check ? llvm::dyn_cast<llvm::CondBrInst>(Check->getTerminator())
              : nullptr;
    if (Check && CheckBr && Check->getSinglePredecessor() == Else &&
        !Check->isLandingPad() && !isCatchPadBlock(*Check) &&
        !hasCleanupPad(*Check) && !isPrintPassthrough(Check) &&
        printBranchTarget(CheckBr->getSuccessor(0)) ==
            printBranchTarget(Then) &&
        straightLineFalseSkip(Check, CheckBr->getSuccessor(1)) &&
        joinPrintsNext(From, Else) && joinPrintsNext(Else, Check) &&
        !edgePrintsPhiCopy(From, Else) && !edgePrintsPhiCopy(From, Then) &&
        !edgePrintsPhiCopy(Else, Check) &&
        !edgePrintsPhiCopy(Check, CheckBr->getSuccessor(0)) &&
        !edgePrintsPhiCopy(Check, CheckBr->getSuccessor(1)) &&
        !straightLineTrueArm(From, Then)) {
      const llvm::BasicBlock *Arm = CheckBr->getSuccessor(1);
      FoldedJoinArms.insert(Else);
      FoldedJoinArms.insert(Check);
      FoldedJoinArms.insert(Arm);
      const llvm::BasicBlock *Want = printBranchTarget(Then);
      bool NextIsThen = false;
      for (const auto &BB : llvm::make_range(std::next(From->getIterator()),
                                             From->getParent()->end())) {
        if (FoldedJoinArms.count(&BB) || InlinedFallthroughBlocks.count(&BB))
          continue;
        if (&BB != &From->getParent()->getEntryBlock() && llvm::pred_empty(&BB))
          continue;
        if (isPrintPassthrough(&BB) || isCatchPadBlock(BB) ||
            hasCleanupPad(BB) ||
            llvm::isa<llvm::CatchSwitchInst>(BB.getTerminator()))
          continue;
        NextIsThen = &BB == Want || printBranchTarget(&BB) == Want;
        break;
      }
      FoldedJoinArms.erase(Else);
      FoldedJoinArms.erase(Check);
      FoldedJoinArms.erase(Arm);
      if (NextIsThen)
        return Else;
    }
  }
  // The false body is the next printed block and the true target is the
  // block after that, so inverting the condition lets the target fall through.
  if (!joinPrintsNext(From, Else) || !joinPrintsNext(Else, Then))
    return nullptr;
  if (edgePrintsPhiCopy(From, Else) || edgePrintsPhiCopy(From, Then))
    return nullptr;
  // A straight true arm is already printed inside the original if.
  // Both store arms of an assign diamond are printed by that fold.
  if (straightLineTrueArm(From, Then))
    return nullptr;
  const llvm::BasicBlock *ElseJoin = straightAssignArmJoin(Else);
  if (ElseJoin && ElseJoin == straightAssignArmJoin(Then))
    return nullptr;
  return Else;
}

bool LLVMCWriter::sameTargetReleaseRegion(
    const llvm::BasicBlock *From, const llvm::BasicBlock *Else,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Region,
    const llvm::BasicBlock *&Join) {
  Region.clear();
  Join = nullptr;
  if (!From || !Else || From == Else || !From->getParent() ||
      Else->getParent() != From->getParent())
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(1) != Else ||
      FromBr->getSuccessor(0) == Else)
    return false;
  const llvm::BasicBlock *Then = FromBr->getSuccessor(0);
  if (!Then || edgePrintsPhiCopy(From, Then) || edgePrintsPhiCopy(From, Else))
    return false;
  Join = printBranchTarget(Then);
  if (!Join || Join == From || Join == Else ||
      Join->getParent() != From->getParent())
    return false;
  if (!joinPrintsNext(From, Else) || straightLineFalseSkip(From, Else) ||
      straightLineTrueArm(From, Then) || andRejoinTest(From, Else))
    return false;
  if (InlinedFallthroughBlocks.count(Else) || FoldedJoinArms.count(Else) ||
      ConditionChainBodies.count(Else) || DuplicatedAssignBlocks.count(Else))
    return false;

  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> In;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work{Else};
  while (!Work.empty()) {
    const llvm::BasicBlock *Cur = Work.pop_back_val();
    if (!Cur || Cur == From || Cur == Join || In.count(Cur))
      continue;
    if (isPrintPassthrough(Cur) && printBranchTarget(Cur) == Join)
      continue;
    // A block laid out before the test has printed there.
    if (In.size() >= 24 || Cur->getParent() != From->getParent() ||
        !precedesInLayout(From, Cur))
      return false;
    if (Cur->isLandingPad() || isCatchPadBlock(*Cur) || hasCleanupPad(*Cur))
      return false;
    const llvm::Instruction *Term = Cur->getTerminator();
    if (!Term || (!llvm::isa<llvm::UncondBrInst>(Term) &&
                  !llvm::isa<llvm::CondBrInst>(Term)))
      return false;
    if (InlinedFallthroughBlocks.count(Cur) || FoldedJoinArms.count(Cur) ||
        ConditionChainBodies.count(Cur) || DuplicatedAssignBlocks.count(Cur))
      return false;
    for (const llvm::Instruction &Inst : *Cur)
      if (llvm::isa<llvm::PHINode>(Inst))
        return false;
    In.insert(Cur);
    for (const llvm::BasicBlock *Succ : llvm::successors(Cur)) {
      if (!Succ || Succ == From)
        return false;
      if (Succ == Join || printBranchTarget(Succ) == Join)
        continue;
      Work.push_back(Succ);
    }
  }
  if (!In.count(Else))
    return false;

  auto PredOk = [&](const llvm::BasicBlock *Pred) {
    if (!Pred)
      return false;
    if (Pred == From || In.count(Pred))
      return true;
    if (!isPrintPassthrough(Pred) || printBranchTarget(Pred) == Join)
      return false;
    bool Any = false;
    for (const llvm::BasicBlock *Hop : llvm::predecessors(Pred)) {
      Any = true;
      if (Hop != From && !In.count(Hop))
        return false;
    }
    return Any;
  };
  for (const llvm::BasicBlock *BB : In) {
    bool Any = false;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
      Any = true;
      if (!PredOk(Pred))
        return false;
    }
    if (!Any)
      return false;
  }
  auto IsSkipPath = [&](const llvm::BasicBlock *Pred) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    const llvm::BasicBlock *Cur = Pred;
    while (Cur && Seen.insert(Cur).second) {
      if (Cur == From)
        return true;
      if (In.count(Cur) || !isPrintPassthrough(Cur))
        return false;
      Cur = Cur->getSinglePredecessor();
    }
    return false;
  };
  bool SharedTail = false;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Join)) {
    if (In.count(Pred) || IsSkipPath(Pred))
      continue;
    SharedTail = true;
    break;
  }
  if (!SharedTail)
    return false;

  const llvm::BasicBlock *Exit = nullptr;
  for (const llvm::BasicBlock *BB : In) {
    if (isPrintPassthrough(BB))
      continue;
    for (const llvm::BasicBlock *Succ : llvm::successors(BB)) {
      if (Succ != Join && printBranchTarget(Succ) != Join)
        continue;
      const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
      if (!Br || printBranchTarget(Br->getSuccessor(0)) != Join)
        return false;
      if (Exit && Exit != BB)
        return false;
      Exit = BB;
    }
  }
  if (!Exit)
    return false;
  const llvm::BasicBlock *LastPrinted = nullptr;
  for (const llvm::BasicBlock &BB : *From->getParent()) {
    if (!In.count(&BB) || isPrintPassthrough(&BB))
      continue;
    LastPrinted = &BB;
  }
  if (LastPrinted != Exit)
    return false;
  for (const llvm::BasicBlock *BB : In)
    Region.push_back(BB);
  return true;
}

bool LLVMCWriter::exclusiveSkipElseIf(
    const llvm::BasicBlock *From,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Headers,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Arms,
    llvm::SmallVectorImpl<char> &ArmOnTrue, const llvm::BasicBlock *&Tail,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Owned,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &FlatConds,
    llvm::SmallVectorImpl<char> &FlatTaken,
    llvm::SmallVectorImpl<unsigned> &FlatCounts,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Elided) {
  Headers.clear();
  Arms.clear();
  ArmOnTrue.clear();
  Owned.clear();
  FlatConds.clear();
  FlatTaken.clear();
  FlatCounts.clear();
  Elided.clear();
  Tail = nullptr;
  if (!From || !From->getParent())
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(0) == FromBr->getSuccessor(1))
    return false;

  auto BadBlock = [&](const llvm::BasicBlock *BB) {
    if (!BB || BB->isLandingPad() || isCatchPadBlock(*BB) || hasCleanupPad(*BB))
      return true;
    const llvm::Instruction *Term = BB->getTerminator();
    if (!Term || llvm::isa<llvm::CatchSwitchInst>(Term) ||
        llvm::isa<llvm::SwitchInst, llvm::InvokeInst, llvm::IndirectBrInst,
                  llvm::CallBrInst, llvm::ResumeInst, llvm::CatchReturnInst,
                  llvm::CleanupReturnInst>(Term))
      return true;
    for (const llvm::Instruction &Inst : *BB)
      if (llvm::isa<llvm::PHINode>(Inst))
        return true;
    return false;
  };
  auto ReturnExit = [](const llvm::BasicBlock *BB) {
    if (!BB || !BB->getTerminator())
      return false;
    return llvm::isa<llvm::ReturnInst>(BB->getTerminator()) ||
           llvm::isa<llvm::UnreachableInst>(BB->getTerminator());
  };
  auto PrintedCall = [&](const llvm::BasicBlock *BB) {
    if (!BB)
      return false;
    for (const llvm::Instruction &Inst : *BB) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
      if (!Call || Call->isInlineAsm() || !instructionIsPrinted(Inst))
        continue;
      if (const llvm::Function *Callee = Call->getCalledFunction())
        if (Callee->isIntrinsic())
          continue;
      return true;
    }
    return false;
  };
  auto DirectShared = [&](const llvm::BasicBlock *Header,
                          const llvm::BasicBlock *Edge,
                          llvm::SmallVectorImpl<const llvm::BasicBlock *> &Hops)
      -> const llvm::BasicBlock * {
    Hops.clear();
    if (!Header || !Edge || edgePrintsPhiCopy(Header, Edge))
      return nullptr;
    const llvm::BasicBlock *Pred = Header;
    const llvm::BasicBlock *Cur = Edge;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    while (Cur && isPrintPassthrough(Cur) &&
           Cur->getSinglePredecessor() == Pred && Seen.insert(Cur).second) {
      Hops.push_back(Cur);
      Pred = Cur;
      const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
      if (!Br)
        return nullptr;
      Cur = Br->getSuccessor(0);
    }
    if (!Cur || Cur == Header || Cur->getSinglePredecessor() ||
        edgePrintsPhiCopy(Pred, Cur) || !PrintedCall(Cur))
      return nullptr;
    return Cur;
  };

  struct ArmInfo {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Blocks;
    llvm::SmallVector<const llvm::BasicBlock *, 4> Hops;
    llvm::SmallVector<const llvm::BasicBlock *, 4> Exits;
    const llvm::BasicBlock *Start = nullptr;
  };
  auto CollectArm = [&](const llvm::BasicBlock *Header,
                        const llvm::BasicBlock *Edge, ArmInfo &Arm,
                        const llvm::BasicBlock *LayoutLimit) -> bool {
    Arm = {};
    if (!Header || !Edge || edgePrintsPhiCopy(Header, Edge) || BadBlock(Edge))
      return false;
    const llvm::BasicBlock *Pred = Header;
    const llvm::BasicBlock *Start = Edge;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> HopSeen;
    while (isPrintPassthrough(Start) && Start->getSinglePredecessor() == Pred &&
           HopSeen.insert(Start).second) {
      Arm.Hops.push_back(Start);
      Pred = Start;
      const auto *Br =
          llvm::dyn_cast<llvm::UncondBrInst>(Start->getTerminator());
      if (!Br)
        return false;
      Start = Br->getSuccessor(0);
      if (!Start || Start == Pred)
        return false;
    }
    if (!Start || Start == Header || Start->getSinglePredecessor() != Pred ||
        BadBlock(Start))
      return false;
    Arm.Start = Start;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 32> In;
    if (In.size() >=
            ::neverd::limits::backend::
                kLLVMCFuncWriterLLVMCWriterExclusiveSkipElseIfCollectArmInSizeLimit ||
        BadBlock(Start))
      return false;
    In.insert(Start);
    bool Grew = true;
    while (Grew) {
      Grew = false;
      llvm::SmallVector<const llvm::BasicBlock *, 32> Cands;
      for (const llvm::BasicBlock *BB : In) {
        const llvm::Instruction *Term = BB->getTerminator();
        if (!Term || llvm::isa<llvm::ReturnInst>(Term) ||
            llvm::isa<llvm::UnreachableInst>(Term))
          continue;
        if (!llvm::isa<llvm::UncondBrInst>(Term) &&
            !llvm::isa<llvm::CondBrInst>(Term))
          return false;
        for (const llvm::BasicBlock *Succ : llvm::successors(BB)) {
          if (!Succ || edgePrintsPhiCopy(BB, Succ))
            return false;
          if (!In.count(Succ))
            Cands.push_back(Succ);
        }
      }
      for (const llvm::BasicBlock *Cand : Cands) {
        if (In.count(Cand))
          continue;
        if (isPrintPassthrough(Cand)) {
          const auto *HopBr =
              llvm::dyn_cast<llvm::UncondBrInst>(Cand->getTerminator());
          const llvm::BasicBlock *Dest =
              HopBr ? HopBr->getSuccessor(0) : nullptr;
          bool Shared = false;
          if (Dest) {
            for (const llvm::BasicBlock *Pred : llvm::predecessors(Dest)) {
              if (Pred == Cand || In.count(Pred) || Pred == Header)
                continue;
              Shared = true;
              break;
            }
          }
          if (Shared)
            continue;
        }
        bool Any = false;
        bool Ok = true;
        for (const llvm::BasicBlock *Pred : llvm::predecessors(Cand)) {
          Any = true;
          if (Pred == Header || In.count(Pred))
            continue;
          if (isPrintPassthrough(Pred)) {
            const llvm::BasicBlock *Origin = Pred;
            llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
            while (Origin && isPrintPassthrough(Origin) &&
                   Seen.insert(Origin).second) {
              const llvm::BasicBlock *Prev = Origin->getSinglePredecessor();
              if (!Prev)
                break;
              Origin = Prev;
            }
            if (Origin == Header || In.count(Origin))
              continue;
          }
          Ok = false;
          break;
        }
        if (Any && Ok) {
          if (In.size() >=
                  ::neverd::limits::backend::
                      kLLVMCFuncWriterLLVMCWriterExclusiveSkipElseIfCollectArmInSizeLimit ||
              BadBlock(Cand))
            return false;
          if (InlinedFallthroughBlocks.count(Cand))
            continue;
          if (LayoutLimit && !precedesInLayout(Cand, LayoutLimit))
            continue;
          In.insert(Cand);
          Grew = true;
        }
      }
    }
    bool Pulled = true;
    while (Pulled) {
      Pulled = false;
      llvm::SmallVector<const llvm::BasicBlock *, 16> Extra;
      for (const llvm::BasicBlock *BB : In) {
        const llvm::Instruction *Term = BB->getTerminator();
        if (!Term || llvm::isa<llvm::ReturnInst>(Term) ||
            llvm::isa<llvm::UnreachableInst>(Term))
          continue;
        for (const llvm::BasicBlock *Succ : llvm::successors(BB)) {
          if (!Succ || In.count(Succ) || BadBlock(Succ))
            continue;
          bool Any = false;
          bool Ok = true;
          for (const llvm::BasicBlock *Pred : llvm::predecessors(Succ)) {
            Any = true;
            const llvm::BasicBlock *Origin = Pred;
            llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
            while (Origin && !In.count(Origin) && isPrintPassthrough(Origin) &&
                   Origin->getSinglePredecessor() && Seen.insert(Origin).second)
              Origin = Origin->getSinglePredecessor();
            if (In.count(Origin) || Origin == Header)
              continue;
            Ok = false;
            break;
          }
          if (Any && Ok &&
              (!LayoutLimit || precedesInLayout(Succ, LayoutLimit)))
            Extra.push_back(Succ);
        }
      }
      for (const llvm::BasicBlock *BB : Extra) {
        if (In.count(BB) ||
            In.size() >=
                ::neverd::limits::backend::
                    kLLVMCFuncWriterLLVMCWriterExclusiveSkipElseIfCollectArmInSizeLimit)
          continue;
        In.insert(BB);
        Pulled = true;
      }
    }
    {
      llvm::DenseMap<const llvm::BasicBlock *, int> Color;
      std::function<bool(const llvm::BasicBlock *)> Cyclic =
          [&](const llvm::BasicBlock *BB) {
            Color[BB] = 1;
            const llvm::Instruction *Term = BB->getTerminator();
            if (Term && !llvm::isa<llvm::ReturnInst>(Term) &&
                !llvm::isa<llvm::UnreachableInst>(Term)) {
              for (const llvm::BasicBlock *Succ : llvm::successors(BB)) {
                if (!In.count(Succ))
                  continue;
                const int Seen = Color.lookup(Succ);
                if (Seen == 1 || (Seen == 0 && Cyclic(Succ)))
                  return true;
              }
            }
            Color[BB] = 2;
            return false;
          };
      for (const llvm::BasicBlock *BB : In)
        if (Color.lookup(BB) == 0 && Cyclic(BB))
          return false;
    }
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> HopSet(Arm.Hops.begin(),
                                                          Arm.Hops.end());
    auto PredOk = [&](const llvm::BasicBlock *BB) {
      bool Any = false;
      for (const llvm::BasicBlock *PredBB : llvm::predecessors(BB)) {
        Any = true;
        if (PredBB == Header || In.count(PredBB) || HopSet.count(PredBB))
          continue;
        if (isPrintPassthrough(PredBB)) {
          const llvm::BasicBlock *Origin = PredBB;
          llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
          while (Origin && isPrintPassthrough(Origin) &&
                 Seen.insert(Origin).second) {
            const llvm::BasicBlock *Prev = Origin->getSinglePredecessor();
            if (!Prev)
              break;
            Origin = Prev;
          }
          if (Origin == Header || In.count(Origin) || HopSet.count(Origin))
            continue;
        }
        return false;
      }
      return Any;
    };
    bool Changed = true;
    while (Changed) {
      Changed = false;
      llvm::SmallVector<const llvm::BasicBlock *, 32> Drop;
      for (const llvm::BasicBlock *BB : In)
        if (!PredOk(BB))
          Drop.push_back(BB);
      for (const llvm::BasicBlock *BB : Drop) {
        In.erase(BB);
        Changed = true;
      }
      if (!In.count(Start))
        return false;
      llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Reach;
      llvm::SmallVector<const llvm::BasicBlock *, 32> Left{Start};
      while (!Left.empty()) {
        const llvm::BasicBlock *Cur = Left.pop_back_val();
        if (!Cur || !In.count(Cur) || !Reach.insert(Cur).second)
          continue;
        for (const llvm::BasicBlock *Succ : llvm::successors(Cur))
          if (In.count(Succ))
            Left.push_back(Succ);
      }
      if (Reach.size() != In.size()) {
        In = std::move(Reach);
        Changed = true;
      }
    }
    if (!In.count(Start))
      return false;
    if (LayoutLimit) {
      llvm::SmallVector<const llvm::BasicBlock *, 16> Drop;
      for (const llvm::BasicBlock *BB : In)
        if (!precedesInLayout(Header, BB) || !precedesInLayout(BB, LayoutLimit))
          Drop.push_back(BB);
      for (const llvm::BasicBlock *BB : Drop)
        In.erase(BB);
      if (!In.count(Start))
        return false;
    }
    bool SawCall = false;
    for (const llvm::BasicBlock *BB : In)
      if (PrintedCall(BB))
        SawCall = true;
    if (!SawCall)
      return false;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 4> ExitSet;
    for (const llvm::BasicBlock *BB : In) {
      const llvm::Instruction *Term = BB->getTerminator();
      if (!Term || llvm::isa<llvm::ReturnInst>(Term) ||
          llvm::isa<llvm::UnreachableInst>(Term))
        continue;
      for (const llvm::BasicBlock *Succ : llvm::successors(BB)) {
        if (!Succ || In.count(Succ))
          continue;
        const llvm::BasicBlock *PredBB = BB;
        const llvm::BasicBlock *Cur = Succ;
        llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
        while (Cur && !In.count(Cur) && isPrintPassthrough(Cur) &&
               Cur->getSinglePredecessor() == PredBB &&
               Seen.insert(Cur).second) {
          PredBB = Cur;
          const auto *Br =
              llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
          if (!Br)
            break;
          Cur = Br->getSuccessor(0);
        }
        if (!Cur || In.count(Cur))
          continue;
        ExitSet.insert(Cur);
      }
    }
    if (ExitSet.empty()) {
      bool SawLeave = false;
      for (const llvm::BasicBlock *BB : In) {
        const llvm::Instruction *Term = BB->getTerminator();
        if (llvm::isa<llvm::ReturnInst>(Term) ||
            llvm::isa<llvm::UnreachableInst>(Term))
          SawLeave = true;
      }
      if (!SawLeave)
        return false;
    }
    Arm.Blocks = std::move(In);
    for (const llvm::BasicBlock *Exit : ExitSet)
      Arm.Exits.push_back(Exit);
    return true;
  };
  auto ExitsOk = [&](const ArmInfo &Arm, const llvm::BasicBlock *Want) {
    if (!Want)
      return false;
    for (const llvm::BasicBlock *Exit : Arm.Exits)
      if (Exit != Want && !ReturnExit(Exit))
        return false;
    return true;
  };
  auto LayoutOk = [&](const llvm::BasicBlock *Header, const ArmInfo &Arm,
                      const llvm::BasicBlock *Limit) {
    if (!Limit || !precedesInLayout(Header, Limit))
      return false;
    for (const llvm::BasicBlock *BB : Arm.Hops)
      if (!precedesInLayout(Header, BB) || !precedesInLayout(BB, Limit))
        return false;
    for (const llvm::BasicBlock *BB : Arm.Blocks)
      if (!precedesInLayout(Header, BB) || !precedesInLayout(BB, Limit))
        return false;
    return true;
  };

  struct Chain {
    llvm::SmallVector<const llvm::BasicBlock *, 4> Headers;
    llvm::SmallVector<const llvm::BasicBlock *, 4> Arms;
    llvm::SmallVector<char, 4> ArmOnTrue;
    llvm::SmallVector<const llvm::BasicBlock *, 64> Owned;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Elided;
    llvm::SmallVector<const llvm::BasicBlock *, 8> FlatConds;
    llvm::SmallVector<char, 8> FlatTaken;
    llvm::SmallVector<unsigned, 4> FlatCounts;
    const llvm::BasicBlock *Tail = nullptr;
    bool AndChain = false;
  };
  std::function<bool(const llvm::BasicBlock *, int, Chain, Chain &)> Walk;
  Walk = [&](const llvm::BasicBlock *Cur, int Depth, Chain St,
             Chain &Out) -> bool {
    if (!Cur ||
        Depth >=
            ::neverd::limits::backend::
                kLLVMCFuncWriterLLVMCWriterExclusiveSkipElseIfWalkDepthLimit ||
        BadBlock(Cur))
      return false;
    const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Cur->getTerminator());
    if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
      return false;
    if (edgePrintsPhiCopy(Cur, Br->getSuccessor(0)) ||
        edgePrintsPhiCopy(Cur, Br->getSuccessor(1)))
      return false;
    for (const llvm::BasicBlock *Header : St.Headers)
      if (Header == Cur)
        return false;
    const llvm::BasicBlock *TrueEdge = Br->getSuccessor(0);
    const llvm::BasicBlock *FalseEdge = Br->getSuccessor(1);
    llvm::SmallVector<const llvm::BasicBlock *, 4> TrueHops;
    llvm::SmallVector<const llvm::BasicBlock *, 4> FalseHops;
    const llvm::BasicBlock *TrueTail = DirectShared(Cur, TrueEdge, TrueHops);
    const llvm::BasicBlock *FalseTail = DirectShared(Cur, FalseEdge, FalseHops);

    auto AddOwned = [](Chain &Next, const ArmInfo &Arm,
                       llvm::ArrayRef<const llvm::BasicBlock *> Extra) {
      auto Push = [&](const llvm::BasicBlock *BB) {
        if (!BB || BB == Next.Tail)
          return;
        if (llvm::is_contained(Next.Owned, BB) ||
            llvm::is_contained(Next.Headers, BB))
          return;
        Next.Owned.push_back(BB);
      };
      for (const llvm::BasicBlock *BB : Arm.Blocks)
        Push(BB);
      for (const llvm::BasicBlock *BB : Arm.Hops)
        Push(BB);
      for (const llvm::BasicBlock *BB : Extra)
        Push(BB);
    };
    auto TryLast = [&](bool ArmTrue, const llvm::BasicBlock *Direct,
                       llvm::ArrayRef<const llvm::BasicBlock *> DirectHops,
                       const llvm::BasicBlock *ArmEdge) -> bool {
      if (!Direct)
        return false;
      if (St.Tail && St.Tail != Direct)
        return false;
      ArmInfo Arm;
      if (!CollectArm(Cur, ArmEdge, Arm, nullptr) || !Arm.Start)
        return false;
      if (!LayoutOk(Cur, Arm, Direct))
        return false;
      Chain Next = St;
      if (!Next.Tail)
        Next.Tail = Direct;
      if (!ExitsOk(Arm, Next.Tail))
        return false;
      if (Cur != From)
        Next.Owned.push_back(Cur);
      Next.Headers.push_back(Cur);
      Next.Arms.push_back(Arm.Start);
      Next.ArmOnTrue.push_back(ArmTrue ? 1 : 0);
      AddOwned(Next, Arm, DirectHops);
      if (llvm::is_contained(Next.Owned, Next.Tail))
        return false;
      Out = std::move(Next);
      return true;
    };
    if (TryLast(true, FalseTail, FalseHops, TrueEdge) ||
        TryLast(false, TrueTail, TrueHops, FalseEdge))
      return true;

    auto TryCont = [&](bool ArmTrue, const llvm::BasicBlock *ArmEdge,
                       const llvm::BasicBlock *ContEdge) -> bool {
      if (DirectShared(Cur, ContEdge, ArmTrue ? FalseHops : TrueHops))
        return false;
      const llvm::BasicBlock *NextHeader = ContEdge;
      llvm::SmallVector<const llvm::BasicBlock *, 4> Hops;
      const llvm::BasicBlock *Pred = Cur;
      const llvm::BasicBlock *Hop = ContEdge;
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
      while (Hop && isPrintPassthrough(Hop) &&
             Hop->getSinglePredecessor() == Pred && Seen.insert(Hop).second) {
        Hops.push_back(Hop);
        Pred = Hop;
        const auto *HopBr =
            llvm::dyn_cast<llvm::UncondBrInst>(Hop->getTerminator());
        if (!HopBr)
          return false;
        Hop = HopBr->getSuccessor(0);
      }
      NextHeader = Hop;
      if (!NextHeader || NextHeader == Cur ||
          NextHeader->getSinglePredecessor() != Pred ||
          !llvm::isa<llvm::CondBrInst>(NextHeader->getTerminator()) ||
          BadBlock(NextHeader))
        return false;
      ArmInfo Arm;
      if (!CollectArm(Cur, ArmEdge, Arm, nullptr) || !Arm.Start ||
          Arm.Blocks.count(NextHeader))
        return false;
      if (!LayoutOk(Cur, Arm, NextHeader))
        return false;
      const llvm::BasicBlock *Fall = nullptr;
      for (const llvm::BasicBlock *Exit : Arm.Exits) {
        if (ReturnExit(Exit))
          continue;
        if (Fall && Fall != Exit)
          return false;
        Fall = Exit;
      }
      Chain Next = St;
      if (Fall) {
        if (Next.Tail && Next.Tail != Fall)
          return false;
        if (!Next.Tail)
          Next.Tail = Fall;
        if (!PrintedCall(Next.Tail))
          return false;
      }
      if (Next.Tail && !ExitsOk(Arm, Next.Tail) && Fall)
        return false;
      if (Cur != From)
        Next.Owned.push_back(Cur);
      Next.Headers.push_back(Cur);
      Next.Arms.push_back(Arm.Start);
      Next.ArmOnTrue.push_back(ArmTrue ? 1 : 0);
      AddOwned(Next, Arm, Hops);
      Chain Child;
      if (!Walk(NextHeader, Depth + 1, Next, Child))
        return false;
      Out = std::move(Child);
      return true;
    };
    return TryCont(true, TrueEdge, FalseEdge) ||
           TryCont(false, FalseEdge, TrueEdge);
  };

  auto StraightReturn =
      [&](const llvm::BasicBlock *Start,
          llvm::SmallVectorImpl<const llvm::BasicBlock *> &ChainOut) {
        ChainOut.clear();
        const llvm::BasicBlock *Cur = Start;
        llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
        while (Cur &&
               ChainOut.size() <
                   ::neverd::limits::backend::
                       kLLVMCFuncWriterStraightReturnChainOutSizeLimit &&
               Seen.insert(Cur).second) {
          if (BadBlock(Cur) && Cur != Start)
            return false;
          ChainOut.push_back(Cur);
          const llvm::Instruction *Term = Cur->getTerminator();
          if (!Term)
            return false;
          if (llvm::isa<llvm::ReturnInst>(Term) ||
              llvm::isa<llvm::UnreachableInst>(Term))
            return true;
          const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Term);
          if (!Br || !Br->getSuccessor(0) || Br->getSuccessor(0) == Cur)
            return false;
          Cur = Br->getSuccessor(0);
        }
        return false;
      };
  auto ResolveShared =
      [&](const llvm::BasicBlock *Header, const llvm::BasicBlock *Edge,
          llvm::SmallVectorImpl<const llvm::BasicBlock *> &Hops)
      -> const llvm::BasicBlock * {
    Hops.clear();
    if (!Header || !Edge || edgePrintsPhiCopy(Header, Edge))
      return nullptr;
    const llvm::BasicBlock *Pred = Header;
    const llvm::BasicBlock *Cur = Edge;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    while (Cur && isPrintPassthrough(Cur) &&
           Cur->getSinglePredecessor() == Pred && Seen.insert(Cur).second) {
      Hops.push_back(Cur);
      Pred = Cur;
      const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
      if (!Br)
        return nullptr;
      Cur = Br->getSuccessor(0);
    }
    return Cur;
  };

  Chain Done;
  bool AndOk = false;
  {
    const llvm::BasicBlock *Cursor = From;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> SeenClause;
    while (
        Done.Headers.size() <
            ::neverd::limits::backend::
                kLLVMCFuncWriterLLVMCWriterExclusiveSkipElseIfDoneHeadersSizeLimit &&
        Cursor && SeenClause.insert(Cursor).second) {
      llvm::SmallVector<const llvm::BasicBlock *, 4> Conds;
      llvm::SmallVector<char, 4> Taken;
      llvm::SmallVector<const llvm::BasicBlock *, 4> Hops;
      const llvm::BasicBlock *Miss = nullptr;
      const llvm::BasicBlock *ArmEdge = nullptr;
      const llvm::BasicBlock *Cur = Cursor;
      bool ClauseOk = true;
      while (
          Conds.size() <
              ::neverd::limits::backend::
                  kLLVMCFuncWriterLLVMCWriterExclusiveSkipElseIfCondsSizeLimit &&
          Cur) {
        const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Cur->getTerminator());
        if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1) ||
            BadBlock(Cur) || edgePrintsPhiCopy(Cur, Br->getSuccessor(0)) ||
            edgePrintsPhiCopy(Cur, Br->getSuccessor(1))) {
          ClauseOk = false;
          break;
        }
        llvm::SmallVector<const llvm::BasicBlock *, 4> TrueHops;
        llvm::SmallVector<const llvm::BasicBlock *, 4> FalseHops;
        const llvm::BasicBlock *TrueDest =
            ResolveShared(Cur, Br->getSuccessor(0), TrueHops);
        const llvm::BasicBlock *FalseDest =
            ResolveShared(Cur, Br->getSuccessor(1), FalseHops);
        auto Private = [&](const llvm::BasicBlock *Header,
                           const llvm::BasicBlock *Dest,
                           const llvm::SmallVector<const llvm::BasicBlock *, 4>
                               &EdgeHops) {
          if (!Header || !Dest)
            return false;
          const llvm::BasicBlock *Pred =
              EdgeHops.empty() ? Header : EdgeHops.back();
          return Dest->getSinglePredecessor() == Pred;
        };
        const bool TrueShared = TrueDest && !TrueDest->getSinglePredecessor();
        const bool FalseShared =
            FalseDest && !FalseDest->getSinglePredecessor();
        const llvm::BasicBlock *Share = nullptr;
        const llvm::BasicBlock *Priv = nullptr;
        bool TakenTrue = false;
        const llvm::SmallVector<const llvm::BasicBlock *, 4> *ShareHops =
            nullptr;
        if (TrueShared && Private(Cur, FalseDest, FalseHops) && !FalseShared) {
          Share = TrueDest;
          Priv = FalseDest;
          ShareHops = &TrueHops;
        } else if (FalseShared && Private(Cur, TrueDest, TrueHops) &&
                   !TrueShared) {
          Share = FalseDest;
          Priv = TrueDest;
          TakenTrue = true;
          ShareHops = &FalseHops;
        } else {
          ClauseOk = false;
          break;
        }
        if (Miss && Share != Miss) {
          ArmEdge = Cur;
          break;
        }
        Miss = Share;
        Conds.push_back(Cur);
        Taken.push_back(TakenTrue ? 1 : 0);
        if (ShareHops)
          Hops.append(*ShareHops);
        bool Extend = false;
        if (Priv && llvm::isa<llvm::CondBrInst>(Priv->getTerminator()) &&
            !BadBlock(Priv)) {
          const auto *PrivBr =
              llvm::cast<llvm::CondBrInst>(Priv->getTerminator());
          llvm::SmallVector<const llvm::BasicBlock *, 4> HopA;
          llvm::SmallVector<const llvm::BasicBlock *, 4> HopB;
          const llvm::BasicBlock *DestA =
              ResolveShared(Priv, PrivBr->getSuccessor(0), HopA);
          const llvm::BasicBlock *DestB =
              ResolveShared(Priv, PrivBr->getSuccessor(1), HopB);
          const bool AShare = DestA && !DestA->getSinglePredecessor();
          const bool BShare = DestB && !DestB->getSinglePredecessor();
          if ((AShare && DestA == Miss && Private(Priv, DestB, HopB)) ||
              (BShare && DestB == Miss && Private(Priv, DestA, HopA)))
            Extend = !conditionNeedsStatements(Priv);
        }
        if (!Extend) {
          ArmEdge = Priv;
          break;
        }
        Cur = Priv;
      }
      if (!ClauseOk || !Miss || !ArmEdge || Conds.empty() || ArmEdge == Miss)
        break;
      const llvm::BasicBlock *ArmHeader = Conds.back();
      ArmInfo Arm;
      if (ArmEdge == ArmHeader ||
          !CollectArm(ArmHeader == ArmEdge ? Conds.back() : ArmHeader, ArmEdge,
                      Arm, Miss) ||
          !Arm.Start) {
        // ArmEdge is the private successor of the last consumed cond.
        if (Conds.back() == ArmEdge ||
            !CollectArm(Conds.back(), ArmEdge, Arm, Miss) || !Arm.Start)
          break;
      }
      const llvm::BasicBlock *Fall = nullptr;
      bool ExitOk = true;
      llvm::SmallVector<const llvm::BasicBlock *, 4> ReturnExits;
      for (const llvm::BasicBlock *Exit : Arm.Exits) {
        llvm::SmallVector<const llvm::BasicBlock *, 4> RetChain;
        if (StraightReturn(Exit, RetChain)) {
          ReturnExits.push_back(Exit);
          continue;
        }
        if (Fall && Fall != Exit) {
          ExitOk = false;
          break;
        }
        Fall = Exit;
      }
      if (!ExitOk || !Fall)
        break;
      const bool Last = Fall == Miss;
      if (!Last && (!llvm::isa<llvm::CondBrInst>(Miss->getTerminator()) ||
                    BadBlock(Miss)))
        break;
      const llvm::BasicBlock *Limit = Last ? Fall : Miss;
      if (!LayoutOk(Conds.back(), Arm, Limit) ||
          !precedesInLayout(Conds.front(), Limit))
        break;
      if (Arm.Blocks.count(Miss) ||
          Arm.Blocks.count(Fall) && Fall != Miss && Arm.Blocks.count(Fall))
        break;
      if (!Last && !precedesInLayout(Arm.Start, Miss))
        break;
      if (Done.Tail && Done.Tail != Fall)
        break;
      Done.Tail = Fall;
      Done.Headers.push_back(Conds.front());
      Done.Arms.push_back(Arm.Start);
      Done.ArmOnTrue.push_back(Taken.front());
      Done.FlatCounts.push_back(static_cast<unsigned>(Conds.size()));
      Done.FlatConds.append(Conds.begin(), Conds.end());
      Done.FlatTaken.append(Taken.begin(), Taken.end());
      auto PushOwned = [&](const llvm::BasicBlock *BB) {
        if (!BB || BB == From || BB == Done.Tail ||
            llvm::is_contained(Done.Owned, BB) ||
            llvm::is_contained(Done.Headers, BB))
          return;
        Done.Owned.push_back(BB);
      };
      for (const llvm::BasicBlock *BB : Conds)
        PushOwned(BB);
      for (const llvm::BasicBlock *BB : Hops)
        PushOwned(BB);
      for (const llvm::BasicBlock *BB : Arm.Blocks)
        PushOwned(BB);
      for (const llvm::BasicBlock *BB : Arm.Hops)
        PushOwned(BB);
      for (const llvm::BasicBlock *Exit : ReturnExits) {
        if (!llvm::is_contained(Done.Elided, Exit) && Exit != Done.Tail)
          Done.Elided.push_back(Exit);
      }
      Done.AndChain = true;
      if (Last)
        break;
      Cursor = Miss;
    }
    bool Wide = false;
    for (unsigned Count : Done.FlatCounts)
      if (Count >= 2)
        Wide = true;
    if (Done.AndChain && Wide && Done.Tail) {
      llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Have(Done.Owned.begin(),
                                                           Done.Owned.end());
      for (const llvm::BasicBlock *Header : Done.Headers)
        Have.insert(Header);
      Have.insert(From);
      llvm::SmallVector<const llvm::BasicBlock *, 4> Keep;
      for (const llvm::BasicBlock *Exit : Done.Elided) {
        if (!Exit || Exit == Done.Tail)
          continue;
        bool Ok = true;
        bool Any = false;
        for (const llvm::BasicBlock *Pred : llvm::predecessors(Exit)) {
          Any = true;
          const llvm::BasicBlock *Origin = Pred;
          llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
          while (Origin && isPrintPassthrough(Origin) &&
                 Seen.insert(Origin).second) {
            const llvm::BasicBlock *Prev = Origin->getSinglePredecessor();
            if (!Prev)
              break;
            Origin = Prev;
          }
          if (!Have.count(Origin) && !Have.count(Pred)) {
            Ok = false;
            break;
          }
        }
        if (Ok && Any)
          Keep.push_back(Exit);
      }
      Done.Elided = std::move(Keep);
    }
    AndOk = Done.AndChain && Wide && Done.Headers.size() >= 2 && Done.Tail &&
            PrintedCall(Done.Tail) && Done.Headers.front() == From;
    if (!AndOk)
      Done = Chain{};
  }
  if (!AndOk && !Walk(From, 0, Chain{}, Done))
    return false;
  if (!Done.AndChain) {
    Done.FlatConds.append(Done.Headers.begin(), Done.Headers.end());
    Done.FlatTaken.append(Done.ArmOnTrue.begin(), Done.ArmOnTrue.end());
    Done.FlatCounts.assign(Done.Headers.size(), 1u);
  }
  if (Done.Headers.size() < 2 || !Done.Tail || !PrintedCall(Done.Tail) ||
      Done.Headers.size() != Done.Arms.size() ||
      Done.Headers.size() != Done.ArmOnTrue.size())
    return false;
  if (Done.Headers.front() != From ||
      llvm::is_contained(Done.Owned, Done.Tail) ||
      llvm::is_contained(Done.Owned, From))
    return false;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> OwnedSet(Done.Owned.begin(),
                                                           Done.Owned.end());
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> HeaderSet(Done.Headers.begin(),
                                                           Done.Headers.end());
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> ElidedSet(Done.Elided.begin(),
                                                           Done.Elided.end());
  if (!Done.AndChain) {
    for (size_t I = 0; I < Done.Headers.size(); ++I) {
      const bool OnTrue = Done.ArmOnTrue[I] != 0;
      const auto *Br =
          llvm::cast<llvm::CondBrInst>(Done.Headers[I]->getTerminator());
      ArmInfo Arm;
      if (!CollectArm(Done.Headers[I], Br->getSuccessor(OnTrue ? 0 : 1), Arm,
                      nullptr) ||
          Arm.Start != Done.Arms[I] || !ExitsOk(Arm, Done.Tail))
        return false;
      const llvm::BasicBlock *Limit =
          I + 1 < Done.Headers.size() ? Done.Headers[I + 1] : Done.Tail;
      if (!LayoutOk(Done.Headers[I], Arm, Limit))
        return false;
    }
  }
  auto OriginOf = [&](const llvm::BasicBlock *BB) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    const llvm::BasicBlock *Cur = BB;
    while (Cur && isPrintPassthrough(Cur) && Seen.insert(Cur).second) {
      const llvm::BasicBlock *Prev = Cur->getSinglePredecessor();
      if (!Prev)
        break;
      Cur = Prev;
    }
    return Cur;
  };
  for (const llvm::BasicBlock *BB : Done.Owned) {
    bool Any = false;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
      Any = true;
      const llvm::BasicBlock *Origin = OriginOf(Pred);
      if (Origin == From || HeaderSet.count(Origin) || OwnedSet.count(Origin) ||
          HeaderSet.count(Pred) || OwnedSet.count(Pred))
        continue;
      return false;
    }
    if (!Any)
      return false;
  }
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Done.Tail)) {
    const llvm::BasicBlock *Origin = OriginOf(Pred);
    if (Origin == From || HeaderSet.count(Origin) || OwnedSet.count(Origin) ||
        HeaderSet.count(Pred) || OwnedSet.count(Pred))
      continue;
    return false;
  }
  for (const auto &BB : llvm::make_range(std::next(From->getIterator()),
                                         From->getParent()->end())) {
    if (OwnedSet.count(&BB) || HeaderSet.count(&BB) || ElidedSet.count(&BB) ||
        isPrintPassthrough(&BB) || InlinedFallthroughBlocks.count(&BB) ||
        FoldedJoinArms.count(&BB) || ConditionChainBodies.count(&BB) ||
        DuplicatedAssignBlocks.count(&BB))
      continue;
    if (&BB != &From->getParent()->getEntryBlock() && llvm::pred_empty(&BB))
      continue;
    if (isCatchPadBlock(BB) || hasCleanupPad(BB) ||
        llvm::isa<llvm::CatchSwitchInst>(BB.getTerminator()))
      continue;
    if (&BB != Done.Tail)
      return false;
    break;
  }
  Headers.append(Done.Headers.begin(), Done.Headers.end());
  Arms.append(Done.Arms.begin(), Done.Arms.end());
  ArmOnTrue.append(Done.ArmOnTrue.begin(), Done.ArmOnTrue.end());
  Owned.append(Done.Owned.begin(), Done.Owned.end());
  FlatConds.append(Done.FlatConds.begin(), Done.FlatConds.end());
  FlatTaken.append(Done.FlatTaken.begin(), Done.FlatTaken.end());
  FlatCounts.append(Done.FlatCounts.begin(), Done.FlatCounts.end());
  Elided.append(Done.Elided.begin(), Done.Elided.end());
  Tail = Done.Tail;
  return true;
}

bool LLVMCWriter::privateJoinElseIf(
    const llvm::BasicBlock *From,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Conds,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &TrueEdges,
    const llvm::BasicBlock *&ElseEdge, const llvm::BasicBlock *&Join,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Skip) {
  Conds.clear();
  TrueEdges.clear();
  Skip.clear();
  ElseEdge = nullptr;
  Join = nullptr;
  if (!From || !From->getParent())
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(0) == FromBr->getSuccessor(1))
    return false;
  if (!joinPrintsNext(From, FromBr->getSuccessor(1)))
    return false;

  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Owned;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Exits;
  const llvm::BasicBlock *JoinCand = nullptr;
  const llvm::BasicBlock *Cur = From;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> SeenHead;

  auto Claim = [&](const llvm::BasicBlock *BB) {
    if (!BB || BB == JoinCand)
      return false;
    // Scan records tails before print. Membership in those sets is not an
    // outside entry.
    if (BB->isLandingPad() || isCatchPadBlock(*BB) || hasCleanupPad(*BB))
      return false;
    Owned.insert(BB);
    return true;
  };
  auto HasPrintedCall = [&](llvm::ArrayRef<const llvm::BasicBlock *> Blocks) {
    for (const llvm::BasicBlock *BB : Blocks) {
      for (const llvm::Instruction &Inst : *BB) {
        const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
        if (Call && !Call->isInlineAsm() && instructionIsPrinted(Inst))
          return true;
      }
    }
    return false;
  };
  auto AsArm = [&](const llvm::BasicBlock *Header, const llvm::BasicBlock *Edge,
                   const llvm::BasicBlock *&OutJoin) {
    OutJoin = nullptr;
    if (!Header || !Edge || edgePrintsPhiCopy(Header, Edge))
      return false;
    llvm::SmallVector<const llvm::BasicBlock *, 4> Blocks;
    llvm::SmallVector<const llvm::BasicBlock *, 4> Chain;
    if (singleEntryUncondTail(Header, Header, Edge, Chain)) {
      const auto *Br =
          llvm::dyn_cast<llvm::UncondBrInst>(Chain.back()->getTerminator());
      if (!Br)
        return false;
      OutJoin = printBranchTarget(Br->getSuccessor(0));
      Blocks.append(Chain.begin(), Chain.end());
      Exits.insert(Chain.back());
    } else {
      const auto *HBr =
          llvm::dyn_cast<llvm::CondBrInst>(Header->getTerminator());
      const llvm::BasicBlock *Region = nullptr;
      llvm::SmallVector<const llvm::BasicBlock *, 4> TrueChain;
      llvm::SmallVector<const llvm::BasicBlock *, 4> FalseChain;
      if (!HBr || HBr->getSuccessor(0) != Edge ||
          !singleEntryCondRegion(Header, Edge, Region, TrueChain, FalseChain))
        return false;
      const auto *TrueBr =
          llvm::dyn_cast<llvm::UncondBrInst>(TrueChain.back()->getTerminator());
      const auto *FalseBr = llvm::dyn_cast<llvm::UncondBrInst>(
          FalseChain.back()->getTerminator());
      if (!TrueBr || !FalseBr)
        return false;
      OutJoin = printBranchTarget(TrueBr->getSuccessor(0));
      if (!OutJoin || OutJoin != printBranchTarget(FalseBr->getSuccessor(0)))
        return false;
      Blocks.push_back(Region);
      Blocks.append(TrueChain.begin(), TrueChain.end());
      Blocks.append(FalseChain.begin(), FalseChain.end());
      Exits.insert(TrueChain.back());
      Exits.insert(FalseChain.back());
    }
    if (!OutJoin || !HasPrintedCall(Blocks))
      return false;
    for (const llvm::BasicBlock *BB : Blocks)
      if (!Claim(BB))
        return false;
    return true;
  };

  for (int Step = 0;
       Step < ::neverd::limits::backend::
                  kLLVMCFuncWriterLLVMCWriterPrivateJoinElseIfStepLimit &&
       Cur;
       ++Step) {
    if (!SeenHead.insert(Cur).second)
      return false;
    const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Cur->getTerminator());
    if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
      return false;
    if (edgePrintsPhiCopy(Cur, Br->getSuccessor(0)) ||
        edgePrintsPhiCopy(Cur, Br->getSuccessor(1)))
      return false;
    const llvm::BasicBlock *TrueJoin = nullptr;
    const llvm::BasicBlock *FalseJoin = nullptr;
    const bool TrueArm = AsArm(Cur, Br->getSuccessor(0), TrueJoin);
    const bool FalseArm = AsArm(Cur, Br->getSuccessor(1), FalseJoin);
    if (TrueArm && FalseArm) {
      if (TrueJoin != FalseJoin || (JoinCand && JoinCand != TrueJoin))
        return false;
      JoinCand = TrueJoin;
      Conds.push_back(Cur);
      TrueEdges.push_back(Br->getSuccessor(0));
      ElseEdge = Br->getSuccessor(1);
      if (Cur != From && !Claim(Cur))
        return false;
      break;
    }
    if (!TrueArm || FalseArm || (JoinCand && JoinCand != TrueJoin))
      return false;
    JoinCand = TrueJoin;
    Conds.push_back(Cur);
    TrueEdges.push_back(Br->getSuccessor(0));
    if (Cur != From && !Claim(Cur))
      return false;
    const llvm::BasicBlock *Next = printBranchTarget(Br->getSuccessor(1));
    if (!Next || Next == Cur || Next == JoinCand ||
        !llvm::isa<llvm::CondBrInst>(Next->getTerminator()))
      return false;
    // Another way to the next test, such as a loop's, needs it at its place.
    const llvm::BasicBlock *Way = Cur;
    for (const llvm::BasicBlock *Hop = Br->getSuccessor(1);
         Hop && Hop->getSinglePredecessor() == Way && Way != Next;
         Hop = Hop->getSingleSuccessor())
      Way = Hop;
    if (Way != Next)
      return false;
    if (!Claim(Next) ||
        (Next != Br->getSuccessor(1) && !Claim(Br->getSuccessor(1))))
      return false;
    Cur = Next;
  }
  if (!JoinCand || !ElseEdge || Conds.empty())
    return false;
  if (Conds.size() < 2) {
    // One header folds only when its true edge is already a conditional
    // region. A plain arm stays with the existing if.
    const llvm::BasicBlock *Region = nullptr;
    llvm::SmallVector<const llvm::BasicBlock *, 4> TrueChain;
    llvm::SmallVector<const llvm::BasicBlock *, 4> FalseChain;
    if (!singleEntryCondRegion(From, TrueEdges[0], Region, TrueChain,
                               FalseChain))
      return false;
  }
  Join = JoinCand;
  if (Owned.count(Join))
    return false;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Join)) {
    if (Exits.count(Pred) || Owned.count(Pred))
      continue;
    if (isPrintPassthrough(Pred)) {
      bool Any = false;
      bool Ok = true;
      for (const llvm::BasicBlock *Hop : llvm::predecessors(Pred)) {
        Any = true;
        if (!Owned.count(Hop) && !Exits.count(Hop))
          Ok = false;
      }
      if (Ok && Any)
        continue;
    }
    return false;
  }
  for (const llvm::BasicBlock *BB : Owned)
    if (BB != From)
      Skip.push_back(BB);
  return !Skip.empty();
}

bool LLVMCWriter::regionBeforeSkipTarget(
    const llvm::BasicBlock *From, const llvm::BasicBlock *Else,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Region,
    const llvm::BasicBlock *&SkipTarget) {
  Region.clear();
  SkipTarget = nullptr;
  if (!From || !Else || !From->getParent() ||
      Else->getParent() != From->getParent())
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(1) != Else ||
      FromBr->getSuccessor(0) == Else)
    return false;
  if (edgePrintsPhiCopy(From, Else))
    return false;
  SkipTarget = printBranchTarget(FromBr->getSuccessor(0));
  if (!SkipTarget || SkipTarget == Else || SkipTarget == From ||
      edgePrintsPhiCopy(From, FromBr->getSuccessor(0)))
    return false;
  // A pure skip that the or-chain already inlined is not the printed body.
  // Follow it only when the header reaches the skip through a passthrough
  // and the skip itself is not the shared assign those skips jump to.
  const llvm::BasicBlock *RegionStart = Else;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> SkipChain;
  bool SkipAssigns = false;
  if (const auto *SkipBr =
          llvm::dyn_cast<llvm::UncondBrInst>(SkipTarget->getTerminator())) {
    for (const llvm::Instruction &Inst : *SkipTarget) {
      if (&Inst == SkipBr)
        break;
      if (llvm::isa<llvm::StoreInst>(Inst) && instructionIsPrinted(Inst))
        SkipAssigns = true;
    }
  }
  const bool ThroughHop =
      isPrintPassthrough(FromBr->getSuccessor(0)) && !SkipAssigns;
  while (
      ThroughHop && RegionStart &&
      InlinedFallthroughBlocks.count(RegionStart) &&
      SkipChain.size() <
          ::neverd::limits::backend::
              kLLVMCFuncWriterLLVMCWriterRegionBeforeSkipTargetSkipChainSizeLimit) {
    const auto *ChainBr =
        llvm::dyn_cast<llvm::CondBrInst>(RegionStart->getTerminator());
    if (!ChainBr || printBranchTarget(ChainBr->getSuccessor(0)) != SkipTarget ||
        edgePrintsPhiCopy(RegionStart, ChainBr->getSuccessor(0)) ||
        edgePrintsPhiCopy(RegionStart, ChainBr->getSuccessor(1)))
      break;
    SkipChain.insert(RegionStart);
    RegionStart = ChainBr->getSuccessor(1);
  }
  if (!RegionStart || RegionStart == SkipTarget || RegionStart == From ||
      !joinPrintsNext(From, RegionStart) ||
      edgePrintsPhiCopy(From, RegionStart) ||
      !precedesInLayout(RegionStart, SkipTarget))
    return false;
  {
    // A true edge that is already a conditional region is printed by that
    // fold. Treating it as the later skip drops its arms.
    const llvm::BasicBlock *RegionBlock = nullptr;
    llvm::SmallVector<const llvm::BasicBlock *, 4> TrueChain;
    llvm::SmallVector<const llvm::BasicBlock *, 4> FalseChain;
    if (singleEntryCondRegion(From, FromBr->getSuccessor(0), RegionBlock,
                              TrueChain, FalseChain))
      return false;
  }
  // The header's edge to the skip may be a print passthrough, and the
  // false-edge region may take another passthrough to that same skip.
  // A successor that also has an entry from outside the region stays
  // outside, so a shared block is not pulled into this test.
  auto PassthroughOrigin =
      [&](const llvm::BasicBlock *Pred) -> const llvm::BasicBlock * {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    const llvm::BasicBlock *Cur = Pred;
    while (Cur && isPrintPassthrough(Cur) && Seen.insert(Cur).second) {
      const llvm::BasicBlock *Prev = Cur->getSinglePredecessor();
      if (!Prev)
        return nullptr;
      Cur = Prev;
    }
    return Cur;
  };
  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> In;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work{RegionStart};
  while (!Work.empty()) {
    const llvm::BasicBlock *Cur = Work.pop_back_val();
    if (!Cur || Cur == SkipTarget || Cur == From || In.count(Cur) ||
        SkipChain.count(Cur))
      continue;
    // This region is printed in function layout, starting at RegionStart.
    // An earlier target has already been printed or would precede the region's
    // entry. Moving it here duplicates labels and can execute the wrong block.
    if (Cur != RegionStart && !precedesInLayout(RegionStart, Cur))
      return false;
    if (!isPrintPassthrough(Cur) && !precedesInLayout(From, Cur))
      return false;
    // An empty hop, or a single-entry block with real instructions, may be
    // laid out after the shared exit and still fall into a block before it.
    const bool LateFromRegion = !precedesInLayout(Cur, SkipTarget) &&
                                Cur->getSinglePredecessor() &&
                                In.count(Cur->getSinglePredecessor());
    const bool LateFallthrough = LateFromRegion && isPrintPassthrough(Cur);
    const bool LateBody = LateFromRegion && !isPrintPassthrough(Cur) &&
                          llvm::isa<llvm::UncondBrInst>(Cur->getTerminator());
    const bool LateCond = LateFromRegion && !isPrintPassthrough(Cur) &&
                          llvm::isa<llvm::CondBrInst>(Cur->getTerminator());
    const bool LateUnreachable =
        LateFromRegion && Cur->getTerminator() &&
        llvm::isa<llvm::UnreachableInst>(Cur->getTerminator());
    if (In.size() >=
        ::neverd::limits::backend::
            kLLVMCFuncWriterLLVMCWriterRegionBeforeSkipTargetInSizeLimit)
      return false;
    if (!precedesInLayout(Cur, SkipTarget) && !LateFallthrough && !LateBody &&
        !LateCond && !LateUnreachable)
      continue;
    if (Cur->isLandingPad() || isCatchPadBlock(*Cur) || hasCleanupPad(*Cur))
      return false;
    const llvm::Instruction *Term = Cur->getTerminator();
    if (!Term ||
        llvm::isa<llvm::SwitchInst, llvm::InvokeInst, llvm::IndirectBrInst,
                  llvm::CallBrInst, llvm::ResumeInst, llvm::CatchReturnInst,
                  llvm::CleanupReturnInst>(Term))
      return false;
    In.insert(Cur);
    for (const llvm::BasicBlock *Succ : llvm::successors(Cur)) {
      if (!Succ || Succ == From)
        return false;
      if (Succ == SkipTarget || printBranchTarget(Succ) == SkipTarget ||
          SkipChain.count(Succ))
        continue;
      if (!precedesInLayout(Succ, SkipTarget)) {
        const bool HopOk =
            Cur == RegionStart && Succ->getSinglePredecessor() == Cur &&
            !edgePrintsPhiCopy(Cur, Succ) && !Succ->isLandingPad() &&
            !isCatchPadBlock(*Succ) && !hasCleanupPad(*Succ);
        const auto *HopBr =
            llvm::dyn_cast<llvm::UncondBrInst>(Succ->getTerminator());
        const llvm::BasicBlock *HopSucc =
            HopBr ? HopBr->getSuccessor(0) : nullptr;
        const bool HopTargetOk = HopSucc && precedesInLayout(Cur, HopSucc) &&
                                 precedesInLayout(HopSucc, SkipTarget) &&
                                 HopSucc != From &&
                                 !edgePrintsPhiCopy(Succ, HopSucc);
        if (HopOk && HopTargetOk &&
            ((isPrintPassthrough(Succ) && joinPrintsNext(Cur, Succ)) ||
             (!isPrintPassthrough(Succ) && joinPrintsNext(Cur, HopSucc))))
          Work.push_back(Succ);
        else if (HopOk && !HopBr) {
          const auto *CondHop =
              llvm::dyn_cast<llvm::CondBrInst>(Succ->getTerminator());
          if (CondHop && !edgePrintsPhiCopy(Succ, CondHop->getSuccessor(0)) &&
              !edgePrintsPhiCopy(Succ, CondHop->getSuccessor(1))) {
            const llvm::BasicBlock *TrueT =
                printBranchTarget(CondHop->getSuccessor(0));
            const llvm::BasicBlock *FalseT =
                printBranchTarget(CondHop->getSuccessor(1));
            const llvm::BasicBlock *WorkEdge = nullptr;
            if (TrueT == SkipTarget && FalseT &&
                precedesInLayout(FalseT, SkipTarget))
              WorkEdge = FalseT;
            else if (FalseT == SkipTarget && TrueT &&
                     precedesInLayout(TrueT, SkipTarget))
              WorkEdge = TrueT;
            const auto *WorkBr = WorkEdge ? llvm::dyn_cast<llvm::UncondBrInst>(
                                                WorkEdge->getTerminator())
                                          : nullptr;
            if (WorkEdge && WorkEdge->getSinglePredecessor() == Succ &&
                joinPrintsNext(Cur, WorkEdge) && WorkBr &&
                printBranchTarget(WorkBr->getSuccessor(0)) == SkipTarget &&
                !edgePrintsPhiCopy(Succ, WorkEdge) &&
                !edgePrintsPhiCopy(WorkEdge, WorkBr->getSuccessor(0)))
              Work.push_back(Succ);
          }
        }
        // A division check or its trap may be laid out after the shared
        // exit and still belong to this test. A block that falls into a
        // different successor would make the exit check reject the region.
        if (Succ->getSinglePredecessor() == Cur) {
          const llvm::Instruction *SuccTerm = Succ->getTerminator();
          bool Keep = SuccTerm && llvm::isa<llvm::UnreachableInst>(SuccTerm);
          if (!Keep && SuccTerm) {
            bool AnySucc = false;
            bool Leaves = false;
            for (const llvm::BasicBlock *Next : llvm::successors(Succ)) {
              if (!Next)
                continue;
              AnySucc = true;
              if (Next == SkipTarget || printBranchTarget(Next) == SkipTarget ||
                  precedesInLayout(Next, SkipTarget))
                continue;
              const llvm::Instruction *NextTerm = Next->getTerminator();
              if (NextTerm && llvm::isa<llvm::UnreachableInst>(NextTerm))
                continue;
              Leaves = true;
            }
            Keep = AnySucc && !Leaves;
          }
          if (Keep)
            Work.push_back(Succ);
        }
        continue;
      }
      Work.push_back(Succ);
    }
  }
  auto RegionPredOk = [&](const llvm::BasicBlock *Pred) {
    const llvm::BasicBlock *Origin = PassthroughOrigin(Pred);
    return Origin == From ||
           (Origin && (In.count(Origin) || SkipChain.count(Origin)));
  };
  bool Changed = true;
  while (Changed) {
    Changed = false;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Drop;
    for (const llvm::BasicBlock *BB : In) {
      bool Any = false;
      bool Ok = true;
      for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
        Any = true;
        if (!RegionPredOk(Pred)) {
          Ok = false;
          break;
        }
      }
      if (!Any || !Ok)
        Drop.push_back(BB);
    }
    for (const llvm::BasicBlock *BB : Drop) {
      In.erase(BB);
      Changed = true;
    }
    llvm::SmallPtrSet<const llvm::BasicBlock *, 32> Reach;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Left{RegionStart};
    while (!Left.empty()) {
      const llvm::BasicBlock *Cur = Left.pop_back_val();
      if (!Cur || !In.count(Cur) || !Reach.insert(Cur).second)
        continue;
      for (const llvm::BasicBlock *Succ : llvm::successors(Cur)) {
        if (!Succ || Succ == SkipTarget ||
            printBranchTarget(Succ) == SkipTarget)
          continue;
        if (In.count(Succ))
          Left.push_back(Succ);
      }
    }
    if (Reach.size() != In.size()) {
      In = std::move(Reach);
      Changed = true;
    }
  }
  // The test falls into the first block that prints, which has to be here.
  if (In.size() < 2 || !In.count(RegionStart) ||
      !In.count(printBranchTarget(RegionStart)))
    return false;
  auto SkipOriginOwned = [&](const llvm::BasicBlock *Origin) {
    if (!Origin)
      return false;
    if (Origin == From || In.count(Origin) || SkipChain.count(Origin))
      return true;
    const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(Origin->getTerminator());
    if (!Br)
      return false;
    const llvm::BasicBlock *TrueTarget = printBranchTarget(Br->getSuccessor(0));
    const llvm::BasicBlock *FalseTarget =
        printBranchTarget(Br->getSuccessor(1));
    if (TrueTarget != SkipTarget && FalseTarget != SkipTarget)
      return false;
    const llvm::BasicBlock *Other =
        TrueTarget == SkipTarget ? FalseTarget : TrueTarget;
    return Other == From || In.count(Other);
  };
  bool OnlyFrom = false;
  auto OwnOrigin = [&](const llvm::BasicBlock *Pred) -> bool {
    if (Pred && isPrintPassthrough(Pred) && !Pred->getSinglePredecessor()) {
      bool Any = false;
      for (const llvm::BasicBlock *Hop : llvm::predecessors(Pred)) {
        Any = true;
        const llvm::BasicBlock *Origin = PassthroughOrigin(Hop);
        const llvm::BasicBlock *Use = Origin ? Origin : Hop;
        if (!SkipOriginOwned(Use))
          return false;
        if (Use == From)
          OnlyFrom = true;
      }
      return Any;
    }
    const llvm::BasicBlock *Origin = PassthroughOrigin(Pred);
    if (!SkipOriginOwned(Origin))
      return false;
    if (Origin == From)
      OnlyFrom = true;
    return true;
  };
  for (const llvm::BasicBlock *Pred : llvm::predecessors(SkipTarget)) {
    if (!OwnOrigin(Pred))
      return false;
  }
  if (!OnlyFrom)
    return false;
  bool SawCall = false;
  for (const llvm::BasicBlock *BB : In) {
    bool Any = false;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
      Any = true;
      if (!RegionPredOk(Pred))
        return false;
    }
    if (!Any)
      return false;
    for (const llvm::Instruction &Inst : *BB) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
      if (Call && !Call->isInlineAsm()) {
        if (const llvm::Function *Callee = Call->getCalledFunction()) {
          if (Callee->isIntrinsic())
            continue;
        }
        SawCall = true;
      }
    }
  }
  bool SawLoop = false;
  if (!SawCall) {
    for (const llvm::BasicBlock *BB : In) {
      const llvm::BasicBlock *Latch = nullptr;
      const llvm::BasicBlock *LoopExit = nullptr;
      const llvm::BasicBlock *LoopBody = nullptr;
      const llvm::AllocaInst *LoopSlot = nullptr;
      if (cursorForLoop(BB, Latch, LoopExit, LoopBody, LoopSlot)) {
        SawLoop = true;
        break;
      }
      const llvm::BasicBlock *PhiLatch = nullptr;
      const llvm::BasicBlock *PhiStep = nullptr;
      const llvm::AllocaInst *PhiSlot = nullptr;
      if (splitPhiCursorLoop(BB, PhiLatch, PhiStep, PhiSlot)) {
        SawLoop = true;
        break;
      }
    }
  }
  if (!SawCall && !SawLoop)
    return false;
  // An unconditional exit that prints next is not given its own goto. A
  // trailing goto to a different skip would run that exit as well.
  if (!joinPrintsNext(From, SkipTarget)) {
    for (const llvm::BasicBlock *BB : In) {
      // A passthrough is not printed, so its branch is not a fallthrough
      // the trailing skip goto can steal.
      if (isPrintPassthrough(BB))
        continue;
      const auto *ExitBr =
          llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
      if (!ExitBr)
        continue;
      const llvm::BasicBlock *ExitTarget =
          printBranchTarget(ExitBr->getSuccessor(0));
      if (!ExitTarget || ExitTarget == SkipTarget || In.count(ExitTarget) ||
          SkipChain.count(ExitTarget))
        continue;
      if (joinPrintsNext(BB, ExitTarget))
        return false;
    }
  }
  for (const llvm::BasicBlock *BB : In)
    Region.push_back(BB);
  return true;
}

bool LLVMCWriter::laterTrueArmJoinsFallthrough(
    const llvm::BasicBlock *From, const llvm::BasicBlock *Else,
    llvm::SmallVectorImpl<const llvm::BasicBlock *> &Region,
    const llvm::BasicBlock *&Arm, const llvm::BasicBlock *&Join) {
  Region.clear();
  Arm = nullptr;
  Join = nullptr;
  if (!From || !Else || !From->getParent() ||
      Else->getParent() != From->getParent())
    return false;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!FromBr || FromBr->getSuccessor(1) != Else ||
      FromBr->getSuccessor(0) == Else)
    return false;
  if (!joinPrintsNext(From, Else) || edgePrintsPhiCopy(From, Else) ||
      edgePrintsPhiCopy(From, FromBr->getSuccessor(0)))
    return false;
  const llvm::BasicBlock *Body =
      straightLineTrueArm(From, FromBr->getSuccessor(0), true);
  if (!Body)
    return false;
  const auto *BodyBr =
      llvm::dyn_cast<llvm::UncondBrInst>(Body->getTerminator());
  if (!BodyBr || !BodyBr->getSuccessor(0) || BodyBr->getSuccessor(0) == Body)
    return false;
  if (edgePrintsPhiCopy(Body, BodyBr->getSuccessor(0)))
    return false;
  Join = printBranchTarget(BodyBr->getSuccessor(0));
  if (!Join || Join == Body || Join == Else || Join == From ||
      Join->getParent() != From->getParent())
    return false;
  Arm = Body;
  if (!precedesInLayout(Else, Join))
    return false;

  llvm::SmallPtrSet<const llvm::BasicBlock *, 32> In;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> SideSet;
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work{Else};
  while (!Work.empty()) {
    const llvm::BasicBlock *Cur = Work.pop_back_val();
    if (!Cur || Cur == Join || Cur == From || Cur == Arm || In.count(Cur))
      continue;
    // A block laid out before the test has printed there.
    if (In.size() >= 24 || Cur->getParent() != From->getParent() ||
        Cur->isLandingPad() || isCatchPadBlock(*Cur) || hasCleanupPad(*Cur) ||
        isPrintPassthrough(Cur) || !precedesInLayout(From, Cur))
      return false;
    const llvm::Instruction *Term = Cur->getTerminator();
    if (!Term ||
        llvm::isa<llvm::SwitchInst, llvm::InvokeInst, llvm::IndirectBrInst,
                  llvm::CallBrInst, llvm::ResumeInst, llvm::CatchReturnInst,
                  llvm::CleanupReturnInst, llvm::ReturnInst>(Term))
      return false;
    for (const llvm::Instruction &Inst : *Cur)
      if (llvm::isa<llvm::PHINode>(&Inst))
        return false;
    if (!precedesInLayout(Cur, Join)) {
      const llvm::BasicBlock *ArmJoin = straightAssignArmJoin(Cur);
      if (!ArmJoin || ArmJoin == Cur)
        return false;
      if (ArmJoin != Join && !precedesInLayout(ArmJoin, Join) &&
          ArmJoin != Else)
        return false;
      const auto *SideBr = llvm::dyn_cast<llvm::UncondBrInst>(Term);
      if (!SideBr || printBranchTarget(SideBr->getSuccessor(0)) != ArmJoin)
        return false;
      if (!Cur->getSinglePredecessor())
        return false;
      In.insert(Cur);
      SideSet.insert(Cur);
      if (ArmJoin != Join && !In.count(ArmJoin))
        Work.push_back(ArmJoin);
      continue;
    }
    In.insert(Cur);
    for (const llvm::BasicBlock *Succ : llvm::successors(Cur)) {
      if (!Succ || Succ == From || Succ == Arm)
        return false;
      if (Succ == Join || printBranchTarget(Succ) == Join)
        continue;
      Work.push_back(Succ);
    }
  }
  if (!In.count(Else))
    return false;
  for (const llvm::BasicBlock *BB : In) {
    bool Any = false;
    for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
      Any = true;
      if (Pred != From && !In.count(Pred))
        return false;
    }
    if (!Any)
      return false;
  }
  auto FromArm = [&](const llvm::BasicBlock *Pred) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    const llvm::BasicBlock *Cur = Pred;
    while (Cur && Seen.insert(Cur).second) {
      if (Cur == Arm)
        return true;
      if (!isPrintPassthrough(Cur))
        return false;
      Cur = Cur->getSinglePredecessor();
    }
    return false;
  };
  bool SawArm = false;
  bool SawRegion = false;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Join)) {
    if (FromArm(Pred)) {
      SawArm = true;
      continue;
    }
    if (In.count(Pred)) {
      SawRegion = true;
      continue;
    }
    if (isPrintPassthrough(Pred)) {
      const llvm::BasicBlock *Hop = Pred->getSinglePredecessor();
      if (Hop && (In.count(Hop) || Hop == From)) {
        SawRegion = Hop != From || SawRegion;
        if (Hop == From)
          SawArm = true;
        continue;
      }
    }
    return false;
  }
  if (!SawArm || !SawRegion)
    return false;
  bool SawCall = false;
  for (const llvm::BasicBlock *BB : In) {
    if (SideSet.count(BB))
      continue;
    if (!precedesInLayout(BB, Join))
      return false;
    for (const llvm::Instruction &Inst : *BB) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
      if (!Call || Call->isInlineAsm())
        continue;
      if (const llvm::Function *Callee = Call->getCalledFunction())
        if (Callee->isIntrinsic())
          continue;
      SawCall = true;
    }
    Region.push_back(BB);
  }
  if (!SawCall || Region.empty())
    return false;
  const llvm::BasicBlock *Last = nullptr;
  for (const llvm::BasicBlock &BB : *From->getParent())
    if (In.count(&BB) && !SideSet.count(&BB))
      Last = &BB;
  return Last && joinPrintsNext(Last, Join);
}

bool LLVMCWriter::pureSameTargetSkip(const llvm::BasicBlock *BB,
                                     const llvm::BasicBlock *Target,
                                     const llvm::BasicBlock *Pred) {
  if (!BB || !Target || !Pred || BB->getSinglePredecessor() != Pred)
    return false;
  if (BB->isLandingPad() || isCatchPadBlock(*BB) || hasCleanupPad(*BB) ||
      FoldedJoinArms.count(BB) || InlinedFallthroughBlocks.count(BB))
    return false;
  for (const llvm::Instruction &Inst : *BB)
    if (llvm::isa<llvm::PHINode>(&Inst))
      return false;
  const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(BB->getTerminator());
  if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
    return false;
  if (printBranchTarget(Br->getSuccessor(0)) != Target)
    return false;
  // Folding this test into its predecessor removes both of its edges.
  // The true target is shared, but the false target must actually
  // print next. A cold test can jump back to an earlier shared block.
  if (!joinPrintsNext(BB, Br->getSuccessor(1)))
    return false;
  if (edgePrintsPhiCopy(BB, Br->getSuccessor(0)) ||
      edgePrintsPhiCopy(BB, Br->getSuccessor(1)))
    return false;
  if (straightLineTrueArm(BB, Br->getSuccessor(0)) ||
      straightLineFalseSkip(BB, Br->getSuccessor(1)))
    return false;
  for (const llvm::Instruction &Inst : *BB) {
    if (&Inst == Br)
      continue;
    if (instructionIsPrinted(Inst))
      return false;
  }
  return true;
}

const llvm::BasicBlock *
LLVMCWriter::andRejoinTest(const llvm::BasicBlock *From,
                           const llvm::BasicBlock *Else) {
  if (!From || !Else || Else->getSinglePredecessor() != From)
    return nullptr;
  if (Else->isLandingPad() || isCatchPadBlock(*Else) || hasCleanupPad(*Else) ||
      FoldedJoinArms.count(Else) || InlinedFallthroughBlocks.count(Else))
    return nullptr;
  for (const llvm::Instruction &Inst : *Else)
    if (llvm::isa<llvm::PHINode>(&Inst))
      return nullptr;
  const auto *FromBr = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  const auto *ElseBr = llvm::dyn_cast<llvm::CondBrInst>(Else->getTerminator());
  if (!FromBr || !ElseBr || FromBr->getSuccessor(1) != Else)
    return nullptr;
  if (ElseBr->getSuccessor(0) == ElseBr->getSuccessor(1))
    return nullptr;
  if (printBranchTarget(ElseBr->getSuccessor(1)) !=
      printBranchTarget(FromBr->getSuccessor(0)))
    return nullptr;
  // The combined test prints no else: what it skips to has to follow it.
  if (!joinPrintsNext(Else, ElseBr->getSuccessor(1)))
    return nullptr;
  if (edgePrintsPhiCopy(From, Else) ||
      edgePrintsPhiCopy(From, FromBr->getSuccessor(0)) ||
      edgePrintsPhiCopy(Else, ElseBr->getSuccessor(0)) ||
      edgePrintsPhiCopy(Else, ElseBr->getSuccessor(1)))
    return nullptr;
  if (!straightLineTrueArm(Else, ElseBr->getSuccessor(0)))
    return nullptr;
  // Loads and casts that only feed this condition are not statements.
  // `instructionIsPrinted` still reports them before a predecessor store
  // has been forwarded, which would keep a label nothing jumps to.
  // There are no PHIs here. In reverse SSA order every local user has
  // already been decided. Visiting a store or an escaping load through
  // its address is not proof that it belongs to the condition.
  llvm::SmallPtrSet<const llvm::User *, 8> OnlyCond;
  OnlyCond.insert(ElseBr);
  for (const llvm::Instruction &Inst : llvm::reverse(*Else)) {
    if (&Inst == ElseBr)
      continue;
    const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
    if (Load && (!Load->isSimple() || isLLVMX86SegmentedAddressSpace(
                                          Load->getPointerAddressSpace())))
      return nullptr;
    if ((Load ||
         llvm::isa<llvm::CastInst, llvm::CmpInst, llvm::FreezeInst,
                   llvm::BinaryOperator, llvm::GetElementPtrInst>(Inst)) &&
        llvm::all_of(Inst.users(), [&](const llvm::User *U) {
          return OnlyCond.contains(U);
        })) {
      OnlyCond.insert(&Inst);
      continue;
    }
    if (instructionIsPrinted(Inst))
      return nullptr;
  }
  return Else;
}

bool LLVMCWriter::uncondBranchFallsIntoEHBoundary(
    const llvm::BasicBlock *From, const llvm::BasicBlock *To) const {
  if (!From || !To || !EHBoundaryBlocks.count(To) || !From->getParent() ||
      To->getParent() != From->getParent() || EHMainBlock != From)
    return false;
  for (const auto &BB : llvm::make_range(std::next(From->getIterator()),
                                         From->getParent()->end())) {
    if (&BB == To)
      return true;
    // Only blocks held for the later handler clause may intervene.  Any
    // other main-walk block or EH marker would print before this target.
    if (EHBoundaryBlocks.count(&BB) || !EHSkippedMainBlocks.count(&BB))
      return false;
  }
  return false;
}

/// Whether writeGoto prints the jump \p From ends in. A funclet's return is the
/// end of its clause, and a call that unwinds to a funclet goes on with what
/// prints next or with a goto of its own.
static bool endsInPrintedJump(const llvm::BasicBlock &From) {
  const llvm::Instruction *Term = From.getTerminator();
  if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term))
    return Invoke->getUnwindDest()->isLandingPad();
  return llvm::isa<llvm::UncondBrInst, llvm::CondBrInst, llvm::SwitchInst>(
      Term);
}

bool LLVMCWriter::backEdgeCallBeforeHeader(const llvm::BasicBlock *BB) {
  if (!BB || !BB->getParent())
    return false;
  // Only a call falling through to a shared header can move. Rule out
  // branch-only chains before walking their predecessors for every block.
  const auto *Br =
      llvm::dyn_cast_or_null<llvm::UncondBrInst>(BB->getTerminator());
  if (!Br || &BB->front() == Br)
    return false;
  const llvm::BasicBlock *Succ = Br->getSuccessor(0);
  const auto Next = std::next(BB->getIterator());
  if (Next == BB->getParent()->end() || &*Next != Succ ||
      Succ->getSinglePredecessor())
    return false;
  if (BB->isLandingPad() || isCatchPadBlock(*BB) || hasCleanupPad(*BB))
    return false;
  // The code whose jump prints the call: a block that only jumps prints none.
  const llvm::BasicBlock *Pred = BB->getSinglePredecessor();
  llvm::SmallPtrSet<const llvm::BasicBlock *, 4> Hops;
  while (Pred && isPrintPassthrough(Pred) && Hops.insert(Pred).second)
    Pred = Pred->getSinglePredecessor();
  if (!Pred || !endsInPrintedJump(*Pred) || edgePrintsPhiCopy(BB, Succ))
    return false;
  if (!precedesInLayout(BB, Pred))
    return false;
  // Code that stands right before the call and reaches it over the later block
  // prints that block in front of it (elseBodyFallsIntoNext).
  const llvm::BasicBlock *Before = Pred->getSinglePredecessor();
  Hops.clear();
  while (Before && isPrintPassthrough(Before) && Hops.insert(Before).second)
    Before = Before->getSinglePredecessor();
  if (Before && precedesInLayout(Before, BB) &&
      std::all_of(std::next(Before->getIterator()), BB->getIterator(),
                  [&](const llvm::BasicBlock &Between) {
                    return isPrintPassthrough(&Between);
                  }))
    return false;
  const llvm::Instruction *Printed = nullptr;
  for (const llvm::Instruction &Inst : *BB) {
    if (&Inst == Br || llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    if (!instructionIsPrinted(Inst))
      continue;
    if (Printed || !llvm::isa<llvm::CallInst>(&Inst))
      return false;
    Printed = &Inst;
  }
  return Printed != nullptr;
}

bool LLVMCWriter::wayFallsInto(const llvm::BasicBlock *BB) {
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
  llvm::SmallVector<const llvm::BasicBlock *, 8> Work(llvm::predecessors(BB));
  while (!Work.empty()) {
    const llvm::BasicBlock *From = Work.pop_back_val();
    if (!Seen.insert(From).second)
      continue;
    if (isPrintPassthrough(From))
      llvm::append_range(Work, llvm::predecessors(From));
    else if (joinPrintsNext(From, BB))
      return true;
  }
  return false;
}

const llvm::BasicBlock *
LLVMCWriter::sharedReturnEpilogue(const llvm::BasicBlock *Tail) {
  if (!Tail || !Tail->getParent() || Tail->isLandingPad() ||
      isCatchPadBlock(*Tail) || hasCleanupPad(*Tail))
    return nullptr;
  const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Tail->getTerminator());
  if (!Ret)
    return nullptr;
  for (const llvm::Instruction &Inst : *Tail)
    if (llvm::isa<llvm::PHINode>(&Inst))
      return nullptr;
  unsigned Returns = 0;
  for (const llvm::BasicBlock &BB : *Tail->getParent())
    if (llvm::isa<llvm::ReturnInst>(BB.getTerminator()))
      ++Returns;
  if (Returns != 1)
    return nullptr;
  const llvm::CallInst *Call = nullptr;
  unsigned Calls = 0;
  for (const llvm::Instruction &Inst : *Tail) {
    if (&Inst == Ret || llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    if (!instructionIsPrinted(Inst))
      continue;
    const auto *C = llvm::dyn_cast<llvm::CallInst>(&Inst);
    if (!C || ++Calls > 1)
      return nullptr;
    Call = C;
  }
  if (Calls != 1 || !Call)
    return nullptr;
  const std::string Name = printedCalleeName(*Call);
  const MsvcCallee *Msvc = msvcMember(Name);
  if (!Msvc || Msvc->Kind != MsvcCalleeKind::Dtor)
    return nullptr;
  unsigned Preds = 0;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Tail)) {
    if (edgePrintsPhiCopy(Pred, Tail))
      return nullptr;
    ++Preds;
  }
  if (Preds < 2)
    return nullptr;
  return Tail;
}

const llvm::BasicBlock *
LLVMCWriter::phiFedCallTail(const llvm::BasicBlock *Tail) {
  if (!Tail || Tail->isLandingPad() || isCatchPadBlock(*Tail) ||
      hasCleanupPad(*Tail))
    return nullptr;
  const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(Tail->getTerminator());
  if (!Br || !Br->getSuccessor(0) || Br->getSuccessor(0) == Tail)
    return nullptr;
  if (edgePrintsPhiCopy(Tail, Br->getSuccessor(0)))
    return nullptr;
  const llvm::CallInst *Call = nullptr;
  for (const llvm::Instruction &Inst : *Tail) {
    if (&Inst == Br || llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    if (!instructionIsPrinted(Inst))
      continue;
    const auto *C = llvm::dyn_cast<llvm::CallInst>(&Inst);
    if (!C || Call)
      return nullptr;
    Call = C;
  }
  if (!Call)
    return nullptr;
  // A second printed argument is the value the later call still needs.
  // Hiding those edge stores leaves the join call with an unset slot.
  const unsigned Limit = printedCallArgLimit(*Call, printedCalleeName(*Call));
  if (Limit != 1 || Call->arg_size() < 1)
    return nullptr;
  const llvm::AllocaInst *Slot =
      joinAllocaForCallArg(Call->getArgOperand(0), *Call);
  if (!Slot || allocaAddressTaken(Slot))
    return nullptr;
  unsigned Preds = 0;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(Tail)) {
    if (edgePrintsPhiCopy(Pred, Tail))
      return nullptr;
    const auto *PredBr =
        llvm::dyn_cast<llvm::UncondBrInst>(Pred->getTerminator());
    if (!PredBr || PredBr->getSuccessor(0) != Tail)
      return nullptr;
    bool Stored = false;
    for (const llvm::Instruction &Inst : *Pred) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (SI && asAllocaPointer(SI->getPointerOperand()) == Slot) {
        if (!SI->isSimple() || SI->getPointerOperand() != Slot ||
            SI->getValueOperand()->getType() != Slot->getAllocatedType())
          return nullptr;
        Stored = true;
      }
    }
    if (!Stored)
      return nullptr;
    ++Preds;
  }
  if (Preds < 2)
    return nullptr;
  return Tail;
}

bool LLVMCWriter::storeFeedsPhiCallTail(const llvm::StoreInst *SI) {
  if (!SI)
    return false;
  const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
  const auto *Br =
      llvm::dyn_cast<llvm::UncondBrInst>(SI->getParent()->getTerminator());
  if (!Slot || !Br)
    return false;
  const llvm::BasicBlock *Tail = phiFedCallTail(Br->getSuccessor(0));
  if (!Tail || isReservedEHNormalTarget(Tail))
    return false;
  for (const llvm::Instruction &Inst : *Tail) {
    const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
    if (!Call || !instructionIsPrinted(Inst))
      continue;
    const unsigned Limit = printedCallArgLimit(*Call, printedCalleeName(*Call));
    for (unsigned I = 0; I < Limit && I < Call->arg_size(); ++I)
      if (joinAllocaForCallArg(Call->getArgOperand(I), *Call) == Slot)
        return true;
  }
  return false;
}

const llvm::BasicBlock *
LLVMCWriter::duplicatedCallTail(const llvm::BasicBlock *Edge) {
  const llvm::BasicBlock *BB = printBranchTarget(Edge);
  if (!BB || isPrintPassthrough(BB) || BB->isLandingPad() ||
      isCatchPadBlock(*BB) || hasCleanupPad(*BB))
    return nullptr;
  const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
  if (!Br || !Br->getSuccessor(0) || Br->getSuccessor(0) == BB)
    return nullptr;
  if (edgePrintsPhiCopy(BB, Br->getSuccessor(0)))
    return nullptr;
  const llvm::Instruction *Printed = nullptr;
  for (const llvm::Instruction &Inst : *BB) {
    if (&Inst == Br || llvm::isa<llvm::AllocaInst>(&Inst))
      continue;
    if (!instructionIsPrinted(Inst))
      continue;
    // A single shared observation (for example a resumable kernel WARN)
    // cannot move to one of its incoming edges. Keep the original join.
    const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
    if (Printed || !Call || Call->cannotDuplicate())
      return nullptr;
    Printed = &Inst;
  }
  if (!Printed)
    return nullptr;
  unsigned Arms = 0;
  for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
    if (!isPrintPassthrough(Pred) || edgePrintsPhiCopy(Pred, BB))
      return nullptr;
    const llvm::BasicBlock *Origin = Pred->getSinglePredecessor();
    const auto *Cond =
        Origin ? llvm::dyn_cast<llvm::CondBrInst>(Origin->getTerminator())
               : nullptr;
    if (!Cond || (printBranchTarget(Cond->getSuccessor(0)) != BB &&
                  printBranchTarget(Cond->getSuccessor(1)) != BB))
      return nullptr;
    ++Arms;
  }
  if (Arms < 2)
    return nullptr;
  return BB;
}

bool LLVMCWriter::cursorForExitsAt(const llvm::BasicBlock *Succ) {
  const CursorForContinue &State = cursorForContinue();
  if (!State.Depth || !State.Exit || !Succ)
    return false;
  return Succ == State.Exit || printBranchTarget(Succ) == State.Exit;
}

bool LLVMCWriter::redundantLoopElseContinue(const llvm::BasicBlock *From,
                                            const llvm::BasicBlock *Else) {
  const CursorForContinue &State = cursorForContinue();
  if (!State.Depth || !From || !Else || !From->getParent())
    return false;
  auto IsLatch = [&](const llvm::BasicBlock *BB) {
    if (!BB)
      return false;
    const llvm::BasicBlock *Printed = printBranchTarget(BB);
    return BB == State.Latch || BB == State.Step || Printed == State.Latch ||
           Printed == State.Step;
  };
  const llvm::BasicBlock *Cur = Else;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
  bool Reached = false;
  while (Cur && Seen.insert(Cur).second) {
    if (IsLatch(Cur)) {
      Reached = true;
      break;
    }
    for (const llvm::Instruction &Inst : *Cur) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      if (instructionIsPrinted(Inst))
        return false;
    }
    const auto *Go = llvm::dyn_cast<llvm::UncondBrInst>(Cur->getTerminator());
    if (!Go || !Go->getSuccessor(0) || Go->getSuccessor(0) == Cur)
      return false;
    Cur = Go->getSuccessor(0);
  }
  if (!Reached)
    return false;
  for (const auto &BB : llvm::make_range(std::next(From->getIterator()),
                                         From->getParent()->end())) {
    if (IsLatch(&BB) || InlinedFallthroughBlocks.count(&BB) ||
        FoldedJoinArms.count(&BB) || DuplicatedAssignBlocks.count(&BB) ||
        ConditionChainBodies.count(&BB) || isPrintPassthrough(&BB))
      continue;
    if (State.Exit &&
        (&BB == State.Exit || printBranchTarget(&BB) == State.Exit))
      break;
    return false;
  }
  return true;
}

bool LLVMCWriter::isReservedEHNormalTarget(const llvm::BasicBlock *BB) const {
  return BB &&
         std::any_of(EHInvokeNormalGotos.begin(), EHInvokeNormalGotos.end(),
                     [&](const auto &Edge) { return Edge.second == BB; });
}

void LLVMCWriter::writeGoto(const llvm::BasicBlock *From,
                            const llvm::BasicBlock *To, int Indent,
                            bool EmitGoto) {
  if (!From || !To)
    return;
  noteLabelPlace(From);
  std::set<const llvm::BasicBlock *> Seen;
  const llvm::BasicBlock *CurFrom = From;
  const llvm::BasicBlock *CurTo = To;
  auto EmptyUncondBridge = [&](const llvm::BasicBlock *BB) {
    if (!cursorForContinue().Depth || !BB || isReservedEHNormalTarget(BB))
      return false;
    const CursorForContinue &State = cursorForContinue();
    if (BB == State.Latch || BB == State.Step)
      return false;
    const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
    if (!Br || Br->getNumSuccessors() != 1 || Br->getSuccessor(0) == BB ||
        BB->getSinglePredecessor() != CurFrom)
      return false;
    // Record field texts the statement printer would record, then fold the
    // block away when that recording emits no statement.
    for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(BB)) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      writeInstruction(Inst, Indent);
    }
    InlinedFallthroughBlocks.insert(BB);
    return true;
  };
  while (CurTo && Seen.insert(CurTo).second &&
         (isPrintPassthrough(CurTo) || EmptyUncondBridge(CurTo))) {
    writePhiCopies(CurFrom, CurTo, Indent);
    CurFrom = CurTo;
    CurTo = CurTo->getTerminator()->getSuccessor(0);
  }
  if (CurTo)
    writePhiCopies(CurFrom, CurTo, Indent);
  if (!EmitGoto && !EHClausePlaces.empty() && EHClausePlaces.count(From) &&
      EHMovedContinuationBlocks.count(CurTo))
    EHFallthroughLabelCandidates.insert(CurTo);
  if (EmitGoto && CurTo && CurTo->size() == 1 &&
      CurTo->getSinglePredecessor() == CurFrom && !CurTo->hasAddressTaken() &&
      !isReservedEHNormalTarget(CurTo)) {
    const auto &Function = *CurTo->getParent();
    if (auto *Return = llvm::dyn_cast<llvm::ReturnInst>(CurTo->getTerminator());
        Return && !Function.hasPersonalityFn() &&
        !Function.getMetadata(windows_eh_md::FunctionAttachment) &&
        !Function.getMetadata(windows_eh_md::NativeAttachment) &&
        !Function.getParent()->getNamedMetadata(windows_eh_md::FunctionTable)) {
      // This edge owns an effect-free return block. PHI selection happened in
      // the source clone; print the same return here without a status local or
      // a jump to a one-instruction label. Cleanup/EH continuations stay whole.
      writeInstruction(*const_cast<llvm::ReturnInst *>(Return), Indent);
      InlinedFallthroughBlocks.insert(CurTo);
      ReferencedBlocks.erase(CurTo);
      return;
    }
  }
  if (const llvm::BasicBlock *Tail = phiFedCallTail(CurTo);
      Tail && !isReservedEHNormalTarget(Tail)) {
    const llvm::CallInst *Call = nullptr;
    for (const llvm::Instruction &Inst : *Tail) {
      const auto *C = llvm::dyn_cast<llvm::CallInst>(&Inst);
      if (!C || !instructionIsPrinted(Inst))
        continue;
      Call = C;
      break;
    }
    const llvm::AllocaInst *Slot = nullptr;
    if (Call) {
      const unsigned Limit =
          printedCallArgLimit(*Call, printedCalleeName(*Call));
      for (unsigned I = 0; I < Limit && I < Call->arg_size(); ++I) {
        if (const llvm::AllocaInst *Home =
                joinAllocaForCallArg(Call->getArgOperand(I), *Call)) {
          Slot = Home;
          break;
        }
      }
    }
    // Specialization owns this predecessor's final store, not the printer's
    // most recently visited block. Keep that edge value explicit while the
    // shared call is emitted here.
    const llvm::Value *Incoming = nullptr;
    if (Slot)
      for (const auto &Instruction : llvm::reverse(*CurFrom))
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Instruction);
            Store && Store->getPointerOperand() == Slot) {
          if (Store->isSimple() &&
              Store->getValueOperand()->getType() == Slot->getAllocatedType())
            Incoming = Store->getValueOperand();
          break;
        }
    if (Call && Slot && Incoming) {
      PhiTailSlot = Slot;
      PhiTailIncoming = Incoming;
      writeInstruction(const_cast<llvm::CallInst &>(*Call), Indent);
      PhiTailSlot = nullptr;
      PhiTailIncoming = nullptr;
      FoldedLocalNames.push_back(getName(Slot));
      InlinedFallthroughBlocks.insert(Tail);
      ReferencedBlocks.erase(Tail);
      const auto *TailBr =
          llvm::cast<llvm::UncondBrInst>(Tail->getTerminator());
      writeGoto(Tail, TailBr->getSuccessor(0), Indent,
                !joinPrintsNext(From, TailBr->getSuccessor(0)));
      return;
    }
  }
  if (EmitGoto) {
    if (const llvm::BasicBlock *Epi = sharedReturnEpilogue(CurTo)) {
      const bool NeedsEHNormalLabel = isReservedEHNormalTarget(Epi);
      for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Epi)) {
        if (llvm::isa<llvm::AllocaInst>(&Inst))
          continue;
        if (&Inst != Epi->getTerminator() &&
            (!llvm::isa<llvm::CallInst>(&Inst) || !instructionIsPrinted(Inst)))
          continue;
        writeInstruction(Inst, Indent);
      }
      if (!NeedsEHNormalLabel)
        ReferencedBlocks.erase(Epi);
      if (!NeedsEHNormalLabel && !wayFallsInto(Epi))
        InlinedFallthroughBlocks.insert(Epi);
      return;
    }
  }
  if (!EmitGoto)
    return;
  if (const CursorForContinue &State = cursorForContinue();
      State.Depth && CurTo &&
      (CurTo == State.Latch || CurTo == State.Step ||
       printBranchTarget(CurTo) == State.Latch ||
       printBranchTarget(CurTo) == State.Step)) {
    emitIndent(Indent);
    OS << "continue;\n";
    return;
  }
  if (const CursorForContinue &State = cursorForContinue();
      State.Depth && State.Exit && CurTo &&
      (CurTo == State.Exit || printBranchTarget(CurTo) == State.Exit)) {
    emitIndent(Indent);
    OS << "break;\n";
    return;
  }
  if (CurTo && backEdgeCallBeforeHeader(CurTo) &&
      !InlinedFallthroughBlocks.count(CurTo) && !FoldedJoinArms.count(CurTo) &&
      !DuplicatedAssignBlocks.count(CurTo) &&
      !ConditionChainBodies.count(CurTo)) {
    InlinedFallthroughBlocks.insert(CurTo);
    for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(CurTo)) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      if (!instructionIsPrinted(Inst))
        continue;
      writeInstruction(Inst, Indent);
    }
    const auto *BackBr = llvm::cast<llvm::UncondBrInst>(CurTo->getTerminator());
    writeGoto(CurTo, BackBr->getSuccessor(0), Indent, true);
    return;
  }
  if (const llvm::BasicBlock *Tail = duplicatedCallTail(CurTo ? CurTo : To);
      Tail && !isReservedEHNormalTarget(Tail)) {
    for (llvm::Instruction &Inst : *const_cast<llvm::BasicBlock *>(Tail)) {
      if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(&Inst))
        continue;
      if (!instructionIsPrinted(Inst))
        continue;
      writeInstruction(Inst, Indent);
    }
    if (!wayFallsInto(Tail))
      InlinedFallthroughBlocks.insert(Tail);
    ReferencedBlocks.erase(Tail);
    const auto *Br = llvm::cast<llvm::UncondBrInst>(Tail->getTerminator());
    writeGoto(Tail, Br->getSuccessor(0), Indent, true);
    return;
  }
  emitIndent(Indent);
  const llvm::BasicBlock *LabelBB = CurTo ? CurTo : To;
  ReferencedBlocks.insert(LabelBB);
  OS << "goto " << blockLabel(LabelBB) << ";\n";
}

bool LLVMCWriter::allocaHasPrintedLoad(const llvm::AllocaInst *Slot) {
  if (!Slot)
    return false;
  const auto &Uses = allocaUseFacts(Slot);
  // An over-budget presence query retains storage rather than proving every
  // observation redundant. This is not a cached print-state decision.
  if (Uses.Loads.size() > limits::backend::kLLVMCStorageUseQueryWork)
    return true;
  for (const auto *LI : Uses.Loads) {
    if (Analysis.DeadFrameStores.count(LI) || Analysis.Inlinable.count(LI) ||
        isImportCalleeOnlyLoad(LI) || computedAllocaLoadIsForwarded(LI) ||
        typedLoadAccess(*LI) || typedIndexAccess(LI->getPointerOperand()) ||
        isTypedRecordCursorSlot(Slot))
      continue;
    // A value folded from the current print path cannot prove that every
    // predecessor stores the same value into this home. Normal branches and
    // EH joins both need their distinct stores visible in C.
    if (foldImmediate(LI) && !LI->use_empty() && uniqueAllocaImmediate(Slot))
      continue;
    if (!valueFeedsPrintedUse(LI))
      continue;
    return true;
  }
  return false;
}

void LLVMCWriter::emitFunctionDecls(llvm::Function &Fn) {
  for (auto &Block : Fn)
    for (auto &Inst : Block)
      if (auto Flag = DeferredUnknownFlags.find(&Inst);
          Flag != DeferredUnknownFlags.end()) {
        emitIndent(1);
        OS << "uint8_t " << Flag->second << " = 0;\n";
      }
  // A query in a nested region can feed an extract in a later block. Declare
  // its array at function scope rather than at the effect's execution point.
  for (auto &BB : Fn)
    for (auto &Inst : BB)
      if (Analysis.IntrinsicStructVals.count(&Inst)) {
        const auto Name = getName(&Inst);
        CallDeclNames.push_back(Name);
        emitIndent(1);
        OS << "uint32_t " << Name << "["
           << llvm::cast<llvm::StructType>(Inst.getType())->getNumElements()
           << "];\n";
      }
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI || Analysis.DeadFrameStores.count(SI))
        continue;
      const uint16_t Size = llvmAccessSize(SI->getValueOperand()->getType());
      if (!Size || Size > 4)
        continue;
      (void)frameSlotAccess(SI->getPointerOperand(), Size,
                            /*AddressOf=*/false, /*Synthesize=*/true,
                            /*Overlay=*/false,
                            SI->getValueOperand()->getType());
    }
  }
  for (auto &BB : Fn)
    for (auto &Inst : BB)
      if (const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst))
        if (isTypedRecordCursorSlot(AI) && !isThisFieldValueHome(AI) &&
            (cursorSlotIsObserved(AI) || allocaAddressTaken(AI)))
          (void)getName(AI);

  std::set<const llvm::Value *> NeedsDecl;
  // Two views share one freshVar sequence. The cross-block view is what
  // already-named temps used. writeBasicBlock also forgets stores at each
  // block, and a load printed from that view needs a declaration too.
  const auto SavedLastValues = AllocaLastValues;
  auto collectDecls = [&](bool ClearEachBlock) {
    AllocaLastValues.clear();
    for (auto &BB : Fn) {
      if (ClearEachBlock)
        AllocaLastValues.clear();
      for (auto &Inst : BB) {
        if (!ClearEachBlock && Opts.Format == BinaryFormat::COFF &&
            Opts.TheArch == Arch::X64)
          if (auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
            collectPrintfLoadTypes(*Call);
        if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
          if (const llvm::AllocaInst *Slot =
                  asAllocaPointer(SI->getPointerOperand()))
            AllocaLastValues[Slot] = SI->getValueOperand();
        }
        // writeInstruction still emits `name = ...` for unused non-calls
        // (they are not inlinable when use_empty).  Skip only values that
        // the statement writer does not assign.
        if (Inst.getType()->isVoidTy() || Inst.getType()->isTokenTy())
          continue;
        if (llvm::isa<llvm::AllocaInst>(&Inst))
          continue;
        if (llvm::isa<llvm::CatchSwitchInst, llvm::CatchPadInst,
                      llvm::CleanupPadInst>(&Inst))
          continue;
        if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst))
          if (classifyX86RepStos(Opts.TheArch, *Call) ||
              classifyX86RepMovs(Opts.TheArch, *Call))
            continue;
        if (Analysis.IntrinsicStructVals.count(&Inst))
          continue;
        if (auto *EV = llvm::dyn_cast<llvm::ExtractValueInst>(&Inst))
          if (Analysis.IntrinsicStructNames.count(EV->getAggregateOperand()))
            continue;
        if (Analysis.Inlinable.count(&Inst))
          continue;
        if (Analysis.DeadFrameStores.count(&Inst))
          continue;
        if (isUnusedCallClobber(Inst) || isImportCalleeOnlyCast(Inst))
          continue;
        if ((llvm::isa<llvm::CastInst, llvm::FreezeInst, llvm::PHINode>(
                 &Inst) ||
             isUnknownCopyInst(Inst)) &&
            usersAreDeadCopies(&Inst)) {
          const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
          if (!Phi || !phiPrintedAsJoinCallArg(Phi))
            continue;
        }
        if (auto Imm = foldImmediate(&Inst)) {
          (void)Imm;
          if (!Inst.use_empty() || imageDataVA(&Inst))
            continue;
        }
        if (auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
          if (!LI->isSimple() ||
              isLLVMX86SegmentedAddressSpace(LI->getPointerAddressSpace())) {
            if (!isImportCalleeOnlyLoad(LI) && !isDiscardedRead(*LI))
              NeedsDecl.insert(LI);
            continue;
          }
          if (isImportCalleeOnlyLoad(LI) || computedAllocaLoadIsForwarded(LI) ||
              (typedLoadAccess(*LI) && !readCrossesItsStore(*LI)) ||
              (slotReadAtUses(*LI) &&
               frameSlotAccess(LI->getPointerOperand(),
                               llvmAccessSize(LI->getType()),
                               /*AddressOf=*/false,
                               /*Synthesize=*/false,
                               /*Overlay=*/false, LI->getType())) ||
              (typedIndexAccess(LI->getPointerOperand()) &&
               !readCrossesItsStore(*LI)) ||
              joinFieldDefaultText(asAllocaPointer(LI->getPointerOperand())) ||
              isTypedRecordCursorSlot(
                  asAllocaPointer(LI->getPointerOperand())) ||
              isJoinCallArgAlloca(asAllocaPointer(LI->getPointerOperand())))
            continue;
          if (!valueFeedsPrintedUse(LI))
            continue;
          if (auto Text = ValueTexts.find(LI);
              Text != ValueTexts.end() && !Text->second.empty())
            continue;
        }
        if (auto *CB = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
          if (callDoesNotReturn(*CB) || !ctorThisAddress(*CB).empty() ||
              unreadMsvcThisReturn(*CB))
            continue;
        }
        if (ReturnsNoValue) {
          if (auto *CI = llvm::dyn_cast<llvm::CallInst>(&Inst))
            if (!isCallResultLive(Analysis, CI))
              continue;
        }
        NeedsDecl.insert(&Inst);
      }
    }
  };
  collectDecls(false);
  collectDecls(true);
  AllocaLastValues = SavedLastValues;

  // Name temps in instruction order. NeedsDecl is a pointer set, so
  // iterating it assigns freshVar suffixes in an ASLR-dependent order.
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (!NeedsDecl.count(&Inst))
        continue;
      auto DeclName = getName(&Inst);
      // A later print can hide this value. Drop the declaration when the
      // name never appears in the body, and keep a printed unused assign.
      CallDeclNames.push_back(DeclName);
      emitIndent(1);
      OS << sourceVariableDeclaration(Inst, DeclName) << "\n";
    }
  }

  bool EmittedLocal = false;
  std::set<std::string> DeclaredSlots;
  for (const auto &[_, Slot] : FrameSlots) {
    // Members of the frame record are declared with it.
    if (FrameRecord)
      break;
    if (Slot.Name.empty() || !DeclaredSlots.insert(Slot.Name).second)
      continue;
    emitIndent(1);
    // A whole unit without the program's record definitions declares a
    // record incomplete: a record, or an array of them, is its bytes there,
    // aligned as the record is, which the body reads through casts.
    if (localRecordIsBytes(Slot.Type)) {
      const uint64_t Alignment = localRecordBytesAlignment(Slot.Type);
      OS << "_Alignas(" << Alignment << ") uint8_t " << Slot.Name << "["
         << Slot.Type->Size << "];\n";
    } else if (Slot.Type) {
      noteRecordValue(Slot.Type);
      OS << declarationToC(Slot.Type, Slot.Name) << ";\n";
    } else
      OS << "uint64_t " << Slot.Name << ";\n";
    CallDeclNames.push_back(Slot.Name);
    EmittedLocal = true;
  }

  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst)) {
        // Which members the storage has, or whether the body names it at all,
        // is known behind the body, and there it is declared.
        if (AI == SyntheticFrame && (FrameRecord || IndirectFrameRecord)) {
          CallDeclNames.push_back(rawSourceName(AI));
          EmittedLocal = true;
          emitIndent(1);
          OS << kFrameRecordMarker << "\n";
          continue;
        }
        const bool RawFrame =
            Analysis.RawFrameAllocas.count(AI) ||
            (!Analysis.RawFrameLocations.empty() && AI == SyntheticFrame);
        if (Analysis.DeadFrameAllocas.count(AI) && !RawFrame)
          continue;
        if (!RawFrame && !allocaAddressTaken(AI) &&
            !(isTypedRecordCursorSlot(AI) && cursorSlotIsObserved(AI) &&
              !isThisFieldValueHome(AI)) &&
            !isJoinCallArgAlloca(AI) && !allocaHasPrintedLoad(AI))
          continue;
        auto AllocName = getName(AI);
        // Same rule as instruction temps: an alloca declared for a load that
        // the statement walk never prints is not a live local.
        CallDeclNames.push_back(AllocName);
        EmittedLocal = true;
        emitIndent(1);
        OS << allocaAlignment(*AI);
        auto *AllocTy = AI->getAllocatedType();
        if (auto Type = argumentEnum(AI)) {
          OS << declarationToC(Type, AllocName) << ";\n";
        } else if (auto *ArrTy = llvm::dyn_cast<llvm::ArrayType>(AllocTy)) {
          OS << typeToCLLVM(ArrTy->getElementType()) << " " << AllocName << "["
             << ArrTy->getNumElements() << "];\n";
        } else {
          if (const TypeRef Type = recordPointerAllocaType(AI)) {
            if (std::string Pointer = recordPointerSpelling(*Type->Pointee);
                !Pointer.empty()) {
              OS << Pointer << " " << AllocName << ";\n";
              continue;
            }
          }
          OS << typeToCLLVM(AllocTy) << " " << AllocName << ";\n";
        }
      }
    }
  }

  if (!NeedsDecl.empty() || EmittedLocal)
    OS << "\n";
}

namespace {

bool isCIdentChar(unsigned char C) {
  return (C >= '0' && C <= '9') || (C >= 'A' && C <= 'Z') ||
         (C >= 'a' && C <= 'z') || C == '_';
}

bool lineDeclaresName(llvm::StringRef Line, llvm::StringRef Name,
                      llvm::StringRef ArrayDeclaration = {}) {
  // Fixed array declarations come from their LLVM type. Match the complete
  // spelling so an indexed access or return can never look like a declaration.
  if (!ArrayDeclaration.empty())
    return Line.trim() == ArrayDeclaration;
  if (Name.empty() || Line.find('=') != llvm::StringRef::npos)
    return false;
  bool Found = false;
  size_t Pos = 0;
  while (Pos < Line.size()) {
    const size_t At = Line.find(Name, Pos);
    if (At == llvm::StringRef::npos)
      break;
    const bool Left =
        At == 0 || !isCIdentChar(static_cast<unsigned char>(Line[At - 1]));
    const size_t End = At + Name.size();
    const bool Right = End >= Line.size() ||
                       !isCIdentChar(static_cast<unsigned char>(Line[End]));
    if (Left && Right) {
      Found = true;
      size_t I = End;
      while (I < Line.size() && (Line[I] == ' ' || Line[I] == '\t'))
        ++I;
      // A declaration ends at the semicolon. `for (; cur;) {` is a use.
      if (I >= Line.size() || Line[I] != ';')
        return false;
      ++I;
      while (I < Line.size() && (Line[I] == ' ' || Line[I] == '\t'))
        ++I;
      if (I < Line.size())
        return false;
    }
    Pos = End;
  }
  return Found;
}

std::optional<size_t>
firstNameUseOutsideDecl(llvm::StringRef Text, llvm::StringRef Name,
                        llvm::StringRef ArrayDeclaration = {}) {
  size_t Pos = 0;
  while (Pos < Text.size()) {
    const size_t At = Text.find(Name, Pos);
    if (At == llvm::StringRef::npos)
      return std::nullopt;
    const bool Left =
        At == 0 || !isCIdentChar(static_cast<unsigned char>(Text[At - 1]));
    const size_t End = At + Name.size();
    const bool Right = End >= Text.size() ||
                       !isCIdentChar(static_cast<unsigned char>(Text[End]));
    if (Left && Right) {
      size_t LineStart = Text.rfind('\n', At);
      LineStart = LineStart == llvm::StringRef::npos ? 0 : LineStart + 1;
      size_t LineEnd = Text.find('\n', At);
      if (LineEnd == llvm::StringRef::npos)
        LineEnd = Text.size();
      if (!lineDeclaresName(Text.substr(LineStart, LineEnd - LineStart), Name,
                            ArrayDeclaration))
        return At;
    }
    Pos = End;
  }
  return std::nullopt;
}

std::string
dropUnusedCallDeclsSlow(std::string Text, llvm::ArrayRef<std::string> Names,
                        const llvm::StringMap<std::string> &ArrayDeclarations) {
  for (const std::string &Name : Names) {
    const auto Array = ArrayDeclarations.find(Name);
    const llvm::StringRef ArrayDeclaration =
        Array == ArrayDeclarations.end() ? llvm::StringRef() : Array->second;
    if (Name.empty() || firstNameUseOutsideDecl(Text, Name, ArrayDeclaration))
      continue;
    std::string Out;
    Out.reserve(Text.size());
    size_t Start = 0;
    while (Start < Text.size()) {
      size_t End = Text.find('\n', Start);
      const bool HaveNl = End != std::string::npos;
      if (!HaveNl)
        End = Text.size();
      const llvm::StringRef Line(Text.data() + Start, End - Start);
      if (!lineDeclaresName(Line, Name, ArrayDeclaration))
        Out.append(Text, Start, HaveNl ? End - Start + 1 : End - Start);
      Start = HaveNl ? End + 1 : End;
    }
    Text = std::move(Out);
  }
  return Text;
}

bool isIdentifierName(llvm::StringRef Name) {
  return !Name.empty() &&
         llvm::all_of(Name, [](unsigned char C) { return isCIdentChar(C); });
}

// Both callers supply sorted disjoint half-open line ranges. Compact
// forwards after the last textual query, reusing the function's buffer.
template <class Ranges>
void eraseRenderedLines(std::string &Text, const Ranges &Drops) {
  size_t Read = 0, Write = 0;
  auto KeepUntil = [&](size_t End) {
    const size_t Bytes = End - Read;
    if (Bytes && Read != Write)
      std::char_traits<char>::move(Text.data() + Write, Text.data() + Read,
                                   Bytes);
    Write += Bytes;
  };
  for (const auto &[Begin, End] : Drops) {
    KeepUntil(Begin);
    Read = End;
  }
  KeepUntil(Text.size());
  Text.resize(Write);
}

// Index only queried names, once per immutable rendering. Keep exact token
// and declaration rules, including mentions in comments and string literals.
class RenderedNameUses {
  struct Occurrence {
    size_t At;
    size_t LineStart;
    size_t LineEnd;
  };
  llvm::StringRef Text;
  llvm::StringMap<llvm::SmallVector<Occurrence, 2>> Names;
  std::map<size_t, size_t> DroppedLines;

public:
  RenderedNameUses(llvm::StringRef Text, llvm::ArrayRef<std::string> Candidates)
      : Text(Text) {
    for (const auto &Name : Candidates)
      if (isIdentifierName(Name))
        Names.try_emplace(Name);
    if (Names.empty())
      return;
    for (size_t Start = 0; Start < Text.size();) {
      size_t End = Text.find('\n', Start);
      if (End == llvm::StringRef::npos)
        End = Text.size();
      for (size_t Pos = Start; Pos < End;) {
        if (!isCIdentChar(static_cast<unsigned char>(Text[Pos]))) {
          ++Pos;
          continue;
        }
        const size_t At = Pos;
        while (Pos < End && isCIdentChar(static_cast<unsigned char>(Text[Pos])))
          ++Pos;
        if (auto It = Names.find(Text.substr(At, Pos - At)); It != Names.end())
          It->second.push_back({At, Start, End});
      }
      Start = End == Text.size() ? End : End + 1;
    }
  }

  std::optional<size_t> firstUse(llvm::StringRef Name,
                                 llvm::StringRef ArrayDeclaration = {}) const {
    if (!isIdentifierName(Name))
      return firstNameUseOutsideDecl(Text, Name, ArrayDeclaration);
    const auto It = Names.find(Name);
    if (It == Names.end())
      return std::nullopt;
    for (const auto &Use : It->second) {
      if (DroppedLines.count(Use.LineStart))
        continue;
      if (!lineDeclaresName(Text.slice(Use.LineStart, Use.LineEnd), Name,
                            ArrayDeclaration))
        return Use.At;
    }
    return std::nullopt;
  }

  void dropDeclarations(llvm::StringRef Name,
                        llvm::StringRef ArrayDeclaration) {
    const auto It = Names.find(Name);
    if (It == Names.end())
      return;
    for (const auto &Use : It->second)
      if (!DroppedLines.count(Use.LineStart) &&
          lineDeclaresName(Text.slice(Use.LineStart, Use.LineEnd), Name,
                           ArrayDeclaration))
        DroppedLines.emplace(Use.LineStart,
                             Use.LineEnd + (Use.LineEnd < Text.size()));
  }

  std::string withoutDeclarations(std::string Original) const {
    eraseRenderedLines(Original, DroppedLines);
    return Original;
  }
};

std::string
dropUnusedCallDecls(std::string Text, llvm::ArrayRef<std::string> Names,
                    const llvm::StringMap<std::string> &ArrayDeclarations) {
  // Source expressions are not necessarily identifiers. Retain the original
  // substring rules for that uncommon input rather than tokenizing it.
  if (llvm::any_of(Names, [](const std::string &Name) {
        return !Name.empty() && !isIdentifierName(Name);
      }))
    return dropUnusedCallDeclsSlow(std::move(Text), Names, ArrayDeclarations);
  RenderedNameUses Uses(Text, Names);
  for (const std::string &Name : Names) {
    const auto Array = ArrayDeclarations.find(Name);
    const llvm::StringRef Declaration =
        Array == ArrayDeclarations.end() ? llvm::StringRef() : Array->second;
    if (!Name.empty() && !Uses.firstUse(Name, Declaration))
      Uses.dropDeclarations(Name, Declaration);
  }
  return Uses.withoutDeclarations(std::move(Text));
}

std::string
dropUnreferencedFallthroughEHLabels(std::string Text,
                                    llvm::ArrayRef<std::string> Labels) {
  struct Mention {
    size_t Count = 0;
    size_t Definition = std::string::npos;
  };
  llvm::StringMap<Mention> Mentions;
  for (const std::string &Label : Labels) {
    if (!Label.empty() &&
        std::all_of(Label.begin(), Label.end(),
                    [](unsigned char C) { return isCIdentChar(C); }))
      Mentions[Label];
  }
  if (Mentions.empty())
    return Text;

  // Count exact C identifier tokens throughout the rendered function. A
  // mention even in a comment or string retains the label conservatively.
  const llvm::StringRef Source(Text);
  for (size_t Pos = 0; Pos < Source.size();) {
    if (!isCIdentChar(static_cast<unsigned char>(Source[Pos]))) {
      ++Pos;
      continue;
    }
    const size_t Start = Pos;
    while (Pos < Source.size() &&
           isCIdentChar(static_cast<unsigned char>(Source[Pos])))
      ++Pos;
    auto It = Mentions.find(Source.substr(Start, Pos - Start));
    if (It == Mentions.end())
      continue;
    ++It->second.Count;
    if ((Start == 0 || Source[Start - 1] == '\n') && Pos + 1 < Source.size() &&
        Source[Pos] == ':' && Source[Pos + 1] == '\n')
      It->second.Definition = Start;
  }

  std::vector<std::pair<size_t, size_t>> Drops;
  for (const auto &Entry : Mentions)
    if (Entry.getValue().Count == 1 &&
        Entry.getValue().Definition != std::string::npos)
      Drops.emplace_back(Entry.getValue().Definition,
                         Entry.getValue().Definition + Entry.getKey().size() +
                             2);
  std::sort(Drops.begin(), Drops.end());
  eraseRenderedLines(Text, Drops);
  return Text;
}

} // namespace

// The unoptimized IR has no tail marker. Require the entire def-use chain
// from an opaque entry seed or live slot load to a returned indirect call. Only
// the original instruction and its unwind extent establish the tail transfer.
static bool isRegisterTailTransfer(
    const llvm::Function &Fn, Arch Architecture,
    const c_stub::COFFRegisterThunk &Thunk,
    llvm::function_ref<bool(const llvm::Value *)> BindDispatchSlot) {
  if (Fn.size() != 1 || !Fn.arg_empty() || Fn.isVarArg() ||
      !Fn.getReturnType()->isIntegerTy(64) || Fn.doesNotReturn() ||
      Fn.hasPersonalityFn() || Fn.getCallingConv() != llvm::CallingConv::C)
    return false;
  auto I = Fn.front().begin();
  const auto End = Fn.front().end();
  const auto Next = [&]() -> const llvm::Instruction * {
    return I == End ? nullptr : &*I++;
  };
  const auto *Seed = Next();
  if (!Seed || Seed->getType() != Fn.getReturnType())
    return false;
  if (Thunk.DispatchSlot) {
    const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Seed);
    if (!Load || Load->isAtomic() || Load->getPointerAddressSpace() ||
        !BindDispatchSlot(Load->getPointerOperand()))
      return false;
  } else {
    const auto *Unknown = llvm::dyn_cast<llvm::CallInst>(Seed);
    if (!Unknown || !llvm_source_unknown::isValue(Unknown) ||
        !Unknown->arg_empty() ||
        !Unknown->getCalledFunction()->doesNotAccessMemory())
      return false;
  }
  auto *Address = llvm::dyn_cast_or_null<llvm::IntToPtrInst>(Next());
  auto *Call = llvm::dyn_cast_or_null<llvm::CallInst>(Next());
  if (!Address || Address->getOperand(0) != Seed ||
      Address->getAddressSpace() || !Call ||
      Call->getCalledOperand() != Address ||
      Call->getFunctionType() != Fn.getFunctionType() ||
      Call->hasOperandBundles() ||
      Call->getCallingConv() != Fn.getCallingConv() || Call->doesNotReturn() ||
      Call->isNoTailCall())
    return false;
  const auto *Last = Next();
  // AArch64 can also have an unused unknown second result.
  if (Architecture == Arch::AArch64 && llvm_source_unknown::isValue(Last) &&
      Last->use_empty() && Last->getType() == Fn.getReturnType() &&
      llvm::cast<llvm::CallInst>(Last)->arg_empty())
    Last = Next();
  auto *Return = llvm::dyn_cast_or_null<llvm::ReturnInst>(Last);
  return Return && Return->getReturnValue() == Call && I == End;
}

bool c_detail::needsWin32RuntimeStorage(const BinaryImage &Image, va_t Entry) {
  if (!Entry || Image.Arch != Arch::X86 || !Image.isCOFF() ||
      Image.Bits != Bitness::Bits32 || Image.IsRelocatable)
    return false;
  if (c_stub::Win32StackReport::read(Image, Entry) ||
      c_stub::Win32RegistrationPrologue::read(Image, Entry) ||
      c_stub::Win32Onexit::read(Image, Entry))
    return true;
  // A split prologue owns the report even if its tail, not the prologue,
  // performs the stores. Check the complete layout at the original entry.
  for (unsigned Args : {0u, 1u, 3u})
    if (c_stub::Win32ContextReport::read(Image, Entry, Args))
      return true;
  for (unsigned Args : {0u, 1u})
    if (auto Body = c_stub::win32CxxBody(Image, Entry, Args);
        Body && Body->Word)
      return true;
  return false;
}

bool LLVMCWriter::writeWin32ContextReport(llvm::Function &Fn, va_t Entry) {
  auto Plain = [&](llvm::Function &F) {
    return SelectedFunctions.contains(F) && !F.isDeclaration() &&
           F.getReturnType()->isIntegerTy(32) && !F.isVarArg() &&
           F.getCallingConv() == llvm::CallingConv::C &&
           !isLocalSourceDefinition(F) && !debugFunction(F) &&
           !F.hasFnAttribute(llvm_analysis_dispatch::FunctionAttribute) &&
           !F.hasFnAttribute(windows_eh_md::MsvcSourceRefusal) &&
           !carriesSEHScopeTable(F) &&
           !userDeclaresRoutine(functionIdentifier(F)) &&
           !definitionSourceTypes(F).Result.Type &&
           llvm::all_of(F.args(),
                        [](auto &A) { return A.getType()->isIntegerTy(32); });
  };
  constexpr unsigned Prologue = 3;
  auto Start = Entry;
  llvm::Function *Body = &Fn;
  llvm::Function *Outer = nullptr;
  auto Original = [](const llvm::Function &F) -> std::optional<va_t> {
    if (auto A = rewrite_source::getOriginalVA(F))
      return *A;
    else
      llvm::consumeError(A.takeError());
    return std::nullopt;
  };
  if (Fn.arg_size() == 1 && Opts.PrecallMemory == Win64PrecallMemory::None) {
    if (auto R = c_stub::Win32StackReport::read(*Img, Entry)) {
      if (!Plain(Fn) || userDeclaresRoutine("memset") ||
          userDeclaresRoutine("IsProcessorFeaturePresent") ||
          userDeclaresRoutine("IsDebuggerPresent") ||
          userDeclaresRoutine("SetUnhandledExceptionFilter") ||
          userDeclaresRoutine("UnhandledExceptionFilter"))
        return false;
      DefinitionDeclarations[&Fn] =
          R->writeOriginal(OS.stream(), functionIdentifier(Fn), "uint32_t",
                           namedImageObject(Img->Base), Img->Base);
      return true;
    }
  }
  if (Fn.arg_size() == 2 && Fn.use_empty() && Plain(Fn) &&
      Opts.PrecallMemory == Win64PrecallMemory::None) {
    const auto Frame = c_stub::Win32RegistrationPrologue::read(*Img, Entry);
    if (!Frame || userDeclaresRoutine("_except_handler4_common"))
      return false;
    llvm::Function *Translate = nullptr;
    llvm::Function *Check = nullptr;
    for (auto &F : *Fn.getParent()) {
      if (F.isDeclaration() || !SelectedFunctions.contains(F))
        continue;
      const auto VA = Original(F);
      if (VA == Frame->Translate)
        Translate = &F;
      if (VA == Frame->Check)
        Check = &F;
    }
    if (!Translate || !Plain(*Translate) || Translate->arg_size() != 1 ||
        !Check || Check->arg_size() != 1 || Check->isVarArg() ||
        Check->getCallingConv() != llvm::CallingConv::C ||
        !Check->getArg(0)->getType()->isIntegerTy(32) ||
        isLocalSourceDefinition(*Check) || debugFunction(*Check) ||
        userDeclaresRoutine(functionIdentifier(*Check)))
      return false;
    const std::string Object = namedImageObject(Img->Base) + "+" +
                               std::to_string(Frame->Cookie - Img->Base);
    DefinitionDeclarations[&Fn] = Frame->write(
        OS.stream(), functionIdentifier(Fn), "uint32_t", Object,
        functionIdentifier(*Translate), functionIdentifier(*Check));
    return true;
  }
  // A split entry is valid only with its one caller, a three-byte
  // prologue falling straight through. Do not fabricate a frame for
  // a separately selected interior entry or an address-taken target.
  const auto *Bytes = Img->readVA(Start, Prologue);
  if (!Bytes || (Bytes[0] != 0x55 && Bytes[0] != 0x81))
    return false;
  // Without simplification the prologue also has an empty setup block.
  // In either form it must do nothing but return its sole direct call.
  const auto Forwarded = [](llvm::Function &F) -> llvm::Function * {
    if (F.empty() || !F.arg_empty() || F.size() > 2)
      return nullptr;
    auto *BB = &F.front();
    if (F.size() == 2) {
      auto *Jump = llvm::dyn_cast<llvm::UncondBrInst>(BB->getTerminator());
      if (BB->size() != 1 || !Jump || Jump->getSuccessor(0) != &F.back() ||
          F.back().hasAddressTaken())
        return nullptr;
      BB = &F.back();
    }
    if (BB->size() != 2)
      return nullptr;
    auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(BB->getTerminator());
    auto *Call = llvm::dyn_cast<llvm::CallInst>(&BB->front());
    if (!Ret || !Call || !Call->arg_empty() || Ret->getReturnValue() != Call)
      return nullptr;
    return Call->getCalledFunction();
  };
  if (Fn.arg_empty()) {
    if (Bytes[0] == 0x81 && Bytes[1] == 0xec && Fn.hasOneUse() &&
        Start >= Prologue) {
      if (auto *C = llvm::dyn_cast<llvm::CallInst>(*Fn.user_begin())) {
        Outer = C->getFunction();
        Start -= Prologue;
      }
    } else if (Bytes[0] == 0x55 && Bytes[1] == 0x8b && Bytes[2] == 0xec) {
      if (auto *Dest = Forwarded(Fn); Dest && Dest->arg_empty() &&
                                      Dest->hasOneUse() &&
                                      Original(*Dest) == Start + Prologue) {
        Outer = &Fn;
        Body = Dest;
      }
    }
  }
  if (auto Report =
          c_stub::Win32ContextReport::read(*Img, Start, Body->arg_size());
      Report && Plain(*Body) &&
      (!Outer ||
       (Plain(*Outer) && Original(*Outer) == Start &&
        !Img->functionHasBytePatch(Start + Prologue) && Body->hasOneUse() &&
        Original(*Body) == Start + Prologue && Forwarded(*Outer) == Body))) {
    llvm::Function *Submit = nullptr;
    bool Query = false;
    for (auto &B : *Body)
      for (auto &I : B)
        if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&I)) {
          if (auto *Callee = Call->getCalledFunction()) {
            if (!Callee->isDeclaration() &&
                Original(*Callee) == Report->Submit &&
                Callee->arg_size() == 1 &&
                Callee->getReturnType()->isIntegerTy(32) &&
                Callee->getArg(0)->getType()->isIntegerTy(32))
              Submit = Callee;
          } else if (Call->arg_size() == 1 &&
                     Call->getType()->isIntegerTy(32)) {
            Query = boundImportCallee(*Call) == "IsProcessorFeaturePresent";
          }
        }
    if (Query && Submit && !userDeclaresRoutine("IsProcessorFeaturePresent")) {
      const std::string Name = functionIdentifier(Fn);
      if (&Fn == Outer) {
        const std::string Decl = "uint32_t " + Name + "(void)";
        OS << "__attribute__((naked)) " << Decl
           << " {\n"
              "    __asm__(\"pushl %ebp\\n\\tmovl %esp, %ebp\\n\\tjmp _"
           << functionIdentifier(*Body) << "\");\n}\n";
        DefinitionDeclarations[&Fn] = Decl;
      } else {
        const auto Address = [&](uint32_t VA) {
          return namedImageObject(Img->Base) + " + " +
                 std::to_string(VA - Img->Base);
        };
        c_stub::Win32ContextReport::Bindings Storage;
        Storage.Eax = Address(Report->Eax);
        Storage.Record = Address(Report->Record);
        Storage.Info = Address(Report->Info);
        if (!Report->Args)
          for (unsigned I = 0; I != 2; ++I)
            Storage.Cookies[I] = Address(Report->Cookies[I]);
        const std::vector<std::string> Parameters(Report->Args, "uint32_t");
        DefinitionDeclarations[&Fn] = Report->write(
            OS.stream(), Name, Storage, functionIdentifier(*Submit),
            Outer != nullptr, "uint32_t", Parameters);
      }
      return true;
    }
  }
  return false;
}

static llvm::StringRef nativeFrameAttribute(const llvm::Function &Fn) {
  return Fn.hasFnAttribute("neverd.x86_linux_frame")
             ? "neverd.x86_linux_frame"
             : "neverd.x64_dispatch_frame";
}

void LLVMCWriter::writeFunction(llvm::Function &Fn) {
  // A native registration frame whose callbacks C cannot state keeps its
  // frame intrinsics. A unit that names what it leaves out says why.
  if (LeavesOutRefusedDefinitions &&
      Fn.hasFnAttribute(llvmc::RegistrationFrameRefusal))
    throw std::runtime_error("x86 registration frame has no C form: " +
                             Fn.getFnAttribute(llvmc::RegistrationFrameRefusal)
                                 .getValueAsString()
                                 .str());
  // A C++ landing pad C cannot enter as the personality would stays out.
  if (Fn.hasFnAttribute(llvmc::ItaniumExceptionRefusal))
    throw std::runtime_error("C++ exception flow has no C form: " +
                             Fn.getFnAttribute(llvmc::ItaniumExceptionRefusal)
                                 .getValueAsString()
                                 .str());
  // A pad value without its slot would print as a variable nothing assigns.
  if (Fn.hasFnAttribute(llvmc::PadValueRefusal))
    throw std::runtime_error(
        "exception pad value has no C form: " +
        Fn.getFnAttribute(llvmc::PadValueRefusal).getValueAsString().str());
  if (isLinuxVerwObject(Fn)) {
    OS << X86LinuxVerwObject;
    return;
  }
  const bool LinuxFrame = Fn.hasFnAttribute("neverd.x86_linux_frame");
  const auto FrameAttribute = nativeFrameAttribute(Fn);
  if (Fn.hasFnAttribute(FrameAttribute)) {
    if (!EmitFunctionWrapper ||
        (Opts.TheArch != Arch::X64 &&
         !(LinuxFrame && Opts.TheArch == Arch::X86)) ||
        (LinuxFrame &&
         (!Img || Fn.hasFnAttribute("neverd.x64_dispatch_frame"))))
      throw std::invalid_argument(
          "physical bridge requires a complete x86 function");
    const auto Assembly = Fn.getFnAttribute(FrameAttribute).getValueAsString();
    std::string LLVMAssembly;
    for (char C : Assembly) {
      LLVMAssembly += C;
      if (C == '$')
        LLVMAssembly += C;
    }
    const auto *Call = Fn.size() == 1 && Fn.front().size() == 2
                           ? llvm::dyn_cast<llvm::CallInst>(&Fn.front().front())
                           : nullptr;
    const auto *Native =
        Call ? llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand())
             : nullptr;
    if (!Fn.hasFnAttribute(llvm::Attribute::Naked) ||
        Fn.getCallingConv() !=
            (LinuxFrame ? llvm::CallingConv::C : llvm::CallingConv::Win64) ||
        !Native || !Call->arg_empty() || !Call->getType()->isVoidTy() ||
        !Native->hasSideEffects() || Native->getAsmString() != LLVMAssembly ||
        Native->getConstraintString() != "~{memory}" ||
        !llvm::isa<llvm::UnreachableInst>(Fn.front().back()))
      throw std::invalid_argument("physical dispatch bridge body was changed");
    if (Img) {
      auto Address = rewrite_source::getOriginalVA(Fn);
      if (!Address)
        throw std::invalid_argument(llvm::toString(Address.takeError()));
      std::string Expected;
      if (*Address) {
        if (LinuxFrame) {
          if (const auto *S = Img->findSymbolAt(**Address))
            Expected = x86LinuxNativeFrame(*Img, **Address, S->Name);
        } else if (const auto Frame = x64DispatchFrame(*Img, **Address))
          Expected = x64DispatchFrameAssembly(*Frame);
      }
      if (Expected.empty() || Expected != Assembly)
        throw std::invalid_argument(
            "physical dispatch bridge image was changed");
    }
  }
  if (Fn.hasFnAttribute("neverd.x86_get_pc_thunk") && EmitFunctionWrapper) {
    unsigned Reg = 0;
    if (Fn.getFnAttribute("neverd.x86_get_pc_thunk")
            .getValueAsString()
            .getAsInteger(10, Reg) ||
        Reg >= 8 || Reg == 4 || !Fn.hasFnAttribute(llvm::Attribute::Naked))
      throw std::invalid_argument("invalid i386 get-PC helper metadata");
    const auto *Call = Fn.size() == 1 && Fn.front().size() == 2
                           ? llvm::dyn_cast<llvm::CallInst>(&Fn.front().front())
                           : nullptr;
    const auto *Assembly =
        Call ? llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand())
             : nullptr;
    if (!Assembly || !Call->arg_empty() || !Call->getType()->isVoidTy() ||
        !Assembly->hasSideEffects() ||
        Assembly->getAsmString() != x86GetPcThunkAssembly(Reg) ||
        Assembly->getConstraintString() != "~{memory}" ||
        !llvm::isa<llvm::UnreachableInst>(Fn.front().back()))
      throw std::invalid_argument(
          "i386 get-PC helper body no longer matches its metadata");
    const std::string Identifier = functionIdentifier(Fn);
    std::string Symbol;
    if (auto It = FunctionSpellings.find(&Fn);
        Opts.EmitComments && It != FunctionSpellings.end())
      Symbol = symbolComment(It->second.Symbol, Identifier);
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    c_stub::writeGetPcThunk(Stream, Identifier, typeToCLLVM(Fn.getReturnType()),
                            Reg, Symbol);
    OS << Text;
    return;
  }

  if (Img && !Fn.isDeclaration()) {
    std::optional<uint64_t> Entry;
    if (auto VA = rewrite_source::getOriginalVA(Fn))
      Entry = *VA;
    else
      llvm::consumeError(VA.takeError());
    if (Entry && EmitFunctionWrapper && Opts.Format == BinaryFormat::COFF &&
        Opts.TheArch == Arch::X86 && Fn.getReturnType()->isIntegerTy(32) &&
        Fn.arg_size() <= 3 && !Fn.isVarArg() &&
        isOriginalImageStorageBase(Img->Base) &&
        writeWin32ContextReport(Fn, *Entry))
      return;
    if (Entry && EmitFunctionWrapper && Opts.Format == BinaryFormat::COFF &&
        Opts.PrecallMemory == Win64PrecallMemory::None &&
        Opts.TheArch == Arch::AArch64 && Fn.arg_empty() && !Fn.isVarArg() &&
        !Fn.doesNotReturn() && !Fn.hasPersonalityFn() &&
        Fn.getCallingConv() == llvm::CallingConv::C &&
        (Fn.getReturnType()->isVoidTy() ||
         (!Opts.PreserveLLVMFunctionTypes &&
          llvm_value_provenance::returnsNoValue(Fn))))
      if (auto Leaf = c_stub::coffArm64RegisterLeaf(*Img, *Entry);
          Leaf && !debugFunction(Fn) && !isLocalSourceDefinition(Fn) &&
          !getLLVMAArch64ReturnProtection(Fn) &&
          !definitionSourceTypes(Fn).Result.Type &&
          !Fn.hasFnAttribute(llvm_analysis_dispatch::FunctionAttribute) &&
          !Fn.hasFnAttribute(windows_eh_md::MsvcSourceRefusal) &&
          !carriesSEHScopeTable(Fn) &&
          !userDeclaresRoutine(functionIdentifier(Fn))) {
        writeExceptionAnnotation(Fn);
        DefinitionDeclarations[&Fn] =
            Leaf->write(OS.stream(), functionIdentifier(Fn));
        return;
      }
    if (Entry && EmitFunctionWrapper && Opts.Format == BinaryFormat::COFF &&
        Opts.PrecallMemory == Win64PrecallMemory::None && Fn.size() == 1 &&
        Fn.arg_empty()) {
      const auto Thunk = c_stub::coffRegisterThunk(*Img, *Entry, Opts.TheArch);
      std::string SlotAddress;
      auto BindSlot = [&](const llvm::Value *Pointer) {
        if (imageDataVA(Pointer) != Thunk->DispatchSlot)
          return false;
        if (auto Backing = imageByteArrayPointer(Pointer, sizeof(uint64_t)))
          SlotAddress = *Backing;
        else if (auto Name = imageDataCName(Pointer); !Name.empty())
          SlotAddress = "&" + Name;
        return !SlotAddress.empty();
      };
      if (Thunk && isRegisterTailTransfer(Fn, Opts.TheArch, *Thunk, BindSlot) &&
          !isLocalSourceDefinition(Fn) && !debugFunction(Fn) &&
          !getLLVMAArch64ReturnProtection(Fn) &&
          !definitionSourceTypes(Fn).Result.Type &&
          !Fn.hasFnAttribute(llvm_analysis_dispatch::FunctionAttribute) &&
          !Fn.hasFnAttribute(windows_eh_md::MsvcSourceRefusal) &&
          !carriesSEHScopeTable(Fn) &&
          !userDeclaresRoutine(functionIdentifier(Fn))) {
        const std::string Identifier = functionIdentifier(Fn);
        std::string Symbol;
        if (auto It = FunctionSpellings.find(&Fn);
            Opts.EmitComments && It != FunctionSpellings.end())
          Symbol = symbolComment(It->second.Symbol, Identifier);
        writeExceptionAnnotation(Fn);
        DefinitionDeclarations[&Fn] =
            Thunk->write(OS.stream(), Identifier,
                         typeToCLLVM(Fn.getReturnType()), Symbol, SlotAddress);
        return;
      }
    }
    if (const std::string Import =
            Entry ? c_stub::variadicImportOfStub(*Img, *Entry) : std::string();
        !Import.empty()) {
      std::string Text;
      llvm::raw_string_ostream Stub(Text);
      // The stub is named for its import where it is called; its definition
      // keeps the function's own name, as HighC prints it.
      std::string Name = functionIdentifier(Fn);
      if (Name == Import)
        Name = canonicalizeCProjectionIdentifier(
            cNameOfGlobal(Fn.getName(), /*Declaration=*/false), "nd_function");
      c_stub::writeVariadicImportStub(
          Stub, c_stub::variadicStubName(Name, Import, *Entry), Import, {},
          libc::libcVariadicForward(Import), libcVariant(), Opts.TheArch,
          Opts.Format, Img, *Entry);
      OS << Text;
      return;
    }
  }
  // Analysis-only EH still emits the same native instruction expressions.
  // Their fallback macros and target attributes belong to every definition.
  if (EmitFunctionWrapper)
    OS << x86NativeFunctionPreamble(Fn, Opts.TheArch);
  if (GuardAnalysisOnlyFunctions && isAnalysisOnlyFunction(Fn) &&
      (Fn.hasFnAttribute(llvm_analysis_dispatch::FunctionAttribute) ||
       Fn.hasFnAttribute(language_eh_md::ItaniumUnloweredAttribute) ||
       Fn.hasFnAttribute(GoSourceRefusalAttribute) ||
       Fn.hasFnAttribute(windows_eh_md::MsvcSourceRefusal) ||
       functionHasWindowsEHPads(Fn) || functionNeedsAnalysisOnlyEHWrap(Fn) ||
       carriesSEHScopeTable(Fn))) {
    writeAnalysisOnlyFunction(Fn);
    return;
  }
  writeFunctionProjection(Fn);
}

void LLVMCWriter::writeAnalysisOnlyFunction(llvm::Function &Fn) {
  if (const auto Bridge =
          Fn.getFnAttribute(windows_eh_md::MsvcSourceBridgeRefusal);
      Bridge.isValid())
    OS << "#error \"" << Bridge.getValueAsString() << "\"\n";
  if (Opts.EmitComments) {
    if (Fn.hasFnAttribute(llvm_analysis_dispatch::FunctionAttribute))
      OS << "/* neverd.analysis-only: tentative control flow or deferred "
            "native state proof; not binary-output evidence. */\n";
    else if (Fn.hasFnAttribute(language_eh_md::ItaniumUnloweredAttribute))
      OS << "/* neverd.analysis-only: recovered C++ exception flow as readable "
            "C; "
         << llvmc::itaniumUnloweredReason(Fn) << ". */\n";
    else if (Fn.hasFnAttribute(GoSourceRefusalAttribute))
      OS << "/* neverd.analysis-only: recovered Go defer, panic and recover as "
            "readable C; "
         << Fn.getFnAttribute(GoSourceRefusalAttribute).getValueAsString()
         << ". */\n";
    else if (Fn.hasFnAttribute(windows_eh_md::MsvcSourceRefusal))
      OS << "/* neverd.analysis-only: recovered Windows SEH/C++ as readable C; "
         << Fn.getFnAttribute(windows_eh_md::MsvcSourceRefusal)
                .getValueAsString()
         << ". */\n";
    else
      OS << "/* neverd.analysis-only: recovered Windows SEH/C++ as readable C. "
            "*/\n";
  }
  writeFunctionProjection(Fn);
}

namespace {
bool isCallIdentifierByte(char C) { return llvm::isAlnum(C) || C == '_'; }

/// Whether \p Text prints \p Call just once. A longer name that ends in
/// the same spelling is another call.
bool printedOnce(llvm::StringRef Text, llvm::StringRef Call) {
  bool Seen = false;
  for (size_t At = Text.find(Call); At != llvm::StringRef::npos;
       At = Text.find(Call, At + 1)) {
    if (At && isCallIdentifierByte(Text[At - 1]))
      continue;
    if (Seen)
      return false;
    Seen = true;
  }
  return Seen;
}

/// A simple call starts with an identifier and contains just the pair
/// of parentheses around its arguments. Index these raw byte ranges
/// lazily, preserving the spelling test even in comments or literals.
class PrintedCalls {
public:
  explicit PrintedCalls(llvm::StringRef Text) : Text(Text) {}

  bool once(llvm::StringRef Call) {
    if (!simple(Call))
      return printedOnce(Text, Call);
    if (Lookups++ == ::neverd::limits::backend::kLLVMCIndexSimpleCallsAfter)
      index();
    if (!Repeated)
      return printedOnce(Text, Call);
    const auto It = Repeated->find(Call);
    return It != Repeated->end() && !It->second;
  }

private:
  static bool simple(llvm::StringRef Call) {
    const size_t Open = Call.find('(');
    return Open != llvm::StringRef::npos && Open != 0 && Call.ends_with(")") &&
           llvm::all_of(Call.take_front(Open), isCallIdentifierByte) &&
           Call.drop_front(Open + 1).drop_back().find_first_of("()") ==
               llvm::StringRef::npos;
  }

  void index() {
    auto &Seen = Repeated.emplace();
    size_t Open = llvm::StringRef::npos;
    for (size_t I = 0; I != Text.size(); ++I) {
      if (Text[I] == '(') {
        Open = I;
      } else if (Text[I] == ')' && Open != llvm::StringRef::npos) {
        size_t Start = Open;
        while (Start && isCallIdentifierByte(Text[Start - 1]))
          --Start;
        if (Start != Open) {
          auto [At, Added] = Seen.try_emplace(Text.slice(Start, I + 1), false);
          if (!Added)
            At->second = true;
          if (Seen.size() >
              ::neverd::limits::backend::kMaxLLVMCIndexedCallSpellings) {
            // An incomplete index cannot prove uniqueness. Use the exact
            // text search for the rest of this rendering.
            Repeated.reset();
            return;
          }
        }
        Open = llvm::StringRef::npos;
      }
    }
  }

  llvm::StringRef Text;
  size_t Lookups = 0;
  std::optional<llvm::DenseMap<llvm::StringRef, bool>> Repeated;
};

// Optimization can append a split precondition block containing try.begin
// after its protected body. Restore that entry's lexical position only when
// the CFG proves a closed, single-entry range already contiguous in the
// normal block walk. No edge, instruction or exception scope is changed.
void restoreSEHRangeEntryOrder(llvm::Function &Fn) {
  llvm::InvokeInst *Begin = nullptr;
  llvm::InvokeInst *End = nullptr;
  for (auto &BB : Fn) {
    auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator());
    auto *Callee = Invoke ? Invoke->getCalledFunction() : nullptr;
    if (!Callee)
      continue;
    if (Callee->getIntrinsicID() == llvm::Intrinsic::seh_try_begin) {
      if (Begin)
        return;
      Begin = Invoke;
    } else if (Callee->getIntrinsicID() == llvm::Intrinsic::seh_try_end) {
      if (End)
        return;
      End = Invoke;
    }
  }
  if (!Begin || !End || Begin->getUnwindDest() != End->getUnwindDest())
    return;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Body, Normal;
  collectNormalReachable(Fn, Normal);
  llvm::SmallVector<const llvm::BasicBlock *, 16> Work{Begin->getNormalDest()};
  while (!Work.empty()) {
    const auto *BB = Work.pop_back_val();
    if (BB == Begin->getParent() || !Normal.count(BB))
      return;
    if (!Body.insert(BB).second || BB == End->getParent())
      continue;
    const auto *Term = BB->getTerminator();
    if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
      if (Invoke->getUnwindDest() != Begin->getUnwindDest())
        return;
      Work.push_back(Invoke->getNormalDest());
    } else {
      if (Term->getNumSuccessors() == 0)
        return;
      for (const auto *Successor : llvm::successors(BB))
        Work.push_back(Successor);
    }
  }
  if (!Body.count(End->getParent()))
    return;
  for (const auto *BB : Body)
    for (const auto *Pred : llvm::predecessors(BB))
      if (!Body.count(Pred) &&
          !(BB == Begin->getNormalDest() && Pred == Begin->getParent()))
        return;
  bool Inside = false, Ended = false, BeginAfter = false;
  for (auto &BB : Fn) {
    if (&BB == Begin->getParent()) {
      BeginAfter = Ended;
      continue;
    }
    if (!Normal.count(&BB))
      continue;
    if (Body.count(&BB)) {
      if (Ended || (!Inside && &BB != Begin->getNormalDest()))
        return;
      Inside = true;
      if (&BB == End->getParent())
        Ended = true;
    } else if (Inside && !Ended) {
      return;
    }
  }
  if (BeginAfter)
    Begin->getParent()->moveBefore(Begin->getNormalDest()->getIterator());
}

struct SEHBlockClause {
  const llvm::CatchSwitchInst *Dispatch = nullptr;
  const llvm::CatchPadInst *Pad = nullptr;
  const llvm::BasicBlock *Handler = nullptr;
  const llvm::CleanupPadInst *Cleanup = nullptr;
  llvm::SmallVector<const llvm::BasicBlock *, 4> CleanupBody;
  // A closed inner try consists of one block between the two markers.
  // It belongs to the funclet, never to the parent's normal CFG.
  const llvm::InvokeInst *NestedBegin = nullptr;
  bool LinearCleanup = true;
  const llvm::BasicBlock *Unwind = nullptr;
  /// The block a `__finally`'s handler resumes this function at by its local
  /// unwind on every way out, and the catch that does
  /// (windows_eh_md::HandlerResume).
  const llvm::BasicBlock *ResumeTo = nullptr;
  const llvm::BasicBlock *ResumeCatch = nullptr;
  /// The function's own blocks a `__finally`'s body jumps out to, as a
  /// `goto` or a `return` in it does: each goes on under the scopes around
  /// the `__finally`.
  llvm::SmallVector<const llvm::BasicBlock *, 2> Exits;
  /// The funclet names no scope it unwinds to, as one that only jumps out:
  /// Unwind is the scope its range begins in.
  bool UnwindFromRange = false;
};

// Fragments of a finally can differ in the source range they cover.
// Neither a different handler nor a local-unwind call is a duplicate.
static bool sameRangeHandler(const llvm::CallInst *A, const llvm::CallInst *B) {
  using namespace windows_eh_md;
  if (!A || !B)
    return A == B;
  auto Left = A->getOperandBundle(ProvenanceBundle)->Inputs;
  auto Right = B->getOperandBundle(ProvenanceBundle)->Inputs;
  if (Left.size() != ProvenanceOperandCount || Left.size() != Right.size())
    return false;
  for (unsigned I = 0; I < Left.size(); ++I)
    if (!llvm::isa<llvm::ConstantInt>(Left[I].get()) ||
        !llvm::isa<llvm::ConstantInt>(Right[I].get()) ||
        (I != ProvenanceRegion && Left[I].get() != Right[I].get()))
      return false;
  auto Is = [&](unsigned I, unsigned Value) {
    return llvm::cast<llvm::ConstantInt>(Left[I].get())->equalsInt(Value);
  };
  return Is(ProvenanceVersion, ProvenanceSchemaVersion) &&
         Is(ProvenanceModel,
            static_cast<unsigned>(NativeProvenanceModel::SEH)) &&
         Is(ProvenanceRole,
            static_cast<unsigned>(NativeProvenanceRole::RegionDispatch));
}

// A nested finally can split the outer filter into two funclets.
// Keep one __except only if both deliver exactly the exception code
// to the same PHI. Nothing else from either pad may be observed.
static bool sameExceptionCodeHandler(const SEHBlockClause &A,
                                     const SEHBlockClause &B) {
  if (!A.Dispatch || !B.Dispatch || A.Unwind || B.Unwind ||
      A.Handler != B.Handler || A.Pad->arg_size() != 1 ||
      B.Pad->arg_size() != 1)
    return false;
  const auto *Left = A.Pad->getArgOperand(0);
  const auto *Right = B.Pad->getArgOperand(0);
  if (Left != Right) {
    const auto *F = llvm::dyn_cast<llvm::Function>(Left);
    const auto *G = llvm::dyn_cast<llvm::Function>(Right);
    if (!F || !G || !isSEHFilterAdapter(*F) || !isSEHFilterAdapter(*G))
      return false;
    const auto &Parent = *A.Dispatch->getFunction();
    const auto X = matchSEHFilterAdapter(*F, Parent);
    const auto Y = matchSEHFilterAdapter(*G, Parent);
    if (!X || !Y || X->Filter != Y->Filter || X->Frame != Y->Frame ||
        X->Offset != Y->Offset)
      return false;
  }
  const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&A.Handler->front());
  if (!Phi || llvm::isa<llvm::PHINode>(Phi->getNextNode()))
    return false;
  auto OnlyCode = [&](const SEHBlockClause &C, const llvm::CallInst *&Range) {
    const auto *BB = C.Pad->getParent();
    if (&BB->front() != C.Pad || BB->hasAddressTaken() ||
        C.Dispatch->getParent()->hasAddressTaken() ||
        &C.Dispatch->getParent()->front() != C.Dispatch)
      return false;
    const auto *Code = llvm::dyn_cast<llvm::CallInst>(C.Pad->getNextNode());
    if (!Code || Code->getIntrinsicID() != llvm::Intrinsic::eh_exceptioncode ||
        Code->getArgOperand(0) != C.Pad || Code->hasOperandBundles() ||
        Code->hasMetadata() || !Code->hasOneUse() ||
        Phi->getIncomingValueForBlock(BB) != Code)
      return false;
    const auto *I = Code->getNextNode();
    if (const auto *M = llvm::dyn_cast<llvm::CallInst>(I)) {
      if (M->getIntrinsicID() != llvm::Intrinsic::sideeffect ||
          M->getNumOperandBundles() != 2 || M->hasMetadata() ||
          M->countOperandBundlesOfType(windows_eh_md::ProvenanceBundle) != 1)
        return false;
      const auto T = M->getOperandBundle("funclet");
      if (!T || T->Inputs.size() != 1 || T->Inputs.front().get() != C.Pad)
        return false;
      Range = M;
      I = M->getNextNode();
    }
    return I == BB->getTerminator() && !I->hasMetadata();
  };
  const llvm::CallInst *First = nullptr, *Second = nullptr;
  return OnlyCode(A, First) && OnlyCode(B, Second) &&
         sameRangeHandler(First, Second);
}

// Two copies of a split range can have different funclet tokens
// for the same outlined termination handler. Compare the actual
// calls, including the frame address, not names or rendered text.
static bool sameOutlinedFinally(const SEHBlockClause &A,
                                const SEHBlockClause &B) {
  auto Action = [](const SEHBlockClause &C,
                   const llvm::CallInst *&Range) -> const llvm::CallBase * {
    const auto *Pad = C.Cleanup;
    if (&Pad->getParent()->front() != Pad || Pad->arg_size() ||
        Pad->getParent()->hasAddressTaken() ||
        !isEHTokenNone(Pad->getParentPad()))
      return nullptr;
    auto Owns = [&](const llvm::CallBase &Call) {
      auto T = Call.getOperandBundle("funclet");
      return T && T->Inputs.size() == 1 && T->Inputs.front().get() == Pad;
    };
    const auto *I = Pad->getNextNode();
    if (auto *M = llvm::dyn_cast<llvm::CallInst>(I);
        M && M->getIntrinsicID() == llvm::Intrinsic::sideeffect) {
      if (M->getNumOperandBundles() != 2 || M->hasMetadata() ||
          M->countOperandBundlesOfType(windows_eh_md::ProvenanceBundle) != 1 ||
          !Owns(*M))
        return nullptr;
      Range = M;
      I = M->getNextNode();
    }
    const auto *Frame =
        llvm::isa<llvm::GetElementPtrInst, llvm::PtrToIntInst>(I) ? I : nullptr;
    if (Frame)
      I = Frame->getNextNode();
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(I);
    if (!Call || !Call->getCalledFunction() || Call->hasMetadata() ||
        Call->getCalledFunction()->isIntrinsic() || !Call->use_empty() ||
        Call->getNumOperandBundles() != 1 ||
        (Frame && (Frame->hasMetadata() || !Frame->hasOneUse() ||
                   *Frame->user_begin() != Call)))
      return nullptr;
    if (!Owns(*Call))
      return nullptr;
    if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Call)) {
      if (C.CleanupBody.size() != 2 || Invoke->getUnwindDest() != C.Unwind ||
          Invoke->getNormalDest()->hasAddressTaken())
        return nullptr;
      I = &Invoke->getNormalDest()->front();
    } else if (C.CleanupBody.size() == 1 && llvm::isa<llvm::CallInst>(Call)) {
      I = Call->getNextNode();
    } else {
      return nullptr;
    }
    const auto *End = llvm::dyn_cast<llvm::CleanupReturnInst>(I);
    if (!End || End->hasMetadata() || End->getCleanupPad() != Pad ||
        End->getUnwindDest() != C.Unwind)
      return nullptr;
    return Call;
  };
  const llvm::CallInst *First = nullptr, *Second = nullptr;
  const auto *Left = Action(A, First);
  const auto *Right = Action(B, Second);
  if (!Left || !Right ||
      Left->getCalledFunction() != Right->getCalledFunction() ||
      Left->arg_size() != Right->arg_size() ||
      !sameRangeHandler(First, Second) || !Left->isSameOperationAs(Right) ||
      Left->getAttributes() != Right->getAttributes())
    return false;
  for (const auto &[X, Y] : llvm::zip(Left->args(), Right->args())) {
    if (X.get() == Y.get())
      continue;
    const auto *L = llvm::dyn_cast<llvm::Instruction>(X.get());
    const auto *R = llvm::dyn_cast<llvm::Instruction>(Y.get());
    if (!L || !R || L->getParent() != Left->getParent() ||
        R->getParent() != Right->getParent() || !L->isIdenticalTo(R))
      return false;
  }
  return true;
}

// Do not substitute a C++ unwind, a user callback, or a thunk with the
// same spelling but a different import. The original frame and the CRT
// argument list must agree independently on the registration protocol.
bool isRegistrationCapture(const llvm::CallBase &Call, const BinaryImage &Image,
                           bool EH4) {
  const auto *Target = Call.getCalledFunction();
  if (!Target || !Target->isDeclaration() || Target->getName() != "_setjmp3" ||
      !Call.getType()->isIntegerTy(32) || Call.arg_size() != (EH4 ? 5u : 4u) ||
      !Call.getArgOperand(0)->getType()->isPointerTy() ||
      !Call.getArgOperand(3)->getType()->isIntegerTy(32))
    return false;
  const auto *Count = llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(1));
  const auto *Callback =
      llvm::dyn_cast<llvm::ConstantExpr>(Call.getArgOperand(2));
  if (!Count || !Count->getType()->isIntegerTy(32) ||
      !Count->equalsInt(Call.arg_size() - 2) || !Callback ||
      !Callback->getType()->isIntegerTy(32) ||
      Callback->getOpcode() != llvm::Instruction::PtrToInt)
    return false;
  if (EH4) {
    const auto *Cookie =
        llvm::dyn_cast<llvm::ConstantExpr>(Call.getArgOperand(4));
    if (!Cookie || !Cookie->getType()->isIntegerTy(32) ||
        Cookie->getOpcode() != llvm::Instruction::PtrToInt)
      return false;
  }
  const auto *Thunk = llvm::dyn_cast<llvm::Function>(Callback->getOperand(0));
  if (!Thunk)
    return false;
  auto VA = rewrite_source::getOriginalVA(*Thunk);
  if (!VA) {
    llvm::consumeError(VA.takeError());
    return false;
  }
  // Import thunks can be references only. The source clone keeps the
  // address in their canonical sub_<hex> name, without a definition.
  uint64_t Address = VA->value_or(0);
  if (!Address) {
    auto Hex = Thunk->getName();
    if (!Thunk->isDeclaration() || !Hex.consume_front(kAutoFuncPrefix) ||
        Hex.empty() || Hex.getAsInteger(16, Address))
      return false;
  }
  return c_stub::isRegistrationUnwindThunk(Image, Address, EH4);
}

/// Whether \p Inst, printed as C, may raise an exception.
bool mayRaise(const llvm::Instruction &Inst) {
  if (Inst.isIntDivRem()) {
    const auto *Divisor = llvm::dyn_cast<llvm::ConstantInt>(Inst.getOperand(1));
    return !Divisor || Divisor->isZero() || Divisor->isMinusOne();
  }
  if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
    switch (Call->getIntrinsicID()) {
    case llvm::Intrinsic::not_intrinsic:
      return true;
    case llvm::Intrinsic::seh_try_begin:
    case llvm::Intrinsic::seh_try_end:
    case llvm::Intrinsic::sideeffect:
    case llvm::Intrinsic::assume:
    case llvm::Intrinsic::lifetime_start:
    case llvm::Intrinsic::lifetime_end:
      return false;
    default:
      return Inst.mayReadOrWriteMemory();
    }
  if (!Inst.mayReadOrWriteMemory() || llvm::isa<llvm::FenceInst>(Inst))
    return false;
  const llvm::Value *Pointer = llvm::getLoadStorePointerOperand(&Inst);
  return !Pointer ||
         !llvm::isa<llvm::AllocaInst>(llvm::getUnderlyingObject(Pointer));
}

struct SEHBlockScopes {
  using Scope = std::vector<const llvm::BasicBlock *>;
  std::map<const llvm::BasicBlock *, Scope> Protected;
  std::map<const llvm::BasicBlock *, SEHBlockClause> Clauses;
};

/// The blocks \p Term goes on at because the termination handler its test
/// compares the result of resumes the function there
/// (med_llvm_eh::sehHandlerResumes): code of the function, whatever else
/// leads to it.
llvm::SmallVector<const llvm::BasicBlock *, 1>
handlerResumeSuccessors(const llvm::Instruction &Term) {
  auto IsResult = [](const llvm::Value *Value) {
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(Value);
    const auto *Handler = Call ? Call->getCalledFunction() : nullptr;
    return Handler &&
           Handler->hasFnAttribute(windows_eh_md::HandlerResumesParent);
  };
  llvm::SmallVector<const llvm::BasicBlock *, 1> Resumed;
  if (const auto *Branch = llvm::dyn_cast<llvm::CondBrInst>(&Term)) {
    const auto *Test = llvm::dyn_cast<llvm::ICmpInst>(Branch->getCondition());
    if (Test && Test->isEquality() && IsResult(Test->getOperand(0)) &&
        llvm::isa<llvm::ConstantInt>(Test->getOperand(1))) {
      const bool Zero =
          llvm::cast<llvm::ConstantInt>(Test->getOperand(1))->isZero();
      const bool Equal = Test->getPredicate() == llvm::ICmpInst::ICMP_EQ;
      Resumed.push_back(Branch->getSuccessor(Equal == Zero ? 1 : 0));
    }
  } else if (const auto *Switch = llvm::dyn_cast<llvm::SwitchInst>(&Term)) {
    if (IsResult(Switch->getCondition()))
      for (const auto &Case : Switch->cases())
        if (!Case.getCaseValue()->isZero())
          Resumed.push_back(Case.getCaseSuccessor());
  }
  return Resumed;
}

// Range markers own the scope state, independently of LLVM's block order.
// Each protected block keeps its complete ordered unwind chain. All normal
// and handler edges leave the C compounds before entering their destination;
// a fragmented range never needs a goto into another protected statement.
// \p UnwindRunsScopes says the runtime ends the scopes a jump out of a
// `__finally` leaves, as it does where scope tables describe them; Win32 code
// calls their handlers itself.
std::optional<SEHBlockScopes> planSEHBlockScopes(const llvm::Function &Fn,
                                                 bool UnwindRunsScopes) {
  SEHBlockScopes Plan;
  unsigned Begins = 0, Ends = 0;
  std::map<const llvm::BasicBlock *, std::pair<unsigned, unsigned>> Markers;
  for (const auto &BB : Fn) {
    if (const auto *Switch =
            llvm::dyn_cast<llvm::CatchSwitchInst>(BB.getTerminator())) {
      if (!isEHTokenNone(Switch->getParentPad()) ||
          Switch->getNumHandlers() != 1)
        return std::nullopt;
      // A handler's resume is the end of its `__finally`, no clause.
      if (llvmcHandlerResumeTarget(&BB))
        continue;
      auto &Clause = Plan.Clauses[&BB];
      Clause.Dispatch = Switch;
      Clause.Pad = firstCatchPad(*Switch);
      if (!Clause.Pad || Clause.Pad->arg_size() == 0)
        return std::nullopt;
      if (Clause.Pad->arg_size() != 1) {
        const auto *Filter = llvm::dyn_cast<llvm::Function>(
            Clause.Pad->getArgOperand(0)->stripPointerCasts());
        if (!Filter || !Filter->hasFnAttribute(LLVMSourceSEHFilter))
          return std::nullopt;
      }
      const auto *Ret = llvm::dyn_cast<llvm::CatchReturnInst>(
          Clause.Pad->getParent()->getTerminator());
      if (!Ret)
        return std::nullopt;
      Clause.Handler = Ret->getSuccessor();
      Clause.Unwind = Switch->getUnwindDest();
    }
    for (const auto &Inst : BB)
      if (const auto *Pad = llvm::dyn_cast<llvm::CleanupPadInst>(&Inst)) {
        if (!isEHTokenNone(Pad->getParentPad())) {
          auto *Outer =
              llvm::dyn_cast<llvm::CleanupPadInst>(Pad->getParentPad());
          if (!Outer || !isEHTokenNone(Outer->getParentPad()))
            return std::nullopt;
        }
        Plan.Clauses[&BB].Cleanup = Pad;
      }
    if (const auto *Invoke =
            llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator()))
      if (const auto *Callee = Invoke->getCalledFunction()) {
        Begins += Callee->getIntrinsicID() == llvm::Intrinsic::seh_try_begin;
        Ends += Callee->getIntrinsicID() == llvm::Intrinsic::seh_try_end;
        auto &Counts = Markers[Invoke->getUnwindDest()];
        Counts.first +=
            Callee->getIntrinsicID() == llvm::Intrinsic::seh_try_begin;
        Counts.second +=
            Callee->getIntrinsicID() == llvm::Intrinsic::seh_try_end;
      }
  }
  // The function's own code: what its entry and its handlers reach along
  // normal edges. A pad's funclet is reached only through its pad.
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Parent;
  {
    llvm::SmallVector<const llvm::BasicBlock *, 16> Roots{&Fn.getEntryBlock()};
    for (const auto &[Entry, Clause] : Plan.Clauses)
      if (Clause.Handler)
        Roots.push_back(Clause.Handler);
    for (const llvm::BasicBlock &BB : Fn)
      llvm::append_range(Roots, handlerResumeSuccessors(*BB.getTerminator()));
    while (!Roots.empty()) {
      const llvm::BasicBlock *BB = Roots.pop_back_val();
      if (BB->isEHPad() || !Parent.insert(BB).second)
        continue;
      const llvm::Instruction *Term = BB->getTerminator();
      if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
        Roots.push_back(Invoke->getNormalDest());
        continue;
      }
      if (llvm::isa<llvm::CatchSwitchInst, llvm::CatchReturnInst,
                    llvm::CleanupReturnInst>(Term))
        continue;
      for (const llvm::BasicBlock *Succ : llvm::successors(BB))
        Roots.push_back(Succ);
    }
  }
  // Whether a `__finally`'s body jumps out to the function's own code, which
  // only this plan prints.
  const bool FinallyJumpsOut =
      handlerResumesFunction(Fn) ||
      llvm::any_of(Plan.Clauses, [&](const auto &Entry) {
        if (!Entry.second.Cleanup)
          return false;
        llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
        llvm::SmallVector<const llvm::BasicBlock *, 8> Work{Entry.first};
        while (!Work.empty()) {
          const llvm::BasicBlock *BB = Work.pop_back_val();
          if (Parent.count(BB))
            return true;
          if ((BB != Entry.first && BB->isEHPad()) || !Seen.insert(BB).second)
            continue;
          const llvm::Instruction *Term = BB->getTerminator();
          if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term))
            Work.push_back(Invoke->getNormalDest());
          else if (!llvm::isa<llvm::CleanupReturnInst>(Term))
            for (const llvm::BasicBlock *Succ : llvm::successors(BB))
              Work.push_back(Succ);
        }
        return false;
      });
  // Keep the lexical renderer for a single closed range. This plan owns
  // fragmented or independently nested ranges whose block order is immaterial,
  // and a finally range that leaves before its end: only the per-block
  // normal-exit flag tells that exit from an exception.
  const bool CleanupLeavesEarly =
      llvm::any_of(Plan.Clauses, [&](const auto &Entry) {
        return Entry.second.Cleanup && sehRangeLeavesEarly(Fn, Entry.first);
      });
  const bool EnteredMidway = llvm::any_of(Plan.Clauses, [&](const auto &Entry) {
    return sehRangeEnteredFromOutside(Fn, Entry.first);
  });
  const bool LaidOutApart = llvm::any_of(Plan.Clauses, [&](const auto &Entry) {
    return sehRangeLaidOutApart(Fn, Entry.first);
  });
  if (Plan.Clauses.empty() || !Begins || !Ends ||
      (Begins == 1 && Ends == 1 && !CleanupLeavesEarly && !EnteredMidway &&
       !LaidOutApart && !FinallyJumpsOut))
    return std::nullopt;
  // The existing lexical renderer also owns one closed finally nested in
  // one closed except. Preserve that compact source form when each clause
  // has exactly one marker pair.
  if (!CleanupLeavesEarly && !EnteredMidway && !LaidOutApart &&
      !FinallyJumpsOut && Plan.Clauses.size() == 2 &&
      llvm::count_if(Plan.Clauses,
                     [](const auto &Entry) {
                       return Entry.second.Dispatch != nullptr;
                     }) == 1 &&
      llvm::all_of(Plan.Clauses,
                   [&](const auto &Entry) {
                     return Markers[Entry.first] == std::pair(1u, 1u);
                   }) &&
      sehRangesNestAsLaidOut(Fn, Plan.Clauses.begin()->first,
                             std::next(Plan.Clauses.begin())->first))
    return std::nullopt;
  for (auto &[Entry, Clause] : Plan.Clauses) {
    if (!Clause.Cleanup)
      continue;
    // A cleanup may branch, loop or end in a nonreturning call. Collect its
    // closed normal CFG; every returning edge must name this pad and the same
    // outer unwind destination. Each printed copy gets private labels below.
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Seen;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Work{Entry};
    bool HasUnwind = false;
    auto SetUnwind = [&](const llvm::BasicBlock *Destination) {
      if (HasUnwind && Clause.Unwind != Destination)
        return false;
      HasUnwind = true;
      Clause.Unwind = Destination;
      return true;
    };
    while (!Work.empty()) {
      const auto *BB = Work.pop_back_val();
      if (Parent.count(BB)) {
        if (!llvm::is_contained(Clause.Exits, BB))
          Clause.Exits.push_back(BB);
        continue;
      }
      if (!Seen.insert(BB).second)
        continue;
      if (BB != Entry && BB->isEHPad())
        return std::nullopt;
      Clause.CleanupBody.push_back(BB);
      const auto *Term = BB->getTerminator();
      if (const auto *Ret = llvm::dyn_cast<llvm::CleanupReturnInst>(Term)) {
        const llvm::BasicBlock *Unwind = Ret->getUnwindDest();
        if (const llvm::BasicBlock *Resume = llvmcHandlerResumeTarget(Unwind)) {
          Clause.ResumeTo = Resume;
          Clause.ResumeCatch = Unwind;
          Unwind = llvm::cast<llvm::CatchSwitchInst>(Unwind->getTerminator())
                       ->getUnwindDest();
        }
        if (Ret->getCleanupPad() != Clause.Cleanup || !SetUnwind(Unwind))
          return std::nullopt;
        continue;
      }
      if (llvm::isa<llvm::UnreachableInst>(Term))
        continue;
      if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
        const llvm::BasicBlock *Unwind = Invoke->getUnwindDest();
        if (llvmcHandlerResumeTarget(Unwind))
          Unwind = llvm::cast<llvm::CatchSwitchInst>(Unwind->getTerminator())
                       ->getUnwindDest();
        auto Inner = Plan.Clauses.find(Unwind);
        if (Inner != Plan.Clauses.end() && Inner->second.Cleanup &&
            Inner->second.Cleanup->getParentPad() == Clause.Cleanup) {
          const auto *Try = Invoke->getNormalDest();
          const auto *End =
              llvm::dyn_cast<llvm::InvokeInst>(Try->getTerminator());
          if (Clause.NestedBegin || !Invoke->getCalledFunction() ||
              Invoke->getCalledFunction()->getIntrinsicID() !=
                  llvm::Intrinsic::seh_try_begin ||
              Try->isEHPad() || Try->getSinglePredecessor() != BB ||
              !Try->phis().empty() || !End || !End->getCalledFunction() ||
              End->getCalledFunction()->getIntrinsicID() !=
                  llvm::Intrinsic::seh_try_end ||
              End->getUnwindDest() != Unwind ||
              Markers[Unwind] != std::pair(1u, 1u) || !Seen.insert(Try).second)
            return std::nullopt;
          Clause.NestedBegin = Invoke;
          Clause.LinearCleanup = false;
          Work.push_back(End->getNormalDest());
          continue;
        }
        if (!SetUnwind(Unwind))
          return std::nullopt;
        Work.push_back(Invoke->getNormalDest());
      } else if (llvm::isa<llvm::UncondBrInst, llvm::CondBrInst,
                           llvm::SwitchInst>(Term)) {
        for (const auto *Next : llvm::reverse(llvm::successors(BB)))
          Work.push_back(Next);
      } else {
        return std::nullopt;
      }
    }
    // A funclet that only jumps out names no scope it unwinds to: where its
    // range begins says which scope holds it.
    if (!HasUnwind)
      Clause.UnwindFromRange = true;
    for (const auto *BB : Clause.CleanupBody) {
      if (BB != Entry)
        for (const auto *Pred : llvm::predecessors(BB))
          if (!Seen.contains(Pred))
            return std::nullopt;
      const auto *Term = BB->getTerminator();
      const llvm::BasicBlock *Next = nullptr;
      if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term))
        Next = Invoke->getNormalDest();
      else if (const auto *Branch = llvm::dyn_cast<llvm::UncondBrInst>(Term))
        Next = Branch->getSuccessor(0);
      else if (!llvm::isa<llvm::CleanupReturnInst, llvm::UnreachableInst>(Term))
        Clause.LinearCleanup = false;
      if (Next && (Next == Entry || Next->getSinglePredecessor() != BB))
        Clause.LinearCleanup = false;
    }
    if (!Clause.Exits.empty())
      Clause.LinearCleanup = false;
  }
  for (const auto &[Entry, Clause] : Plan.Clauses) {
    if (!Clause.Cleanup || isEHTokenNone(Clause.Cleanup->getParentPad()))
      continue;
    auto *Outer =
        llvm::cast<llvm::CleanupPadInst>(Clause.Cleanup->getParentPad());
    const auto &Owner = Plan.Clauses.at(Outer->getParent());
    if (!Owner.NestedBegin || Owner.NestedBegin->getUnwindDest() != Entry ||
        !Clause.Exits.empty() || Clause.ResumeTo || Clause.UnwindFromRange ||
        Clause.Unwind != Owner.Unwind)
      return std::nullopt;
  }
  std::map<const llvm::BasicBlock *, SEHBlockScopes::Scope> Chains;
  // A clause whose funclet names no scope it unwinds to takes the scope its
  // range begins in, once the walk reaches its begin marker; each one found
  // walks the function again.
  std::set<const llvm::BasicBlock *> Placed;
  // The scopes that hold a block only a `__finally` may lead to: the first
  // range marker or protected call its code meets says so, and code that meets
  // none stands outside every scope. The walk checks the answer.
  auto ScopesAt = [&](const llvm::BasicBlock *At) {
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
    llvm::SmallVector<const llvm::BasicBlock *, 8> Work{At};
    while (!Work.empty()) {
      const llvm::BasicBlock *BB = Work.pop_back_val();
      if (!Seen.insert(BB).second)
        continue;
      const llvm::Instruction *Term = BB->getTerminator();
      const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term);
      if (!Invoke) {
        if (!llvm::isa<llvm::CatchSwitchInst, llvm::CatchReturnInst,
                       llvm::CleanupReturnInst>(Term))
          llvm::append_range(Work, llvm::successors(BB));
        continue;
      }
      const auto Found = Chains.find(Invoke->getUnwindDest());
      if (Found == Chains.end())
        break;
      auto Scopes = Found->second;
      if (const auto *Callee = Invoke->getCalledFunction();
          Callee && Callee->getIntrinsicID() == llvm::Intrinsic::seh_try_begin)
        Scopes.pop_back();
      return Scopes;
    }
    return SEHBlockScopes::Scope{};
  };
  enum class Walked { Done, Failed, Again };
  auto WalkScopes = [&]() -> Walked {
    Chains.clear();
    Plan.Protected.clear();
    for (const auto &[Entry, Clause] : Plan.Clauses) {
      auto &Chain = Chains[Entry];
      for (const auto *Current = Entry; Current;) {
        const auto Found = Plan.Clauses.find(Current);
        if (Found == Plan.Clauses.end() || llvm::is_contained(Chain, Current))
          return Walked::Failed;
        Chain.push_back(Current);
        Current = Found->second.Unwind;
      }
      std::reverse(Chain.begin(), Chain.end());
    }
    llvm::SmallVector<
        std::pair<const llvm::BasicBlock *, SEHBlockScopes::Scope>, 16>
        Work{{&Fn.getEntryBlock(), {}}};
    // A handler's code, and the code a `__finally`'s handler resumes the
    // function at (which the lift took only outside every scope), stand
    // outside the scopes.
    for (const auto &[Entry, Clause] : Plan.Clauses) {
      if (Clause.Handler)
        Work.emplace_back(Clause.Handler, SEHBlockScopes::Scope{});
      if (Clause.ResumeTo)
        Work.emplace_back(Clause.ResumeTo, SEHBlockScopes::Scope{});
      if (UnwindRunsScopes)
        for (const llvm::BasicBlock *Exit : Clause.Exits)
          Work.emplace_back(Exit, ScopesAt(Exit));
    }
    while (!Work.empty()) {
      auto [BB, Incoming] = Work.pop_back_val();
      auto [It, Inserted] = Plan.Protected.emplace(BB, Incoming);
      if (!Inserted) {
        if (It->second != Incoming)
          return Walked::Failed;
        continue;
      }
      const auto *Term = BB->getTerminator();
      if (const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
        const auto Found = Chains.find(Invoke->getUnwindDest());
        if (Found == Chains.end())
          return Walked::Failed;
        const auto *Callee = Invoke->getCalledFunction();
        const auto ID =
            Callee ? Callee->getIntrinsicID() : llvm::Intrinsic::not_intrinsic;
        if (ID == llvm::Intrinsic::seh_try_begin) {
          auto &Clause = Plan.Clauses.at(Invoke->getUnwindDest());
          if (Clause.UnwindFromRange &&
              Placed.insert(Invoke->getUnwindDest()).second) {
            Clause.Unwind = Incoming.empty() ? nullptr : Incoming.back();
            return Walked::Again;
          }
        }
        auto Outgoing = Found->second;
        if (ID == llvm::Intrinsic::seh_try_begin) {
          auto Outside = Outgoing;
          Outside.pop_back();
          if (Incoming != Outside)
            return Walked::Failed;
        } else {
          if (Incoming != Outgoing)
            return Walked::Failed;
          if (ID == llvm::Intrinsic::seh_try_end)
            Outgoing.pop_back();
        }
        Work.emplace_back(Invoke->getNormalDest(), std::move(Outgoing));
        continue;
      }
      if (llvm::isa<llvm::CatchSwitchInst, llvm::CatchReturnInst,
                    llvm::CleanupReturnInst, llvm::IndirectBrInst>(Term))
        return Walked::Failed;
      // A return inside a finally scope sets the normal-exit flag first, as
      // an edge out of it does.
      for (const auto *Next : llvm::successors(BB))
        Work.emplace_back(Next, Incoming);
    }
    return Walked::Done;
  };
  for (Walked Result = WalkScopes(); Result != Walked::Done;
       Result = WalkScopes())
    if (Result == Walked::Failed)
      return std::nullopt;
  // A clause whose range no walk began places nothing it holds.
  for (const auto &[Entry, Clause] : Plan.Clauses)
    if (Clause.UnwindFromRange && !Placed.count(Entry))
      return std::nullopt;
  // A jump out of a `__finally` goes on under the scopes around it, or past
  // `__except` scopes among them, which leaving runs nothing of, or past
  // `__finally` scopes the runtime ends on the way, as C does; it enters none:
  // C forbids a jump into a `__try`.
  for (const auto &[Entry, Clause] : Plan.Clauses)
    for (const llvm::BasicBlock *Exit : Clause.Exits) {
      const auto Found = Plan.Protected.find(Exit);
      SEHBlockScopes::Scope Around = Chains.at(Entry);
      Around.pop_back();
      if (Found == Plan.Protected.end() ||
          Found->second.size() > Around.size() ||
          !std::equal(Found->second.begin(), Found->second.end(),
                      Around.begin()) ||
          (!UnwindRunsScopes &&
           llvm::any_of(llvm::drop_begin(Around, Found->second.size()),
                        [&](const llvm::BasicBlock *Left) {
                          return Plan.Clauses.at(Left).Dispatch == nullptr;
                        })))
        return std::nullopt;
    }
  return Plan;
}

} // namespace

void LLVMCWriter::writeFunctionProjection(llvm::Function &Fn) {
  if (Fn.hasFnAttribute(windows_eh_md::UnresolvedSourceFrame))
    OS << "/* neverd.seh: runtime stack has no recovered frame; entry values "
          "stay explicit. Native reconstruction is unavailable. */\n";
  restoreSEHRangeEntryOrder(Fn);
  // A call the analysis sinks into the one use that needs it must print
  // there exactly once: text that prints the use twice (`(c) & (c)` for
  // `test eax, eax`) runs it twice, and text that drops the use loses it.
  // The text decides, so a function whose text prints such a call other than
  // once is rendered again with those calls as statements.  Both of a source
  // map's renders count the same plain text. A marked render of just
  // this body may already have the calls its ordinary render kept.
  if (!SourceRecorder || OnlyFunction != &Fn ||
      SelectedFunctions.selected().size() != 1)
    StatementCalls.clear();
  for (unsigned Render = 1;; ++Render) {
    std::string Text;
    llvm::raw_string_ostream TextOS(Text);
    {
      struct Restore {
        LLVMCOut &Out;
        llvm::raw_ostream *Primary;
        ~Restore() { Out.retarget(Primary); }
      } Guard{OS, &OS.stream()};
      OS.retarget(&TextOS);
      renderFunctionProjection(Fn);
    }
    TextOS.flush();
    bool Misprinted = false;
    if (Render < limits::kMaxLLVMCFunctionRenders) {
      std::string Storage;
      std::optional<PrintedCalls> Plain;
      for (const llvm::Value *Value : Analysis.Inlinable) {
        const auto *Call = llvm::dyn_cast<llvm::CallBase>(Value);
        if (!Call || llvm::isa<llvm::IntrinsicInst>(Call) ||
            Call->getFunction() != &Fn)
          continue;
        const auto Printed = InlineCache.find(Call);
        std::string CallStorage;
        const llvm::StringRef CallText =
            Printed == InlineCache.end() ? llvm::StringRef()
            : SourceRecorder
                ? SourceRecorder->plain(Printed->second, CallStorage)
                : llvm::StringRef(Printed->second);
        // Most statements need no occurrence check. Strip navigation
        // markers only when a printed call needs the plain body.
        if (!CallText.empty() && !Plain)
          Plain.emplace(SourceRecorder ? SourceRecorder->plain(Text, Storage)
                                       : llvm::StringRef(Text));
        if (CallText.empty() || !Plain->once(CallText))
          Misprinted |= StatementCalls.insert(Call).second;
      }
    }
    if (!Misprinted) {
      finishHolds(Fn, Text);
      OS << Text;
      return;
    }
  }
}

void LLVMCWriter::finishHolds(const llvm::Function &Fn, std::string &Text) {
  const std::string Marker = (kHeldWordsMarker + "\n").str();
  const size_t At = Text.find(Marker);
  if (At == std::string::npos)
    return;
  Text.erase(At, Marker.size());
  const llvm::StringSet<> Routines = calledRoutines(Fn);
  const c_stub::HeldDefinition Held{
      At, HeldCare, PrintedHolds.size() == HeldDispatches.size(),
      Opts.TheArch == Arch::X86, &Routines};
  const auto Finished = c_stub::finishHeldDefinition(
      Text, Held, [&](llvm::ArrayRef<csyntax::Token> Tokens) {
        return fitsGeneralRegisters(Fn, Tokens, Routines);
      });
  HoldNames |= Finished.Names;
}

void LLVMCWriter::renderFunctionProjection(llvm::Function &Fn) {
  HasInterruptedEntry = false;
  const llvm::InlineAsm *ContextRestore = nullptr;
  if (Fn.hasFnAttribute(AArch64SVEContextRestoreAttribute)) {
    const auto *Call = Fn.size() == 1 && Fn.front().size() == 2
                           ? llvm::dyn_cast<llvm::CallInst>(&Fn.front().front())
                           : nullptr;
    ContextRestore =
        Call ? llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand())
             : nullptr;
    if (Opts.TheArch != Arch::AArch64 ||
        !Fn.hasFnAttribute(llvm::Attribute::Naked) || !ContextRestore ||
        !Call->arg_empty() || !Call->getType()->isVoidTy() ||
        !ContextRestore->hasSideEffects() ||
        ContextRestore->getConstraintString() != "~{memory}" ||
        !llvm::isa<llvm::UnreachableInst>(Fn.front().back()))
      throw std::invalid_argument("invalid AArch64 SVE context restore body");
    if (!EmitFunctionWrapper) {
      writeAArch64SVEContextRestore(OS.stream(),
                                    ContextRestore->getAsmString());
      return;
    }
  }
  const bool UnwindRunsScopes = Opts.TheArch != Arch::X86;
  const auto BlockScopes = planSEHBlockScopes(Fn, UnwindRunsScopes);
  const bool HasNestedCleanup =
      BlockScopes && llvm::any_of(BlockScopes->Clauses, [](const auto &E) {
        return E.second.NestedBegin != nullptr;
      });
  ExplicitSEHBlockScopes = BlockScopes.has_value();
  HeldDispatches.clear();
  PrintedHolds.clear();
  setupFunction(Fn);
  RegistrationReads.clear();
  const bool Win32Cleanup =
      EmitFunctionWrapper && Opts.TheArch == Arch::X86 &&
      !functionIsCxxEH(Fn) &&
      llvm::any_of(llvm::instructions(Fn), [](const llvm::Instruction &Inst) {
        return llvm::isa<llvm::CleanupPadInst>(Inst);
      });
  const bool Win32HandlerCleanup =
      Win32Cleanup && BlockScopes && !HasNestedCleanup &&
      llvm::any_of(BlockScopes->Clauses,
                   [](const auto &Entry) {
                     const auto *Pad = Entry.second.Pad;
                     return Pad && Pad->arg_size() == 1 &&
                            llvm::isa<llvm::ConstantPointerNull>(
                                Pad->getArgOperand(0));
                   }) &&
      llvm::any_of(BlockScopes->Clauses, [](const auto &Entry) {
        return Entry.second.Cleanup != nullptr;
      });
  // Any function that Clang expands into this one may hold an assembly.
  IndirectFrameRecord =
      Win32Cleanup && SyntheticFrame &&
      SyntheticFrame->getAlign().value() == kSyntheticStackAlignment &&
      SyntheticFrame->getAllocatedType()->isArrayTy();
  if (Win32HandlerCleanup)
    for (const auto &[BB, Chain] : BlockScopes->Protected) {
      if (Chain.empty())
        continue;
      for (const auto &Inst : *BB)
        if (const auto *Load = llvm::dyn_cast<llvm::LoadInst>(&Inst);
            Load && Load->isVolatile() && !Load->isAtomic() &&
            !Load->getPointerAddressSpace() &&
            Load->getType()->isIntegerTy(32) &&
            llvm::isa<llvm::IntToPtrInst>(Load->getPointerOperand())) {
          // A fixed stack slot is local storage, not the indirect access
          // through the pointer that it holds.
          auto Base = peelPointerOffset(Load->getPointerOperand());
          if (!Base || !llvm::isa<llvm::AllocaInst>(Base->first))
            RegistrationReads.insert(Load);
        }
    }
  RegistrationCaptures.clear();
  if (Img && Opts.TheArch == Arch::X86 && Img->Format == BinaryFormat::COFF &&
      Img->Bits == Bitness::Bits32 && HasNestedCleanup) {
    const auto *Payload = Fn.getMetadata(windows_eh_md::FunctionAttachment);
    if (!Payload)
      Payload = Fn.getMetadata(windows_eh_md::NativeAttachment);
    if (Payload) {
      const auto Name =
          ehAnnotationString(*Payload, windows_eh_md::PersonalityName);
      if (Name == "_except_handler3" || Name == "_except_handler4")
        for (const auto &Inst : llvm::instructions(Fn))
          if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
              Call &&
              isRegistrationCapture(*Call, *Img, Name == "_except_handler4"))
            RegistrationCaptures.insert(Call);
    }
  }
  CallDeclNames.clear();
  std::string Buffered;
  llvm::raw_string_ostream BufOS(Buffered);
  struct Retarget {
    LLVMCOut &Out;
    llvm::raw_ostream *Primary;
    bool Armed = true;
    ~Retarget() {
      if (Armed)
        Out.retarget(Primary);
    }
  } Guard{OS, &OS.stream()};
  OS.retarget(&BufOS);

  std::string FName = functionIdentifier(Fn);
  std::optional<mips::CRecordEntry> RecordEntry;
  if (EmitFunctionWrapper && !Opts.PreserveLLVMFunctionTypes &&
      isMIPS(Opts.TheArch) && DebugFn && FunctionEntry &&
      mips::hasRecordEntryDeclaration(*DebugFn)) {
    const auto Physical = [&](llvm::Type *T, RecoveredParamSite Site) {
      if (T->isSized())
        Site.Bytes = Fn.getDataLayout().getTypeStoreSize(T);
      const auto K = T->isIntegerTy()         ? NdTypeKind::Int
                     : T->isPointerTy()       ? NdTypeKind::Ptr
                     : T->isFloatingPointTy() ? NdTypeKind::Float
                     : T->isVoidTy()          ? NdTypeKind::Void
                                              : NdTypeKind::Struct;
      mips::CEntryCarrier Carrier{Site, K, typeToCLLVM(T), {}};
      if (auto *ST = llvm::dyn_cast<llvm::StructType>(T); ST && ST->isSized()) {
        const auto &DL = Fn.getDataLayout();
        const auto *Layout = DL.getStructLayout(ST);
        for (unsigned I = 0; I < ST->getNumElements(); ++I) {
          auto *E = ST->getElementType(I);
          if (!E->isIntegerTy() && !E->isFloatingPointTy())
            break;
          Carrier.Fields.push_back(
              {E->isIntegerTy() ? NdTypeKind::Int : NdTypeKind::Float,
               unsigned(Layout->getElementOffset(I)),
               unsigned(DL.getTypeStoreSize(E))});
        }
      }
      return Carrier;
    };
    if (const auto Sites = parameter_sites::getParameterSites(Fn)) {
      std::vector<mips::CEntryCarrier> Inputs;
      for (const auto &Arg : Fn.args()) {
        const auto &Site = (*Sites)[Arg.getArgNo()];
        auto Carrier = Physical(Arg.getType(),
                                {Site.RegOff, static_cast<int>(Site.MedIndex)});
        Carrier.Unused = Arg.use_empty();
        Inputs.push_back(std::move(Carrier));
      }
      RecordEntry = mips::cRecordEntry(
          Opts, Dbg, *DebugFn, *FunctionEntry, FName, Inputs,
          Physical(InferredVoid ? llvm::Type::getVoidTy(Fn.getContext())
                                : Fn.getReturnType(),
                   {}));
      if (RecordEntry) {
        noteRecordValue(DebugFn->ReturnType);
        for (const auto &Parameter : DebugFn->Params)
          noteRecordValue(Parameter.second);
        FName = RecordEntry->BodyName;
      }
    }
  }
  // A definition whose identifier is not its symbol names the symbol: a C++
  // one its demangled signature, as the C identifier keeps only its scopes
  // and name, and a start-up function the C runtime defines its own name.
  if (Opts.EmitComments)
    if (auto Symbol = FunctionSpellings.find(&Fn);
        Symbol != FunctionSpellings.end())
      if (const std::string Demangled =
              symbolComment(Symbol->second.Symbol, FName);
          !Demangled.empty())
        OS << "/* " << Demangled << " */\n";
  writeExceptionAnnotation(Fn);

  const bool IndirectReturn =
      !Opts.PreserveLLVMFunctionTypes && DebugFn &&
      isMsvcIndirectReturn(DebugFn->ReturnType, Opts.TheArch, Opts.Format);
  const int SretParamIdx = debugResultArgument();
  if (IndirectReturn) {
    ReturnsNoValue = false;
    InferredVoid = false;
  }
  auto IndirectReturnTypeStr = [&]() -> std::string {
    if (!IndirectReturn)
      return {};
    const NdType *Record = msvcIndirectReturnRecord(DebugFn->ReturnType,
                                                    Opts.TheArch, Opts.Format);
    if (!Record)
      return {};
    return recordPointerSpelling(*Record);
  };

  // The program's main declares what the C runtime passes it and takes back
  // (libc::kProgramMainDeclaration), as HighC declares it, whatever widths
  // the code holds them in: the code's integer return converts to int, and
  // an argument held as an integer converts where the code uses it.
  const bool ProgramMain = !Opts.PreserveLLVMFunctionTypes && DebugFn &&
                           SretParamIdx < 0 && declaresProgramMain(*DebugFn);
  const auto &DefinitionTypes = definitionSourceTypes(Fn);
  auto BindParam = [&](llvm::Argument &Arg, unsigned) { return getName(&Arg); };
  auto ParamTypeStr = [&](llvm::Argument &Arg, unsigned ParamIdx) {
    if (Opts.PreserveLLVMFunctionTypes)
      return typeToCLLVM(Arg.getType());
    if (SretParamIdx >= 0 && static_cast<int>(ParamIdx) == SretParamIdx) {
      if (std::string Ty = IndirectReturnTypeStr(); !Ty.empty())
        return Ty;
    }
    if (const auto Binding = debugParamBindingOf(ParamIdx)) {
      if (auto It = DefinitionTypes.NarrowIntegers.find(ParamIdx);
          It != DefinitionTypes.NarrowIntegers.end())
        return typeToC(It->second);
      TypeRef Ty = heldParamType(*DebugFn, *Binding, Dbg);
      if (Ty && Ty->Kind == NdTypeKind::Struct && Ty->IsEnum &&
          !Ty->SourceName.empty()) {
        const std::string Tag = cNamedTypeSpelling(Ty->SourceName);
        if (!Tag.empty())
          return Tag;
      }
    }
    return sourceScalarType(
        Arg.getType(),
        Fn.getAttributes().hasParamAttr(ParamIdx, LLVMSourceSignedParameter));
  };

  // The typedef a prototype names a parameter's or the result's type by
  // (NdType::TypedefName), where the unit defines the program's types and
  // the integer or enumeration has the width the code holds. Pointer
  // spellings belong to definitionSourceTypes, including the call bridges.
  auto Alias = [&](const TypeRef &Ty, const llvm::Type *Held) -> std::string {
    if (!Opts.RecordDefinitions || Opts.PreserveLLVMFunctionTypes || !Ty ||
        Ty->TypedefName.empty() || !Held)
      return {};
    const bool Integer = (Ty->Kind == NdTypeKind::Int ||
                          (Ty->Kind == NdTypeKind::Struct && Ty->IsEnum)) &&
                         Held->isIntegerTy() && Ty->Size &&
                         Held->getIntegerBitWidth() == Ty->Size * 8u;
    if (!Integer)
      return {};
    return cNamedTypeSpelling(Ty->TypedefName);
  };
  // The char and short arguments the definition takes as whole words, and the
  // word each one arrives in.
  std::vector<std::pair<const llvm::Argument *, std::string>> NarrowedArguments;
  auto ParamDecl = [&](llvm::Argument &Arg, unsigned ParamIdx) {
    if (ParamIdx < DefinitionTypes.Parameters.size()) {
      const auto &Pointer = DefinitionTypes.Parameters[ParamIdx];
      if (Pointer.Type) {
        if (Arg.getType()->isIntegerTy())
          PointerParams.insert(&Arg);
        auto Pointee = Pointer.Type->Pointee;
        while (Pointee && Pointee->Kind == NdTypeKind::Ptr)
          Pointee = Pointee->Pointee;
        if (Pointee && Pointee->Kind == NdTypeKind::Struct)
          (void)recordPointerSpelling(*Pointee);
        return Pointer.declaration(BindParam(Arg, ParamIdx));
      }
    }
    const auto Binding = debugParamBindingOf(ParamIdx);
    const TypeRef DebugType =
        Binding ? heldParamType(*DebugFn, *Binding, Dbg) : nullptr;
    const bool Sret =
        SretParamIdx >= 0 && static_cast<int>(ParamIdx) == SretParamIdx;
    if (ProgramMain && Binding)
      return declarationToC(DebugType, BindParam(Arg, ParamIdx));
    if (!Sret && Binding) {
      if (const std::string Name = Alias(DebugType, Arg.getType());
          !Name.empty()) {
        return Name + " " + BindParam(Arg, ParamIdx);
      }
    }
    // A char or short argument with no extension attribute arrives with
    // whatever bits its caller left above it: the code reads its low bits
    // only, so an int argument the original declared passes it too. C would
    // let the definition rely on an extension the original never did, so it
    // takes the whole word and narrows it itself. A declared narrow type is
    // one its callers extend, and keeps its spelling.
    if (!Sret && !Binding && !Opts.PreserveLLVMFunctionTypes &&
        cCallersExtendNarrowArguments(Opts.TheArch, Opts.Format) &&
        (Arg.getType()->isIntegerTy(8) || Arg.getType()->isIntegerTy(16)) &&
        !Arg.hasZExtAttr() && !Arg.hasSExtAttr() &&
        !Fn.hasFnAttribute("neverd.x64_dispatch_frame")) {
      const std::string Name = BindParam(Arg, ParamIdx);
      if (Arg.use_empty())
        return "uint32_t " + Name;
      std::string Word = Name + "_word";
      if (!UsedNames.insert(Word).second)
        Word = freshVar(Word);
      NarrowedArguments.emplace_back(&Arg, Word);
      return "uint32_t " + Word;
    }
    return ParamTypeStr(Arg, ParamIdx) + " " + BindParam(Arg, ParamIdx);
  };

  if (EmitFunctionWrapper) {
    if (!RegistrationReads.empty())
      OS << c_stub::ClangRegistrationRead;
    if (!RegistrationCaptures.empty())
      OS << c_stub::ClangRegistrationCapture;
    // A nested cleanup with a saved frame base and an in-place x87 wait
    // has the same Win32 register constraint as a transfer out of a finally.
    const bool WaitsInFrame =
        Opts.TheArch == Arch::X86 && HasNestedCleanup &&
        llvm::any_of(llvm::instructions(Fn), [](const auto &I) {
          const auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(&I);
          return Call && Call->getIntrinsicID() == llvm::Intrinsic::x86_fwait;
        });
    c_stub::FaultPlan Plan = c_stub::careOverFaults(
        Fn, Opts.TheArch,
        [](const llvm::BasicBlock &Pad) {
          return llvmcHandlerResumeTarget(&Pad) != nullptr;
        },
        mayRaise,
        [this](const llvm::CallBase &Call) { return printedCalleeName(Call); });
    if (WaitsInFrame)
      Plan.Care = c_stub::FaultCare::InMemory;
    HeldDispatches = std::move(Plan.Held);
    HeldCare = Plan.Care;
    // On x86 the finished text tells what every `__try` needs.
    if (Plan.Care == c_stub::FaultCare::Held ||
        (Opts.TheArch == Arch::X86 && Fn.hasPersonalityFn()))
      OS << kHeldWordsMarker << "\n";
    else
      c_stub::writeFaultCare(OS, Plan.Care);
    if (Fn.hasFnAttribute("neverd.x86_linux_frame")) {
      OS << "/* Physical Linux entry: incoming registers and stack, not a C "
            "call. */\n"
            "__attribute__((naked)) ";
    } else if (Fn.hasFnAttribute("neverd.x64_dispatch_frame")) {
      InferredVoid = false;
      std::string Preamble;
      llvm::raw_string_ostream Stream(Preamble);
      c_stub::writeDispatchFramePreamble(Stream);
      OS << Preamble;
    }
    auto *FuncTy = Fn.getFunctionType();
    const SourcePointerType *ReturnPointer = nullptr;
    std::string RetStr = InferredVoid ? "void" : sourceFunctionResultType(Fn);
    // Two results in the register pair keep the integer that carries them
    // (pairResultCarrier), whatever record the debug information names.
    const bool PairCarrier = !InferredVoid && pairResultCarrier(Fn);
    if (std::string Ty = IndirectReturnTypeStr(); !Ty.empty()) {
      // The function returns the address its hidden parameter gave it,
      // which the code may hold as an integer.
      RetStr = PointerReturnType = std::move(Ty);
      if (SretParamIdx >= 0 &&
          static_cast<unsigned>(SretParamIdx) < Fn.arg_size())
        IndirectResultParam = Fn.getArg(SretParamIdx);
    } else if (!InferredVoid && !PairCarrier && DefinitionTypes.Result.Type) {
      ReturnPointer = &DefinitionTypes.Result;
      RetStr = PointerReturnType = DefinitionTypes.Result.declaration();
    } else if (!InferredVoid && !PairCarrier && DebugFn) {
      if (std::string Name =
              Alias(DebugFn->ReturnType, FuncTy->getReturnType());
          !Name.empty())
        RetStr = std::move(Name);
    }
    if (ProgramMain && !InferredVoid)
      RetStr = typeToC(DebugFn->ReturnType);
    // The original dispatcher supplies a bridge's return value. Its source
    // scalar declaration may be narrower than that internal target's inferred
    // machine word; the known source ABI owns the result width and signedness.
    if (Fn.hasFnAttribute("neverd.x64_dispatch_frame") && DebugFn &&
        !Opts.PreserveLLVMFunctionTypes)
      if (const auto Return = DebugFn->ReturnType;
          Return && Return->Kind == NdTypeKind::Int &&
          (Return->Size == 1 || Return->Size == 2 || Return->Size == 4 ||
           Return->Size == 8))
        RetStr = typeToC(NdType::makeInt(Return->Size, Return->IsSigned));
    std::string Signature;
    llvm::raw_string_ostream SignatureOS(Signature);
    if (isLocalSourceDefinition(Fn))
      SignatureOS << "static ";
    // Every physical context body ends in LLVM unreachable, even when its
    // assembly returns. Only the proved entry contract makes it _Noreturn.
    if (ContextRestore && Fn.doesNotReturn())
      SignatureOS << "_Noreturn ";
    // Its native entry names it in assembly alone (AArch64ResultStorageC.h).
    if (Fn.getName().starts_with(kAArch64IndirectResultBodyPrefix))
      SignatureOS << "__attribute__((used)) ";
    // An inlined entry-SP read would see the caller's own argument area.
    if ((Img && FunctionEntry &&
         isX86LinuxPatchableEntry(*Img, *FunctionEntry)) ||
        (Fn.hasFnAttribute(llvm::Attribute::NoInline) &&
         llvm::any_of(llvm::instructions(Fn), [](const auto &I) {
           const auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(&I);
           return Call &&
                  (Call->getIntrinsicID() == llvm::Intrinsic::sponentry ||
                   Call->getIntrinsicID() ==
                       llvm::Intrinsic::addressofreturnaddress);
         })))
      SignatureOS << kRetainStackFrame;
    if (isMIPS(Opts.TheArch)) {
      if (Fn.hasFnAttribute(mips::BarrierSourceMarker))
        SignatureOS << mips::BarrierNoInlineC;
      SignatureOS << mips::sourceCompilerCAttribute(
          Opts.TheArch, Img ? Img : Opts.Image,
          Fn.hasFnAttribute(mips::DSPSourceMarker),
          Fn.hasFnAttribute(mips::NoMSAMarker));
      SignatureOS << mipsModeAttribute(Fn, /*HasBody=*/true);
    }
    const llvm::StringRef Convention = definitionConvention(Fn);
    SignatureOS << Convention;
    // Return pointers may contain callback or array declarators. Attach the
    // whole function name/parameter list at the shared declarator boundary;
    // concatenating an abstract type and a name loses the C grouping.
    std::string Declarator;
    llvm::raw_string_ostream DeclaratorOS(Declarator);
    const bool Precall =
        Opts.PrecallMemory != Win64PrecallMemory::None && OnlyFunction == &Fn;
    if (Precall && Fn.isVarArg())
      throw std::invalid_argument(
          "original_call_state requires a fixed C entry");
    DeclaratorOS << FName;
    if (Precall)
      DeclaratorOS << Win64PrecallSuffix;
    DeclaratorOS << "(";

    unsigned ParamIdx = 0;
    std::set<size_t> Declared;
    for (auto &Arg : Fn.args()) {
      if (ParamIdx > 0)
        DeclaratorOS << ", ";
      DeclaratorOS << ParamDecl(Arg, ParamIdx);
      if (const auto Binding = debugParamBindingOf(ParamIdx))
        Declared.insert(static_cast<size_t>(Binding->Index));
      ++ParamIdx;
    }
    // The parameters main takes that its code never reads, as envp, where
    // the unit calls it nowhere: a whole module's start-up code passes what
    // the code reads.
    if (ProgramMain && OnlyFunction == &Fn && !Fn.isVarArg())
      for (size_t Index = 0; Index < DebugFn->Params.size(); ++Index)
        if (!Declared.count(Index) && Index >= ParamIdx) {
          if (ParamIdx++ > 0)
            DeclaratorOS << ", ";
          const auto &[Name, Ty] = DebugFn->Params[Index];
          DeclaratorOS << declarationToC(
              Ty, Name.empty() ? "arg" + std::to_string(Index) : Name);
        }
    if (Precall) {
      if (ParamIdx)
        DeclaratorOS << ", ";
      DeclaratorOS << win64PrecallParameters(Opts.PrecallMemory);
    } else if (ParamIdx == 0 && !Convention.empty())
      DeclaratorOS << "void";
    if (Fn.isVarArg() && ParamIdx != 0) {
      if (ParamIdx > 0)
        DeclaratorOS << ", ";
      DeclaratorOS << "...";
    }
    DeclaratorOS << ")";
    SignatureOS << (ReturnPointer ? ReturnPointer->declaration(Declarator)
                                  : RetStr + " " + Declarator);
    DefinitionDeclarations[&Fn] =
        (Fn.hasFnAttribute("neverd.x64_dispatch_frame")
             ? "__attribute__((ms_abi)) "
             : "") +
        Signature;
    if (NeedsAArch64ShadowStack &&
        !Fn.hasFnAttribute(llvm::Attribute::ShadowCallStack))
      OS << kReturnProtectionCNoShadowStack;
    if (const auto Protection = getLLVMAArch64ReturnProtection(Fn)) {
      if (Opts.TheArch != Arch::AArch64)
        throw std::invalid_argument(kReturnProtectionCRequiresAArch64);
      OS << llvm::formatv(kReturnProtectionCAttribute,
                          aarch64ReturnProtectionCTarget(*Protection));
    }
    if (RecordEntry) {
      DefinitionDeclarations[&Fn] = RecordEntry->Declaration;
      OS << RecordEntry->Declaration << ";\nstatic ";
    }
    if (Img && Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF &&
        Opts.PrecallMemory == Win64PrecallMemory::None && !RecordEntry &&
        !Fn.isVarArg() && Fn.arg_size() == 3 && !Fn.hasPersonalityFn() &&
        Fn.getCallingConv() == llvm::CallingConv::C && !debugFunction(Fn) &&
        !isLocalSourceDefinition(Fn) && !userDeclaresRoutine(FName) &&
        isOriginalImageStorageBase(Img->Base) &&
        Signature ==
            "uint8_t " + FName + "(void* arg0, uint32_t arg1, uint32_t arg2)") {
      auto Entry = rewrite_source::getOriginalVA(Fn);
      if (!Entry) {
        llvm::consumeError(Entry.takeError());
      } else if (auto Init = *Entry ? c_stub::Win32Onexit::read(*Img, **Entry)
                                    : std::nullopt) {
        const auto Binds = [&](va_t PC, llvm::StringRef Name, unsigned Count) {
          if (userDeclaresRoutine(Name))
            return false;
          auto *F = Fn.getParent()->getFunction(Name);
          // An omitted no-argument query may have an unprototyped
          // declaration. The checked leaf reads only its own global.
          if (!F || F->arg_size() != Count ||
              (F->isVarArg() && (Count || !F->isDeclaration())) ||
              F->getCallingConv() != llvm::CallingConv::C ||
              !F->getReturnType()->isIntegerTy(32) ||
              isLocalSourceDefinition(*F) || debugFunction(*F) ||
              functionIdentifier(*F) != Name)
            return false;
          auto Address = rewrite_source::getOriginalVA(*F);
          if (!Address) {
            llvm::consumeError(Address.takeError());
            return false;
          }
          return *Address ? **Address == PC : F->isDeclaration();
        };
        if (!userDeclaresRoutine("_initialize_onexit_table") &&
            !userDeclaresRoutine("_seh_filter_dll") &&
            Binds(Init->Code.Query, Init->Query, 0) &&
            Binds(Init->Code.Report, Init->Report, 1)) {
          Init->write(OS.stream(), Signature, namedImageObject(Img->Base),
                      Img->Base);
          BufOS.flush();
          Guard.Armed = false;
          OS.retarget(Guard.Primary);
          OS << Buffered;
          return;
        }
      }
    }
    auto NativeBody = x86UD0EntryBody(Opts.TheArch, Fn);
    if (ContextRestore) {
      llvm::raw_string_ostream Stream(NativeBody.emplace());
      writeAArch64SVEContextRestore(Stream, ContextRestore->getAsmString());
      Stream << "}\n";
    }
    // The native entry of a function that takes result storage in X8, for
    // the body that takes it in a register (AArch64ResultStorageC.h).
    std::optional<std::string> ResultEntry;
    if (const llvm::Attribute Entry =
            Fn.getFnAttribute(kAArch64IndirectResultEntry);
        Entry.isValid()) {
      const auto [Register, BodyName] = Entry.getValueAsString().split(':');
      const llvm::Function *Body = Fn.getParent()->getFunction(BodyName);
      unsigned Number = 0;
      if (Opts.TheArch != Arch::AArch64 || !Body || Body->isDeclaration() ||
          Register.getAsInteger(10, Number))
        throw std::runtime_error(
            "The AArch64 result storage entry lost its body");
      std::vector<std::string> Parameters;
      for (llvm::Argument &Arg : Fn.args()) {
        const auto Narrowed =
            llvm::find_if(NarrowedArguments,
                          [&](const auto &Each) { return Each.first == &Arg; });
        Parameters.push_back(Narrowed == NarrowedArguments.end()
                                 ? getName(&Arg)
                                 : Narrowed->second);
      }
      if (Number >= kAArch64CallWithResultIntegerArguments)
        noteAArch64ABISupport(Opts);
      ResultEntry = aarch64ResultEntryC(Signature, FName, Number,
                                        functionIdentifier(*Body), Parameters,
                                        ReturnPointer || RetStr != "void");
    }
    // One function's C links back by the image's symbol for it when its
    // identifier is another, as Rust's drop glue `core_ptr_drop_in_place`:
    // a declaration before the definition names the symbol. The image's own
    // copy of a C library routine keeps out of the routine's name, which it
    // would otherwise take from the library.
    if (OnlyFunction == &Fn && Img && !RecordEntry && !NativeBody &&
        !HeaderRoutineCopies.count(&Fn)) {
      auto VA = rewrite_source::getOriginalVA(Fn);
      if (!VA) {
        llvm::consumeError(VA.takeError());
      } else if (*VA) {
        const std::string Symbol = Img->getFunctionNameAt(**VA);
        if (!Symbol.empty() && !isSynthesizedFuncName(Symbol)) {
          const llvm::StringRef CName =
              cNameOfSymbol(Symbol, Opts.Format, Opts.TheArch);
          if (CName != functionIdentifier(Fn))
            OS << Signature << " __asm__(\""
               << escapeCString(symbolOfCName(CName, Opts.Format, Opts.TheArch))
               << "\");\n";
        }
      }
    }
    if (ResultEntry) {
      OS << *ResultEntry;
      BufOS.flush();
      Guard.Armed = false;
      OS.retarget(Guard.Primary);
      OS << Buffered;
      return;
    }
    if (ContextRestore && Fn.getAlign())
      OS << "__attribute__((aligned(" << Fn.getAlign()->value() << "))) ";
    const bool VariadicBridge = ContextRestore && Fn.isVarArg();
    if (NativeBody && !VariadicBridge)
      OS << "__attribute__((naked)) ";
    if (Opts.TheArch == Arch::X64 &&
        Fn.hasFnAttribute(X64InterruptedEntryAttribute) && !NativeBody &&
        !ReturnPointer && !IndirectResultParam && !RecordEntry && !Precall &&
        !Fn.isVarArg() && !Fn.hasPersonalityFn() && Convention.empty() &&
        !Fn.hasFnAttribute(WindowsStartupAttribute) &&
        Fn.getCallingConv() == llvm::CallingConv::C &&
        ParamIdx == Fn.arg_size()) {
      auto Word = [](const llvm::Type *T) {
        return T->isPointerTy() ||
               (T->isIntegerTy() && T->getIntegerBitWidth() <= 64);
      };
      if ((Fn.getReturnType()->isVoidTy() || Word(Fn.getReturnType())) &&
          llvm::all_of(FuncTy->params(), Word)) {
        llvm::SmallVector<uint64_t, 8> Registers;
        for (const auto &I : Fn.getEntryBlock())
          if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&I))
            if (const auto Reg = x86LinuxEntryRegister(Opts.TheArch, *Call);
                Reg && !llvm::is_contained(Registers, *Reg))
              Registers.push_back(*Reg);
        HasInterruptedEntry =
            writeX64InterruptedEntry(OS.stream(), Signature, FName, RetStr,
                                     Declarator, ParamIdx, Registers);
      }
    }
    if (VariadicBridge) {
      OS << Signature << ";\n";
      writeAArch64VariadicBridge(OS.stream(),
                                 GlobalIdentifierAllocator.allocate(
                                     "__neverd_tail_" + FName, "nd_tail"),
                                 FName);
    } else if (Opts.Format == BinaryFormat::COFF &&
               Fn.hasFnAttribute(WindowsStartupAttribute))
      c_stub::writeStartupEntry(OS.stream(), Opts.TheArch, Signature, FName,
                                RetStr);
    else if (!HasInterruptedEntry)
      OS << Signature << " {\n";
    const auto FrameAttribute = nativeFrameAttribute(Fn);
    if (Fn.hasFnAttribute(FrameAttribute)) {
      llvm::raw_string_ostream Stream(NativeBody.emplace());
      c_stub::writeDispatchFrameBody(
          Stream, Fn.getFnAttribute(FrameAttribute).getValueAsString());
    }
    // Only replace the body after preserving the ordinary declaration,
    // linkage and analysis annotation. The C-only bridge stays independent.
    if (!NativeBody && Img && FunctionEntry &&
        (Opts.StructuredExceptionSyntax || Opts.WholeProgram) &&
        Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF &&
        Opts.PrecallMemory == Win64PrecallMemory::None && !DebugFn &&
        !Fn.isVarArg() && !DefinitionTypes.Result.Type &&
        Fn.getCallingConv() == llvm::CallingConv::C &&
        !userDeclaresRoutine(FName) && !isLocalSourceDefinition(Fn) &&
        !Fn.hasFnAttribute(windows_eh_md::MsvcSourceRefusal) &&
        !Fn.hasFnAttribute(windows_eh_md::MsvcSourceBridgeRefusal) &&
        (RetStr == "int32_t" || RetStr == "uint32_t") &&
        (Fn.arg_empty() ||
         (Fn.arg_size() == 1 && (Declarator == FName + "(uint32_t arg0)" ||
                                 Declarator == FName + "(int32_t arg0)")))) {
      const auto Syntax = Opts.StructuredExceptionSyntax
                              ? c_stub::Win32CxxSyntax::Both
                              : c_stub::Win32CxxSyntax::C;
      if (auto Body = c_stub::win32CxxBody(*Img, *FunctionEntry, Fn.arg_size(),
                                           Syntax)) {
        if (!Body->Word)
          NativeBody = Body->render({});
        else if (isOriginalImageStorageBase(Img->Base))
          NativeBody = Body->render(namedImageObject(Img->Base) + " + " +
                                    std::to_string(Body->Word - Img->Base));
      }
    }
    if (NativeBody) {
      OS << *NativeBody;
      BufOS.flush();
      Guard.Armed = false;
      OS.retarget(Guard.Primary);
      OS << Buffered;
      return;
    }
    for (const auto &[Arg, Word] : NarrowedArguments) {
      const std::string Type = typeToCLLVM(Arg->getType());
      emitIndent(1);
      OS << Type << " " << getName(Arg) << " = (" << Type << ")" << Word
         << ";\n";
    }
  } else {
    unsigned ParamIdx = 0;
    for (auto &Arg : Fn.args()) {
      BindParam(Arg, ParamIdx);
      ++ParamIdx;
    }
  }

  // Expression planning can reject an unsupported body. Capture its actual
  // projected signature first so callers still have that same declaration.
  collectOmittedUnknowns(Fn);
  collectOmittedInlinedImmediates(Fn);
  if (!ExplicitSEHBlockScopes)
    collectTypedHomes(Fn);
  markSinglePrintedUseCalls(Fn);
  planRawMemoryUpdates(Fn);
  scanReferencedBlocks(Fn);
  // Layout queries can render a select or address before a frame load has
  // its final spelling. Its temporary name is not a definition in the body.
  InlineCache.clear();
  // The scan predicts references and layout; it has not emitted any region.
  // Re-evaluate ownership during the statement walk, where folded conditions
  // and call results can cause a predicted inline region to be declined.
  InlinedFallthroughBlocks.clear();
  DuplicatedAssignBlocks.clear();
  ConditionChainBodies.clear();
  collectDeferredUnknowns(Fn);
  collectObservedKnownBits(Fn);

  if (Opts.EmitComments) {
    writeSourceImageStringComments(OS.stream(), readSourceImageBytes(Fn));
    for (const auto &Bytes : readSourceFrameBytes(Fn))
      if (const auto Text = sourceFrameStringComment(Bytes)) {
        emitIndent(1);
        OS << "/* " << *Text << " */\n";
      }
  }
  BufOS.flush();
  const size_t DeclInsertPos = Buffered.size();
  emitFunctionDecls(Fn);
  // Probing a constructor's destination can cache an address before
  // declarations have named its inputs. Render the body with those
  // final names and member accesses.
  InlineCache.clear();
  writeLabelTables(Fn);
  // A Win32 exception continuation can resume with the dispatcher's
  // nonvolatile registers. A realigned frame can save ESI yet still lose
  // the caller's EDI or EBX. Keep all three across the handler.
  if (Win32HandlerCleanup &&
      (IndirectFrameRecord ||
       (!FrameRecord && Analysis.RawFrameAllocas.empty() &&
        Analysis.RawFrameLocations.empty())))
    c_stub::preserveWin32HandlerRegisters(OS.stream());
  {
    llvm::SmallPtrSet<const llvm::AllocaInst *, 8> Seen;
    for (const llvm::BasicBlock &BB : Fn) {
      for (const llvm::Instruction &Inst : BB) {
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
        if (!SI)
          continue;
        const llvm::AllocaInst *Slot = asAllocaPointer(SI->getPointerOperand());
        if (!Slot || !Seen.insert(Slot).second)
          continue;
        std::optional<std::string> Imm = joinFieldDefaultText(Slot);
        if (!Imm || !allocaHasPrintedLoad(Slot))
          continue;
        const std::string Name = getName(const_cast<llvm::AllocaInst *>(Slot));
        if (Name.empty())
          continue;
        emitIndent(1);
        OS << Name << " = " << *Imm << ";\n";
      }
    }
  }

  std::vector<EHWrapClause> EHWraps;
  // The places below point into it.
  const llvm::scope_exit ForgetClauses([&] { EHClausePlaces.clear(); });
  // SEH this view cannot structure prints no __try at all. A catch-all around
  // the whole body would claim the function swallows every exception, where
  // its scopes let exceptions pass or run a __finally and continue unwinding.
  bool SEHNotLowered = false;
  auto IsSEHFallback = [](const std::vector<EHWrapClause> &Wraps) {
    return Wraps.size() == 1 &&
           Wraps.front().Kind == EHWrapClause::Kind::SEHExcept &&
           !Wraps.front().Switch && !Wraps.front().Cleanup;
  };
  if (functionHasWindowsEHPads(Fn)) {
    EHWraps = collectWindowsEHWraps(Fn);
    // C forbids a jump into a __try, and the lexical form prints each range
    // over the blocks laid out between its markers: a range code outside
    // enters midway, or one laid out inside another it does not nest in, has
    // no lexical form either. Nor has a `__finally` whose handler resumes the
    // function: that form has no transfer for the jump out of it.
    std::vector<const llvm::BasicBlock *> SEHPads;
    for (const EHWrapClause &Clause : EHWraps)
      if (Clause.Kind == EHWrapClause::Kind::SEHExcept ||
          Clause.Kind == EHWrapClause::Kind::SEHFinally)
        if (const llvm::BasicBlock *Pad =
                Clause.Switch    ? Clause.Switch->getParent()
                : Clause.Cleanup ? Clause.Cleanup->getParent()
                                 : nullptr)
          SEHPads.push_back(Pad);
    auto Unprintable = [&] {
      if (handlerResumesFunction(Fn))
        return true;
      for (size_t I = 0; I < SEHPads.size(); ++I) {
        if (sehRangeEnteredFromOutside(Fn, SEHPads[I]))
          return true;
        for (size_t J = I + 1; J < SEHPads.size(); ++J)
          if (!sehRangesNestAsLaidOut(Fn, SEHPads[I], SEHPads[J]))
            return true;
      }
      return false;
    };
    if (!BlockScopes && (IsSEHFallback(EHWraps) || Unprintable())) {
      EHWraps.clear();
      SEHNotLowered = true;
    }
    if (!BlockScopes)
      for (const EHWrapClause &Clause : EHWraps)
        for (const auto &[Index, BB] : llvm::enumerate(Clause.Body))
          EHClausePlaces.try_emplace(BB, &Clause, Index);
  } else if (GuardAnalysisOnlyFunctions && isAnalysisOnlyFunction(Fn) &&
             !Fn.hasFnAttribute(windows_eh_md::SEHScopesLowered) &&
             (functionNeedsAnalysisOnlyEHWrap(Fn) ||
              carriesSEHScopeTable(Fn))) {
    // A scope table says so whatever its language handler is called: a
    // function whose handler checks a stack cookie first runs the same
    // scopes, and prints none of them here either.
    const bool Cxx = functionIsCxxEH(Fn) || [&Fn]() {
      const llvm::MDNode *Payload =
          Fn.getMetadata(windows_eh_md::FunctionAttachment);
      if (!Payload)
        Payload = Fn.getMetadata(windows_eh_md::NativeAttachment);
      if (!Payload ||
          windows_eh_md::PersonalityName >= Payload->getNumOperands())
        return false;
      if (const auto *Name = llvm::dyn_cast<llvm::MDString>(
              Payload->getOperand(windows_eh_md::PersonalityName)))
        return Name->getString().contains("CxxFrame");
      return false;
    }();
    if (Cxx) {
      // A personality alone establishes neither the protected ranges nor
      // a cleanup to run. Do not put an unmatched try around the function.
      emitIndent(1);
      OS << "/* neverd.cxx: not lowered: no recovered handler or cleanup "
            "body here. */\n";
    } else {
      SEHNotLowered = true;
    }
  }
  if (SEHNotLowered) {
    emitIndent(1);
    OS << "/* neverd.seh: not lowered: no __try here, so this C runs none of "
          "the function's SEH handlers. */\n";
  }
  // Code a handler's local unwind resumes this function at, where no edge of
  // it leads: the handler's page names the address, and this one says that
  // nothing printed here reaches the code there.
  if (const llvm::MDNode *Unreached =
          Fn.getMetadata(windows_eh_md::UnreachedUnwindTargets)) {
    std::string Addresses;
    const unsigned Count = Unreached->getNumOperands();
    for (unsigned I = 0; I < Count; ++I)
      if (const auto *Address = llvm::mdconst::dyn_extract<llvm::ConstantInt>(
              Unreached->getOperand(I))) {
        if (!Addresses.empty())
          Addresses += I + 1 == Count ? " and " : ", ";
        Addresses += "0x" + llvm::utohexstr(Address->getZExtValue());
      }
    emitIndent(1);
    OS << "/* neverd.seh: a handler's _local_unwind resumes this function at "
       << Addresses << "; nothing printed here leads to the code there. */\n";
  }
  EHTryDepth = 0;

  // A filter that takes the establisher frame reads the frame captured below
  // wherever its clause prints, the block form's clauses too.
  auto FilterTakesFrame = [](const llvm::Instruction &Inst) {
    const auto *Pad = llvm::dyn_cast<llvm::CatchPadInst>(&Inst);
    const auto *Filter = Pad && Pad->arg_size()
                             ? llvm::dyn_cast<llvm::Function>(
                                   Pad->getArgOperand(0)->stripPointerCasts())
                             : nullptr;
    // A filter adapter passes the parent's emulated frame instead.
    return Filter && !Filter->hasFnAttribute(LLVMSourceSEHFilter) &&
           !isSEHFilterAdapter(*Filter) && Filter->arg_size() == 2;
  };
  if (SEHParentFrameName.empty() && (!EHWraps.empty() || BlockScopes))
    for (const llvm::BasicBlock &BB : Fn)
      for (const llvm::Instruction &Inst : BB)
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
            SEHParentFrameName.empty() &&
            ((Call &&
              Call->getIntrinsicID() == llvm::Intrinsic::localaddress) ||
             FilterTakesFrame(Inst))) {
          SEHParentFrameName = freshVar("seh_parent_frame");
          break;
        }
  if (!SEHParentFrameName.empty()) {
    // The source compiler outlines both __except filters and __finally bodies.
    // Every localaddress in this LLVM function names its parent's local area,
    // not a newly outlined C helper's frame. Capture it once before outlining;
    // frameaddress(0) can name a different base after stack realignment.
    const std::string LocalAddress = freshVar(kLocalAddressName.str());
    emitIndent(1);
    OS << llvm::formatv(
        kStackIntrinsicDecl.data(), LocalAddress,
        llvm::Intrinsic::getBaseName(llvm::Intrinsic::localaddress));
    emitIndent(1);
    OS << "void *" << SEHParentFrameName << " = " << LocalAddress << "();\n";
  }

  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> SkipInTry;
  for (const EHWrapClause &Clause : EHWraps)
    for (const llvm::BasicBlock *BB : Clause.Body)
      SkipInTry.insert(BB);
  for (const llvm::BasicBlock &BB : Fn) {
    if (isEHDispatchOrPad(BB))
      SkipInTry.insert(&BB);
  }

  struct SehRangeMarker {
    const llvm::BasicBlock *Begin = nullptr;
    const llvm::BasicBlock *End = nullptr;
    const llvm::BasicBlock *LiteralJoin = nullptr;
  };
  std::vector<SehRangeMarker> RangeMarkers(EHWraps.size());
  // A __finally range's end that goes on at a block the walk does not print
  // next, and that block.
  llvm::DenseMap<const llvm::BasicBlock *, const llvm::BasicBlock *>
      RangeExitGotos;
  bool UseRanges = !BlockScopes && !EHWraps.empty();
  auto PadBlock = [](const EHWrapClause &Clause) -> const llvm::BasicBlock * {
    if (Clause.Switch)
      return Clause.Switch->getParent();
    if (Clause.Cleanup)
      return Clause.Cleanup->getParent();
    return nullptr;
  };
  auto SehRangeInvoke = [](const llvm::BasicBlock &BB,
                           llvm::Intrinsic::ID ID) -> const llvm::InvokeInst * {
    const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator());
    if (!Invoke)
      return nullptr;
    const llvm::Function *Callee = Invoke->getCalledFunction();
    if (!Callee || Callee->getIntrinsicID() != ID)
      return nullptr;
    return Invoke;
  };
  if (UseRanges) {
    for (const llvm::BasicBlock &BB : Fn) {
      const llvm::InvokeInst *Begin =
          SehRangeInvoke(BB, llvm::Intrinsic::seh_try_begin);
      const llvm::InvokeInst *End =
          SehRangeInvoke(BB, llvm::Intrinsic::seh_try_end);
      const llvm::InvokeInst *Marker = Begin ? Begin : End;
      if (!Marker)
        continue;
      int Index = -1;
      for (size_t I = 0; I < EHWraps.size(); ++I)
        if (PadBlock(EHWraps[I]) == Marker->getUnwindDest())
          Index = static_cast<int>(I);
      if (Index < 0) {
        UseRanges = false;
        break;
      }
      SehRangeMarker &Slot = RangeMarkers[static_cast<size_t>(Index)];
      const llvm::BasicBlock *&Bound = Begin ? Slot.Begin : Slot.End;
      if (Bound) {
        UseRanges = false;
        break;
      }
      Bound = &BB;
    }
  }
  if (UseRanges) {
    for (const SehRangeMarker &Slot : RangeMarkers)
      if (!Slot.Begin || !Slot.End)
        UseRanges = false;
  }
  if (UseRanges) {
    std::vector<int> Stack;
    for (const llvm::BasicBlock &BB : Fn) {
      int BeginIndex = -1;
      int EndIndex = -1;
      for (size_t I = 0; I < RangeMarkers.size(); ++I) {
        if (RangeMarkers[I].Begin == &BB)
          BeginIndex = static_cast<int>(I);
        if (RangeMarkers[I].End == &BB)
          EndIndex = static_cast<int>(I);
      }
      if (BeginIndex >= 0 && EndIndex >= 0) {
        UseRanges = false;
        break;
      }
      if (BeginIndex >= 0)
        Stack.push_back(BeginIndex);
      if (EndIndex >= 0) {
        if (Stack.empty() || Stack.back() != EndIndex) {
          UseRanges = false;
          break;
        }
        Stack.pop_back();
      }
    }
    if (UseRanges && !Stack.empty())
      UseRanges = false;
  }
  // The block plan prints a range with a block laid out outside its span. A
  // function it did not take has no form here that keeps the block guarded.
  if (UseRanges)
    for (const EHWrapClause &Clause : EHWraps)
      if (const llvm::BasicBlock *Pad = PadBlock(Clause);
          Pad && sehRangeLaidOutApart(Fn, Pad))
        throw std::runtime_error(
            "LLVMC SEH range has a block laid out outside its __try");

  auto Anchor = [](const llvm::Instruction &Inst) {
    auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
    if (Call && Call->use_empty() && Call->arg_empty() &&
        llvm_source_unknown::isValue(Call))
      return true;
    return Call && (Call->getIntrinsicID() == llvm::Intrinsic::sideeffect ||
                    Call->getIntrinsicID() == llvm::Intrinsic::donothing);
  };
  auto LiteralExit = [&](const llvm::BasicBlock *B,
                         const llvm::BasicBlock *To) {
    const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&To->front());
    return Phi && Phi->getType()->isIntegerTy() &&
           llvm::isa<llvm::ReturnInst>(To->getTerminator()) &&
           llvm::all_of(llvm::drop_begin(llvm::drop_end(*To)), Anchor) &&
           llvm::isa<llvm::ConstantInt>(Phi->getIncomingValueForBlock(B)) &&
           !DeferredUnknownFlags.count(Phi) && !ValueTexts.count(Phi) &&
           phiIncomingIsPrinted(Phi, Phi->getIncomingValueForBlock(B),
                                /*ForceMaterialized=*/true);
  };
  // The blocks that hold a range's markers, which print at their places.
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Markers;
  if (UseRanges)
    for (const SehRangeMarker &Slot : RangeMarkers) {
      Markers.insert(Slot.Begin);
      Markers.insert(Slot.End);
    }
  auto Printed = [&](const llvm::BasicBlock &BB) {
    return !FoldedJoinArms.count(&BB) && !InlinedFallthroughBlocks.count(&BB) &&
           !ConditionChainBodies.count(&BB) &&
           !DuplicatedAssignBlocks.count(&BB) &&
           (!isPrintPassthrough(&BB) ||
            EHPrintedPassthroughHandlers.count(&BB));
  };
  // What the walk below prints at a block's place.
  auto WalkPrints = [&](const llvm::BasicBlock &BB) {
    return Markers.contains(&BB) ||
           (!SkipInTry.contains(&BB) &&
            (&BB == &Fn.getEntryBlock() || !llvm::pred_empty(&BB)) &&
            !backEdgeCallBeforeHeader(&BB) && Printed(BB));
  };
  auto HasLabel = [&](const llvm::BasicBlock *BB) {
    const llvm::BasicBlock *LoopLatch = nullptr;
    const llvm::BasicBlock *LoopExit = nullptr;
    const llvm::BasicBlock *LoopBody = nullptr;
    const llvm::AllocaInst *LoopSlot = nullptr;
    const llvm::BasicBlock *SplitLatch = nullptr;
    const llvm::BasicBlock *SplitStep = nullptr;
    const llvm::AllocaInst *SplitSlot = nullptr;
    return Markers.contains(BB) ||
           (Printed(*BB) && !isPrintPassthrough(BB) &&
            !backEdgeCallBeforeHeader(BB) &&
            !cursorForLoop(BB, LoopLatch, LoopExit, LoopBody, LoopSlot) &&
            !splitPhiCursorLoop(BB, SplitLatch, SplitStep, SplitSlot));
  };
  // The tries around each block's label, outermost first: a begin marker's
  // label precedes its try and an end marker's is inside it.
  llvm::DenseMap<const llvm::BasicBlock *, llvm::SmallVector<size_t, 4>> Around;
  // A goto may leave a try but not enter one, and leaving a __finally's try
  // runs its handler as an abnormal exit.
  auto Reaches = [&](llvm::ArrayRef<size_t> From, const llvm::BasicBlock *To) {
    if (!To || SkipInTry.contains(To) || !HasLabel(To))
      return false;
    const auto &Into = Around[To];
    if (Into.size() > From.size() ||
        !std::equal(Into.begin(), Into.end(), From.begin()))
      return false;
    return llvm::all_of(From.drop_front(Into.size()), [&](size_t Range) {
      return EHWraps[Range].Kind == EHWrapClause::Kind::SEHExcept ||
             EHWraps[Range].Kind == EHWrapClause::Kind::CxxCatch;
    });
  };

  if (UseRanges) {
    // Range continuations are printed after their handlers. Incoming PHI
    // constants are path-local, so materialize them on both normal and
    // handler edges instead of folding the last printed edge globally.
    for (const SehRangeMarker &Slot : RangeMarkers) {
      const auto *End = llvm::cast<llvm::InvokeInst>(Slot.End->getTerminator());
      EHMovedContinuationBlocks.insert(End->getNormalDest());
    }

    llvm::DenseMap<const llvm::BasicBlock *, size_t> BeginOf;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Ends;
    for (size_t I = 0; I < RangeMarkers.size(); ++I) {
      BeginOf[RangeMarkers[I].Begin] = I;
      Ends.insert(RangeMarkers[I].End);
    }
    llvm::SmallVector<size_t, 4> Open;
    for (const llvm::BasicBlock &BB : Fn) {
      Around[&BB] = Open;
      if (const auto Begin = BeginOf.find(&BB); Begin != BeginOf.end())
        Open.push_back(Begin->second);
      if (Ends.contains(&BB))
        Open.pop_back();
    }
    auto PathCopies = [&](const llvm::BasicBlock *From,
                          const llvm::BasicBlock *To) {
      for (std::set<const llvm::BasicBlock *> Seen;
           To && Seen.insert(To).second;
           From = To, To = To->getTerminator()->getSuccessor(0)) {
        if (edgePrintsPhiCopy(From, To))
          return true;
        if (!isPrintPassthrough(To))
          break;
      }
      return false;
    };
    // Each statement goes on at the block the walk prints next.
    for (size_t I = 0; I < RangeMarkers.size(); ++I)
      for (auto It = std::next(RangeMarkers[I].End->getIterator());
           It != Fn.end(); ++It)
        if (WalkPrints(*It)) {
          EHWraps[I].Follower = &*It;
          break;
        }
    for (size_t I = 0; I < RangeMarkers.size(); ++I) {
      const EHWrapClause &Clause = EHWraps[I];
      const llvm::BasicBlock *End = RangeMarkers[I].End;
      const llvm::BasicBlock *Next = Clause.Follower;
      llvm::SmallVector<size_t, 4> Inside = Around[End];
      llvm::SmallVector<size_t, 4> After(Inside.begin(), Inside.end() - 1);

      // The try's end goes on where its marker's normal edge goes, through
      // blocks that only jump. The marker prints its own edge's copies, so
      // the end falls through only to the block printed next by a path that
      // copies nothing more. Otherwise an __except range jumps from inside
      // its try, and a __finally range after its statement, which only the
      // try's end reaches: a jump out of that try runs the termination code.
      const llvm::BasicBlock *Continue =
          llvm::cast<llvm::InvokeInst>(End->getTerminator())->getNormalDest();
      const llvm::BasicBlock *Target = printBranchTarget(Continue);
      // On a normal exit the marker can point past the common
      // return to a private anchor that branches straight back to it.
      // Do not jump over that return and then back. Only the normal
      // path gets the edge's copy. An integer literal can be assigned
      // at the end of the try, but no computation may enter the scope.
      const bool PrivateReturn =
          Next && Target == Continue && After.empty() &&
          Clause.Kind == EHWrapClause::Kind::SEHExcept &&
          llvm::isa<llvm::ReturnInst>(Next->getTerminator()) &&
          Next->getNextNode() == Continue &&
          Continue->getSinglePredecessor() == End &&
          !Continue->hasAddressTaken() && !ReferencedBlocks.count(Continue) &&
          WalkPrints(*Continue) &&
          llvm::isa<llvm::UncondBrInst>(Continue->getTerminator()) &&
          Continue->getTerminator()->getSuccessor(0) == Next &&
          llvm::all_of(llvm::drop_end(*Continue), Anchor);
      if (PrivateReturn && LiteralExit(Continue, Next)) {
        RangeMarkers[I].LiteralJoin = Next;
        EHMovedContinuationBlocks.insert(Next);
      }
      if (PrivateReturn &&
          (RangeMarkers[I].LiteralJoin || !edgePrintsPhiCopy(Continue, Next))) {
        SkipInTry.insert(Continue);
        EHFallthroughLabelCandidates.insert(Next);
      } else if (Target != Next ||
                 (Target != Continue &&
                  PathCopies(Continue,
                             Continue->getTerminator()->getSuccessor(0)))) {
        const bool Except = Clause.Kind == EHWrapClause::Kind::SEHExcept ||
                            Clause.Kind == EHWrapClause::Kind::CxxCatch;
        if (!Reaches(Except ? Inside : After, Target))
          throw std::runtime_error(
              "LLVMC SEH range end has no C jump to its continuation");
        ReferencedBlocks.insert(Target);
        if (Except)
          EHInvokeNormalGotos.emplace(End, Target);
        else
          RangeExitGotos.try_emplace(End, Target);
      }

      // The clause's first block has no jump that leads to it; the clause
      // leaves the statement for the block printed after it. One that only
      // jumps prints nothing, so the clause prints its jump: the edge's
      // copies, and a goto unless it goes on there. So does a clause whose
      // handler is a block of the normal flow.
      const llvm::BasicBlock *Entry =
          Clause.Switch ? catchRetDest(*Clause.Switch) : nullptr;
      if (Entry && Clause.Body.empty()) {
        const llvm::BasicBlock *Resume = printBranchTarget(Entry);
        if (Resume != Next && !returnsOnly(Resume)) {
          if (!Reaches(After, Resume))
            throw std::runtime_error(
                "LLVMC SEH range handler has no C jump to its continuation");
          ReferencedBlocks.insert(Resume);
        }
        EHRangeHandlerJumps.emplace(firstCatchPad(*Clause.Switch)->getParent(),
                                    Resume != Next);
        continue;
      }
      if (!Entry || Clause.Body.empty() || Clause.Body.front() != Entry)
        continue;
      if (!Entry->hasAddressTaken())
        EHFallthroughLabelCandidates.insert(Entry);
      if (!isPrintPassthrough(Entry))
        continue;
      const llvm::BasicBlock *Follower = Next;
      for (const llvm::BasicBlock *Body : llvm::drop_begin(Clause.Body))
        if (Printed(*Body)) {
          Follower = Body;
          break;
        }
      const llvm::BasicBlock *Jump = Entry->getTerminator()->getSuccessor(0);
      const llvm::BasicBlock *Resume = printBranchTarget(Jump);
      if (Resume == Follower && !PathCopies(Entry, Jump))
        continue;
      if (Resume != Follower) {
        const bool InClause = llvm::is_contained(Clause.Body, Resume);
        if (InClause ? !HasLabel(Resume) : !Reaches(After, Resume))
          throw std::runtime_error(
              "LLVMC SEH range handler has no C jump to its continuation");
        ReferencedBlocks.insert(Resume);
      }
      EHRangeHandlerJumps.emplace(Entry, Resume != Follower);
    }
  }

  auto ClearRangeNormalImmediates = [&](const llvm::InvokeInst &Marker) {
    for (const llvm::Instruction &Inst : *Marker.getNormalDest()) {
      const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
      if (!Phi)
        break;
      KnownImmediates.erase(Phi);
    }
  };
  auto WriteRangeResidue = [&](llvm::BasicBlock &BB, int Indent) {
    AfterCxxThrow = false;
    for (llvm::Instruction &Inst : BB) {
      if (llvm::isa<llvm::InvokeInst, llvm::UncondBrInst>(&Inst))
        continue;
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
        if (const llvm::Function *Callee = Call->getCalledFunction()) {
          const llvm::Intrinsic::ID IID = Callee->getIntrinsicID();
          if (IID == llvm::Intrinsic::seh_try_begin ||
              IID == llvm::Intrinsic::seh_try_end ||
              IID == llvm::Intrinsic::sideeffect ||
              IID == llvm::Intrinsic::donothing)
            continue;
        }
      }
      writeInstruction(Inst, Indent);
    }
  };

  // Without ranges the tries hold every normal block, and a handler that is
  // one of them cannot be reached from its clause: only a return can print
  // there again.
  if (!BlockScopes && !UseRanges)
    for (const EHWrapClause &Clause : EHWraps) {
      const llvm::BasicBlock *Entry =
          Clause.Switch ? catchRetDest(*Clause.Switch) : nullptr;
      if (!Entry || !Clause.Body.empty())
        continue;
      const llvm::BasicBlock *Resume = printBranchTarget(Entry);
      if (!Resume ||
          (!returnsOnly(Resume) && sharedReturnEpilogue(Resume) != Resume))
        throw std::runtime_error(
            "LLVMC EH fallback handler enters protected try body");
      EHRangeHandlerJumps.emplace(firstCatchPad(*Clause.Switch)->getParent(),
                                  true);
    }

  // A single __except whose handler resumes at the invoke's normal
  // destination prints that destination after the wrap. Leaving it inside
  // the try drops it from the handler path once the resume goto is omitted.
  llvm::SmallPtrSet<const llvm::BasicBlock *, 16> AfterWrap;
  if (!BlockScopes && !UseRanges && EHWraps.size() == 1 &&
      EHWraps.front().Kind == EHWrapClause::Kind::SEHExcept &&
      EHWraps.front().Switch && EHWraps.front().Body.size() == 1) {
    const llvm::BasicBlock *Dispatch = EHWraps.front().Switch->getParent();
    const llvm::BasicBlock *Handler = EHWraps.front().Body.front();
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Normal;
    collectNormalReachable(Fn, Normal);
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> InvokeBlocks;
    for (const llvm::BasicBlock &BB : Fn) {
      const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator());
      if (!Invoke || Invoke->getUnwindDest() != Dispatch)
        continue;
      InvokeBlocks.insert(&BB);
    }
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> TryRegion = InvokeBlocks;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Back(InvokeBlocks.begin(),
                                                         InvokeBlocks.end());
    while (!Back.empty()) {
      const llvm::BasicBlock *Cur = Back.pop_back_val();
      for (const llvm::BasicBlock *Pred : llvm::predecessors(Cur)) {
        if (Pred && Normal.count(Pred) && TryRegion.insert(Pred).second)
          Back.push_back(Pred);
      }
    }
    for (const llvm::BasicBlock &BB : Fn) {
      if (!Normal.count(&BB) || TryRegion.count(&BB) || &BB == Handler ||
          isEHDispatchOrPad(BB) || hasCleanupPad(BB))
        continue;
      AfterWrap.insert(&BB);
    }
    EHMovedContinuationBlocks.insert(AfterWrap.begin(), AfterWrap.end());
    const llvm::Instruction *HandlerTerm =
        Handler ? Handler->getTerminator() : nullptr;
    const auto *HandlerBr =
        llvm::dyn_cast_or_null<llvm::UncondBrInst>(HandlerTerm);
    // A split normal edge can place a print-passthrough block before the
    // actual normal/handler join in LLVM order.  The handler successor owns
    // that join; the preceding bridge belongs to the normal exit only.
    const llvm::BasicBlock *FirstCont =
        HandlerBr ? HandlerBr->getSuccessor(0) : nullptr;
    if (!HandlerBr)
      for (const llvm::BasicBlock &BB : Fn)
        if (AfterWrap.count(&BB)) {
          FirstCont = &BB;
          break;
        }
    bool Ok = FirstCont && AfterWrap.count(FirstCont) &&
              !InvokeBlocks.empty() && HandlerTerm &&
              ((HandlerBr && HandlerBr->getSuccessor(0) == FirstCont) ||
               llvm::isa<llvm::ReturnInst>(HandlerTerm));
    // Post-try blocks can have several entries, and their LLVM list order
    // need not start with the handler's join. Explicit edges below preserve
    // that CFG; requiring one fallthrough join needlessly sent valid layouts
    // to the unsafe all-blocks-inside-try fallback.
    auto MainBlocks = [&]() {
      llvm::SmallVector<const llvm::BasicBlock *, 16> Blocks;
      for (const llvm::BasicBlock &BB : Fn)
        if (!SkipInTry.contains(&BB) && !AfterWrap.contains(&BB) &&
            (&BB == &Fn.getEntryBlock() || !llvm::pred_empty(&BB)) &&
            !isPrintPassthrough(&BB) && !FoldedJoinArms.count(&BB) &&
            !InlinedFallthroughBlocks.count(&BB) &&
            !ConditionChainBodies.count(&BB) &&
            !DuplicatedAssignBlocks.count(&BB) &&
            !backEdgeCallBeforeHeader(&BB))
          Blocks.push_back(&BB);
      return Blocks;
    };
    auto NormalPrintTarget =
        [&](const llvm::InvokeInst &Invoke) -> const llvm::BasicBlock * {
      const llvm::BasicBlock *Target = Invoke.getNormalDest();
      llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
      while (Target && isPrintPassthrough(Target)) {
        if (!Seen.insert(Target).second)
          return nullptr;
        const llvm::BasicBlock *Next = Target->getTerminator()->getSuccessor(0);
        // The invoke printer walks this same path and prints PHI copies on
        // each skipped edge before reaching the printed target.
        Target = Next;
      }
      return Target;
    };
    auto ConsumedByOtherPrinter = [&](const llvm::BasicBlock *Target) {
      const llvm::BasicBlock *LoopLatch = nullptr;
      const llvm::BasicBlock *LoopExit = nullptr;
      const llvm::BasicBlock *LoopBody = nullptr;
      const llvm::AllocaInst *LoopSlot = nullptr;
      const llvm::BasicBlock *SplitLatch = nullptr;
      const llvm::BasicBlock *SplitStep = nullptr;
      const llvm::AllocaInst *SplitSlot = nullptr;
      return FoldedJoinArms.count(Target) ||
             InlinedFallthroughBlocks.count(Target) ||
             ConditionChainBodies.count(Target) ||
             DuplicatedAssignBlocks.count(Target) ||
             cursorForLoop(Target, LoopLatch, LoopExit, LoopBody, LoopSlot) ||
             splitPhiCursorLoop(Target, SplitLatch, SplitStep, SplitSlot);
    };
    auto HasGotoLabel = [&](const llvm::BasicBlock *Target) {
      // A printed goto needs a label on its actual target block.
      return Target && !ConsumedByOtherPrinter(Target) &&
             !isPrintPassthrough(Target) && !backEdgeCallBeforeHeader(Target);
    };
    bool HandlerCopy = false;
    if (Ok && HandlerBr)
      for (const llvm::Instruction &Inst : *FirstCont) {
        const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
        if (!Phi)
          break;
        const int Index = Phi->getBasicBlockIndex(Handler);
        if (Index >= 0 &&
            phiIncomingIsPrinted(Phi, Phi->getIncomingValue(Index), true)) {
          HandlerCopy = true;
          break;
        }
      }
    if (HandlerCopy && ConsumedByOtherPrinter(Handler))
      Ok = false;
    llvm::SmallVector<const llvm::BasicBlock *, 16> MainWalk;
    if (Ok)
      MainWalk = MainBlocks();
    bool HasNormalExit = false;
    std::map<const llvm::BasicBlock *, const llvm::BasicBlock *> NeedGoto;
    if (Ok) {
      for (const llvm::BasicBlock *InvokeBB : InvokeBlocks) {
        const auto *Invoke =
            llvm::cast<llvm::InvokeInst>(InvokeBB->getTerminator());
        const llvm::BasicBlock *NormalDest = NormalPrintTarget(*Invoke);
        const bool ExitsTry = AfterWrap.count(Invoke->getNormalDest()) &&
                              AfterWrap.count(NormalDest);
        HasNormalExit |= ExitsTry;
        if (!ExitsTry && !TryRegion.count(Invoke->getNormalDest())) {
          Ok = false;
          break;
        }
        const auto It = std::find(MainWalk.begin(), MainWalk.end(), InvokeBB);
        if (It == MainWalk.end() || !NormalDest ||
            (ExitsTry ? !AfterWrap.count(NormalDest)
                      : std::find(MainWalk.begin(), MainWalk.end(),
                                  NormalDest) == MainWalk.end())) {
          Ok = false;
          break;
        }
        if (!ExitsTry) {
          // The invoke printer falls through after the call and PHI copies.
          // Preserve an internal normal edge that is not the next statement.
          if (Invoke->getNormalDest() != NormalDest ||
              std::next(It) == MainWalk.end() || *std::next(It) != NormalDest)
            NeedGoto.emplace(InvokeBB, NormalDest);
          continue;
        }
        // Both normal and exception exits name their actual continuation;
        // neither can borrow the first block printed after the wrapper.
        NeedGoto.emplace(InvokeBB, NormalDest);
      }
    }
    Ok = Ok && HasNormalExit;
    if (Ok)
      for (const auto &[_, Target] : NeedGoto)
        if (!HasGotoLabel(Target)) {
          Ok = false;
          break;
        }
    if (Ok) {
      for (const llvm::BasicBlock *BB : AfterWrap) {
        bool Any = false;
        for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
          Any = true;
          const auto *PredInvoke =
              llvm::dyn_cast<llvm::InvokeInst>(Pred->getTerminator());
          const bool FromInvoke = InvokeBlocks.count(Pred) && PredInvoke &&
                                  PredInvoke->getNormalDest() == BB;
          const bool FromHandler = Pred == Handler && BB == FirstCont;
          const bool FromCont = AfterWrap.count(Pred);
          const bool FromTry = TryRegion.count(Pred) && Normal.count(Pred);
          if (!FromInvoke && !FromHandler && !FromCont && !FromTry) {
            Ok = false;
            break;
          }
        }
        if (!Any || !Ok)
          break;
      }
    }
    if (!Ok) {
      AfterWrap.clear();
      EHMovedContinuationBlocks.clear();
      NeedGoto.clear();
      // The fallback places every main-walk block inside one __try.  Its
      // handler is printed later in __except, so a goto to a main block would
      // enter that protected C scope.  writeGoto can instead inline its
      // proven shared return epilogue and finish inside __except.
      if (!HandlerTerm)
        throw std::runtime_error("LLVMC EH fallback handler has no terminator");
      if (ConsumedByOtherPrinter(Handler))
        throw std::runtime_error(
            "LLVMC EH fallback handler has no printed C body");
      for (unsigned I = 0; I < HandlerTerm->getNumSuccessors(); ++I) {
        const llvm::BasicBlock *Successor = HandlerTerm->getSuccessor(I);
        if (Successor == Handler) {
          if (isPrintPassthrough(Handler))
            throw std::runtime_error(
                "LLVMC EH fallback handler has no printed C loop");
          ReferencedBlocks.insert(Handler);
          continue;
        }
        const bool EmitsGoto =
            llvm::isa<llvm::CatchReturnInst>(HandlerTerm) ||
            (HandlerBr && !joinPrintsNext(Handler, Successor));
        const bool ReturnsInline =
            EmitsGoto && sharedReturnEpilogue(Successor) == Successor;
        if (!ReturnsInline)
          throw std::runtime_error(
              "LLVMC EH fallback handler enters protected try body");
        EHPrintedPassthroughHandlers.insert(Handler);
      }

      // The invoke printer emits the call and direct normal-edge PHI copies,
      // then falls through.  Its normal successor must be the next printed
      // main block or an explicit goto to a labeled block in the same __try.
      const auto FallbackWalk = MainBlocks();
      for (const llvm::BasicBlock *InvokeBB : InvokeBlocks) {
        const auto *Invoke =
            llvm::cast<llvm::InvokeInst>(InvokeBB->getTerminator());
        const llvm::BasicBlock *Target = NormalPrintTarget(*Invoke);
        const auto From =
            std::find(FallbackWalk.begin(), FallbackWalk.end(), InvokeBB);
        const auto To =
            std::find(FallbackWalk.begin(), FallbackWalk.end(), Target);
        if (From == FallbackWalk.end() || To == FallbackWalk.end())
          throw std::runtime_error(
              "LLVMC EH fallback invoke normal edge has no printed try target");
        if (std::next(From) == To && Invoke->getNormalDest() == Target)
          continue;
        if (!HasGotoLabel(Target))
          throw std::runtime_error(
              "LLVMC EH fallback invoke normal target has no C label");
        NeedGoto.emplace(InvokeBB, Target);
      }
    }
    EHInvokeNormalGotos.insert(NeedGoto.begin(), NeedGoto.end());
    for (const auto &[_, Target] : NeedGoto)
      ReferencedBlocks.insert(Target);
    if (Ok && HandlerBr) {
      EHPrintedPassthroughHandlers.insert(Handler);
    }
  }

  if (!BlockScopes && !UseRanges && AfterWrap.empty() && EHWraps.size() == 1 &&
      (EHWraps.front().Kind == EHWrapClause::Kind::SEHFinally ||
       EHWraps.front().Kind == EHWrapClause::Kind::CxxCleanup) &&
      EHWraps.front().Cleanup && EHWraps.front().Body.size() == 1) {
    const llvm::BasicBlock *CleanupBB = EHWraps.front().Cleanup->getParent();
    const auto *CRet = llvm::dyn_cast_or_null<llvm::CleanupReturnInst>(
        CleanupBB ? CleanupBB->getTerminator() : nullptr);
    const llvm::BasicBlock *Dest = CRet ? CRet->getUnwindDest() : nullptr;
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> Normal;
    collectNormalReachable(Fn, Normal);
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> InvokeBlocks;
    for (const llvm::BasicBlock &BB : Fn) {
      const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(BB.getTerminator());
      if (!Invoke || Invoke->getUnwindDest() != CleanupBB)
        continue;
      InvokeBlocks.insert(&BB);
    }
    llvm::SmallPtrSet<const llvm::BasicBlock *, 16> TryRegion = InvokeBlocks;
    llvm::SmallVector<const llvm::BasicBlock *, 16> Back(InvokeBlocks.begin(),
                                                         InvokeBlocks.end());
    while (!Back.empty()) {
      const llvm::BasicBlock *Cur = Back.pop_back_val();
      for (const llvm::BasicBlock *Pred : llvm::predecessors(Cur)) {
        if (Pred && Normal.count(Pred) && TryRegion.insert(Pred).second)
          Back.push_back(Pred);
      }
    }
    for (const llvm::BasicBlock &BB : Fn) {
      if (!Normal.count(&BB) || TryRegion.count(&BB) || &BB == CleanupBB ||
          isEHDispatchOrPad(BB) || hasCleanupPad(BB))
        continue;
      AfterWrap.insert(&BB);
    }
    const llvm::BasicBlock *FirstCont = nullptr;
    for (const llvm::BasicBlock &BB : Fn) {
      if (!AfterWrap.count(&BB))
        continue;
      FirstCont = &BB;
      break;
    }
    bool Ok = FirstCont && !InvokeBlocks.empty() && Dest == FirstCont &&
              !edgePrintsPhiCopy(CleanupBB, FirstCont);
    if (Ok) {
      for (const llvm::BasicBlock *InvokeBB : InvokeBlocks) {
        const auto *Invoke =
            llvm::cast<llvm::InvokeInst>(InvokeBB->getTerminator());
        if (Invoke->getNormalDest() != FirstCont) {
          Ok = false;
          break;
        }
      }
    }
    if (Ok) {
      for (const llvm::BasicBlock *BB : AfterWrap) {
        bool Any = false;
        for (const llvm::BasicBlock *Pred : llvm::predecessors(BB)) {
          Any = true;
          const bool FromInvoke = InvokeBlocks.count(Pred) && BB == FirstCont;
          const bool FromCleanup = Pred == CleanupBB && BB == FirstCont;
          const bool FromCont = AfterWrap.count(Pred);
          if (!FromInvoke && !FromCleanup && !FromCont) {
            Ok = false;
            break;
          }
        }
        if (!Any || !Ok)
          break;
      }
    }
    if (!Ok)
      AfterWrap.clear();
    else {
      for (const llvm::BasicBlock *BB : AfterWrap) {
        OmitCleanupRetTo.insert(BB);
        ReferencedBlocks.erase(BB);
      }
    }
  }

  // A call whose exception a pad handles goes on along its normal edge. Other
  // code follows it in the listing, so that is a jump unless the block there
  // prints next: the two arms of an if that each end in a call must not run
  // into one another. The block form prints every edge on its own, and a call
  // with a landing pad prints as a branch does.
  if (!BlockScopes) {
    // Each list of blocks that prints in order, the tries around it, and the
    // block that prints once the list ends.
    struct BlockRun {
      std::vector<const llvm::BasicBlock *> Blocks;
      llvm::SmallVector<size_t, 4> Tries;
      const llvm::BasicBlock *After = nullptr;
    };
    std::vector<BlockRun> Runs;
    llvm::SmallVector<size_t, 4> AllTries;
    for (size_t I = 0; I < EHWraps.size(); ++I)
      AllTries.push_back(I);
    BlockRun Main, Moved;
    for (const llvm::BasicBlock &BB : Fn) {
      if (AfterWrap.contains(&BB)) {
        if (WalkPrints(BB))
          Moved.Blocks.push_back(&BB);
        continue;
      }
      if (!UseRanges)
        Around[&BB] = AllTries;
      if (WalkPrints(BB))
        Main.Blocks.push_back(&BB);
    }
    const llvm::BasicBlock *FirstMoved =
        Moved.Blocks.empty() ? nullptr : Moved.Blocks.front();
    for (size_t I = 0; I < EHWraps.size(); ++I) {
      BlockRun Clause;
      for (const llvm::BasicBlock *BB : EHWraps[I].Body)
        if (Printed(*BB))
          Clause.Blocks.push_back(BB);
      if (UseRanges) {
        const auto &Inside = Around[RangeMarkers[I].End];
        Clause.Tries.assign(Inside.begin(), Inside.end() - 1);
      } else {
        EHWraps[I].Follower = FirstMoved;
        Clause.Tries.assign(AllTries.begin(),
                            AllTries.begin() + static_cast<ptrdiff_t>(I));
      }
      Clause.After = EHWraps[I].Follower;
      Runs.push_back(std::move(Clause));
    }
    Main.After = FirstMoved;
    Runs.push_back(std::move(Main));
    Runs.push_back(std::move(Moved));
    for (const BlockRun &Run : Runs)
      for (size_t I = 0; I < Run.Blocks.size(); ++I) {
        const llvm::BasicBlock *BB = Run.Blocks[I];
        const auto *Invoke =
            llvm::dyn_cast<llvm::InvokeInst>(BB->getTerminator());
        if (!Invoke || Invoke->getUnwindDest()->isLandingPad() ||
            Markers.contains(BB) || EHInvokeNormalGotos.count(BB))
          continue;
        const llvm::BasicBlock *Target =
            printBranchTarget(Invoke->getNormalDest());
        if (Target ==
            (I + 1 < Run.Blocks.size() ? Run.Blocks[I + 1] : Run.After))
          continue;
        const bool InRun = llvm::is_contained(Run.Blocks, Target);
        const auto Tries = Around.find(BB);
        if (InRun && SkipInTry.contains(Target)
                ? !HasLabel(Target)
                : !Reaches(Tries == Around.end() || SkipInTry.contains(BB)
                               ? llvm::ArrayRef<size_t>(Run.Tries)
                               : llvm::ArrayRef<size_t>(Tries->second),
                           Target))
          throw std::runtime_error(
              "LLVMC protected call has no C jump to its continuation");
        ReferencedBlocks.insert(Target);
        EHInvokeNormalGotos.emplace(BB, Target);
      }
  }

  // A range __finally guards its cleanup with AbnormalTermination(), which C
  // also sets when the try returns or jumps out. planSEHBlockScopes owns the
  // ranges that can, so refuse a range try that still could.
  if (UseRanges)
    for (const EHWrapClause &Clause : EHWraps)
      if (Clause.Kind == EHWrapClause::Kind::SEHFinally &&
          sehRangeLeavesEarly(Fn, PadBlock(Clause)))
        throw std::runtime_error("LLVMC lexical __finally cannot tell a "
                                 "return or jump out of its try from an "
                                 "exception");

  // Every jump out of an __except's try prints inside it, but the one its
  // end makes by falling out of the statement.
  if (!BlockScopes && llvm::any_of(EHWraps, [](const EHWrapClause &Clause) {
        return Clause.Kind == EHWrapClause::Kind::SEHExcept;
      })) {
    c_stub::SEHStateFlow States;
    std::map<const llvm::BasicBlock *, unsigned> PointOf;
    std::vector<const llvm::BasicBlock *> Blocks;
    for (const llvm::BasicBlock &BB : Fn) {
      PointOf.emplace(&BB, States.add(llvm::any_of(BB, mayRaise)));
      Blocks.push_back(&BB);
    }
    States.enter(PointOf.at(&Fn.getEntryBlock()));
    // The tries around each clause, and around the blocks it prints.
    std::vector<llvm::SmallVector<size_t, 4>> ClauseTries(EHWraps.size());
    llvm::DenseMap<const llvm::BasicBlock *, size_t> BeginOf, EndOf;
    for (size_t I = 0; I < EHWraps.size(); ++I) {
      for (size_t Outer = 0; !UseRanges && Outer < I; ++Outer)
        ClauseTries[I].push_back(Outer);
      if (!UseRanges)
        continue;
      BeginOf[RangeMarkers[I].Begin] = I;
      EndOf[RangeMarkers[I].End] = I;
      ClauseTries[I] = Around[RangeMarkers[I].End];
      ClauseTries[I].pop_back();
    }
    for (size_t I = 0; I < EHWraps.size(); ++I)
      for (const llvm::BasicBlock *BB : EHWraps[I].Body)
        Around[BB] = ClauseTries[I];
    // Control goes on at \p To from \p Point, inside the tries \p From.
    auto Go = [&](unsigned Point, llvm::ArrayRef<size_t> From,
                  const llvm::BasicBlock *To) {
      To = printBranchTarget(To);
      for (const size_t Range : Around[To])
        if (!From.empty() && From.front() == Range)
          From = From.drop_front();
      States.go(Point, PointOf.at(To), llvm::any_of(From, [&](size_t Range) {
                  return EHWraps[Range].Kind == EHWrapClause::Kind::SEHExcept;
                }));
    };
    for (size_t I = 0; I < EHWraps.size(); ++I) {
      const EHWrapClause &Clause = EHWraps[I];
      const llvm::BasicBlock *Entry =
          Clause.Switch         ? catchRetDest(*Clause.Switch)
          : Clause.Body.empty() ? nullptr
                                : Clause.Body.front();
      if (!Entry)
        continue;
      const unsigned Start = States.add();
      States.enter(Start);
      Go(Start, ClauseTries[I], Entry);
    }
    for (const llvm::BasicBlock *BB : Blocks) {
      const llvm::Instruction *Term = BB->getTerminator();
      if (isEHDispatchOrPad(*BB) ||
          llvm::isa<llvm::CatchReturnInst, llvm::CleanupReturnInst>(Term))
        continue;
      const llvm::SmallVector<size_t, 4> Inside = Around[BB];
      const auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term);
      if (!Invoke) {
        for (const llvm::BasicBlock *Succ : llvm::successors(BB))
          Go(PointOf.at(BB), Inside, Succ);
        continue;
      }
      const llvm::BasicBlock *Next = Invoke->getNormalDest();
      if (BeginOf.count(BB)) {
        States.enter(PointOf.at(printBranchTarget(Next)));
        continue;
      }
      const auto End = EndOf.find(BB);
      Go(PointOf.at(BB),
         End == EndOf.end() || EHInvokeNormalGotos.count(BB)
             ? llvm::ArrayRef<size_t>(Inside)
             : llvm::ArrayRef<size_t>(ClauseTries[End->second]),
         Next);
    }
    for (const unsigned Point : States.landings())
      SEHLandings.insert(Blocks[Point]);
  }

  for (const llvm::BasicBlock &BB : Fn) {
    const auto *Br = llvm::dyn_cast<llvm::UncondBrInst>(BB.getTerminator());
    if (!Br || !Br->getSuccessor(0))
      continue;
    const llvm::BasicBlock *Latch = nullptr;
    const llvm::BasicBlock *Step = nullptr;
    const llvm::AllocaInst *Slot = nullptr;
    if (splitPhiCursorLoop(Br->getSuccessor(0), Latch, Step, Slot) &&
        Latch == &BB)
      InlinedFallthroughBlocks.insert(&BB);
  }

  const bool WroteRegions =
      !BlockScopes && EHWraps.empty() && !UseRanges &&
      ((DeferredUnknownFlags.empty() && tryWriteScalarRegions(Fn, 1)) ||
       tryWriteImageRegions(Fn, 1));
  if (BlockScopes) {
    std::string NormalExit;
    if (llvm::any_of(BlockScopes->Clauses, [](const auto &Entry) {
          return Entry.second.Cleanup != nullptr;
        })) {
      NormalExit = "neverd_seh_normal";
      while (!UsedNames.insert(NormalExit).second)
        NormalExit += "_";
      emitIndent(1);
      OS << "volatile unsigned char " << NormalExit << ";\n";
    }
    // Clang outlines a nested finally against the original function's
    // frame. A flag local to the outer finally would be stored relative to
    // that funclet but read relative to a different frame on unwind.
    std::map<const llvm::BasicBlock *, std::string> InnerNormals;
    if (HasNestedCleanup) {
      for (const auto &BB : Fn) {
        if (!BB.isEHPad())
          continue;
        const auto It = BlockScopes->Clauses.find(&BB);
        if (It == BlockScopes->Clauses.end() || !It->second.NestedBegin)
          continue;
        const auto Name = freshVar("seh_inner_normal");
        InnerNormals.emplace(&BB, Name);
        emitIndent(1);
        OS << "volatile unsigned char " << Name << ";\n";
      }
    }
    // Every edge assigns its own PHIs. None is a lexical fallthrough or a
    // globally known immediate, including bridges with no other statements.
    for (const auto &[BB, Protected] : BlockScopes->Protected) {
      EHMovedContinuationBlocks.insert(BB);
      for (const auto &Inst : *BB)
        if (llvm::isa<llvm::PHINode>(Inst))
          Analysis.Inlinable.erase(&Inst);
    }
    // A block that prints only its jump runs nothing a scope could guard: the
    // range markers and the blocks a call's continuation or a split left
    // empty. Such a block prints no `__try`, and where another block can
    // jump past it, no text at all. Each block is printed apart first, and
    // the layout below names where each of its jumps lands.
    struct JumpSite {
      /// The label's place in the text, and the block it names.
      size_t At = 0;
      size_t Length = 0;
      const llvm::BasicBlock *To = nullptr;
      /// The line before the jump that tells a `__finally` the jump is no
      /// exception, where one printed. The layout keeps it where the jump
      /// leaves the try of a `__finally`.
      size_t FlagAt = 0;
      size_t FlagLength = 0;
      /// Where the line of the jump begins.
      size_t LineAt = 0;

      size_t firstLine() const { return FlagLength ? FlagAt : LineAt; }

      /// A jump in a branch arm or switch still has a closing brace.
      bool endsBody(llvm::StringRef Body) const {
        return Body.substr(At + Length) == ";\n";
      }
    };
    // Keep PHI copies in their own arm. Only an arm made entirely
    // of the normal-edge transfer can go away with that transfer.
    struct PrintedBranch {
      size_t Begin, TestAt, TestEnd, ThenAt, ThenEnd, ElseAt, ElseEnd;

      void fallThrough(const JumpSite &Site, std::string &Text) const {
        const size_t First = Site.firstLine();
        if (First == ElseAt) {
          Text.erase(ThenEnd, ElseEnd - ThenEnd);
        } else if (First == ThenAt) {
          // Keep the other edge, evaluating the original test just once.
          Text.erase(ThenAt, ElseAt - ThenAt);
          Text.insert(TestEnd, ")");
          Text.insert(TestAt, "!(");
        } else {
          const size_t End = First < ThenEnd ? ThenEnd : ElseEnd;
          Text.erase(First, End - First);
        }
      }
    };
    struct PrintedBlock {
      const llvm::BasicBlock *BB = nullptr;
      const SEHBlockScopes::Scope *Scopes = nullptr;
      std::string Label;
      bool InCleanup = false;
      // Its normal edge ends at the omitted unreachable, not live work.
      const llvm::InvokeInst *Stopped = nullptr;
      // An unconditional edge already returned through a common join.
      bool ReturnedThroughJoin = false;
      // A direct branch already printed the return at its destination.
      bool ReturnedOnEdge = false;
      /// The statements inside the innermost `__try`, with the jumps they
      /// print.
      std::string Body;
      std::vector<JumpSite> BodyJumps;
      std::optional<PrintedBranch> Branch;
      /// Where the body jumps when it prints nothing else.
      const llvm::BasicBlock *OnlyJump = nullptr;
    };
    std::vector<PrintedBlock> Printed;
    // The jumps of the text being printed apart, and how much of its part
    // was printed before it.
    std::vector<JumpSite> *PartJumps = nullptr;
    size_t PartBase = 0;
    auto Position = [&] {
      return PartBase + static_cast<size_t>(OS.stream().tell());
    };
    auto PrintApart = [&](llvm::function_ref<void()> Print) {
      std::string Text;
      llvm::raw_string_ostream TextOS(Text);
      struct Restore {
        LLVMCOut &Out;
        llvm::raw_ostream *Outer;
        ~Restore() { Out.retarget(Outer); }
      } Guard{OS, &OS.stream()};
      OS.retarget(&TextOS);
      Print();
      return Text;
    };
    auto PlainFinally = [](const SEHBlockClause &Clause) {
      return Clause.Cleanup && Clause.LinearCleanup && !Clause.NestedBegin &&
             !Clause.ResumeTo && Clause.Exits.empty();
    };
    // The incoming arm still owns the normal-exit flag and any PHI
    // copies. Never move a marker across a clause boundary.
    auto BranchEnd = [&](llvm::BasicBlock &BB,
                         bool Multiple) -> llvm::InvokeInst * {
      if (!SehRangeInvoke(BB, llvm::Intrinsic::seh_try_end) ||
          BB.hasAddressTaken())
        return nullptr;
      auto *End = llvm::cast<llvm::InvokeInst>(BB.getTerminator());
      const auto &Scopes = BlockScopes->Protected;
      const auto Here = Scopes.find(&BB);
      if (Here == Scopes.end() || Here->second.size() != 1 ||
          End->getNormalDest()->phis().empty())
        return nullptr;
      auto InScope = [&](const llvm::BasicBlock *Pred) {
        auto Before = Scopes.find(Pred);
        return Before != Scopes.end() && Before->second == Here->second;
      };
      auto Arm = [&](const llvm::BasicBlock *Pred) {
        if (!InScope(Pred))
          return false;
        // A split edge may carry a location or an unused unknown, but
        // not another entry, a computation, or a PHI assignment.
        if (Multiple && llvm::isa<llvm::UncondBrInst>(Pred->getTerminator())) {
          if (Pred->hasAddressTaken() ||
              !llvm::all_of(llvm::drop_end(*Pred), Anchor))
            return false;
          Pred = Pred->getSinglePredecessor();
          if (!Pred || !InScope(Pred))
            return false;
        }
        return llvm::isa<llvm::CondBrInst>(Pred->getTerminator());
      };
      if (auto *Pred = BB.getSinglePredecessor()) {
        if (Multiple || !Arm(Pred))
          return nullptr;
      } else if (!Multiple || llvm::pred_empty(&BB) ||
                 !llvm::all_of(llvm::predecessors(&BB), Arm)) {
        return nullptr;
      }
      const auto &Clause = BlockScopes->Clauses.at(Here->second.front());
      // Keep a termination handler with its own transfer on its original path.
      if (!Clause.Dispatch && !PlainFinally(Clause))
        return nullptr;
      // A source anchor is part of the marker, not work to move.
      for (auto &Inst : BB) {
        if (&Inst == End || (Multiple && Anchor(Inst)))
          continue;
        const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
        if (!Call || Call->getIntrinsicID() != llvm::Intrinsic::sideeffect)
          return nullptr;
      }
      return End;
    };
    bool InCleanup = false;
    constexpr llvm::StringLiteral JumpWord("goto ");
    auto Jump = [&](const llvm::BasicBlock *To, int Indent) {
      JumpSite Site;
      Site.To = To;
      if (InCleanup) {
        Site.FlagAt = Position();
        emitIndent(Indent);
        OS << NormalExit << " = 1;\n";
        Site.FlagLength = Position() - Site.FlagAt;
      }
      Site.LineAt = Position();
      emitIndent(Indent);
      OS << JumpWord;
      const std::string Label = blockLabel(To);
      Site.At = Position();
      Site.Length = Label.size();
      PartJumps->push_back(Site);
      OS << Label << ";\n";
    };
    auto Edge = [&](const llvm::BasicBlock *From, const llvm::BasicBlock *To,
                    int Indent, bool Shared = false) {
      writePhiCopies(From, To, Indent);
      KnownImmediates.clear();
      if (!Shared)
        Jump(To, Indent);
    };
    // The clause that closes the `__try` at \p Level, the outermost being 1.
    // An `__except` leaves for its handler at \p Landing, and \p Leaves says
    // that jump leaves the try of a `__finally` around the clause.  A
    // `__finally`'s jump out to one of the function's blocks lands at the
    // label \p ExitJump names, which says too whether it leaves the try of a
    // `__finally` around the clause.
    using ExitJumpFn = llvm::function_ref<std::pair<std::string, bool>(
        const llvm::BasicBlock *)>;
    // The blocks a `__finally` leaves for, by the numbers its transfer gives
    // them (c_stub::SEHTransfer).
    auto LeavesFor = [](const SEHBlockClause &Clause)
        -> llvm::ArrayRef<const llvm::BasicBlock *> {
      if (Clause.ResumeTo)
        return Clause.ResumeTo;
      if (Clause.Exits.size() > c_stub::SEHTransfer::MaxExits)
        return {};
      return Clause.Exits;
    };
    // A private catch continuation can exist just for the edge to
    // the return PHI. Print that literal in the handler, not past the
    // try. An ordinary entry or a second clause must keep its label.
    const llvm::BasicBlock *CatchEdge = nullptr;
    llvm::BasicBlock *CatchJoin = nullptr;
    llvm::SmallPtrSet<llvm::BasicBlock *, 4> FailureEnds;
    if (BlockScopes->Clauses.size() == 1) {
      const auto &Clause = BlockScopes->Clauses.begin()->second;
      const auto *B = Clause.Handler;
      if (Clause.Dispatch && !Clause.Unwind && !B->hasAddressTaken() &&
          B->getSinglePredecessor() == Clause.Pad->getParent() &&
          llvm::isa<llvm::UncondBrInst>(B->getTerminator()) &&
          llvm::all_of(llvm::drop_end(*B), Anchor)) {
        auto *To = B->getTerminator()->getSuccessor(0);
        if (LiteralExit(B, To)) {
          CatchEdge = B;
          CatchJoin = To;
          // A failed check can choose the same literal as the handler.
          // When all incoming arms reach a bare end in this try, repeat
          // that return, not the shared jump. Check the fan-in only once.
          auto *Phi = llvm::cast<llvm::PHINode>(&To->front());
          const auto After = BlockScopes->Protected.find(To);
          if (Phi->hasOneUse() && !To->hasAddressTaken() &&
              llvm::cast<llvm::ReturnInst>(To->getTerminator())
                      ->getReturnValue() == Phi &&
              After != BlockScopes->Protected.end() && After->second.empty()) {
            auto *Failure = Phi->getIncomingValueForBlock(B);
            for (unsigned I = 0; I < Phi->getNumIncomingValues(); ++I) {
              auto *From = Phi->getIncomingBlock(I);
              if (Phi->getIncomingValue(I) != Failure)
                continue;
              auto *End = BranchEnd(*From, /*Multiple=*/true);
              if (End && End->getNormalDest() == To)
                FailureEnds.insert(From);
            }
          }
        }
      }
    }
    const PrintedBlock *LocalHandler = nullptr;
    auto WriteClause =
        [&](auto &&Self, const llvm::BasicBlock *Entry, int Level,
            const llvm::BasicBlock *Landing, bool Leaves, ExitJumpFn ExitJump,
            const std::string &Completed, bool FallThrough = false) -> void {
      const int Indent = Level;
      const auto &Clause = BlockScopes->Clauses.at(Entry);
      KnownImmediates.clear();
      AllocaImmediates.clear();
      AllocaLastValues.clear();
      AfterCxxThrow = false;
      emitIndent(Indent);
      if (Clause.Cleanup) {
        OS << "} __finally {\n";
        emitIndent(Indent + 1);
        OS << "if (!" << Completed << ") {\n";
        if (!Clause.LinearCleanup) {
          // C labels have function scope, even inside distinct finally
          // clauses. Every copy needs its own names and explicit PHI edges.
          std::map<const llvm::BasicBlock *, std::string> Labels;
          for (const auto *Body : Clause.CleanupBody) {
            Labels.emplace(Body, freshVar("seh_cleanup"));
            EHMovedContinuationBlocks.insert(Body);
            for (const auto &Inst : *Body)
              if (llvm::isa<llvm::PHINode>(Inst))
                Analysis.Inlinable.erase(&Inst);
          }
          const std::string Done = freshVar("seh_cleanup_done");
          bool ReachesDone = false;
          // Control falls through to the block printed next, and to the end of
          // the clause after the last one; only other jumps name a label. An
          // empty \p To ends the clause.
          auto PrintsNext = [&](const llvm::BasicBlock *From,
                                const llvm::BasicBlock *To) {
            const auto *Next = llvm::find(Clause.CleanupBody, From) + 1;
            return Next == Clause.CleanupBody.end() ? !To : *Next == To;
          };
          // The false edge of a branch prints last, as any single edge does.
          std::set<const llvm::BasicBlock *> Named;
          for (const auto *Body : Clause.CleanupBody) {
            const auto *Term = Body->getTerminator();
            const bool Several = llvm::isa<llvm::SwitchInst>(Term);
            const auto *From = Term == Clause.NestedBegin
                                   ? Clause.NestedBegin->getNormalDest()
                                   : Body;
            for (const auto *To : llvm::successors(From)) {
              const auto *Branch = llvm::dyn_cast<llvm::CondBrInst>(Term);
              if (Several || !PrintsNext(Body, To) ||
                  (Branch && Branch->getSuccessor(0) == To))
                Named.insert(To);
            }
          }
          auto CleanupEdge = [&](const llvm::BasicBlock *From,
                                 const llvm::BasicBlock *To, int Depth,
                                 bool Falls) {
            writePhiCopies(From, To, Depth);
            KnownImmediates.clear();
            if (Falls)
              return;
            if (const auto Label = Labels.find(To); Label != Labels.end()) {
              emitIndent(Depth);
              OS << "goto " << Label->second << ";\n";
              return;
            }
            // A jump out of the `__finally`, which runs only on an exception
            // here: the flag is clear unless it leaves a `__finally`'s try.
            const auto [Target, LeavesTry] = ExitJump(To);
            if (LeavesTry) {
              emitIndent(Depth);
              OS << NormalExit << " = 1;\n";
            }
            emitIndent(Depth);
            const auto Exits = LeavesFor(Clause);
            if (const auto *At = llvm::find(Exits, To); At != Exits.end())
              c_stub::resumeSEHParent(OS.stream(), Opts.TheArch, {Exits.size()},
                                      At - Exits.begin() + 1, Target, Depth);
            else
              OS << "goto " << Target << ";\n";
          };
          for (const auto *Body : Clause.CleanupBody) {
            llvm::SaveAndRestore<const llvm::Instruction *> AtEnd(
                EmittingInstruction, Body->getTerminator());
            KnownImmediates.clear();
            AllocaImmediates.clear();
            AllocaLastValues.clear();
            AfterCxxThrow = false;
            if (Named.count(Body))
              OS << Labels.at(Body) << ":\n";
            for (const auto &Inst : *Body)
              if (!Inst.isTerminator() &&
                  !llvm::isa<llvm::CleanupPadInst, llvm::AllocaInst>(Inst))
                writeInstruction(const_cast<llvm::Instruction &>(Inst),
                                 Indent + 2);
            const auto *Term = Body->getTerminator();
            if (Term == Clause.NestedBegin) {
              const auto *Try = Clause.NestedBegin->getNormalDest();
              const auto *End =
                  llvm::cast<llvm::InvokeInst>(Try->getTerminator());
              const auto &Normal = InnerNormals.at(Entry);
              emitIndent(Indent + 2);
              OS << Normal << " = 0;\n";
              emitIndent(Indent + 2);
              OS << "__try {\n";
              for (const auto &Inst : *Try)
                if (!Inst.isTerminator() && !llvm::isa<llvm::AllocaInst>(Inst))
                  writeInstruction(const_cast<llvm::Instruction &>(Inst),
                                   Indent + 3);
              emitIndent(Indent + 3);
              OS << Normal << " = 1;\n";
              Self(Self, End->getUnwindDest(), Indent + 2, nullptr, false,
                   ExitJump, Normal);
              CleanupEdge(Try, End->getNormalDest(), Indent + 2,
                          PrintsNext(Body, End->getNormalDest()));
            } else if (const auto *Invoke =
                           llvm::dyn_cast<llvm::InvokeInst>(Term)) {
              writeInvokedCall(*const_cast<llvm::InvokeInst *>(Invoke),
                               Indent + 2);
              if (!AfterCxxThrow)
                CleanupEdge(Body, Invoke->getNormalDest(), Indent + 2,
                            PrintsNext(Body, Invoke->getNormalDest()));
            } else if (const auto *Branch =
                           llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
              CleanupEdge(Body, Branch->getSuccessor(0), Indent + 2,
                          PrintsNext(Body, Branch->getSuccessor(0)));
            } else if (const auto *Branch =
                           llvm::dyn_cast<llvm::CondBrInst>(Term)) {
              emitIndent(Indent + 2);
              OS << "if (" << valueStr(Branch->getCondition()) << ") {\n";
              CleanupEdge(Body, Branch->getSuccessor(0), Indent + 3, false);
              emitIndent(Indent + 2);
              // The jump above has left, so the other edge needs no `else`.
              OS << "}\n";
              CleanupEdge(Body, Branch->getSuccessor(1), Indent + 2,
                          PrintsNext(Body, Branch->getSuccessor(1)));
            } else if (const auto *Switch =
                           llvm::dyn_cast<llvm::SwitchInst>(Term)) {
              emitIndent(Indent + 2);
              OS << "switch (" << valueStr(Switch->getCondition()) << ") {\n";
              for (const auto &Case : Switch->cases()) {
                emitIndent(Indent + 2);
                OS << "case "
                   << switchLabel(*Switch, Case.getCaseValue(),
                                  /*Normalize=*/false)
                   << ":\n";
                CleanupEdge(Body, Case.getCaseSuccessor(), Indent + 3, false);
              }
              emitIndent(Indent + 2);
              OS << "default:\n";
              CleanupEdge(Body, Switch->getDefaultDest(), Indent + 3, false);
              emitIndent(Indent + 2);
              OS << "}\n";
            } else if (llvm::isa<llvm::CleanupReturnInst>(Term)) {
              if (!PrintsNext(Body, nullptr)) {
                emitIndent(Indent + 2);
                OS << "goto " << Done << ";\n";
                ReachesDone = true;
              }
            } else if (!AfterCxxThrow) {
              // A call that does not return has said so itself.
              emitIndent(Indent + 2);
              OS << "__builtin_unreachable();\n";
            }
          }
          if (ReachesDone)
            OS << Done << ":;\n";
        } else {
          for (const auto *CleanupBB : Clause.CleanupBody) {
            llvm::SaveAndRestore<const llvm::Instruction *> AtEnd(
                EmittingInstruction, CleanupBB->getTerminator());
            for (const auto &Inst : *CleanupBB)
              if (!Inst.isTerminator() &&
                  !llvm::isa<llvm::CleanupPadInst, llvm::AllocaInst>(Inst))
                writeInstruction(const_cast<llvm::Instruction &>(Inst),
                                 Indent + 2);
            const auto *CleanupTerm = CleanupBB->getTerminator();
            const llvm::BasicBlock *Next = nullptr;
            if (const auto *Invoke =
                    llvm::dyn_cast<llvm::InvokeInst>(CleanupTerm)) {
              writeInvokedCall(*const_cast<llvm::InvokeInst *>(Invoke),
                               Indent + 2);
              Next = Invoke->getNormalDest();
            } else if (const auto *Branch =
                           llvm::dyn_cast<llvm::UncondBrInst>(CleanupTerm))
              Next = Branch->getSuccessor(0);
            // A call that does not return has said so itself.
            if (llvm::isa<llvm::UnreachableInst>(CleanupTerm) &&
                !AfterCxxThrow) {
              emitIndent(Indent + 2);
              OS << "__builtin_unreachable();\n";
            }
            if (Next && !AfterCxxThrow)
              writePhiCopies(CleanupBB, Next, Indent + 2);
          }
        }
        // The handler's local unwind resumes the function there, as a
        // `goto` out of a `__finally` does.
        if (Clause.ResumeTo) {
          writeHandlerResumeValues(*Clause.ResumeCatch, Indent + 2);
          emitIndent(Indent + 2);
          c_stub::resumeSEHParent(OS.stream(), Opts.TheArch, {}, 1,
                                  ExitJump(Clause.ResumeTo).first, Indent + 2,
                                  LLVMCHandlerResumeNote);
        }
        emitIndent(Indent + 1);
        OS << "}\n";
      } else {
        OS << "} __except (" << windowsEHFilterExpr(*Clause.Dispatch)
           << ") {\n";
        for (const auto &Inst : *Clause.Pad->getParent())
          if (!llvm::isa<llvm::CatchPadInst, llvm::CatchReturnInst>(Inst))
            writeInstruction(const_cast<llvm::Instruction &>(Inst), Indent + 1);
        llvm::SaveAndRestore<const llvm::Instruction *> AtPad(
            EmittingInstruction, Clause.Pad->getParent()->getTerminator());
        writePhiCopies(Clause.Pad->getParent(), Clause.Handler, Indent + 1);
        bool Returned = false;
        if (LocalHandler) {
          writeCIndentedSnippet(OS.stream(), LocalHandler->Body, Indent);
          Returned = true;
        } else if (CatchEdge) {
          for (const auto &Inst : llvm::drop_end(*CatchEdge))
            writeInstruction(const_cast<llvm::Instruction &>(Inst), Indent + 1);
          llvm::SaveAndRestore<const llvm::Instruction *> AtExit(
              EmittingInstruction, CatchEdge->getTerminator());
          // The normal edge may need to run more code. Instead of
          // jumping over it, return just the handler's selected value.
          if (!FallThrough && !Leaves && Landing == CatchJoin &&
              BlockScopes->Protected.at(CatchJoin).empty() &&
              tryWritePhiReturn(CatchEdge, CatchJoin, Indent + 1)) {
            EHFallthroughLabelCandidates.insert(CatchJoin);
            Returned = true;
          } else {
            writePhiCopies(CatchEdge, CatchJoin, Indent + 1);
          }
        }
        KnownImmediates.clear();
        if (Leaves) {
          emitIndent(Indent + 1);
          OS << NormalExit << " = 1;\n";
        }
        if (!Returned && !FallThrough) {
          emitIndent(Indent + 1);
          OS << "goto " << blockLabel(Landing) << ";\n";
        }
      }
      emitIndent(Indent);
      OS << "}\n";
      if (!LeavesFor(Clause).empty())
        c_stub::endSEHTransfer(OS.stream(), Indent);
    };
    // Layout also has entries which are not the immediate CFG edge
    // of the conditional. A termination handler can resume its parent
    // at a different block or leave its body with its own transfer.
    const bool DirectExits =
        llvm::all_of(BlockScopes->Clauses, [](const auto &P) {
          return !P.second.ResumeTo && P.second.Exits.empty();
        });
    auto ArmEnd = [&](llvm::BasicBlock &BB) {
      auto *To = &BB;
      if (auto *Forward =
              llvm::dyn_cast<llvm::UncondBrInst>(BB.getTerminator()))
        To = Forward->getSuccessor(0);
      if (FailureEnds.contains(To))
        return llvm::cast<llvm::InvokeInst>(To->getTerminator());
      return BranchEnd(BB, /*Multiple=*/false);
    };
    // Outside the tries, one arm can simply skip the following
    // straight action. The two incoming arms must be bare jumps;
    // the action retains its own copies on the edge to the join.
    auto Guarded = [&] {
      if (!DirectExits || Printed.size() < 2)
        return false;
      auto &Test = Printed[Printed.size() - 2];
      const auto &Action = Printed.back();
      if (!Test.Branch || !Test.Scopes->empty() || !Action.Scopes->empty() ||
          Test.BodyJumps.size() != 2 || Action.BodyJumps.size() != 1 ||
          Action.OnlyJump || Action.BB->hasAddressTaken() ||
          Action.BB->getSinglePredecessor() != Test.BB)
        return false;
      const auto &Finish = Action.BodyJumps.front();
      const auto *Join = Finish.To;
      if (!Finish.endsBody(Action.Body))
        return false;
      const auto &Arms = *Test.Branch;
      const auto &Yes = Test.BodyJumps.front();
      const auto &No = Test.BodyJumps.back();
      if (Yes.LineAt != Arms.ThenAt || No.LineAt != Arms.ElseAt ||
          !((Yes.To == Join && No.To == Action.BB) ||
            (No.To == Join && Yes.To == Action.BB)))
        return false;
      std::string Body;
      llvm::raw_string_ostream Out(Body);
      writeCIndentedSnippet(
          Out, llvm::StringRef(Action.Body).take_front(Finish.LineAt), 1);
      // Replace the later arm first, while all earlier offsets are valid.
      auto &Text = Test.Body;
      if (Yes.To == Join) {
        Text.replace(Arms.ElseAt, Arms.ElseEnd - Arms.ElseAt, Body);
        Arms.fallThrough(Yes, Text);
      } else {
        Arms.fallThrough(No, Text);
        Text.replace(Arms.ThenAt, Arms.ThenEnd - Arms.ThenAt, Body);
      }
      Test.Branch.reset();
      Test.BodyJumps.clear();
      PartJumps = &Test.BodyJumps;
      PartBase = Text.size();
      // Both paths reach the same continuation. Keep one explicit
      // transfer until layout knows whether it can fall through.
      Text += PrintApart([&] { Jump(Join, 1); });
      Printed.pop_back();
      return true;
    };
    const llvm::BasicBlock *Returned = nullptr;
    const llvm::BasicBlock *ReturnAfter = nullptr;
    const llvm::BasicBlock *SplitReturn = nullptr;
    for (auto &BB : Fn) {
      const auto Scope = BlockScopes->Protected.find(&BB);
      if (Scope == BlockScopes->Protected.end() || &BB == Returned ||
          &BB == CatchEdge || ArmEnd(BB))
        continue;
      // A noreturn invoke has already printed its unreachable. LLVM
      // still needs a normal destination. Omit just that empty stub,
      // never another entry, a located instruction or a change of scope.
      if (DirectExits && !Printed.empty() && BB.size() == 1 &&
          llvm::isa<llvm::UnreachableInst>(BB.front()) &&
          !BB.front().hasMetadata() && !BB.hasAddressTaken()) {
        auto &Prev = Printed.back();
        auto *Call = llvm::dyn_cast<llvm::InvokeInst>(Prev.BB->getTerminator());
        if (Call && Call->doesNotReturn() && Call->getNormalDest() == &BB &&
            BB.getSinglePredecessor() == Prev.BB && Prev.BodyJumps.empty() &&
            *Prev.Scopes == Scope->second) {
          Prev.Stopped = Call;
          continue;
        }
      }
      KnownImmediates.clear();
      AllocaImmediates.clear();
      AllocaLastValues.clear();
      AfterCxxThrow = false;
      PrintedBlock &Block = Printed.emplace_back();
      Block.BB = &BB;
      Block.Scopes = &Scope->second;
      Block.Label = blockLabel(&BB);
      InCleanup = llvm::any_of(Scope->second, [&](const auto *Entry) {
        return BlockScopes->Clauses.at(Entry).Cleanup != nullptr;
      });
      Block.InCleanup = InCleanup;
      int Indent = 1 + static_cast<int>(Scope->second.size());
      PartJumps = &Block.BodyJumps;
      PartBase = 0;
      Block.Body = PrintApart([&] {
        for (auto &Inst : BB) {
          if (Inst.isTerminator() || llvm::isa<llvm::AllocaInst>(Inst))
            continue;
          writeInstruction(Inst, Indent);
        }
      });
      auto *Term = BB.getTerminator();
      llvm::SaveAndRestore<const llvm::Instruction *> Context(
          EmittingInstruction, Term);
      PartBase = Block.Body.size();
      // The last ordinary edge stays next to the return that consumes
      // its PHI. Other literal edges can end where the value is known.
      auto Ordinary = [&](const llvm::BasicBlock *B) {
        const auto It = BlockScopes->Protected.find(B);
        return It != BlockScopes->Protected.end() && It->second.empty() &&
               !B->hasAddressTaken();
      };
      auto LocalExit = [&](llvm::BasicBlock *From, llvm::BasicBlock *To) {
        if (!Scope->second.empty() || From->hasAddressTaken() || !Ordinary(To))
          return false;
        const auto *Prev = To->getPrevNode();
        if (!Prev || Prev == From || Prev == CatchEdge ||
            !BlockScopes->Protected.count(Prev))
          return false;
        if (llvm::isa<llvm::UncondBrInst>(Prev->getTerminator()))
          return Prev->getTerminator()->getSuccessor(0) == To &&
                 LiteralExit(From, To);

        // A normal try end can feed the first of two joins. Only
        // the ordinary edge may skip their shared integer view.
        auto *End = SehRangeInvoke(*Prev, llvm::Intrinsic::seh_try_end);
        auto *Edge = llvm::dyn_cast<llvm::UncondBrInst>(To->getTerminator());
        if (!End || End->getNormalDest() != To || !Edge ||
            !llvm::isa<llvm::UncondBrInst>(From->getTerminator()) ||
            !To->hasNPredecessors(2))
          return false;
        auto *Phi = llvm::dyn_cast<llvm::PHINode>(&To->front());
        auto *Join = Edge->getSuccessor(0);
        // A return moved behind its other owner also follows the
        // conversion directly, even when it precedes it in the IR.
        if (!Phi || !Phi->hasOneUse() ||
            (To->getNextNode() != Join && To != ReturnAfter) ||
            !Ordinary(Join) || !llvm::isa<llvm::PHINode>(Join->front()) ||
            !llvm::isa<llvm::ReturnInst>(Join->getTerminator()) ||
            !phiIncomingIsPrinted(Phi, Phi->getIncomingValueForBlock(From),
                                  /*ForceMaterialized=*/true))
          return false;
        return llvm::all_of(llvm::drop_begin(llvm::drop_end(*To)),
                            [&](const auto &I) {
                              return &I == *Phi->user_begin() || Anchor(I);
                            }) &&
               llvm::all_of(llvm::drop_begin(llvm::drop_end(*Join)), Anchor);
      };
      auto BranchEdge = [&](llvm::BasicBlock *To, int Level) {
        // A local unwind can re-enter here with restored registers.
        // Keep that transfer and its explicit copies together.
        if (!DirectExits)
          return Edge(&BB, To, Level);
        auto *From = &BB;
        llvm::BasicBlock *After = nullptr;
        // An ordinary entry may skip one private check. In that
        // check take only a direct PHI return: a separate edge block
        // can already be the private return of GuardReturn below.
        const auto *Entry = &Fn.getEntryBlock();
        const bool Check =
            BB.getPrevNode() == Entry &&
            llvm::isa<llvm::ReturnInst>(To->getTerminator()) &&
            llvm::isa<llvm::CondBrInst>(Entry->getTerminator()) &&
            BB.getSinglePredecessor() == Entry && Ordinary(Entry);
        if ((&BB == Entry || Check) && llvm::isa<llvm::CondBrInst>(Term) &&
            To == BB.getNextNode() && Ordinary(&BB) && Ordinary(To)) {
          auto *Other = Term->getSuccessor(Term->getSuccessor(0) == To ? 1 : 0);
          const bool Split =
              llvm::isa<llvm::UncondBrInst>(To->getTerminator()) &&
              To->getSinglePredecessor() == &BB &&
              llvm::all_of(llvm::drop_end(*To), Anchor);
          auto *Via = Split ? To : &BB;
          auto *Result = Split ? To->getTerminator()->getSuccessor(0) : To;
          // If the return itself separates the arms, it must still
          // have a single ordinary edge to follow after this one.
          if (Via->getNextNode() == Result && Result->getNextNode() == Other &&
              Ordinary(Result) && LiteralExit(Via, Result)) {
            const auto &Phi = llvm::cast<llvm::PHINode>(Result->front());
            if (Phi.getNumIncomingValues() == 2) {
              auto *Owner =
                  Phi.getIncomingBlock(Phi.getIncomingBlock(0) == Via ? 1 : 0);
              if (Owner != CatchEdge && Ordinary(Owner) &&
                  llvm::isa<llvm::UncondBrInst>(Owner->getTerminator()))
                After = Owner;
            }
          }
          if (Split && (After || (To->getNextNode() == Other &&
                                  LocalExit(Via, Result)))) {
            From = Via;
            Returned = Via;
            for (auto &Inst : llvm::drop_end(*Via))
              writeInstruction(Inst, Level);
            To = Result;
          }
        }
        llvm::SaveAndRestore<const llvm::Instruction *> AtEdge(
            EmittingInstruction, From->getTerminator());
        // Keep a shared return until its last ordinary edge. If the
        // preceding arm and any private entry split already returned,
        // the adjacent arm can return its own literal without a copy.
        auto LastLiteral = [&] {
          if (From != &BB || !llvm::isa<llvm::UncondBrInst>(Term) ||
              To != BB.getNextNode() || !Ordinary(&BB) || !Ordinary(To) ||
              To == CatchJoin || To == ReturnAfter || Printed.size() < 2 ||
              To->size() != 2 ||
              !To->hasNPredecessors(To == SplitReturn ? 3 : 2))
            return false;
          const auto &Prior = Printed[Printed.size() - 2];
          return Prior.ReturnedOnEdge && Prior.BB == BB.getPrevNode() &&
                 Ordinary(Prior.BB) &&
                 llvm::isa<llvm::UncondBrInst>(Prior.BB->getTerminator()) &&
                 Prior.BB->getTerminator()->getSuccessor(0) == To &&
                 LiteralExit(From, To);
        };
        const bool Last = LastLiteral();
        if ((Last || After || From != &BB || LocalExit(From, To)) &&
            tryWritePhiReturn(From, To, Level)) {
          if (From != &BB)
            SplitReturn = To;
          if (Last)
            Returned = To;
          Block.ReturnedThroughJoin =
              From == &BB && llvm::isa<llvm::UncondBrInst>(To->getTerminator());
          Block.ReturnedOnEdge = llvm::isa<llvm::UncondBrInst>(Term);
          if (After)
            ReturnAfter = After;
          EHFallthroughLabelCandidates.insert(To);
          return;
        }
        Edge(From, To, Level);
      };
      // A shared handler follows its last try outside both clauses.
      // Returning a literal here lets the last exception fall through;
      // keep the handler's own work, PHI transfer and ordinary return.
      auto EndLiteral = [&](llvm::BasicBlock *To) {
        if (!DirectExits || Scope->second.size() != 1 ||
            !SehRangeInvoke(BB, llvm::Intrinsic::seh_try_end) ||
            BB.hasAddressTaken() || !Ordinary(To) || !To->hasNPredecessors(2))
          return false;
        const auto &Clause = BlockScopes->Clauses.at(Scope->second.front());
        const auto *Prev = To->getPrevNode();
        return Clause.Dispatch && !Clause.Unwind && Clause.Handler &&
               BB.getNextNode() == Clause.Handler && Ordinary(Clause.Handler) &&
               !Clause.Handler->getSinglePredecessor() && Prev && Prev != &BB &&
               Prev != CatchEdge && Ordinary(Prev) &&
               llvm::isa<llvm::UncondBrInst>(Prev->getTerminator()) &&
               Prev->getTerminator()->getSuccessor(0) == To &&
               LiteralExit(&BB, To);
      };
      Block.Body += PrintApart([&] {
        if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
          writeInvokedCall(*Invoke, Indent);
          auto *To = Invoke->getNormalDest();
          if (!AfterCxxThrow) {
            if (EndLiteral(To) && tryWritePhiReturn(&BB, To, Indent))
              EHFallthroughLabelCandidates.insert(To);
            else
              Edge(&BB, To, Indent);
          }
        } else if (const auto *Branch =
                       llvm::dyn_cast<llvm::UncondBrInst>(Term)) {
          BranchEdge(Branch->getSuccessor(0), Indent);
        } else if (const auto *Branch =
                       llvm::dyn_cast<llvm::CondBrInst>(Term)) {
          auto *Yes = ArmEnd(*Branch->getSuccessor(0));
          auto *No = ArmEnd(*Branch->getSuccessor(1));
          const bool Shared =
              Yes && No && Yes->getNormalDest() == No->getNormalDest();
          auto Marker = [&](llvm::InvokeInst &End, unsigned Side) {
            auto *Via = Branch->getSuccessor(Side);
            if (Via != End.getParent())
              for (auto &Inst : llvm::drop_end(*Via))
                writeInstruction(Inst, Indent + 1);
            for (auto &Inst : *End.getParent())
              if (&Inst != &End)
                writeInstruction(Inst, Indent + 1);
            llvm::SaveAndRestore<const llvm::Instruction *> AtEnd(
                EmittingInstruction, &End);
            writeInvokedCall(End, Indent + 1);
          };
          // Two normal edges may supply opposite values of one flag.
          // Keep the test and the PHI's source span on a single assignment.
          auto FlagChoice = [&]() -> llvm::PHINode * {
            if (!Shared)
              return nullptr;
            auto Phis = Yes->getNormalDest()->phis();
            if (!llvm::hasSingleElement(Phis))
              return nullptr;
            auto &Phi = *Phis.begin();
            if (DeferredUnknownFlags.count(&Phi) || ValueTexts.count(&Phi))
              return nullptr;
            auto *A = llvm::dyn_cast<llvm::ConstantInt>(
                Phi.getIncomingValueForBlock(Yes->getParent()));
            auto *B = llvm::dyn_cast<llvm::ConstantInt>(
                Phi.getIncomingValueForBlock(No->getParent()));
            if (!A || !B ||
                !((A->isOne() && B->isZero()) || (A->isZero() && B->isOne())) ||
                !phiIncomingIsPrinted(&Phi, A, /*ForceMaterialized=*/true) ||
                !phiIncomingIsPrinted(&Phi, B, /*ForceMaterialized=*/true))
              return nullptr;
            return &Phi;
          };
          if (auto *Phi = FlagChoice()) {
            auto Bit = [&](llvm::InvokeInst &End, unsigned Side) {
              Marker(End, Side);
              OS << mergeOperandStr(
                  *Phi, Phi->getIncomingValueForBlock(End.getParent()));
            };
            const auto Event = SourceRecorder
                                   ? SourceRecorder->instruction(*Phi)
                                   : std::nullopt;
            if (Event)
              OS << SourceRecorder->begin(*Event);
            emitIndent(Indent);
            OS << getName(Phi) << " = (" << valueStr(Branch->getCondition())
               << ") ? ";
            Bit(*Yes, 0);
            OS << " : ";
            Bit(*No, 1);
            OS << ";\n";
            if (Event)
              OS << SourceRecorder->end(*Event);
            KnownImmediates.clear();
            return Jump(Yes->getNormalDest(), Indent);
          }
          auto Arm = [&](unsigned Side, llvm::InvokeInst *End) {
            if (!End)
              return BranchEdge(Branch->getSuccessor(Side), Indent + 1);
            Marker(*End, Side);
            if (!Shared && FailureEnds.contains(End->getParent()) &&
                tryWritePhiReturn(End->getParent(), CatchJoin, Indent + 1)) {
              EHFallthroughLabelCandidates.insert(CatchJoin);
              KnownImmediates.clear();
              return;
            }
            Edge(End->getParent(), End->getNormalDest(), Indent + 1, Shared);
          };
          auto &Arms = Block.Branch.emplace();
          Arms.Begin = Position();
          emitIndent(Indent);
          OS << "if (";
          Arms.TestAt = Position();
          OS << valueStr(Branch->getCondition());
          Arms.TestEnd = Position();
          OS << ") {\n";
          Arms.ThenAt = Position();
          Arm(0, Yes);
          Arms.ThenEnd = Position();
          emitIndent(Indent);
          OS << "} else {\n";
          Arms.ElseAt = Position();
          Arm(1, No);
          Arms.ElseEnd = Position();
          emitIndent(Indent);
          OS << "}\n";
          // The assignments differ, but a common transfer belongs after
          // the choice. The layout can now let it fall through as usual.
          if (Shared) {
            Block.Branch.reset();
            Jump(Yes->getNormalDest(), Indent);
          }
        } else if (const auto *Switch =
                       llvm::dyn_cast<llvm::SwitchInst>(Term)) {
          emitIndent(Indent);
          OS << "switch (" << valueStr(Switch->getCondition()) << ") {\n";
          // Adjacent cases entering the same block also have the same
          // incoming PHI values. Keep all labels, but print the edge once.
          const llvm::BasicBlock *Pending = nullptr;
          auto Finish = [&](const llvm::BasicBlock *Next) {
            if (Pending && Pending != Next)
              Edge(&BB, Pending, Indent + 1);
            Pending = Next;
          };
          for (const auto &Case : Switch->cases()) {
            Finish(Case.getCaseSuccessor());
            emitIndent(Indent);
            OS << "case "
               << switchLabel(*Switch, Case.getCaseValue(), /*Normalize=*/false)
               << ":\n";
          }
          Finish(Switch->getDefaultDest());
          emitIndent(Indent);
          OS << "default:\n";
          Edge(&BB, Switch->getDefaultDest(), Indent + 1);
          emitIndent(Indent);
          OS << "}\n";
        } else {
          // A return leaves the try normally, as an edge does: that path holds
          // its own copy of the termination code.
          if (InCleanup && llvm::isa<llvm::ReturnInst>(Term)) {
            emitIndent(Indent);
            OS << NormalExit << " = 1;\n";
          }
          writeInstruction(*Term, Indent);
        }
      });
      if (Block.BodyJumps.size() == 1) {
        const llvm::BasicBlock *To = Block.BodyJumps.front().To;
        const std::string Jump = PrintApart([&] {
          if (InCleanup) {
            emitIndent(Indent);
            OS << NormalExit << " = 1;\n";
          }
          emitIndent(Indent);
          OS << "goto " << blockLabel(To) << ";\n";
        });
        std::string Storage;
        if ((SourceRecorder ? SourceRecorder->plain(Block.Body, Storage)
                            : llvm::StringRef(Block.Body)) == Jump)
          Block.OnlyJump = To;
      }
      InCleanup = false;
      // Two guards may share the same continuation. After folding the
      // inner one, its test and work form a single action ending in
      // that same jump. Keep the outer guard private too; do not
      // recursively indent a longer ladder.
      if (llvm::isa<llvm::UncondBrInst>(BB.getTerminator()) && Guarded())
        Guarded();
    }

    // Every clause stays in the text: one whose blocks all print only a jump
    // keeps its nest around one of them, the deepest first so that one nest
    // shows the clauses around it too.
    std::set<const llvm::BasicBlock *> ShownClauses;
    std::vector<PrintedBlock *> OnlyJumps;
    for (PrintedBlock &Block : Printed) {
      if (Block.OnlyJump)
        OnlyJumps.push_back(&Block);
      else
        ShownClauses.insert(Block.Scopes->begin(), Block.Scopes->end());
    }
    llvm::stable_sort(OnlyJumps,
                      [](const PrintedBlock *A, const PrintedBlock *B) {
                        return A->Scopes->size() > B->Scopes->size();
                      });
    for (PrintedBlock *Block : OnlyJumps)
      if (llvm::any_of(*Block->Scopes, [&](const llvm::BasicBlock *Clause) {
            return !ShownClauses.count(Clause);
          })) {
        Block->OnlyJump = nullptr;
        ShownClauses.insert(Block->Scopes->begin(), Block->Scopes->end());
      }
    // A jump to a block that only jumps goes where that one goes. Execution
    // enters the first block from above, and blocks that only jump to one
    // another in a ring are a loop: those keep their text.
    std::map<const llvm::BasicBlock *, const llvm::BasicBlock *> Passed;
    if (CatchEdge)
      Passed.emplace(CatchEdge, CatchJoin);
    for (const PrintedBlock &Block : Printed)
      if (Block.OnlyJump && Block.BB != Printed.front().BB)
        Passed.emplace(Block.BB, Block.OnlyJump);
    std::map<const llvm::BasicBlock *, const llvm::BasicBlock *> Walked;
    std::vector<const llvm::BasicBlock *> Rings;
    for (const PrintedBlock &Block : Printed) {
      // Follow the jumps from this block until they leave the passed blocks
      // or meet one already walked; meeting one of this walk closes a ring.
      const llvm::BasicBlock *At = Block.BB;
      for (auto Jump = Passed.find(At);
           Jump != Passed.end() && Walked.try_emplace(At, Block.BB).second;
           Jump = Passed.find(At))
        At = Jump->second;
      if (const auto Met = Walked.find(At);
          Met == Walked.end() || Met->second != Block.BB || !Passed.count(At))
        continue;
      const llvm::BasicBlock *Ring = At;
      do {
        Rings.push_back(Ring);
        Ring = Passed.at(Ring);
      } while (Ring != At);
    }
    for (const llvm::BasicBlock *Ring : Rings)
      Passed.erase(Ring);
    auto LandsAt = [&](const llvm::BasicBlock *To) {
      for (auto At = Passed.find(To); At != Passed.end(); At = Passed.find(To))
        To = At->second;
      return To;
    };
    // Blocks that follow one another under the same clauses share their
    // `__try`: for each block and the next, the layout keeps how many of
    // their outermost tries are one and the same.  C forbids a jump into a
    // `__try`, so a block's label stands before the tries that open at the
    // block, and a jump lands there only from inside every try that is
    // already open at the label.  A jump that is not takes the sharing away
    // at its label, which another jump may then need, until all of them land.
    std::vector<const PrintedBlock *> Layout;
    for (const PrintedBlock &Block : Printed)
      if (!Passed.count(Block.BB)) {
        Layout.push_back(&Block);
        // A literal edge has already returned. Place the remaining
        // PHI return immediately after its incoming assignments.
        if (Block.BB == ReturnAfter) {
          const auto *Join = ReturnAfter->getTerminator()->getSuccessor(0);
          auto Ret = llvm::find_if(
              Layout, [&](const PrintedBlock *B) { return B->BB == Join; });
          assert(Ret != Layout.end() &&
                 "ordinary return precedes its final owner");
          std::rotate(Ret, Ret + 1, Layout.end());
        }
      }
    const SEHBlockScopes::Scope NoScopes;
    auto ChainOf =
        [&](const PrintedBlock &Block) -> const SEHBlockScopes::Scope & {
      return Block.OnlyJump ? NoScopes : *Block.Scopes;
    };
    // Only the jumps disappear. A PHI copy or a normal-exit flag
    // in either arm must stay on its edge.
    auto BareSplit = [](const PrintedBlock &Block) {
      return Block.Branch && Block.BodyJumps.size() == 2 &&
             Block.BodyJumps.front().LineAt == Block.Branch->ThenAt &&
             Block.BodyJumps.back().LineAt == Block.Branch->ElseAt;
    };
    auto IsSearch = [&](const PrintedBlock &Head, const PrintedBlock &Probe,
                        const PrintedBlock &Step,
                        const llvm::BasicBlock *Exit) {
      auto Test = [&](const PrintedBlock &Block, const llvm::BasicBlock *Take) {
        if (!BareSplit(Block))
          return false;
        const auto *A = LandsAt(Block.BodyJumps.front().To);
        const auto *B = LandsAt(Block.BodyJumps.back().To);
        return (A == Take && B == Step.BB) || (B == Take && A == Step.BB);
      };
      // A branch with a single jump already returns on the other arm.
      return Test(Head, Probe.BB) && Test(Probe, Exit) && Step.Branch &&
             Step.BodyJumps.size() == 1 &&
             LandsAt(Step.BodyJumps.front().To) == Head.BB;
    };
    // A successful probe can precede its retry in the file. Put the
    // retry first, before computing shared scopes, labels and SEH
    // transfers. Only move a straight, private success path with an
    // explicit exit from this try. The retry either returns or jumps
    // back to the head; it cannot fall into the moved path.
    if (DirectExits) {
      for (size_t I = 2; I + 2 < Layout.size(); ++I) {
        const auto &Head = *Layout[I - 2];
        const auto &Probe = *Layout[I - 1];
        if (!Head.Branch || !Probe.Branch || Head.InCleanup ||
            Head.BB->hasAddressTaken() || Probe.BB->hasAddressTaken() ||
            Probe.BB->getSinglePredecessor() != Head.BB)
          continue;
        const auto &Scope = ChainOf(Head);
        if (Scope.size() != 1 || ChainOf(Probe) != Scope)
          continue;
        size_t Retry = I;
        while (Retry + 2 < Layout.size()) {
          const auto &Block = *Layout[Retry];
          if (Block.Branch || Block.BodyJumps.size() != 1 ||
              ChainOf(Block) != Scope || Block.BB->hasAddressTaken() ||
              Block.BB->getSinglePredecessor() != Layout[Retry - 1]->BB)
            break;
          const auto &Jump = Block.BodyJumps.front();
          if (!Jump.endsBody(Block.Body))
            break;
          const auto *To = LandsAt(Jump.To);
          ++Retry;
          if (To == Layout[Retry]->BB)
            continue;
          const auto &Step = *Layout[Retry];
          const auto &After = *Layout[Retry + 1];
          if (To == After.BB && ChainOf(After).empty() &&
              ChainOf(Step) == Scope && !Step.BB->hasAddressTaken() &&
              Step.BB->hasNPredecessors(2) &&
              IsSearch(Head, Probe, Step, Layout[I]->BB))
            std::rotate(Layout.begin() + I, Layout.begin() + Retry,
                        Layout.begin() + Retry + 1);
          break;
        }
      }
    }
    // Two tries can transfer to the same handler between them.
    // Put that path after the normal exit instead of jumping over
    // it. Keep the tries separate: the first can have __leave edges
    // to the start of the second, not to its continuation.
    auto PlaceHandler = [&]() -> const PrintedBlock * {
      if (!DirectExits || Layout.size() < 4)
        return nullptr;
      auto Transfer =
          [&](const PrintedBlock &Block) -> const llvm::BasicBlock * {
        if (Block.BodyJumps.size() != 1 ||
            !Block.BodyJumps.front().endsBody(Block.Body))
          return nullptr;
        return LandsAt(Block.BodyJumps.front().To);
      };
      const auto &Last = *Layout.back();
      if (!ChainOf(Last).empty() ||
          (!llvm::isa<llvm::ReturnInst>(Last.BB->getTerminator()) &&
           !Transfer(Last)))
        return nullptr;

      // Walk back over the common tail, then over the second
      // protected path, including any try-end with its own PHI copies.
      auto Start = [&](size_t End, const SEHBlockScopes::Scope &Scope) {
        while (End && ChainOf(*Layout[End - 1]) == Scope &&
               Transfer(*Layout[End - 1]) == Layout[End]->BB)
          --End;
        return End;
      };
      const size_t Join = Start(Layout.size() - 1, NoScopes);
      if (Join < 3)
        return nullptr;
      const auto &Scope = ChainOf(*Layout[Join - 1]);
      if (Scope.size() != 1)
        return nullptr;
      const auto &Clause = BlockScopes->Clauses.at(Scope.front());
      if (!Clause.Dispatch || !LeavesFor(Clause).empty())
        return nullptr;
      const size_t Restart = Start(Join, Scope);
      if (Restart == Join || Restart < 2)
        return nullptr;
      const auto &Pad = *Layout[Restart - 1];
      const auto &First = *Layout[Restart - 2];
      const auto *Second = Layout[Restart];
      // Keep a detached handler in place when its original transfer to
      // the common tail is now a return.
      const auto *Exit = Pad.ReturnedThroughJoin
                             ? Pad.BB->getTerminator()->getSuccessor(0)
                             : Transfer(Pad);
      if (LandsAt(Clause.Handler) != Pad.BB || !ChainOf(Pad).empty() ||
          Pad.BB->hasAddressTaken() || Pad.InCleanup ||
          !llvm::isa<llvm::UncondBrInst>(Pad.BB->getTerminator()) ||
          Exit != Layout[Join]->BB || ChainOf(First) != Scope ||
          Transfer(First) != Second->BB)
        return nullptr;
      std::rotate(Layout.begin() + Restart - 1, Layout.begin() + Restart,
                  Layout.end());
      return Second;
    };
    const auto *Separate = PlaceHandler();
    std::map<const llvm::BasicBlock *, size_t> PlaceOf;
    for (size_t Place = 0; Place < Layout.size(); ++Place)
      PlaceOf.emplace(Layout[Place]->BB, Place);
    struct LaidJump {
      /// The block that prints the jump, and how many of its tries hold the
      /// jump: all of them for its body, the outer ones for a clause.
      size_t From = 0;
      size_t Depth = 0;
      size_t To = 0;
      /// How many tries stand around the goto that makes the jump.
      size_t Inside = 0;
    };
    std::vector<LaidJump> Jumps;
    bool EveryJumpLands = true;
    auto AddJump = [&](size_t From, size_t Inside, const llvm::BasicBlock *To,
                       size_t Held = std::numeric_limits<size_t>::max()) {
      if (const auto Place = PlaceOf.find(LandsAt(To)); Place != PlaceOf.end())
        Jumps.push_back({From, std::min(Held, Inside), Place->second, Inside});
      else
        EveryJumpLands = false;
    };
    for (size_t Place = 0; Place < Layout.size(); ++Place) {
      const PrintedBlock &Block = *Layout[Place];
      if (Block.OnlyJump) {
        AddJump(Place, 0, Block.OnlyJump);
        continue;
      }
      const auto &Chain = *Block.Scopes;
      for (const JumpSite &Site : Block.BodyJumps)
        AddJump(Place, Chain.size(), Site.To);
      for (size_t Level = 0; Level < Chain.size(); ++Level) {
        const auto &Clause = BlockScopes->Clauses.at(Chain[Level]);
        if (Clause.Dispatch)
          AddJump(Place, Level, Clause.Handler);
        // The runtime has ended the scopes the block it resumes at does not
        // stand in, so a jump there leaves their tries.
        if (Clause.ResumeTo)
          AddJump(Place, Level, Clause.ResumeTo, 0);
        for (const llvm::BasicBlock *Exit : Clause.Exits)
          AddJump(Place, Level, Exit,
                  UnwindRunsScopes ? BlockScopes->Protected.at(Exit).size()
                                   : Level);
      }
    }
    // Shared[Place]: the tries the block there and the next one share.
    std::vector<size_t> Shared(Layout.size(), 0);
    if (EveryJumpLands)
      for (size_t Place = 0; Place + 1 < Layout.size(); ++Place) {
        const auto &Chain = ChainOf(*Layout[Place]);
        if (Layout[Place + 1] == Separate)
          continue;
        const auto &Next = ChainOf(*Layout[Place + 1]);
        size_t &Same = Shared[Place];
        while (Same < Chain.size() && Same < Next.size() &&
               Chain[Same] == Next[Same])
          ++Same;
        // The inner finally still closes here. Keep only the outer
        // catch open on a direct normal edge to its second fragment.
        // As for any common prefix, an outside entry below vetoes it.
        const auto &Block = *Layout[Place];
        if (!Same && DirectExits && !Separate && Chain.size() == 2 &&
            Next.size() == 1 && Block.BodyJumps.size() == 1 &&
            Block.BodyJumps.front().endsBody(Block.Body) &&
            LandsAt(Block.BodyJumps.front().To) == Layout[Place + 1]->BB &&
            !Layout[Place + 1]->BB->hasAddressTaken() &&
            PlainFinally(BlockScopes->Clauses.at(Chain.back())) &&
            sameExceptionCodeHandler(BlockScopes->Clauses.at(Chain.front()),
                                     BlockScopes->Clauses.at(Next.front())))
          Same = 1;
      }
    // The tries open at a block's label.
    auto OpenAt = [&](size_t Place) {
      return Place ? Shared[Place - 1] : size_t(0);
    };
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const LaidJump &Jump : Jumps) {
        const size_t Open = OpenAt(Jump.To);
        if (!Open)
          continue;
        // The tries that hold the jump and are still open at the label.
        size_t Held = Jump.Depth;
        if (Jump.From != Jump.To)
          for (size_t Place = std::min(Jump.From, Jump.To),
                      End = std::max(Jump.From, Jump.To);
               Place < End && Held; ++Place)
            Held = std::min(Held, Shared[Place]);
        if (Open > Held) {
          Shared[Jump.To - 1] = Held;
          Changed = true;
        }
      }
    }
    auto EndsInReturn = [](const PrintedBlock &Block) {
      return Block.BodyJumps.empty() &&
             (Block.ReturnedOnEdge ||
              llvm::isa<llvm::ReturnInst>(Block.BB->getTerminator()));
    };
    // A shared error return can follow the normal path or stand
    // between it and its successor. Keep the two paths intact when
    // more arms of this try can leave to the error return.
    if (EveryJumpLands && DirectExits && !Separate) {
      std::vector<size_t> NewPlace;
      auto Outside = [&](const PrintedBlock &B) {
        return !B.OnlyJump && !B.InCleanup && ChainOf(B).empty() &&
               !B.BB->hasAddressTaken();
      };
      auto Transfer = [&](const PrintedBlock &B,
                          bool Flag) -> const llvm::BasicBlock * {
        if (!B.Branch && B.BodyJumps.size() == 1) {
          const auto &Jump = B.BodyJumps.front();
          if ((Jump.FlagLength != 0) == Flag && Jump.endsBody(B.Body))
            return LandsAt(Jump.To);
        }
        return nullptr;
      };
      auto LastBlock = [&](size_t First) {
        size_t End = First;
        while (End + 1 < Layout.size() && Outside(*Layout[End + 1]) &&
               Transfer(*Layout[End], false) == Layout[End + 1]->BB)
          ++End;
        return End;
      };
      for (size_t I = 1; I + 1 < Layout.size(); ++I) {
        const auto &Last = *Layout[I - 1];
        const auto &Scope = ChainOf(Last);
        const auto &Next = *Layout[I];
        if (Scope.size() != 1 || !Outside(Next) ||
            !PlainFinally(BlockScopes->Clauses.at(Scope.front())) ||
            Transfer(Last, true) != Next.BB)
          continue;
        const size_t Middle = LastBlock(I) + 1;
        if (Middle >= Layout.size() || !Outside(*Layout[Middle]))
          continue;
        const size_t End = LastBlock(Middle);
        if (!EndsInReturn(*Layout[End]))
          continue;
        // No fallthrough can be lost at the cut. Either the first
        // path also returns or it jumps over the second one.
        const auto &Tail = *Layout[Middle - 1];
        if (!EndsInReturn(Tail) &&
            (End + 1 == Layout.size() || !Outside(*Layout[End + 1]) ||
             Transfer(Tail, false) != Layout[End + 1]->BB))
          continue;
        // A side entry splits even a single finally into distinct
        // tries. Only the last one can leave to the moved return.
        size_t First = I - 1;
        while (OpenAt(First))
          --First;
        const auto Group = llvm::ArrayRef<const PrintedBlock *>(Layout).slice(
            First, I - First);
        if (llvm::any_of(Group, [&](const PrintedBlock *B) {
              return ChainOf(*B).size() != 1;
            }))
          continue;
        size_t Early = 0, Normal = 0;
        for (const PrintedBlock *B : Group)
          for (const auto &Jump : B->BodyJumps) {
            if (!Jump.FlagLength)
              continue;
            const auto *To = LandsAt(Jump.To);
            Early += To == Layout[Middle]->BB;
            Normal += To == Next.BB;
          }
        if (Early <= Normal)
          continue;
        // The whole range is outside every try, so the boundaries
        // in Shared stay put. The ranges do not overlap.
        if (NewPlace.empty()) {
          NewPlace.resize(Layout.size());
          std::iota(NewPlace.begin(), NewPlace.end(), size_t{0});
        }
        for (size_t J = I; J < Middle; ++J)
          NewPlace[J] = J + (End + 1 - Middle);
        for (size_t J = Middle; J <= End; ++J)
          NewPlace[J] = J - (Middle - I);
        std::rotate(Layout.begin() + I, Layout.begin() + Middle,
                    Layout.begin() + End + 1);
        I = End;
      }
      if (!NewPlace.empty()) {
        for (auto &Entry : PlaceOf)
          Entry.second = NewPlace[Entry.second];
        for (auto &Jump : Jumps) {
          Jump.From = NewPlace[Jump.From];
          Jump.To = NewPlace[Jump.To];
        }
      }
    }
    // A `__finally` runs its termination code unless the normal-exit flag is
    // set: a jump sets it where it leaves the try of a `__finally`, and a
    // block under one clears it unless every jump to the block comes from
    // under a `__finally` it stays under, where the flag is clear already.
    auto HasFinally = [&](const SEHBlockScopes::Scope &Chain, size_t Begin,
                          size_t End) {
      for (size_t Level = Begin; Level < End && Level < Chain.size(); ++Level)
        if (BlockScopes->Clauses.at(Chain[Level]).Cleanup)
          return true;
      return false;
    };
    auto LeavesFinally = [&](size_t From, size_t Depth,
                             const llvm::BasicBlock *To) {
      const auto Place = PlaceOf.find(To);
      return HasFinally(ChainOf(*Layout[From]),
                        Place == PlaceOf.end() ? 0 : OpenAt(Place->second),
                        Depth);
    };
    // The end of an `__except`'s `__try` gives Clang the state around it back,
    // a jump out of it does not (COFFSEHStates.h). A jump that ends a body
    // therefore goes behind each such try that closes after the block and that
    // the jump leaves: BehindTry holds the level of the outermost.
    auto LeavesExcept = [&](const SEHBlockScopes::Scope &Chain, size_t Begin,
                            size_t End) {
      for (size_t Level = Begin; Level < End && Level < Chain.size(); ++Level)
        if (BlockScopes->Clauses.at(Chain[Level]).Dispatch)
          return true;
      return false;
    };
    constexpr size_t InBody = std::numeric_limits<size_t>::max();
    std::vector<size_t> BehindTry(Layout.size(), InBody);
    c_stub::SEHStateFlow States;
    std::set<size_t> ResetAt;
    if (EveryJumpLands) {
      for (size_t Place = 0; Place < Layout.size(); ++Place) {
        const PrintedBlock &Block = *Layout[Place];
        const auto &Chain = ChainOf(Block);
        if (Block.OnlyJump || Block.BodyJumps.empty())
          continue;
        const JumpSite &Last = Block.BodyJumps.back();
        if (!Last.endsBody(Block.Body))
          continue;
        const size_t Closes =
            Place + 1 < Layout.size() ? Shared[Place] : size_t(0);
        for (size_t Level =
                 std::max(Closes, OpenAt(PlaceOf.at(LandsAt(Last.To))));
             Level < Chain.size(); ++Level)
          if (BlockScopes->Clauses.at(Chain[Level]).Dispatch) {
            BehindTry[Place] = Level;
            break;
          }
      }
      // The points: each block's label, then its body, which a `__try` that
      // opens at the block puts in its own state, then the clauses.
      const auto Body = [&](size_t Place) {
        return static_cast<unsigned>(Layout.size() + Place);
      };
      for (size_t Place = 0; Place < Layout.size(); ++Place)
        States.add();
      for (size_t Place = 0; Place < Layout.size(); ++Place) {
        const PrintedBlock &Block = *Layout[Place];
        States.add(!Block.OnlyJump && llvm::any_of(*Block.BB, mayRaise));
        if (OpenAt(Place) < ChainOf(Block).size())
          States.enter(Body(Place));
        else
          States.go(static_cast<unsigned>(Place), Body(Place));
      }
      const unsigned Clauses = States.add();
      States.enter(Clauses);
      if (!Layout.empty())
        States.enter(0);
      std::vector<size_t> BodyJumps(Layout.size(), 0);
      for (const LaidJump &Jump : Jumps) {
        const PrintedBlock &Block = *Layout[Jump.From];
        const auto &Chain = ChainOf(Block);
        const bool OfBody = Jump.Inside == Chain.size();
        const bool Last =
            OfBody && ++BodyJumps[Jump.From] == Block.BodyJumps.size();
        States.go(OfBody ? Body(Jump.From) : Clauses,
                  static_cast<unsigned>(Jump.To),
                  LeavesExcept(Chain, OpenAt(Jump.To),
                               std::min(Last ? BehindTry[Jump.From] : InBody,
                                        Jump.Inside)));
      }
      for (const unsigned Point : States.landings())
        ResetAt.insert(Point);
    }
    std::vector<size_t> Entries(Layout.size(), 0);
    std::vector<char> EnteredUnclear(Layout.size(), 0);
    if (!Layout.empty())
      EnteredUnclear.front() = 1;
    for (const LaidJump &Jump : Jumps) {
      const auto &Chain = ChainOf(*Layout[Jump.From]);
      const size_t Open = OpenAt(Jump.To);
      ++Entries[Jump.To];
      if (!HasFinally(Chain, 0, Open) || HasFinally(Chain, Open, Jump.Depth))
        EnteredUnclear[Jump.To] = 1;
    }
    // A __leave in the protected body runs past the exception
    // handler. Its continuation can itself be a jump moved out of
    // the try. Find it once per group, after layout and state flow.
    auto LeaveTarget = [&](size_t First) -> const llvm::BasicBlock * {
      const auto &Chain = ChainOf(*Layout[First]);
      if (!EveryJumpLands || Chain.size() != 1)
        return nullptr;
      const auto &Clause = BlockScopes->Clauses.at(Chain.front());
      // A plain finally has no alternate continuation. The normal
      // flag still suppresses its exceptional copy on this edge.
      if ((!Clause.Dispatch && !PlainFinally(Clause)) ||
          !LeavesFor(Clause).empty())
        return nullptr;
      size_t Last = First;
      while (Shared[Last]) {
        ++Last;
        if (ChainOf(*Layout[Last]).size() != 1)
          return nullptr;
      }
      if (BehindTry[Last] == 0)
        return LandsAt(Layout[Last]->BodyJumps.back().To);
      return Last + 1 < Layout.size() ? Layout[Last + 1]->BB : nullptr;
    };
    // Keep everything before a test, including source annotations.
    // Only the additional indentation belongs to the new scope.
    constexpr int ProtectedDepth = 2;
    auto ArgumentTest = [](const PrintedBlock &B) -> const llvm::ICmpInst * {
      const auto *Br = llvm::cast<llvm::CondBrInst>(B.BB->getTerminator());
      const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Br->getCondition());
      if (!Cmp || !llvm::isa<llvm::ConstantInt>(Cmp->getOperand(1)))
        return nullptr;
      auto *Input = Cmp->getOperand(0);
      if (auto *View = llvm::dyn_cast<llvm::TruncInst>(Input))
        Input = View->getOperand(0);
      return llvm::isa<llvm::Argument>(Input) && Input->getType()->isIntegerTy()
                 ? Cmp
                 : nullptr;
    };
    auto TestText = [&](const PrintedBlock &Split, bool Flip,
                        bool Operand = false) {
      // A direct integer argument test can use the existing typed
      // comparison renderer in either direction. Keep every other
      // expression (including an observable read) as first printed.
      if (const auto *Cmp = ArgumentTest(Split);
          Cmp && Analysis.Inlinable.count(Cmp)) {
        auto Text = icmpInlineText(*Cmp, Flip);
        return SourceRecorder
                   ? SourceRecorder->expression(*Cmp, std::move(Text))
                   : Text;
      }
      const auto &B = *Split.Branch;
      const auto Expr = llvm::StringRef(Split.Body).slice(B.TestAt, B.TestEnd);
      if (Flip)
        return "!(" + Expr.str() + ")";
      return Operand ? "(" + Expr.str() + ")" : Expr.str();
    };
    auto OpenTest = [&](const PrintedBlock &Split, int Level, bool Flip) {
      const auto &B = *Split.Branch;
      const llvm::StringRef Body(Split.Body);
      writeCIndentedSnippet(OS.stream(), Body.take_front(B.Begin),
                            Level - 1 -
                                static_cast<int>(ChainOf(Split).size()));
      emitIndent(Level);
      return TestText(Split, Flip);
    };
    // A successful check can skip a private prefix of the next try.
    // Reuse the entry comparison, never the check (which may read
    // memory). The first protected test must still short-circuit; only
    // the remaining work and its own exits move under that guard.
    std::string ProtectedPrefix;
    auto TryPrefix = [&](const PrintedBlock &Head, bool Skip, size_t First,
                         const llvm::BasicBlock *To) -> std::string {
      if (!ArgumentTest(Head))
        return {};

      const size_t Join = PlaceOf.at(To);
      const auto &Gate = *Layout[First];
      const auto &Chain = ChainOf(Gate);
      // The check, the protected test and the last normal edge are
      // all the entries to the join. No other path can run the prefix.
      if (Join <= First + 1 || OpenAt(Join) || Entries[Join] != 3 ||
          Layout[Join]->OnlyJump || To->hasAddressTaken() ||
          ResetAt.count(Join) || Chain.size() != 1 ||
          ChainOf(*Layout[Join]) != Chain ||
          !BlockScopes->Clauses.at(Chain.front()).Dispatch ||
          !BareSplit(Gate) || Gate.Branch->Begin)
        return {};
      const auto *Leave = LeaveTarget(Join);
      if (!Leave)
        return {};
      const bool Flip = LandsAt(Gate.BodyJumps.front().To) == To;
      if (LandsAt(Gate.BodyJumps[Flip ? 1 : 0].To) != Layout[First + 1]->BB ||
          LandsAt(Gate.BodyJumps[Flip ? 0 : 1].To) != To)
        return {};

      std::string Path;
      for (size_t I = First; I < Join; ++I) {
        const auto &B = *Layout[I];
        if (ChainOf(B) != Chain || B.InCleanup || Entries[I] != 1 ||
            B.BB->hasAddressTaken() || ResetAt.count(I) ||
            BehindTry[I] != InBody || Shared[I] != (I + 1 < Join))
          return {};
        if (I == First)
          continue;
        const auto *Next = Layout[I + 1]->BB;
        if (!B.Branch) {
          if (!llvm::isa<llvm::InvokeInst, llvm::UncondBrInst>(
                  B.BB->getTerminator()) ||
              B.BodyJumps.size() != 1)
            return {};
          const auto &Jump = B.BodyJumps.front();
          if (!Jump.endsBody(B.Body) || Jump.FlagLength ||
              LandsAt(Jump.To) != Next)
            return {};
          Path.append(B.Body, 0, Jump.LineAt);
          continue;
        }
        // One arm falls through without copies. The other keeps its
        // own assignments before leaving the combined try.
        if (B.BodyJumps.size() != 2)
          return {};
        std::string Text = B.Body;
        const auto &Arms = *B.Branch;
        const bool Then = LandsAt(B.BodyJumps.front().To) == Next;
        const auto &Pass = B.BodyJumps[Then ? 0 : 1];
        const auto &Exit = B.BodyJumps[Then ? 1 : 0];
        if (Pass.FlagLength || Exit.FlagLength || LandsAt(Pass.To) != Next ||
            LandsAt(Exit.To) != Leave ||
            Pass.LineAt != (Then ? Arms.ThenAt : Arms.ElseAt))
          return {};
        for (const auto &Site : llvm::reverse(B.BodyJumps)) {
          if (&Site == &Pass)
            Arms.fallThrough(Site, Text);
          else
            Text.replace(Site.At - JumpWord.size(),
                         JumpWord.size() + Site.Length, "__leave");
        }
        Path += Text;
      }
      EHFallthroughLabelCandidates.insert(To);
      EHFallthroughLabelCandidates.insert(Leave);
      return PrintApart([&] {
        emitIndent(ProtectedDepth);
        OS << "if ("
           << joinLogicalConditions(TestText(Head, Skip, true),
                                    TestText(Gate, Flip, true),
                                    /*IsAnd=*/true)
           << ") {\n";
        writeCIndentedSnippet(OS.stream(), Path, 1);
        emitIndent(ProtectedDepth);
        OS << "}\n";
      });
    };
    // In front of the tries, an ordinary branch can skip a
    // second choice and its private return. Keep the second choice
    // on its own path and fall through to the first try.
    auto GuardReturn = [&](size_t At) {
      const auto &Head = *Layout[At];
      if (!EveryJumpLands || !DirectExits || At + 2 >= Layout.size() ||
          !ChainOf(Head).empty() || !BareSplit(Head))
        return At;
      const auto &Test = *Layout[At + 1];
      if (!Test.Branch)
        return At;
      // When the second choice printed a PHI return in one arm,
      // there is only one jump and no separate return block.
      const bool Inline = Test.BodyJumps.size() == 1;
      const size_t Last = At + (Inline ? 1 : 2);
      if (Last + 1 >= Layout.size() || ChainOf(*Layout[Last + 1]).empty())
        return At;
      for (size_t I = At + 1; I <= Last; ++I) {
        const auto &Part = *Layout[I];
        if (!ChainOf(Part).empty() || Entries[I] != 1 || ResetAt.count(I) ||
            Part.BB->hasAddressTaken() ||
            Part.BB->getSinglePredecessor() != Layout[I - 1]->BB)
          return At;
      }
      // Both edges are bare. A try-begin marker can itself
      // forward a jump to the label of the protected entry.
      const auto *Next = Layout[Last + 1]->BB;
      const auto *Yes = LandsAt(Head.BodyJumps.front().To);
      const auto *No = LandsAt(Head.BodyJumps.back().To);
      if (!((Yes == Test.BB && No == Next) || (No == Test.BB && Yes == Next)))
        return At;
      bool Flip;
      const llvm::BasicBlock *To;
      llvm::StringRef Tail;
      if (Inline) {
        const auto &Jump = Test.BodyJumps.front();
        const auto &Arms = *Test.Branch;
        Flip = Jump.LineAt == Arms.ElseAt;
        if (!Flip && Jump.LineAt != Arms.ThenAt)
          return At;
        To = LandsAt(Jump.To);
        const llvm::StringRef Body(Test.Body);
        Tail = Flip ? Body.slice(Arms.ThenAt, Arms.ThenEnd)
                    : Body.slice(Arms.ElseAt, Arms.ElseEnd);
      } else {
        const auto &Exit = *Layout[Last];
        if (!BareSplit(Test) || !Exit.BodyJumps.empty())
          return At;
        const auto *Take = LandsAt(Test.BodyJumps.front().To);
        const auto *Skip = LandsAt(Test.BodyJumps.back().To);
        Flip = Take == Exit.BB;
        To = Flip ? Skip : Take;
        if ((Flip ? Take : Skip) != Exit.BB || To == Exit.BB)
          return At;
        Tail = Exit.Body;
      }
      if (To == Next)
        return At;
      if (At == 0 && (Inline || EndsInReturn(*Layout[Last])))
        ProtectedPrefix = TryPrefix(Head, Yes == Test.BB, Last + 1, To);
      const auto First = OpenTest(Head, 1, No == Test.BB);
      OS << "if (" << First << ") {\n";
      if (!ProtectedPrefix.empty()) {
        const auto Reject = OpenTest(Test, 2, !Flip);
        OS << "if (" << Reject << ") {\n";
        writeCIndentedSnippet(OS.stream(), Tail, Inline ? 1 : 2);
        emitIndent(2);
        OS << "}\n";
        emitIndent(1);
        OS << "}\n";
        return PlaceOf.at(To) - 1;
      }
      const auto Second = OpenTest(Test, 2, Flip);
      OS << "if (" << Second << ") {\n";
      emitIndent(3);
      OS << "goto " << blockLabel(To) << ";\n";
      emitIndent(2);
      OS << "}\n";
      writeCIndentedSnippet(OS.stream(), Tail, Inline ? 0 : 1);
      emitIndent(1);
      OS << "}\n";
      EHFallthroughLabelCandidates.insert(Next);
      return Last;
    };
    // A search can skip a second test and take the same step as a
    // failed probe. Keep the conditional read inside the loop, with
    // the back-edge copies after it. Both interior blocks must be
    // private to these edges, in one uninterrupted except scope.
    auto SearchLoop = [&](size_t At) {
      if (!EveryJumpLands || At + 3 >= Layout.size() || Layout[At]->InCleanup ||
          Entries[At + 1] != 1 || Entries[At + 2] != 2)
        return false;
      for (size_t I = At; I <= At + 2; ++I)
        if (ChainOf(*Layout[I]).size() != 1 || Shared[I] != 1 ||
            ResetAt.count(I) || BehindTry[I] != InBody ||
            Layout[I]->BB->hasAddressTaken())
          return false;
      const auto &Head = *Layout[At];
      const auto &Probe = *Layout[At + 1];
      const auto &Step = *Layout[At + 2];
      const auto *Exit = Layout[At + 3]->BB;
      if (!IsSearch(Head, Probe, Step, Exit))
        return false;
      constexpr int Depth = ProtectedDepth;
      auto TakesStep = [&](const PrintedBlock &Split) {
        return LandsAt(Split.BodyJumps.front().To) == Step.BB;
      };
      emitIndent(Depth);
      OS << "while (1) {\n";
      const auto Enter = OpenTest(Head, Depth + 1, TakesStep(Head));
      OS << "if (" << Enter << ") {\n";
      const auto Found = OpenTest(Probe, Depth + 2, TakesStep(Probe));
      OS << "if (" << Found << ") ";
      if (fitsShortGuard(Found, Depth + 2, /*Chained=*/false, SourceRecorder,
                         "break;")) {
        OS << "break;\n";
      } else {
        OS << "{\n";
        emitIndent(Depth + 3);
        OS << "break;\n";
        emitIndent(Depth + 2);
        OS << "}\n";
      }
      emitIndent(Depth + 1);
      OS << "}\n";
      // The step has one jump. Its other arm ends in the direct
      // return emitted by Arm. Guard that exit first so the retry
      // copies need no else and stay at their original indentation.
      const auto &Arms = *Step.Branch;
      const auto &Back = Step.BodyJumps.front();
      const bool RetryFirst = Back.LineAt < Arms.ThenEnd;
      const auto Stop = OpenTest(Step, Depth + 1, RetryFirst);
      const llvm::StringRef Last(Step.Body);
      const auto Reject = RetryFirst ? Last.slice(Arms.ElseAt, Arms.ElseEnd)
                                     : Last.slice(Arms.ThenAt, Arms.ThenEnd);
      OS << "if (" << Stop << ") {\n";
      writeCIndentedSnippet(OS.stream(), Reject, 1);
      emitIndent(Depth + 1);
      OS << "}\n";
      OS << Last.slice(RetryFirst ? Arms.ThenAt : Arms.ElseAt,
                       Back.firstLine());
      emitIndent(Depth);
      OS << "}\n";
      EHFallthroughLabelCandidates.insert(Head.BB);
      EHFallthroughLabelCandidates.insert(Exit);
      return true;
    };
    const llvm::BasicBlock *LeaveTo = nullptr;
    // A private noreturn call at the end of the layout can be the
    // failure arm of a test in another fragment of the same cleanup.
    // Only the normal-path markers separate them. Do not nest another
    // try or suppress an exceptional call by setting the normal flag.
    const PrintedBlock *GuardedEnd = nullptr;
    auto GuardFailure = [&](size_t At) {
      const auto &Head = *Layout[At];
      if (!Head.InCleanup || !Head.Branch || Head.BodyJumps.size() != 2 ||
          !EveryJumpLands || Separate || !DirectExits ||
          At + 2 >= Layout.size() || Shared[At] != ChainOf(Head).size() ||
          ChainOf(*Layout[At + 1]) != ChainOf(Head))
        return false;
      const size_t Last = Layout.size() - 1;
      const auto &End = *Layout[Last];
      const auto &Yes = Head.BodyJumps.front();
      const auto &No = Head.BodyJumps.back();
      if (Yes.firstLine() != Head.Branch->ThenAt ||
          No.firstLine() != Head.Branch->ElseAt || Entries[Last] != 1 ||
          OpenAt(Last) || ResetAt.count(Last) || End.BB->hasAddressTaken() ||
          !End.Stopped || !End.InCleanup ||
          ChainOf(End).size() != ChainOf(Head).size())
        return false;
      const bool Flip = LandsAt(No.To) == End.BB;
      if (LandsAt(Flip ? Yes.To : No.To) != Layout[At + 1]->BB ||
          LandsAt(Flip ? No.To : Yes.To) != End.BB)
        return false;
      if (!End.BB->getSinglePredecessor() ||
          End.Stopped->getUnwindDest() != ChainOf(End).back() ||
          !llvm::all_of(llvm::drop_end(*End.BB), Anchor))
        return false;
      const llvm::BasicBlock *Parent = nullptr, *Peer = nullptr;
      for (auto [From, To] : llvm::zip(ChainOf(Head), ChainOf(End))) {
        const auto &First = BlockScopes->Clauses.at(From);
        const auto &Other = BlockScopes->Clauses.at(To);
        if (!PlainFinally(First) || !PlainFinally(Other) ||
            First.Unwind != Parent || Other.Unwind != Peer ||
            (From != To && !sameOutlinedFinally(First, Other)))
          return false;
        Parent = From;
        Peer = To;
      }
      const int Level = 1 + static_cast<int>(ChainOf(Head).size());
      const auto Test = OpenTest(Head, Level, Flip);
      OS << "if (" << Test << ") {\n";
      writeCIndentedSnippet(OS.stream(), End.Body, 1);
      emitIndent(Level);
      OS << "}\n";
      EHFallthroughLabelCandidates.insert(Layout[At + 1]->BB);
      GuardedEnd = &End;
      return true;
    };
    // if (!p) goto later; action; __leave; later:
    // Keep the normal exit with the guarded action. Every skipped
    // block must be private, straight-line and in the same try.
    auto GuardLeave = [&](size_t At) {
      const PrintedBlock &Head = *Layout[At];
      if (!LeaveTo || !BareSplit(Head) || Shared[At] != 1 ||
          ChainOf(Head).size() != 1 || Head.InCleanup)
        return At;
      const auto *Yes = LandsAt(Head.BodyJumps.front().To);
      const auto *No = LandsAt(Head.BodyJumps.back().To);
      const auto *First = Layout[At + 1]->BB;
      if (Yes != First && No != First)
        return At;
      const bool Flip = No == First;
      const size_t Later = PlaceOf.at(Flip ? Yes : No);
      if (Later <= At + 1)
        return At;
      for (size_t I = At + 1; I < Later; ++I) {
        const auto &B = *Layout[I];
        if (Shared[I] != 1 || ChainOf(B).size() != 1 || B.InCleanup ||
            Entries[I] != 1 || ResetAt.count(I) || BehindTry[I] != InBody ||
            B.BB->hasAddressTaken() ||
            B.BB->getSinglePredecessor() != Layout[I - 1]->BB ||
            !llvm::isa<llvm::InvokeInst, llvm::UncondBrInst>(
                B.BB->getTerminator()) ||
            B.BodyJumps.size() != 1)
          return At;
        const auto &Exit = B.BodyJumps.front();
        const auto *To = I + 1 == Later ? LeaveTo : Layout[I + 1]->BB;
        if (Exit.FlagLength || !Exit.endsBody(B.Body) || LandsAt(Exit.To) != To)
          return At;
      }
      const auto Test = OpenTest(Head, ProtectedDepth, Flip);
      OS << "if (" << Test << ") {\n";
      for (size_t I = At + 1; I < Later; ++I) {
        const auto &B = *Layout[I];
        const auto Text =
            llvm::StringRef(B.Body).take_front(B.BodyJumps.front().LineAt);
        writeCIndentedSnippet(OS.stream(), Text, 1);
      }
      emitIndent(ProtectedDepth + 1);
      OS << "__leave;\n";
      emitIndent(ProtectedDepth);
      OS << "}\n";
      EHFallthroughLabelCandidates.insert(Layout[Later]->BB);
      EHFallthroughLabelCandidates.insert(LeaveTo);
      return Later - 1;
    };
    // A fragmented try may share one handler that only resets a frame
    // slot and returns a literal. Its except arms are mutually exclusive.
    // Keep each reset on the exceptional path, after the pad's own work.
    auto ShortHandler = [&](size_t First) -> const PrintedBlock * {
      if (!EveryJumpLands || !DirectExits || Layout.size() < 2)
        return nullptr;
      const auto &End = *Layout.back();
      const auto *B = End.BB;
      if (!ChainOf(End).empty() || B->hasAddressTaken() ||
          !ChainOf(*Layout[Layout.size() - 2]).empty())
        return nullptr;
      size_t Copies = 0;
      for (size_t I = First; I < Layout.size(); ++I)
        if (!Shared[I] && !ChainOf(*Layout[I]).empty())
          ++Copies;
      if (BlockScopes->Clauses.size() != 1) {
        // The split filter can now have just one closing catch.
        // A private return of its PHI belongs after that catch's
        // copies. Don't pull any other instruction into the handler.
        const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(B->getTerminator());
        if (First || Copies != 1 || Separate || llvm::pred_empty(B) ||
            ResetAt.count(Layout.size() - 1) || !Ret || B->size() != 2 ||
            !llvm::isa<llvm::PHINode>(B->front()) ||
            Ret->getReturnValue() != &B->front() ||
            !llvm::all_of(llvm::predecessors(B), [](const auto *Pred) {
              return llvm::isa<llvm::CatchReturnInst>(Pred->getTerminator());
            }))
          return nullptr;
        for (const auto &[Entry, C] : BlockScopes->Clauses)
          if (C.Dispatch ? C.Unwind || C.Handler != B : !PlainFinally(C))
            return nullptr;
        return &End;
      }
      const auto &Clause = BlockScopes->Clauses.begin()->second;
      if (!Clause.Dispatch || Clause.Unwind || B != Clause.Handler ||
          B->getSinglePredecessor() != Clause.Pad->getParent())
        return nullptr;
      // When the entry bypass merged two protected groups, a direct
      // return in their private handler can stay in the one remaining
      // except. Do not duplicate its work across several handlers.
      if (First && Copies == 1 &&
          llvm::isa<llvm::ReturnInst>(B->getTerminator()) && !End.InCleanup &&
          !ResetAt.count(Layout.size() - 1))
        return &End;
      if (!End.ReturnedThroughJoin)
        return nullptr;
      // ReturnedThroughJoin has already proved the conversion and
      // constant. Require the only other action to be a fixed local store.
      const auto Write = llvm::find_if(
          *B, [](const auto &I) { return llvm::isa<llvm::StoreInst>(I); });
      if (Write == B->end())
        return nullptr;
      const auto &Store = llvm::cast<llvm::StoreInst>(*Write);
      const auto *To = Store.getPointerOperand();
      const auto *Slot = llvm::dyn_cast<llvm::GetElementPtrInst>(To);
      if (!Store.isSimple() ||
          !llvm::isa<llvm::ConstantInt>(Store.getValueOperand()) ||
          (Slot && !Slot->hasAllConstantIndices()) ||
          !llvm::isa<llvm::AllocaInst>(Slot ? Slot->getPointerOperand() : To) ||
          !llvm::all_of(llvm::drop_end(*B), [&](const auto &I) {
            return &I == &Store || &I == Slot || Anchor(I);
          }))
        return nullptr;
      // Each closed range replaces one goto. Pay for the repeated
      // statements out of those transfers and the original labeled tail.
      const size_t Lines = llvm::StringRef(End.Body).count('\n');
      return Copies && Lines * Copies <= Copies + 1 + Lines ? &End : nullptr;
    };
    LocalHandler = ShortHandler(0);
    for (size_t Place = 0; Place < Layout.size(); ++Place) {
      const PrintedBlock &Block = *Layout[Place];
      if (&Block == LocalHandler || &Block == GuardedEnd)
        continue;
      // The entry is reached by calling the function, not by
      // jumping into its first try. Keep a real reference, including
      // a later transfer in the rendered layout.
      if (!Place && Block.BB == &Fn.getEntryBlock() &&
          !Block.BB->hasAddressTaken())
        EHFallthroughLabelCandidates.insert(Block.BB);
      OS << Block.Label << ":\n";
      if (ResetAt.count(Place))
        c_stub::writeSEHStateReset(OS.stream(),
                                   1 + static_cast<int>(OpenAt(Place)));
      const llvm::BasicBlock *Following =
          EveryJumpLands && Place + 1 < Layout.size() ? Layout[Place + 1]->BB
                                                      : nullptr;
      if (Block.OnlyJump) {
        const auto *To = LandsAt(Block.OnlyJump);
        if (To == Following) {
          EHFallthroughLabelCandidates.insert(Block.BB);
          EHFallthroughLabelCandidates.insert(To);
        } else {
          emitIndent(1);
          OS << "goto " << blockLabel(To) << ";\n";
        }
        continue;
      }
      const auto &Chain = *Block.Scopes;
      const size_t Open = OpenAt(Place);
      if (!Open)
        LeaveTo = LeaveTarget(Place);
      if (Block.InCleanup &&
          (!EveryJumpLands || !Entries[Place] || EnteredUnclear[Place])) {
        emitIndent(1 + static_cast<int>(Open));
        OS << NormalExit << " = 0;\n";
      }
      for (size_t Level = Open; Level < Chain.size(); ++Level) {
        const int Depth = 1 + static_cast<int>(Level);
        const auto &Clause = BlockScopes->Clauses.at(Chain[Level]);
        llvm::SmallVector<std::string, 1> Exits;
        for (const llvm::BasicBlock *To : LeavesFor(Clause))
          Exits.push_back("goto " + blockLabel(LandsAt(To)) + ";");
        if (!Exits.empty())
          c_stub::beginSEHTransfer(OS.stream(), Opts.TheArch, {Exits.size()},
                                   Exits, Depth);
        writeSEHTryOpen(Clause.Dispatch ? Chain[Level] : nullptr, Depth);
      }
      if (!ProtectedPrefix.empty()) {
        LocalHandler = ShortHandler(Place);
        OS << ProtectedPrefix;
        ProtectedPrefix.clear();
      }
      if (GuardFailure(Place))
        continue;
      if (const size_t Last = GuardReturn(Place); Last != Place) {
        Place = Last;
        continue;
      }
      if (SearchLoop(Place)) {
        Place += 2;
        continue;
      }
      if (const size_t Last = GuardLeave(Place); Last != Place) {
        Place = Last;
        continue;
      }
      const size_t Stay = Place + 1 < Layout.size() ? Shared[Place] : 0;
      const auto *Next = Stay == Chain.size() ? Following : nullptr;
      const auto *Closing = Chain.size() == Stay + 1
                                ? &BlockScopes->Clauses.at(Chain.back())
                                : nullptr;
      const PrintedBranch *Arms = Block.Branch ? &*Block.Branch : nullptr;
      std::string Text = Block.Body;
      bool NormalFallthrough = false;
      // From the last jump back, so that the places before it still hold.
      for (const JumpSite &Site : llvm::reverse(Block.BodyJumps)) {
        const llvm::BasicBlock *To = LandsAt(Site.To);
        // A normal arm can also finish a try with an except. It skips
        // the handler and reaches the next block if no transfer follows
        // the clause. Keep the arm's PHI copies and the state resets.
        const bool PastExcept = Arms && To == Following && !Stay && Closing &&
                                Closing->Dispatch && !Site.FlagLength &&
                                BehindTry[Place] == InBody &&
                                LeavesFor(*Closing).empty();
        // Keep the normal flag and any reset at the next entry.
        // At a straight exit, several plain finalizers can end here:
        // none adds another continuation or resets the shared flag.
        const bool FinishesTry =
            To == Following && Site.FlagLength &&
            ((Closing && PlainFinally(*Closing)) ||
             (!Stay && !Arms && Chain.size() > 1 && Site.endsBody(Block.Body) &&
              BehindTry[Place] == InBody &&
              llvm::all_of(Chain, [&](const auto *Entry) {
                return PlainFinally(BlockScopes->Clauses.at(Entry));
              })));
        // At the end of the try a bare normal arm can fall out.
        // Its flag belongs after the guard: the other arm still
        // transfers with its own copies and its own flag, if any.
        if (Arms && FinishesTry && To == LeaveTo &&
            Block.BodyJumps.size() == 2 &&
            (Site.FlagAt == Arms->ThenAt || Site.FlagAt == Arms->ElseAt))
          NormalFallthrough = true;
        if (Arms && (To == Next || PastExcept || NormalFallthrough)) {
          Arms->fallThrough(Site, Text);
          Arms = nullptr;
          EHFallthroughLabelCandidates.insert(To);
          continue;
        }
        if (To == Next &&
            llvm::isa<llvm::SwitchInst>(Block.BB->getTerminator())) {
          // A switch arm must still skip the remaining cases. Replace
          // only its transfer; the arm keeps its edge copies.
          Text.replace(Site.At - JumpWord.size(), JumpWord.size() + Site.Length,
                       "break");
          EHFallthroughLabelCandidates.insert(To);
        } else if ((To == Next || FinishesTry) && Site.endsBody(Block.Body)) {
          Text.resize(Site.LineAt);
          EHFallthroughLabelCandidates.insert(To);
        } else if (&Site == &Block.BodyJumps.back() &&
                   BehindTry[Place] != InBody)
          Text.resize(Site.LineAt);
        else if (To == LeaveTo &&
                 (!Site.FlagLength || LeavesFinally(Place, Chain.size(), To))) {
          Text.replace(Site.At - JumpWord.size(), JumpWord.size() + Site.Length,
                       "__leave");
          EHFallthroughLabelCandidates.insert(To);
        } else if (To != Site.To)
          Text.replace(Site.At, Site.Length, blockLabel(To));
        if (Site.FlagLength && !LeavesFinally(Place, Chain.size(), To))
          Text.erase(Site.FlagAt, Site.FlagLength);
      }
      OS << Text;
      if (NormalFallthrough) {
        emitIndent(1 + static_cast<int>(Chain.size()));
        OS << NormalExit << " = 1;\n";
      }
      for (size_t Level = Chain.size(); Level > Stay; --Level) {
        const llvm::BasicBlock *Entry = Chain[Level - 1];
        const auto &Clause = BlockScopes->Clauses.at(Entry);
        const llvm::BasicBlock *Landing =
            Clause.Dispatch ? LandsAt(Clause.Handler) : nullptr;
        auto ExitJump = [&](const llvm::BasicBlock *To) {
          const llvm::BasicBlock *Lands = LandsAt(To);
          if (!UnwindRunsScopes)
            return std::make_pair(blockLabel(Lands),
                                  LeavesFinally(Place, Level - 1, Lands));
          // C runs the `__finally` of each try the jump leaves, as the runtime
          // did, but for one that still guards the block: the layout may leave
          // its try only to enter it again. One flag cannot say both.
          const size_t Kept =
              std::min(Level - 1, BlockScopes->Protected.at(To).size());
          const bool Again = LeavesFinally(Place, Kept, Lands);
          if (Again && HasFinally(Chain, Kept, Level - 1))
            throw std::runtime_error(
                "LLVMC cannot leave one __finally scope and stay in another");
          return std::make_pair(blockLabel(Lands), Again);
        };
        // Only the last closing clause adjoins the next label. Decide
        // its normal exit first: a handler must still jump over a
        // different normal continuation, even if its own label is next.
        const auto *After = Level - 1 == Stay ? Following : nullptr;
        const auto *Normal = BehindTry[Place] == Level - 1
                                 ? LandsAt(Block.BodyJumps.back().To)
                                 : nullptr;
        if (Normal && Normal == After) {
          EHFallthroughLabelCandidates.insert(Normal);
          Normal = nullptr;
        }
        const bool Falls =
            Landing && Landing == After && !Normal && LeavesFor(Clause).empty();
        if (Falls)
          EHFallthroughLabelCandidates.insert(Landing);
        WriteClause(WriteClause, Entry, static_cast<int>(Level), Landing,
                    Landing && LeavesFinally(Place, Level - 1, Landing),
                    ExitJump, NormalExit, Falls);
        if (Normal) {
          emitIndent(static_cast<int>(Level));
          OS << "goto " << blockLabel(Normal) << ";\n";
        }
      }
    }
  } else if (WroteRegions) {
    // The complete region plan owns all blocks and PHI edges.
  } else if (!UseRanges) {
    EHSkippedMainBlocks.insert(SkipInTry.begin(), SkipInTry.end());
    // Multiple try ranges may share one recovered clause.  The fallback
    // prints all normal blocks first and moves handler bodies to __except;
    // only a try-end marker in this main walk can be a fallthrough target.
    for (const llvm::BasicBlock &BB : Fn)
      if (!SkipInTry.contains(&BB) && !AfterWrap.contains(&BB) &&
          SehRangeInvoke(BB, llvm::Intrinsic::seh_try_end))
        EHBoundaryBlocks.insert(&BB);
    // These wraps hold every printed block, so a __finally among them also
    // sees the function's returns.
    if (llvm::any_of(EHWraps, [](const EHWrapClause &Clause) {
          return Clause.Kind == EHWrapClause::Kind::SEHFinally;
        })) {
      WrappedFinallyNormalExit = "neverd_seh_normal";
      while (!UsedNames.insert(WrappedFinallyNormalExit).second)
        WrappedFinallyNormalExit += "_";
      emitIndent(1);
      OS << "volatile unsigned char " << WrappedFinallyNormalExit << " = 0;\n";
    }
    for (const EHWrapClause &Clause : EHWraps) {
      writeEHWrapOpen(Clause, 1 + EHTryDepth);
      ++EHTryDepth;
    }
    for (auto &BB : Fn) {
      if (SkipInTry.contains(&BB) || AfterWrap.contains(&BB))
        continue;
      if (&BB != &Fn.getEntryBlock() && llvm::pred_empty(&BB))
        continue;
      if (backEdgeCallBeforeHeader(&BB))
        continue;
      EHMainBlock = &BB;
      writeBasicBlock(BB, 1 + EHTryDepth);
      EHMainBlock = nullptr;
    }
    bool EmittedEHLabel = false;
    for (const llvm::BasicBlock &BB : Fn) {
      if (!SkipInTry.contains(&BB) || !isEHDispatchOrPad(BB))
        continue;
      OS << blockLabel(&BB) << ":\n";
      EmittedEHLabel = true;
    }
    if (EmittedEHLabel) {
      // A label at the end of a compound statement needs a statement in C11.
      emitIndent(1 + EHTryDepth);
      OS << ";\n";
    }
    while (EHTryDepth > 0) {
      --EHTryDepth;
      writeEHWrapClose(EHWraps[static_cast<size_t>(EHTryDepth)],
                       1 + EHTryDepth);
    }
    WrappedFinallyNormalExit.clear();
    auto ClearPhiImmediates = [&](const llvm::BasicBlock &BB) {
      for (const llvm::Instruction &Inst : BB) {
        const auto *Phi = llvm::dyn_cast<llvm::PHINode>(&Inst);
        if (!Phi)
          break;
        KnownImmediates.erase(Phi);
      }
    };
    // The last printed handler edge may have assigned constants to PHIs in
    // the shared continuation, including passthrough blocks not printed below.
    for (const llvm::BasicBlock *BB : AfterWrap)
      ClearPhiImmediates(*BB);
    for (auto &BB : Fn) {
      if (!AfterWrap.contains(&BB))
        continue;
      if (&BB != &Fn.getEntryBlock() && llvm::pred_empty(&BB))
        continue;
      if (backEdgeCallBeforeHeader(&BB))
        continue;
      // Copies from another continuation edge are also path-local.
      ClearPhiImmediates(BB);
      writeBasicBlock(BB, 1);
    }
  } else {
    EHBoundaryBlocks.clear();
    for (const SehRangeMarker &Slot : RangeMarkers) {
      EHBoundaryBlocks.insert(Slot.Begin);
      EHBoundaryBlocks.insert(Slot.End);
    }
    for (auto &BB : Fn) {
      int BeginIndex = -1;
      int EndIndex = -1;
      for (size_t I = 0; I < RangeMarkers.size(); ++I) {
        if (RangeMarkers[I].Begin == &BB)
          BeginIndex = static_cast<int>(I);
        if (RangeMarkers[I].End == &BB)
          EndIndex = static_cast<int>(I);
      }
      if (BeginIndex >= 0 || EndIndex >= 0) {
        // A lexical boundary does not itself need a label. An actual
        // jump to it, even from a later block, keeps the definition.
        if (!BB.hasAddressTaken())
          EHFallthroughLabelCandidates.insert(&BB);
        OS << blockLabel(&BB) << ":\n";
        if (SEHLandings.count(&BB))
          c_stub::writeSEHStateReset(OS.stream(), 1 + EHTryDepth);
      }
      if (BeginIndex >= 0) {
        WriteRangeResidue(BB, 1 + EHTryDepth);
        writeEHWrapOpen(EHWraps[static_cast<size_t>(BeginIndex)],
                        1 + EHTryDepth);
        ++EHTryDepth;
        writeInvoke(*llvm::cast<llvm::InvokeInst>(BB.getTerminator()), {},
                    1 + EHTryDepth);
        continue;
      }
      if (EndIndex >= 0) {
        WriteRangeResidue(BB, 1 + EHTryDepth);
        auto &Marker = *llvm::cast<llvm::InvokeInst>(BB.getTerminator());
        writeInvoke(Marker, {}, 1 + EHTryDepth);
        const auto Index = static_cast<size_t>(EndIndex);
        if (const auto *Join = RangeMarkers[Index].LiteralJoin)
          writePhiCopies(Marker.getNormalDest(), Join, 1 + EHTryDepth);
        --EHTryDepth;
        writeEHWrapClose(EHWraps[Index], 1 + EHTryDepth);
        if (const auto Exit = RangeExitGotos.find(&BB);
            Exit != RangeExitGotos.end()) {
          // The marker printed its own edge's copies; the rest of the path,
          // through blocks that only jump, prints here.
          const llvm::BasicBlock *Continue = Marker.getNormalDest();
          if (Continue == Exit->second) {
            emitIndent(1 + EHTryDepth);
            OS << "goto " << blockLabel(Continue) << ";\n";
          } else {
            writeGoto(Continue, Continue->getTerminator()->getSuccessor(0),
                      1 + EHTryDepth, true);
          }
        }
        ClearRangeNormalImmediates(Marker);
        continue;
      }
      if (SkipInTry.contains(&BB))
        continue;
      if (&BB != &Fn.getEntryBlock() && llvm::pred_empty(&BB))
        continue;
      if (backEdgeCallBeforeHeader(&BB))
        continue;
      EHMainBlock = &BB;
      writeBasicBlock(BB, 1 + EHTryDepth);
      EHMainBlock = nullptr;
    }
  }

  if (EmitFunctionWrapper)
    OS << "}\n";
  BufOS.flush();
  Guard.Armed = false;
  OS.retarget(Guard.Primary);
  // Structuring can discover a backward goto after its destination has been
  // rendered. The reference scan predicts layout, but cannot decide whether
  // a later region will actually inline. Retain the destination's rendered
  // position and reconcile late references before publishing the function.
  llvm::StringSet<> PrintedGotos, PrintedLabels;
  if (!DeferredBlockLabels.empty() || !AddressLabelBlocks.empty()) {
    const llvm::StringRef Text(Buffered);
    for (size_t Pos = 0; (Pos = Text.find("goto ", Pos)) != Text.npos;) {
      const size_t Start = Pos + 5;
      Pos = Start;
      while (Pos < Text.size() &&
             isCIdentChar(static_cast<unsigned char>(Text[Pos])))
        ++Pos;
      if (Pos < Text.size() && Text[Pos] == ';')
        PrintedGotos.insert(Text.slice(Start, Pos));
    }
    for (size_t Start = 0; Start < Text.size();) {
      const size_t End = Text.find('\n', Start);
      if (End == Text.npos)
        break;
      if (Start && End > Start && Text[End - 1] == ':')
        PrintedLabels.insert(Text.slice(Start, End - 1));
      Start = End + 1;
    }
  }
  // A label table names its blocks as a goto does.
  for (const llvm::BasicBlock *Block : AddressLabelBlocks)
    PrintedGotos.insert(blockLabel(Block));
  std::vector<std::pair<size_t, std::string>> MissingLabels;
  for (const auto &[Block, Position] : DeferredBlockLabels) {
    const std::string Name = blockLabel(Block);
    // A later duplicated tail can erase the prediction from ReferencedBlocks
    // even though an earlier edge has already printed its goto.
    if (!PrintedGotos.contains(Name))
      continue;
    const std::string Label = Name + ":\n";
    if (!PrintedLabels.contains(Name))
      MissingLabels.emplace_back(Position, Label);
  }
  for (const llvm::BasicBlock *Block : AddressLabelBlocks)
    if (!PrintedLabels.contains(blockLabel(Block)) &&
        !DeferredBlockLabels.count(Block))
      throw std::runtime_error(
          "a label table names a block that prints no statement");
  if (!MissingLabels.empty()) {
    std::sort(MissingLabels.begin(), MissingLabels.end());
    std::string WithLabels;
    size_t Extra = 0;
    for (const auto &[_, Label] : MissingLabels)
      Extra += Label.size();
    WithLabels.reserve(Buffered.size() + Extra);
    size_t Start = 0;
    for (const auto &[Position, Label] : MissingLabels) {
      WithLabels.append(Buffered, Start, Position - Start);
      WithLabels += Label;
      Start = Position;
    }
    WithLabels.append(Buffered, Start, std::string::npos);
    Buffered = std::move(WithLabels);
  }
  // Declaration prediction runs before the statement walk. EH wraps and
  // cross-block alloca homes can change which values and slots the statement
  // writer actually prints. Reconcile against the rendered body so
  // every printed local has a C declaration, without naming unprinted values
  // or changing the instruction-order freshVar sequence.
  std::set<std::string> DeclaredNames(CallDeclNames.begin(),
                                      CallDeclNames.end());
  DeclaredNames.insert(ScopedScalarNames.begin(), ScopedScalarNames.end());
  llvm::StringMap<std::string> ArrayDeclarations;
  std::vector<std::pair<size_t, std::string>> MissingDecls;
  {
    std::vector<std::string> CandidateNames;
    for (const auto &[_, Name] : ValNames)
      if (!Name.empty() && !DeclaredNames.count(Name))
        CandidateNames.push_back(Name);
    const RenderedNameUses Uses(Buffered, CandidateNames);
    for (llvm::BasicBlock &BB : Fn) {
      for (llvm::Instruction &Inst : BB) {
        if (Inst.getType()->isVoidTy() || Inst.getType()->isTokenTy())
          continue;
        const auto It = ValNames.find(&Inst);
        if (It == ValNames.end() || It->second.empty())
          continue;
        if (const auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst))
          if (const auto *Array =
                  llvm::dyn_cast<llvm::ArrayType>(AI->getAllocatedType()))
            ArrayDeclarations[It->second] =
                allocaAlignment(*AI) + typeToCLLVM(Array->getElementType()) +
                " " + It->second + "[" +
                std::to_string(Array->getNumElements()) + "];";
        if (DeclaredNames.count(It->second))
          continue;
        const std::optional<size_t> FirstUse = Uses.firstUse(It->second);
        if (!FirstUse)
          continue;
        std::string Declaration;
        if (auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst)) {
          llvm::Type *Allocated = AI->getAllocatedType();
          if (auto *Array = llvm::dyn_cast<llvm::ArrayType>(Allocated)) {
            Declaration = "    " + allocaAlignment(*AI) +
                          typeToCLLVM(Array->getElementType()) + " " +
                          It->second + "[" +
                          std::to_string(Array->getNumElements()) + "];\n";
          } else {
            std::string Type = typeToCLLVM(Allocated);
            if (const TypeRef PointerType = recordPointerAllocaType(AI)) {
              if (std::string Pointer =
                      recordPointerSpelling(*PointerType->Pointee);
                  !Pointer.empty())
                Type = std::move(Pointer);
            }
            Declaration =
                "    " + allocaAlignment(*AI) + Type + " " + It->second + ";\n";
          }
        } else {
          Declaration =
              "    " + sourceVariableDeclaration(Inst, It->second) + "\n";
        }
        MissingDecls.emplace_back(*FirstUse, std::move(Declaration));
        DeclaredNames.insert(It->second);
      }
    }
  }
  if (!MissingDecls.empty()) {
    std::stable_sort(
        MissingDecls.begin(), MissingDecls.end(),
        [](const auto &A, const auto &B) { return A.first < B.first; });
    std::string Declarations;
    for (const auto &[_, Decl] : MissingDecls)
      Declarations += Decl;
    Buffered.insert(DeclInsertPos, Declarations);
  }
  if (const size_t At = Buffered.find(kFrameRecordMarker);
      At != std::string::npos) {
    const size_t Start = Buffered.rfind('\n', At) + 1;
    const size_t End = Buffered.find('\n', At);
    std::string Declaration;
    if (FrameRecord) {
      Declaration = frameRecordDeclaration(*SyntheticFrame);
    } else if (const std::string Name = rawSourceName(SyntheticFrame);
               firstNameUseOutsideDecl(Buffered, Name)) {
      Declaration = c_stub::win32AlignedBytes(
          SyntheticFrame->getAllocatedType()->getArrayNumElements(), Name);
    }
    Buffered.replace(Start, End + 1 - Start, Declaration);
  }
  std::vector<std::string> DropNames = CallDeclNames;
  DropNames.insert(DropNames.end(), FoldedLocalNames.begin(),
                   FoldedLocalNames.end());
  std::vector<std::string> EHFallthroughLabels;
  EHFallthroughLabels.reserve(EHFallthroughLabelCandidates.size());
  for (const llvm::BasicBlock *BB : EHFallthroughLabelCandidates)
    EHFallthroughLabels.push_back(blockLabel(BB));
  std::string Final = dropUnreferencedFallthroughEHLabels(
      dropUnusedCallDecls(std::move(Buffered), DropNames, ArrayDeclarations),
      EHFallthroughLabels);
  // Removed prediction-only declarations need no empty prefix before the
  // first actual scalar statement. This changes whitespace only.
  if (WroteRegions)
    while (DeclInsertPos < Final.size() && Final[DeclInsertPos] == '\n')
      Final.erase(DeclInsertPos, 1);
  if (!EHInvokeNormalGotos.empty()) {
    // Multiple invokes may share one normal destination. Check each
    // emitted label once, without rescanning the whole body per edge.
    struct Destination {
      const llvm::BasicBlock *Block;
      bool Defined = false;
    };
    llvm::StringMap<Destination> Targets;
    for (const auto &[_, Target] : EHInvokeNormalGotos)
      Targets.try_emplace(blockLabel(Target), Destination{Target});
    for (const auto &[Block, Name] : BlockLabels)
      if (auto It = Targets.find(Name);
          It != Targets.end() && It->second.Block != Block)
        throw std::runtime_error(
            "LLVMC EH invoke normal target label is ambiguous");
    const llvm::StringRef Text(Final);
    size_t Previous = Text.find('\n');
    while (Previous != Text.npos) {
      const size_t End = Text.find('\n', Previous + 1);
      if (End == Text.npos)
        break;
      if (End > Previous + 1 && Text[End - 1] == ':') {
        auto It = Targets.find(Text.slice(Previous + 1, End - 1));
        if (It != Targets.end()) {
          if (It->second.Defined)
            throw std::runtime_error(
                "LLVMC EH invoke normal target has no unique emitted label");
          It->second.Defined = true;
        }
      }
      Previous = End;
    }
    if (llvm::any_of(Targets, [](const auto &E) { return !E.second.Defined; }))
      throw std::runtime_error(
          "LLVMC EH invoke normal target has no unique emitted label");
  }
  OS << Final;
  if (RecordEntry)
    OS << RecordEntry->Definition;
}

} // namespace neverd
