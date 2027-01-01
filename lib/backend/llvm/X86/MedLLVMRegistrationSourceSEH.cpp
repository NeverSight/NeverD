//===- MedLLVMRegistrationSourceSEH.cpp - x86 SEH for printed C ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Printed C states each scope of an x86 `_except_handler3` or
/// `_except_handler4` frame as a `__try`.  The decompile view reads from the
/// frame's own code which try level each stretch of it runs at, which code only
/// a handler's or a filter's runtime entry runs, and which `call` runs a
/// `__finally` body on the normal path (RegistrationDisplayFacts).  This builds
/// the WinEH pads a private LLVM-to-C module prints from those facts:
///
/// - Each call runs under the scope of its try level, and each scope's blocks
///   are bracketed by `llvm.seh.try.begin` and `llvm.seh.try.end`.
/// - A `__finally` body is one subroutine of the function: the runtime enters
///   it while unwinding and each normal-path `call` runs it.  Its cleanup pad
///   holds the body, and each `call` becomes a copy of it, which C's
///   `__finally` prints apart from the pad as the normal termination.
/// - An `__except` filter becomes a source helper with explicit captures and
///   exception pointers; a constant EXCEPTION_EXECUTE_HANDLER needs no helper.
/// - `_local_unwind2` and `_local_unwind4` become the exited scopes' cleanup
///   bodies, in unwind order, under each body's enclosing scope.
///
/// Anything else keeps the function's SEH unlowered: printed C then says so.
///
//===----------------------------------------------------------------------===//

#include "../eh/MedLLVMBlockHomes.h"
#include "../eh/MedLLVMEHHelpers.h"
#include "../eh/MedLLVMGuardedAccesses.h"
#include "MedLLVMSourceSEHFilter.h"

#include "neverd/backend/ExceptionRewriteContract.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/LLVMSourceSEHFilter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/WindowsEHNativeSource.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/ir/RegistrationDisplay.h"
#include "neverd/ir/RegistrationState.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionInfo.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsX86.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/ValueMapper.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace neverd {
namespace {

using Stretch = RegistrationDisplayFacts::Stretch;
/// No scope: a level below zero, as the table's sentinels are.
constexpr int32_t kNoScope = -1;

/// EH3 and EH4 use different negative sentinels for the same unguarded state.
std::vector<int32_t> sourceLevels(llvm::ArrayRef<int32_t> Levels) {
  std::vector<int32_t> Result;
  for (int32_t Level : Levels) {
    Level = Level < 0 ? kNoScope : Level;
    if (Result.empty() || Result.back() != Level)
      Result.push_back(Level);
  }
  return Result;
}

/// The stretches holding any byte of [Begin, End), in address order.
llvm::ArrayRef<Stretch> stretchesIn(const RegistrationDisplayFacts &Facts,
                                    va_t Begin, va_t End) {
  const llvm::ArrayRef<Stretch> All(Facts.Stretches);
  const auto First = llvm::partition_point(
      All, [&](const Stretch &S) { return S.Range.End <= Begin; });
  auto Last = First;
  while (Last != All.end() && Last->Range.Begin < End)
    ++Last;
  return All.slice(static_cast<size_t>(First - All.begin()),
                   static_cast<size_t>(Last - First));
}

/// The scopes code at \p Level runs under, innermost first.  The table's
/// enclosing levels decrease, so the walk ends.
std::vector<int32_t>
scopesAt(int32_t Level, const std::vector<RegistrationScopeRecord> &Scopes) {
  std::vector<int32_t> Chain;
  while (Level >= 0 && static_cast<size_t>(Level) < Scopes.size() &&
         Chain.size() < Scopes.size()) {
    Chain.push_back(Level);
    Level = Scopes[static_cast<size_t>(Level)].EnclosingLevel;
  }
  return Chain;
}

/// The innermost scope every level of \p Levels runs under.
int32_t
innermostCommonScope(const std::vector<int32_t> &Levels,
                     const std::vector<RegistrationScopeRecord> &Scopes) {
  if (Levels.empty())
    return kNoScope;
  for (const int32_t Candidate : scopesAt(Levels.front(), Scopes))
    if (llvm::all_of(Levels, [&](int32_t Level) {
          return llvm::is_contained(scopesAt(Level, Scopes), Candidate);
        }))
      return Candidate;
  return kNoScope;
}

/// The value a filter whose code is only \p Block returns, when it computes
/// nothing but a constant: no load, store or call.
std::optional<uint64_t> constantFilterValue(const MedBlock &Block) {
  if (!Block.Succs.empty() || !Block.Phis.empty())
    return std::nullopt;
  std::map<std::pair<int, int>, uint64_t> Known;
  for (const MedOp &Op : Block.Ops) {
    switch (Op.Opcode) {
    case NdOp::NOP:
      continue;
    case NdOp::COPY:
      // The runtime entry's own frame pointer.
      if (Op.RegistrationRoot != MedOp::RegistrationRootKind::None)
        continue;
      if (Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
          Op.Output.Kind == MedVar::Reg) {
        Known[{Op.Output.Id, Op.Output.SSAVer}] = Op.Inputs[0].ConstVal;
        continue;
      }
      return std::nullopt;
    case NdOp::RETURN: {
      if (Op.NumInputs < 1)
        return std::nullopt;
      const MedVar &Value = Op.Inputs[0];
      if (Value.isConst())
        return Value.ConstVal;
      if (Value.Kind != MedVar::Reg)
        return std::nullopt;
      const auto It = Known.find({Value.Id, Value.SSAVer});
      if (It == Known.end())
        return std::nullopt;
      return It->second;
    }
    default:
      return std::nullopt;
    }
  }
  return std::nullopt;
}

/// Whether every value \p Blocks define is read only inside them, so a copy of
/// the blocks reads its own.
bool keepsItsValues(llvm::ArrayRef<llvm::BasicBlock *> Blocks) {
  const std::set<const llvm::BasicBlock *> Within(Blocks.begin(), Blocks.end());
  for (llvm::BasicBlock *Block : Blocks)
    for (llvm::Instruction &Inst : *Block)
      for (const llvm::User *User : Inst.users()) {
        const auto *Reader = llvm::dyn_cast<llvm::Instruction>(User);
        if (!Reader || !Within.count(Reader->getParent()))
          return false;
      }
  return true;
}

/// Whether the result of \p Call, which leaves nothing in the result
/// register, goes only into variable slots.
bool resultOnlyStored(const llvm::CallInst &Call) {
  return llvm::all_of(Call.users(), [&](const llvm::User *User) {
    const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User);
    return Store && Store->getValueOperand() == &Call &&
           llvm::isa<llvm::AllocaInst>(Store->getPointerOperand());
  });
}

/// Remove \p Call, whose result is nothing: the slots it went into keep what
/// they held, as the register keeps what the callee left.
void eraseNoValueCall(llvm::CallInst &Call,
                      med_llvm_eh::SourceCallAddressMap &Addresses) {
  for (llvm::User *User : llvm::make_early_inc_range(Call.users()))
    llvm::cast<llvm::Instruction>(User)->eraseFromParent();
  Addresses.erase(&Call);
  Call.eraseFromParent();
}

/// Replace \p Ret with \p Replacement and drop what only computed its value.
void replaceReturn(llvm::ReturnInst &Ret, llvm::Instruction *Replacement) {
  llvm::Value *Value = Ret.getReturnValue();
  Replacement->insertBefore(Ret.getIterator());
  Ret.eraseFromParent();
  if (Value)
    llvm::RecursivelyDeleteTriviallyDeadInstructions(Value);
}

} // namespace

bool MedLLVMEmitter::emitSourceX86RegistrationSEH(
    const MedFunc &Func, llvm::Function &Parent,
    const std::map<int, llvm::BasicBlock *> &BlockMap,
    const std::map<llvm::BasicBlock *, std::pair<int, int>> &PHICopyEdges) {
  if (!AnalysisRecoveryForSource || TargetArch != Arch::X86 ||
      TargetFormat != BinaryFormat::COFF || !Func.ExceptionMetadata ||
      !Func.RegistrationStates || !Func.RegistrationStates->Display)
    return false;
  if (Parent.hasPersonalityFn())
    return false;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  const auto Source = classifyWindowsEHNativeSource(
      EH, TargetArch, TargetFormat,
      WindowsEHNativeCapability::SourceIRLowering);
  if (!Source.canLowerNativeIR() ||
      Source.Model != WindowsEHNativeSourceModel::X86RegistrationSEH)
    return false;
  if (!med_llvm_eh::collectExactSourceCallAddresses(Parent, CallSiteAddrs))
    return false;
  const med_llvm_eh::I32ModuleFlagState AsyncFlagState =
      med_llvm_eh::classifyI32ModuleFlag(*Mod, "eh-asynch",
                                         llvm::Module::Warning, 1);
  if (AsyncFlagState == med_llvm_eh::I32ModuleFlagState::Conflict)
    return false;
  const bool EH4 = EH.Personality == ExceptionPersonality::ExceptHandler4;
  const llvm::StringRef PersonalityName =
      EH4 ? "_except_handler4" : "_except_handler3";
  if (const llvm::GlobalValue *Named = Mod->getNamedValue(PersonalityName);
      Named && !llvm::isa<llvm::Function>(Named) &&
      !importPlaceholder(PersonalityName))
    return false;

  const RegistrationChainInfo &Chain = *EH.Registration;
  const RegistrationDisplayFacts &Facts = *Func.RegistrationStates->Display;
  const std::vector<RegistrationScopeRecord> &Scopes = Chain.Scopes;

  // Keep every occurrence available while reconstructing the registration.
  // A rewritten or removed instruction no longer identifies the proven store.
  using Origin = std::pair<va_t, int>;
  llvm::SmallVector<std::pair<Origin, llvm::WeakVH>> SourceSaves;
  // A checked call may also own its outgoing words. Keep its stores
  // separate from the fixed group of incoming register saves.
  std::map<Origin, llvm::WeakVH> Arguments;
  std::map<va_t, llvm::WeakVH> Consumers;
  if (Func.AnalysisOnly && !EH4 && !Facts.PrivateStackCalls.empty()) {
    for (const auto &[Site, Out] : Facts.PrivateStackCalls) {
      Consumers.try_emplace(Site.first);
      for (const auto &Key : Out.Stores)
        Arguments.try_emplace(Key);
    }
  }
  if (Func.AnalysisOnly && !EH4)
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops) {
        if (!Op.PrologueSave || Op.Opcode != NdOp::STORE || Op.OriginSeq < 0 ||
            Op.Inputs[1].Kind == MedVar::Unspecified)
          continue;
        const auto It = RegistrationMemoryIR.find({Op.Addr, Op.OriginSeq});
        if (auto Arg = Arguments.find({Op.Addr, Op.OriginSeq});
            Arg != Arguments.end()) {
          if (It != RegistrationMemoryIR.end())
            Arg->second = It->second;
          continue;
        }
        SourceSaves.emplace_back(Origin{Op.Addr, Op.OriginSeq},
                                 It == RegistrationMemoryIR.end() ? nullptr
                                                                  : It->second);
      }

  std::map<va_t, const MedBlock *> ByStart;
  std::map<int, const MedBlock *> ById;
  for (const MedBlock &Block : Func.Blocks) {
    ByStart.emplace(Block.StartAddr, &Block);
    ById.emplace(Block.Id, &Block);
  }
  // A call past the registers a handler reloads, which hold their words
  // already, enters the body as a call of its start does.
  auto rootOf = [&](const MedOp &Call) -> va_t {
    if (const auto Interior = Facts.InteriorCalls.find(Call.Addr);
        Interior != Facts.InteriorCalls.end())
      return Interior->second;
    if (const auto Bound = Facts.BoundInteriorCalls.find(Call.Addr);
        Bound != Facts.BoundInteriorCalls.end())
      return Bound->second.Handler;
    return Call.Inputs[0].ConstVal;
  };
  std::set<va_t> FinallyRoots;
  for (const RegistrationScopeRecord &Scope : Scopes)
    if (Scope.IsFinally)
      FinallyRoots.insert(Scope.HandlerVA);

  // The layout order every walk that names a new block follows: pointer order
  // differs from run to run.
  std::vector<llvm::BasicBlock *> Layout;
  for (llvm::BasicBlock &Block : Parent)
    Layout.push_back(&Block);

  // The Med block each LLVM block emits: a block's own, a PHI copy on an edge
  // out of it, or one emission split off it.
  auto Homes = med_llvm_eh::BlockHomes::build(Parent, BlockMap);
  if (!Homes)
    return false;
  const llvm::DenseMap<const llvm::BasicBlock *, int> &HomeOf = Homes->homes();
  const std::map<int, llvm::BasicBlock *> &Mapped = Homes->entries();
  std::map<int, unsigned> EmittedBlocks;
  for (const auto &[Block, Id] : HomeOf)
    if (!PHICopyEdges.count(const_cast<llvm::BasicBlock *>(Block)))
      ++EmittedBlocks[Id];

  std::map<va_t, llvm::CallInst *> CallAt;
  for (const auto &[Call, Address] : CallSiteAddrs) {
    if (Call->getFunction() != &Parent)
      continue;
    auto [It, Inserted] =
        CallAt.emplace(Address, const_cast<llvm::CallInst *>(Call));
    if (auto Consumer = Consumers.find(Address); Consumer != Consumers.end())
      Consumer->second = Inserted ? It->second : nullptr;
  }

  // What each Med block runs at.  The normal path's call of a `__finally` body
  // and a local unwind can change the level inside a block: the code after
  // the call runs at `After`.
  struct BlockPlan {
    int32_t Level = kNoScope;
    int32_t After = kNoScope;
    va_t Owner = 0;
    const MedOp *Special = nullptr;
    llvm::CallInst *Call = nullptr;
    llvm::Instruction *Split = nullptr;
    llvm::LoadInst *SkippedLoad = nullptr;
    llvm::AllocaInst *CallerWord = nullptr;
    std::vector<size_t> UnwindScopes;
    /// Levels at the outgoing edge, including a quiet trailing state change.
    std::vector<int32_t> ExitLevels;
  };
  // A normal call may skip a handler's reload even when its register
  // differs from the frame word. Require both occurrences and the sole
  // entering edge to survive conversion. Only the normal copy substitutes
  // the live SSA value. Never change what the OS entry reads.
  auto BindEntry = [&](const MedBlock &Site, BlockPlan &Plan,
                       const RegistrationDisplayFacts::BoundInteriorCall &B) {
    const auto Root = ByStart.find(B.Handler);
    if (Plan.Owner || Site.Preds.size() != 1 || Root == ByStart.end() ||
        !Mapped.count(Root->second->Id) || !ById.count(Site.Preds.front()) ||
        !Mapped.count(Site.Preds.front()) || B.Reload < B.Handler ||
        B.Reload >= Plan.Special->Inputs[0].ConstVal ||
        B.Reload >= Root->second->EndAddr)
      return false;
    const auto &Pred = *ById.at(Site.Preds.front());
    if (Mapped.at(Site.Id)->getSinglePredecessor() != Mapped.at(Pred.Id) ||
        Mapped.at(Pred.Id)->getSingleSuccessor() != Mapped.at(Site.Id) ||
        EmittedBlocks[Pred.Id] != 1)
      return false;
    const MedVar *Value = nullptr;
    for (const MedOp &Op : Pred.Ops) {
      if (Op.Dead || Op.Addr != B.ValueAt)
        continue;
      if (B.CallResult) {
        if (Op.Opcode == NdOp::CALL && Op.Output.Kind == MedVar::Reg &&
            Op.Output.RegOff == B.Register && CallAt.count(Op.Addr) &&
            CallAt.at(Op.Addr)->getType()->isIntegerTy(32))
          Value = &Op.Output;
        continue;
      }
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const MedVar &V = Op.Inputs[I];
        if (V.Kind != MedVar::Reg || V.RegOff != B.Register)
          continue;
        if (Value && *Value != V)
          return false;
        Value = &V;
      }
    }
    if (!Value || Value->Size != sizeof(uint32_t) || Value->SSAVer <= 0)
      return false;
    const auto Slot = VarAllocs.find({Value->Id, Value->SSAVer});
    if (Slot == VarAllocs.end() || !Slot->second ||
        !Slot->second->getAllocatedType()->isIntegerTy(32))
      return false;
    Plan.CallerWord = Slot->second;
    for (const MedOp &Op : Root->second->Ops) {
      if (Op.Dead || Op.Addr != B.Reload || Op.Opcode != NdOp::LOAD)
        continue;
      const auto Found = RegistrationMemoryIR.find({Op.Addr, Op.OriginSeq});
      if (Plan.SkippedLoad || Op.OriginSeq < 0 ||
          Found == RegistrationMemoryIR.end())
        return false;
      Plan.SkippedLoad = llvm::dyn_cast_or_null<llvm::LoadInst>(Found->second);
      if (!Plan.SkippedLoad || !Plan.SkippedLoad->isSimple() ||
          !Plan.SkippedLoad->getType()->isIntegerTy(32) ||
          Plan.SkippedLoad->getParent() != Mapped.at(Root->second->Id))
        return false;
    }
    return Plan.SkippedLoad != nullptr;
  };
  // The display graph predates return inference. A throw can still
  // have a fallthrough into a finally at the next instruction, even
  // though the emitted call ends in unreachable. Only the runtime enters
  // that root, at the enclosing level. Keep requiring a single entry and
  // agreement with the actual emitted control flow.
  std::map<va_t, std::pair<int32_t, int32_t>> TerminatedFallthrough;
  for (size_t I = 0; I < Scopes.size(); ++I) {
    const auto &Scope = Scopes[I];
    const auto Found = ByStart.find(Scope.HandlerVA);
    if (!Scope.IsFinally || Found == ByStart.end())
      continue;
    const MedBlock &Handler = *Found->second;
    if (Handler.Preds.size() != 1 || !Mapped.count(Handler.Id) ||
        !llvm::pred_empty(Mapped.at(Handler.Id)))
      continue;
    const auto *Pred = ById.at(Handler.Preds.front());
    if (Pred->EndAddr != Handler.StartAddr || Pred->Succs.size() != 1 ||
        Pred->Succs.front() != Handler.Id || !Mapped.count(Pred->Id))
      continue;
    const auto *End = Mapped.at(Pred->Id)->getTerminator();
    if (!llvm::isa_and_nonnull<llvm::UnreachableInst>(End))
      continue;
    const auto *Call =
        llvm::dyn_cast_or_null<llvm::CallInst>(End->getPrevNode());
    if (!Call || !llvm::any_of(Pred->Ops, [&](const MedOp &Op) {
          const auto At = CallAt.find(Op.Addr);
          return !Op.Dead && Op.Opcode == NdOp::CALL && Op.DoesNotReturn &&
                 At != CallAt.end() && At->second == Call;
        }))
      continue;
    TerminatedFallthrough.emplace(Scope.HandlerVA,
                                  std::make_pair(Scope.EnclosingLevel < 0
                                                     ? kNoScope
                                                     : Scope.EnclosingLevel,
                                                 static_cast<int32_t>(I)));
  }
  std::map<int, BlockPlan> Plans;
  std::map<int, std::vector<int32_t>> SharedLevels;
  for (const MedBlock &Block : Func.Blocks) {
    if (!Mapped.count(Block.Id) || Block.StartAddr >= Block.EndAddr)
      continue;
    const llvm::ArrayRef<Stretch> In =
        stretchesIn(Facts, Block.StartAddr, Block.EndAddr);
    if (In.empty())
      continue;
    BlockPlan Plan;
    std::set<va_t> Owners;
    for (const Stretch &S : In)
      Owners.insert(S.Owner);
    if (Owners.size() != 1)
      return false;
    Plan.Owner = *Owners.begin();
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode != NdOp::CALL || !Facts.NoValueCalls.count(Op.Addr))
        continue;
      const bool Finally = Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
                           FinallyRoots.count(rootOf(Op));
      if (!Finally && !Facts.LocalUnwinds.count(Op.Addr))
        continue;
      if (Plan.Special)
        return false;
      Plan.Special = &Op;
    }
    // A local unwind leaves the level it unwinds to from the next
    // instruction on; a body's call runs at the level it changes to.
    va_t Boundary = Block.EndAddr;
    if (Plan.Special) {
      Boundary = Plan.Special->Addr;
      if (Facts.LocalUnwinds.count(Plan.Special->Addr)) {
        Boundary = Block.EndAddr;
        for (const MedOp &Op : Block.Ops)
          if (Op.Addr > Plan.Special->Addr) {
            Boundary = Op.Addr;
            break;
          }
      }
      const auto Found = CallAt.find(Plan.Special->Addr);
      if (Found == CallAt.end() ||
          Found->second->getParent() != Mapped.at(Block.Id) ||
          !Found->second->getNextNode())
        return false;
      Plan.Call = Found->second;
      if (const auto It = Facts.BoundInteriorCalls.find(Plan.Special->Addr);
          It != Facts.BoundInteriorCalls.end() &&
          !BindEntry(Block, Plan, It->second))
        return false;
      if (EmittedBlocks[Block.Id] != 1)
        return false;
    }
    // Code that cannot raise runs the same under any level: a part of only
    // that takes the level it leaves at.
    auto LevelOf = [&](bool BeforeBoundary) -> std::optional<int32_t> {
      std::set<std::vector<int32_t>> Loud;
      const Stretch *Last = nullptr;
      for (const Stretch &S : In) {
        const bool Part =
            BeforeBoundary ? S.Range.Begin < Boundary : S.Range.End > Boundary;
        if (!Part)
          continue;
        Last = &S;
        if (!S.Quiet)
          Loud.insert(sourceLevels(S.Levels));
      }
      if (Loud.empty())
        return Last ? innermostCommonScope(Last->Levels, Scopes) : kNoScope;
      if (Loud.size() != 1 || Loud.begin()->size() != 1)
        return std::nullopt;
      return Loud.begin()->front();
    };
    auto Before = LevelOf(true);
    // An outlined finally takes different arguments on the normal path and
    // on unwind. Keep the normal call itself. Its argument stores can still
    // belong to the old scope, but the call runs after leaving that scope.
    if (!Before && !Plan.Owner && !Plan.Special &&
        EmittedBlocks[Block.Id] == 1) {
      for (const MedOp &Op : Block.Ops) {
        if (Op.Dead || Op.Opcode != NdOp::CALL || !Op.NumInputs ||
            !Op.Inputs[0].isConst())
          continue;
        const auto Out = Facts.OutlinedCalls.find(Op.Addr);
        if (Out == Facts.OutlinedCalls.end())
          continue;
        const auto Helper = Facts.OutlinedBodies.find(Out->second);
        const auto Site = CallAt.find(Op.Addr);
        if (Plan.Split || Helper == Facts.OutlinedBodies.end() ||
            Helper->second != Op.Inputs[0].ConstVal || Site == CallAt.end() ||
            Site->second->getParent() != Mapped.at(Block.Id))
          return false;
        Boundary = Op.Addr;
        Plan.Split = Site->second;
      }
      if (Plan.Split) {
        Before = LevelOf(true);
        if (!Before)
          return false;
      }
    }
    // A wait can end one protected stretch in the same block that
    // establishes another. Locate the unique wait in both representations
    // and permit only constant copies between it and the level change.
    if (!Before && !Plan.Owner && !Plan.Special && In.size() == 2 &&
        In.front().Levels.size() == 1 && In.back().Levels.size() == 1 &&
        EmittedBlocks[Block.Id] == 1) {
      bool SeenWait = false;
      for (const MedOp &Op : Block.Ops) {
        if (Op.Dead)
          continue;
        if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 1 &&
            Op.Inputs[0].isConst() &&
            Op.Inputs[0].ConstVal ==
                static_cast<uint64_t>(Intrinsic::X87Wait)) {
          if (SeenWait || Op.Addr >= In.back().Range.Begin)
            return false;
          SeenWait = true;
        } else if (SeenWait && Op.Addr < In.back().Range.Begin &&
                   (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
                    !Op.Inputs[0].isConst())) {
          return false;
        }
      }
      if (SeenWait) {
        for (llvm::Instruction &Inst : *Mapped.at(Block.Id))
          if (const auto *Call = llvm::dyn_cast<llvm::IntrinsicInst>(&Inst);
              Call && Call->getIntrinsicID() == llvm::Intrinsic::x86_fwait) {
            if (Plan.Split)
              return false;
            Plan.Split = Inst.getNextNode();
          }
        if (Plan.Split)
          Before = sourceLevels(In.front().Levels).front();
      }
    }
    Plan.ExitLevels = sourceLevels(In.back().Levels);
    std::vector<int32_t> Levels;
    if (!Before ||
        (!Plan.Owner && !Plan.Special && Plan.ExitLevels.size() > 1 &&
         In.front().Levels.size() > 1 &&
         llvm::all_of(In, [](const Stretch &S) { return S.Quiet; })))
      Levels = sourceLevels(In.front().Levels);
    const auto Runtime = TerminatedFallthrough.find(Plan.Owner);
    if (Runtime != TerminatedFallthrough.end() && !Plan.Special &&
        llvm::all_of(In, [&](const Stretch &S) {
          const auto Active = sourceLevels(S.Levels);
          return Active.size() == 2 &&
                 Active.front() == Runtime->second.first &&
                 Active.back() == Runtime->second.second;
        })) {
      // Only the entry ambiguity propagated unchanged through this body.
      // A different or newly established level needs its own proof.
      Plan.Level = Runtime->second.first;
      Plan.ExitLevels = {Plan.Level};
    } else if (!Before || Levels.size() > 1) {
      // Ordinary paths can share an exit while retaining different active
      // scopes. Specialize only a uniform state: changing or handler-owned
      // code needs a different proof, not a guessed common ancestor.
      // Quiet bridges carry those levels to later calls too, even though
      // their own instructions cannot raise. A quiet reset to one known
      // exit level already selects the next scope without copies.
      // Code that cannot raise runs the same under any level, as a quiet
      // reset to the exit level does in each copy.
      if (Plan.Owner || Plan.Special || Levels.size() < 2 ||
          !llvm::all_of(In,
                        [&](const Stretch &S) {
                          return S.Quiet || sourceLevels(S.Levels) == Levels;
                        }) ||
          Levels.back() >= static_cast<int32_t>(Scopes.size()))
        return false;
      SharedLevels.emplace(Block.Id, Levels);
      Plan.Level = Levels.front();
    } else {
      Plan.Level = *Before;
    }
    Plan.After =
        Plan.Split ? sourceLevels(In.back().Levels).front() : Plan.Level;
    if ((Plan.Special || Plan.Split) && Boundary < Block.EndAddr) {
      const auto After = LevelOf(false);
      if (!After)
        return false;
      Plan.After = *After;
    } else if (Plan.Special && Facts.LocalUnwinds.count(Plan.Special->Addr)) {
      // A local unwind that ends its block leaves the level it unwinds to at
      // the code it returns to, which follows it.
      const llvm::ArrayRef<Stretch> Next =
          stretchesIn(Facts, Boundary, Boundary + 1);
      if (Next.size() != 1)
        return false;
      const std::vector<int32_t> NextLevels =
          Next.front().Quiet ? std::vector<int32_t>{innermostCommonScope(
                                   Next.front().Levels, Scopes)}
                             : sourceLevels(Next.front().Levels);
      if (NextLevels.size() != 1)
        return false;
      Plan.After = NextLevels.front();
    }
    if (Plan.Level >= static_cast<int32_t>(Scopes.size()) ||
        Plan.After >= static_cast<int32_t>(Scopes.size()))
      return false;
    if (Plan.Special && Facts.LocalUnwinds.count(Plan.Special->Addr)) {
      int32_t Level = Plan.Level;
      while (Level >= 0 && Level != Plan.After) {
        Plan.UnwindScopes.push_back(static_cast<size_t>(Level));
        Level = Scopes[static_cast<size_t>(Level)].EnclosingLevel;
      }
      if (Level != Plan.After && !(Level < 0 && Plan.After < 0))
        return false;
    }
    Plans.emplace(Block.Id, Plan);
  }
  auto PlanOf = [&](int Id) -> const BlockPlan * {
    const auto It = Plans.find(Id);
    return It == Plans.end() ? nullptr : &It->second;
  };

  // The scopes, and what each needs.
  struct Region {
    size_t Index = 0;
    const RegistrationScopeRecord *Scope = nullptr;
    int Parent = -1;
    size_t Depth = 0;
    /// `__finally`: the body's blocks and the normal path's calls of it.
    std::vector<llvm::BasicBlock *> Body;
    llvm::BasicBlock *BodyEntry = nullptr;
    std::vector<int> BodyCalls;
    std::optional<uint32_t> NormalResult;
    bool ReturnsEAX = true;
    // A single closed try inside this cleanup. The table makes the two
    // handlers siblings, since the first has left its own level on entry.
    llvm::BasicBlock *NestedTry = nullptr;
    llvm::CallInst *NestedCall = nullptr;
    std::optional<size_t> NestedLevel;
    bool Closed = true;
    /// `__except`: the handler, and the filter's blocks that go.
    llvm::BasicBlock *Handler = nullptr;
    std::vector<llvm::BasicBlock *> FilterBlocks;
    va_t FilterRoot = 0;
    llvm::BasicBlock *UnwindDest = nullptr;
    std::set<llvm::BasicBlock *> Blocks;
  };
  std::vector<Region> Regions(Scopes.size());
  std::set<llvm::BasicBlock *> Funclets;
  std::set<llvm::BasicBlock *> Removed;
  std::set<va_t> ClaimedBodies;
  struct FilterPlan {
    X86RegistrationCallbackRequest Request;
    std::optional<X86RegistrationRootSeed> Stack;
    std::optional<x86_registration::SourceFilterPlan> Outline;
    std::optional<uint32_t> Constant;
    llvm::Function *Function = nullptr;
    std::vector<llvm::Value *> Captures;
  };
  std::map<va_t, FilterPlan> Filters;
  x86_registration::SourceFilterWork FilterWork;
  for (size_t K = 0; K < Scopes.size(); ++K) {
    const RegistrationScopeRecord &Scope = Scopes[K];
    Region &R = Regions[K];
    R.Index = K;
    R.Scope = &Scope;
    R.Parent = Scope.EnclosingLevel >= 0 ? Scope.EnclosingLevel : -1;
    R.Depth = scopesAt(static_cast<int32_t>(K), Scopes).size();
    const auto Root = ByStart.find(Scope.HandlerVA);
    if (Root == ByStart.end() || !Mapped.count(Root->second->Id))
      return false;
    const int RootId = Root->second->Id;
    if (Scope.IsFinally) {
      if (!ClaimedBodies.insert(Scope.HandlerVA).second)
        return false;
      std::set<int> Body;
      for (const auto &[Id, Plan] : Plans)
        if (Plan.Owner == Scope.HandlerVA)
          Body.insert(Id);
      if (!Body.count(RootId))
        return false;
      // A body may leave by a jump out of the `__finally`, as a `goto` or a
      // `return` in it compiles to: it goes on in the function itself, first
      // taking back the function's stack, at the level enclosing the scope or
      // past `__except` scopes around it, which leaving runs nothing of.  A
      // `__finally` around it would run first, by a local unwind at that
      // level.
      auto LeavesOnlyExcepts = [&](int32_t From, int32_t To) {
        int32_t Level = From;
        while (Level >= 0 && Level != To) {
          if (Scopes[static_cast<size_t>(Level)].IsFinally)
            return false;
          Level = Scopes[static_cast<size_t>(Level)].EnclosingLevel;
        }
        // Any level below zero is no scope: -1 and _except_handler4's -2.
        return Level == To || (Level < 0 && To < 0);
      };
      std::set<int> Exits;
      bool AllKnown = true;
      for (const int Id : Body) {
        const MedBlock &Block = *ById.at(Id);
        const BlockPlan &Plan = *PlanOf(Id);
        if (Plan.Special) {
          if (R.NestedCall || Facts.LocalUnwinds.count(Plan.Special->Addr) ||
              Plan.After != R.Parent)
            return false;
          if (Plan.Level != R.Parent &&
              llvm::any_of(
                  stretchesIn(Facts, Block.StartAddr, Plan.Special->Addr),
                  [](const Stretch &S) { return !S.Quiet; }))
            return false;
          R.NestedCall = Plan.Call;
        } else if (Plan.Level != R.Parent) {
          if (R.NestedTry || Plan.Level < 0 || EmittedBlocks[Id] != 1)
            return false;
          R.NestedLevel = static_cast<size_t>(Plan.Level);
          R.NestedTry = Mapped.at(Id);
        }
        for (const int Succ : Block.Succs)
          if (!Body.count(Succ)) {
            const BlockPlan *Exit = PlanOf(Succ);
            if (!Exit || Exit->Owner || Succ == RootId ||
                !LeavesOnlyExcepts(R.Parent, Exit->Level))
              return false;
            Exits.insert(Succ);
          }
        for (const int Pred : Block.Preds)
          if ((!Body.count(Pred) || Id == RootId) &&
              !(Id == RootId && TerminatedFallthrough.count(Block.StartAddr)))
            return false;
        // A normal invocation can supply the same scalar on every exit,
        // or a different word on each path through an explicit EAX return.
        // Neither fact gives a runtime invocation a result.
        for (const MedOp &Op : Block.Ops) {
          if (Op.Opcode != NdOp::RETURN)
            continue;
          if (!Facts.FinallyReturns.count(Op.Addr))
            return false;
          if (Op.Dead || Op.NumInputs != 1) {
            R.ReturnsEAX = false;
            AllKnown = false;
            continue;
          }
          const MedVar &V = Op.Inputs[0];
          R.ReturnsEAX &= V.Kind == MedVar::Reg && V.RegOff == x86reg::RAX &&
                          V.Size == sizeof(uint32_t) && V.SSAVer > 0;
          if (!V.isConst() || V.Size != sizeof(uint32_t) ||
              V.ConstVal > UINT32_MAX || V.AddressOwnerVA != InvalidVA ||
              (V.Provenance != ConstantAddressProvenance::Scalar &&
               !(V.ConstVal == 0 &&
                 V.Provenance == ConstantAddressProvenance::Unknown)) ||
              (R.NormalResult && *R.NormalResult != V.ConstVal))
            AllKnown = false;
          else
            R.NormalResult = static_cast<uint32_t>(V.ConstVal);
        }
      }
      R.Closed = Exits.empty();
      if (!AllKnown)
        R.NormalResult.reset();
      R.Body = Homes->blocksOf(Body);
      R.BodyEntry = Mapped.at(RootId);
      if (!llvm::pred_empty(R.BodyEntry) ||
          llvm::isa<llvm::PHINode>(R.BodyEntry->front()) ||
          !keepsItsValues(R.Body))
        return false;
      const std::set<llvm::BasicBlock *> Within(R.Body.begin(), R.Body.end());
      std::set<llvm::BasicBlock *> ExitBlocks;
      for (const int Id : Exits)
        ExitBlocks.insert(Mapped.at(Id));
      for (llvm::BasicBlock *Block : R.Body) {
        // Each copy of the body and the pad jump to the same exit, which so
        // takes no value from the edge.
        for (llvm::BasicBlock *Succ : llvm::successors(Block))
          if (!Within.count(Succ) && (!ExitBlocks.count(Succ) ||
                                      llvm::isa<llvm::PHINode>(Succ->front())))
            return false;
        if (Block != R.BodyEntry)
          for (llvm::BasicBlock *Pred : llvm::predecessors(Block))
            if (!Within.count(Pred))
              return false;
        if (Block->isEHPad())
          return false;
      }
      Funclets.insert(R.Body.begin(), R.Body.end());
      for (const auto &[Id, Plan] : Plans) {
        if (!Plan.Special || Facts.LocalUnwinds.count(Plan.Special->Addr) ||
            rootOf(*Plan.Special) != Scope.HandlerVA)
          continue;
        if (Body.count(Id))
          return false;
        if (!resultOnlyStored(*Plan.Call))
          return false;
        R.BodyCalls.push_back(Id);
      }
      // Every ordinary entry must be one of the calls planned above. Moving
      // the body into a pad cannot leave a call to an unrepresented helper,
      // nor can a clause represent an entry into the middle of that body.
      for (const MedBlock &Block : Func.Blocks)
        for (const MedOp &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
              Op.Inputs[0].isConst() && llvm::any_of(Body, [&](int Id) {
                const MedBlock &B = *ById.at(Id);
                return Op.Inputs[0].ConstVal >= B.StartAddr &&
                       Op.Inputs[0].ConstVal < B.EndAddr;
              })) {
            const BlockPlan *Caller = PlanOf(Block.Id);
            if (rootOf(Op) != Scope.HandlerVA || !Caller ||
                Caller->Special != &Op || Facts.LocalUnwinds.count(Op.Addr))
              return false;
          }
      continue;
    }
    const BlockPlan *HandlerPlan = PlanOf(RootId);
    if (!HandlerPlan || HandlerPlan->Owner != Scope.HandlerVA)
      return false;
    R.Handler = Mapped.at(RootId);
    if (!llvm::pred_empty(R.Handler) ||
        llvm::isa<llvm::PHINode>(R.Handler->front()))
      return false;
    const auto Filter = ByStart.find(Scope.FilterVA);
    if (Filter == ByStart.end() || !Mapped.count(Filter->second->Id))
      return false;
    std::set<int> Body;
    for (const auto &[Id, Plan] : Plans)
      if (Plan.Owner == Scope.FilterVA) {
        if (Plan.Special)
          return false;
        Body.insert(Id);
      }
    if (!Body.count(Filter->second->Id))
      return false;
    R.FilterBlocks = Homes->blocksOf(Body);
    if (!keepsItsValues(R.FilterBlocks))
      return false;
    const auto Value =
        Body.size() == 1 ? constantFilterValue(*Filter->second) : std::nullopt;
    if (Value) {
      const std::set<llvm::BasicBlock *> Within(R.FilterBlocks.begin(),
                                                R.FilterBlocks.end());
      for (llvm::BasicBlock *Block : R.FilterBlocks)
        for (llvm::BasicBlock *Pred : llvm::predecessors(Block))
          if (!Within.count(Pred))
            return false;
    }
    if (!Value || *Value != 1) {
      R.FilterRoot = Scope.FilterVA;
      auto [It, Inserted] = Filters.try_emplace(Scope.FilterVA);
      if (Inserted) {
        auto &Request = It->second.Request;
        Request.Entry = Mapped.at(Filter->second->Id);
        Request.Blocks = R.FilterBlocks;
        Request.Name = Parent.getName().str() + ".seh_filter." +
                       std::to_string(Scope.FilterVA);
        if (Value) {
          It->second.Constant = static_cast<uint32_t>(*Value);
        } else {
          if (FrameAlloca) {
            const int64_t Cell =
                int64_t(FrameEntrySPOffset) +
                registration_display::exceptionPointersSlot(Facts, Chain);
            if (Cell < 0)
              return false;
            Request.Frame.SyntheticFrame = FrameAlloca;
            Request.Frame.ExceptionPointersOffset = static_cast<uint64_t>(Cell);
          }
          // The filter starts on the dispatcher's stack. EBP can name the
          // parent, but the entry ESP and all of its spills are private to
          // this invocation, even when they fit in the parent allocation.
          for (const MedOp &Op : Filter->second->Ops) {
            using Root = MedOp::RegistrationRootKind;
            if (Op.RegistrationRoot == Root::None ||
                Op.Output.RegOff != x86reg::RSP)
              continue;
            // The display projection assigns the called filter a coordinate
            // just below the saved frame. It is a stand-in for the same ESP.
            if (Op.RegistrationRoot != Root::CallbackStackPointer &&
                (Op.RegistrationRoot != Root::RestoredStackPointer ||
                 Facts.StackFromEntry != Op.RegistrationStackOffset))
              return false;
            const auto Slot = VarAllocs.find({Op.Output.Id, Op.Output.SSAVer});
            if (It->second.Stack || Op.Addr != Scope.FilterVA ||
                !hasValidRegistrationRootShape(Op) || Op.Output.SSAVer <= 0 ||
                Slot == VarAllocs.end())
              return false;
            auto *Definition = x86_registration::rootStore(
                *Slot->second, *Request.Entry, FilterWork.Used);
            if (!Definition)
              return false;
            It->second.Stack = {Definition,
                                X86RegistrationRootKind::StackPointer};
            Request.Frame.RootSeeds = *It->second.Stack;
            Request.Frame.InferStackBounds = true;
          }
          auto Prepared = x86_registration::prepareSourceFilter(Parent, Request,
                                                                FilterWork);
          if (!Prepared) {
            llvm::consumeError(Prepared.takeError());
            return false;
          }
          It->second.Outline = std::move(*Prepared);
        }
      }
    }
    // A callback invoked by ordinary code still needs its original entry.
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
            llvm::any_of(Body, [&](int Id) {
              const auto &Part = *ById.at(Id);
              return Op.Inputs[0].ConstVal >= Part.StartAddr &&
                     Op.Inputs[0].ConstVal < Part.EndAddr;
            }))
          return false;
    Removed.insert(R.FilterBlocks.begin(), R.FilterBlocks.end());
  }
  for (const auto &[Id, Plan] : Plans)
    if (Plan.Special && Facts.LocalUnwinds.count(Plan.Special->Addr) &&
        !resultOnlyStored(*Plan.Call))
      return false;
  for (const auto &[Block, Id] : HomeOf)
    if (!Block->getTerminator())
      return false;

  // Only one straight-line protected block, followed by the normal
  // invocation of its own leaf. In particular the lexical parent of the
  // nested scope is the level already active when the outer handler runs.
  for (const Region &R : Regions) {
    if (!R.NestedTry && !R.NestedCall)
      continue;
    if (!R.NestedTry || !R.NestedCall || !R.Closed || R.NestedLevel == R.Index)
      return false;
    const Region &Child = Regions[*R.NestedLevel];
    if (!Child.Scope->IsFinally || Child.Parent != R.Parent || !Child.Closed ||
        Child.NestedCall || Child.BodyCalls.size() != 1 ||
        PlanOf(Child.BodyCalls.front())->Owner != R.Scope->HandlerVA ||
        PlanOf(Child.BodyCalls.front())->Call != R.NestedCall)
      return false;
    auto *Before = R.NestedTry->getSinglePredecessor();
    auto *After = R.NestedCall->getParent();
    if (!Before || Before->getSingleSuccessor() != R.NestedTry ||
        R.NestedTry->isEHPad() || R.NestedTry->getSingleSuccessor() != After ||
        After->getSinglePredecessor() != R.NestedTry ||
        !R.NestedTry->phis().empty() || !After->phis().empty() ||
        !llvm::is_contained(R.Body, Before) ||
        !llvm::is_contained(R.Body, After))
      return false;
    // Only markers need an exceptional edge in this stretch.
    for (const llvm::Instruction &Inst : *R.NestedTry)
      if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
          Call && med_llvm_eh::callMayUnwind(*Call))
        return false;
    for (const auto *Block : Child.Body) {
      for (const auto *Succ : llvm::successors(Block))
        if (!llvm::is_contained(Child.Body, Succ))
          return false;
      for (const auto &Inst : *Block)
        if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
            Call && med_llvm_eh::callMayUnwind(*Call))
          return false;
    }
  }

  // Before copying a shared tail, prove every entering edge's active level.
  // This is deliberately independent of layout and follows cycles as well as
  // acyclic tails. LLVM emission keeps cross-block state in parent allocas.
  std::map<int, std::vector<llvm::BasicBlock *>> SharedBlocks;
  for (llvm::BasicBlock *Block : Layout) {
    const auto Home = HomeOf.find(Block);
    if (Home != HomeOf.end() && SharedLevels.count(Home->second))
      SharedBlocks[Home->second].push_back(Block);
  }
  for (const auto &[Id, Blocks] : SharedBlocks) {
    if (!keepsItsValues(Blocks))
      return false;
    for (llvm::BasicBlock *Block : Blocks) {
      if (Block == &Parent.getEntryBlock() || Block->hasAddressTaken() ||
          !Block->phis().empty() || Block->isEHPad())
        return false;
      for (llvm::BasicBlock *Succ : llvm::successors(Block))
        if (!Succ->phis().empty())
          return false;
      for (llvm::BasicBlock *Pred : llvm::predecessors(Block)) {
        const auto Home = HomeOf.find(Pred);
        const BlockPlan *Plan =
            Home == HomeOf.end() ? nullptr : PlanOf(Home->second);
        if (!Plan || Plan->ExitLevels.empty() ||
            (Plan->ExitLevels.size() != 1 && !SharedLevels.count(Home->second)))
          return false;
        for (int32_t Level : Plan->ExitLevels)
          if (!llvm::is_contained(SharedLevels.at(Id), Level))
            return false;
      }
    }
  }

  // Charge the complete expansion before changing the parent. One large
  // cleanup called at many sites must not multiply the source IR unchecked.
  std::vector<size_t> BodySizes(Regions.size());
  for (const Region &R : Regions)
    for (const llvm::BasicBlock *Block : R.Body)
      BodySizes[R.Index] += Block->size();
  size_t Remaining = limits::backend::kMaxSourceX86SEHClonedInstructions;
  for (const Region &R : Regions)
    if (R.NestedLevel) {
      const size_t Inner = BodySizes[*R.NestedLevel];
      if (Inner > Remaining)
        return false;
      Remaining -= Inner;
      BodySizes[R.Index] += Inner + 1;
    }
  for (const auto &[Id, Blocks] : SharedBlocks) {
    size_t Size = 0;
    for (const llvm::BasicBlock *Block : Blocks)
      Size += Block->size();
    const size_t Copies = SharedLevels.at(Id).size() - 1;
    if (Size > Remaining / Copies)
      return false;
    Remaining -= Size * Copies;
  }
  auto Charge = [&](size_t Index) {
    if (BodySizes[Index] > Remaining)
      return false;
    Remaining -= BodySizes[Index];
    return true;
  };
  for (const Region &R : Regions)
    for (size_t I = 0; I < R.BodyCalls.size(); ++I) {
      if (!Charge(R.Index))
        return false;
    }
  for (const auto &[Id, Plan] : Plans)
    for (const size_t K : Plan.UnwindScopes)
      if (Regions[K].Scope->IsFinally && !Charge(K))
        return false;

  for (const auto &[Root, Filter] : Filters) {
    if (Filter.Constant)
      continue;
    const auto &Plan = *Filter.Outline;
    size_t Cost = Plan.Callback.Recipes.size() + Plan.PrivateSlots.size() +
                  2 * Plan.Initializers.size() +
                  3 * Plan.Callback.Arguments.size();
    for (const auto *Block : Filter.Request.Blocks)
      Cost += Block->size();
    if (Cost > Remaining)
      return false;
    Remaining -= Cost;
  }

  // Commit.  Nothing below refuses.
  // A word that keeps a register the runtime set to nothing is in no C
  // (markRegistrationFilterSaves).
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (!Op.PrologueSave || Op.Opcode != NdOp::STORE || Op.OriginSeq < 0 ||
          Op.Inputs[1].Kind != MedVar::Unspecified)
        continue;
      const auto It = RegistrationMemoryIR.find({Op.Addr, Op.OriginSeq});
      if (It == RegistrationMemoryIR.end() ||
          !llvm::isa<llvm::StoreInst>(It->second))
        continue;
      It->second->eraseFromParent();
      RegistrationMemoryIR.erase(It);
    }
  Homes->layOutTogether();
  // A function without synthetic storage can begin directly in its protected
  // block. New capture homes must be initialized before a try-begin invoke,
  // whose exceptional edge already uses them. Keep static allocas in entry.
  if (HomeOf.count(&Parent.getEntryBlock()) &&
      llvm::any_of(Filters, [](const auto &Entry) {
        return Entry.second.Outline && !Entry.second.Outline->Captures.empty();
      })) {
    auto *OldEntry = &Parent.getEntryBlock();
    auto *Setup = llvm::BasicBlock::Create(*Ctx, "seh.filter.captures", &Parent,
                                           OldEntry);
    auto *Branch = llvm::UncondBrInst::Create(OldEntry, Setup);
    for (auto &Instruction : llvm::make_early_inc_range(*OldEntry))
      if (llvm::isa<llvm::AllocaInst>(Instruction))
        Instruction.moveBefore(Branch->getIterator());
  }
  llvm::FunctionCallee Personality = declareRuntimeRoutine(
      PersonalityName,
      llvm::FunctionType::get(llvm::Type::getInt32Ty(*Ctx), {}, true));
  Parent.setPersonalityFn(llvm::cast<llvm::Constant>(Personality.getCallee()));
  for (auto &[Root, Filter] : Filters) {
    if (!Filter.Constant) {
      auto Outlined =
          x86_registration::commitSourceFilter(Parent, *Filter.Outline);
      Filter.Function = Outlined.Function;
      Filter.Captures = std::move(Outlined.Captures);
      continue;
    }
    llvm::IRBuilder<> Builder(*Ctx);
    Filter.Function = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt32Ty(), {Builder.getPtrTy()},
                                false),
        llvm::GlobalValue::InternalLinkage, Filter.Request.Name, Mod);
    Filter.Function->addFnAttr(LLVMSourceBody);
    Filter.Function->addFnAttr(LLVMSourceSEHFilter);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(*Ctx, "entry", Filter.Function));
    Builder.CreateRet(Builder.getInt32(*Filter.Constant));
  }

  // Make all variants before redirecting any edge, so loops and shared
  // successors select the same level throughout. The original is one variant.
  std::map<llvm::BasicBlock *, std::map<int32_t, llvm::BasicBlock *>> Variants;
  for (const auto &[Id, Blocks] : SharedBlocks) {
    const auto &Levels = SharedLevels.at(Id);
    for (llvm::BasicBlock *Block : Blocks)
      Variants[Block][Levels.front()] = Block;
    for (int32_t Level : llvm::drop_begin(Levels)) {
      llvm::ValueToValueMapTy Copies;
      llvm::SmallVector<llvm::BasicBlock *, 8> Cloned;
      for (llvm::BasicBlock *Block : Blocks) {
        auto *Copy = llvm::CloneBasicBlock(
            Block, Copies, ".seh.level." + std::to_string(Level), &Parent);
        Copy->moveAfter(Block);
        Copies[Block] = Copy;
        Variants[Block][Level] = Copy;
        Cloned.push_back(Copy);
      }
      llvm::remapInstructionsInBlocks(Cloned, Copies);
      for (llvm::BasicBlock *Copy : Cloned)
        for (llvm::Instruction &Inst : *Copy)
          Inst.setMetadata(language_eh_md::InternalSourceCallAttachment,
                           nullptr);
    }
  }
  for (llvm::BasicBlock *Block : Layout) {
    const auto Home = HomeOf.find(Block);
    const BlockPlan *Plan =
        Home == HomeOf.end() ? nullptr : PlanOf(Home->second);
    if (!Plan)
      continue;
    // Read the original targets before redirecting the original variant.
    llvm::SmallVector<llvm::BasicBlock *, 4> Targets(llvm::successors(Block));
    auto Redirect = [&](llvm::BasicBlock *From, int32_t Level) {
      for (size_t I = 0; I < Targets.size(); ++I)
        if (const auto It = Variants.find(Targets[I]); It != Variants.end())
          From->getTerminator()->setSuccessor(I, It->second.at(Level));
    };
    if (const auto It = Variants.find(Block); It != Variants.end()) {
      for (const auto &[Level, Copy] : It->second)
        Redirect(Copy, Level);
    } else if (Plan->ExitLevels.size() == 1) {
      Redirect(Block, Plan->ExitLevels.front());
    }
  }

  const std::set<llvm::BasicBlock *> RemovedSet(Removed.begin(), Removed.end());
  std::map<llvm::BasicBlock *, int32_t> LevelOfBlock;
  for (llvm::BasicBlock *Block : Layout) {
    const auto Home = HomeOf.find(Block);
    if (Home == HomeOf.end() || Funclets.count(Block) ||
        RemovedSet.count(Block))
      continue;
    if (const auto It = Variants.find(Block); It != Variants.end()) {
      for (const auto &[Level, Copy] : It->second)
        LevelOfBlock[Copy] = Level;
    } else if (const BlockPlan *Plan = PlanOf(Home->second))
      LevelOfBlock[Block] =
          PHICopyEdges.count(Block) ? Plan->After : Plan->Level;
  }

  for (const auto &[Id, Plan] : Plans)
    if (Plan.Split) {
      auto *Tail = Mapped.at(Id)->splitBasicBlock(Plan.Split->getIterator(),
                                                  "seh.after.scope");
      LevelOfBlock[Tail] = Plan.After;
    }

  // Ordinary calls and explicit local unwinds execute their own copies. The
  // writer's finally guard runs the pad only on an exception: a normal C goto
  // cannot stand in for the runtime's local unwind.
  auto CopyBody = [&](const Region &R, llvm::BasicBlock *Next, int32_t Level,
                      llvm::StringRef Suffix,
                      llvm::CallInst *NormalCall = nullptr,
                      Region *Owner = nullptr,
                      const BlockPlan *Binding = nullptr) {
    llvm::ValueToValueMapTy Copies;
    llvm::SmallVector<llvm::BasicBlock *, 8> Cloned;
    for (llvm::BasicBlock *Block : R.Body) {
      llvm::BasicBlock *Copy =
          llvm::CloneBasicBlock(Block, Copies, Suffix, &Parent);
      Copy->moveBefore(Next);
      Copies[Block] = Copy;
      Cloned.push_back(Copy);
      if (Owner)
        Owner->Body.push_back(Copy);
      else
        LevelOfBlock[Copy] =
            Block == R.NestedTry ? static_cast<int32_t>(*R.NestedLevel) : Level;
    }
    llvm::remapInstructionsInBlocks(Cloned, Copies);
    if (Binding && Binding->SkippedLoad) {
      auto *Load = llvm::cast<llvm::LoadInst>(Copies[Binding->SkippedLoad]);
      Load->setOperand(llvm::LoadInst::getPointerOperandIndex(),
                       Binding->CallerWord);
    }
    // The normal call's users are stores in its freshly split continuation.
    // Only returns in this copy enter it. Take the actual cloned word before
    // replaceReturn drops the computations used only by the old terminator.
    if (NormalCall && R.ReturnsEAX && !NormalCall->use_empty() &&
        NormalCall->getType()->isIntegerTy(32)) {
      llvm::SmallVector<llvm::ReturnInst *> Returns;
      for (auto *Copy : Cloned)
        if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Copy->getTerminator()))
          Returns.push_back(Ret);
      if (!Returns.empty() && llvm::all_of(Returns, [&](auto *Ret) {
            auto *Value = Ret->getReturnValue();
            return Value && Value->getType() == NormalCall->getType() &&
                   !llvm::isa<llvm::UndefValue>(Value);
          })) {
        llvm::Value *Result = Returns.front()->getReturnValue();
        if (Returns.size() > 1) {
          auto *Join =
              llvm::PHINode::Create(NormalCall->getType(), Returns.size(),
                                    "finally.result", Next->begin());
          for (auto *Ret : Returns)
            Join->addIncoming(Ret->getReturnValue(), Ret->getParent());
          Result = Join;
        }
        NormalCall->replaceAllUsesWith(Result);
      }
    }
    for (llvm::BasicBlock *Copy : Cloned)
      for (llvm::Instruction &Inst : llvm::make_early_inc_range(*Copy)) {
        Inst.setMetadata(language_eh_md::InternalSourceCallAttachment, nullptr);
        if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(&Inst))
          replaceReturn(*Ret, llvm::UncondBrInst::Create(Next));
      }
    return llvm::cast<llvm::BasicBlock>(Copies[R.BodyEntry]);
  };
  auto ReplaceCall = [&](llvm::CallInst &Call, llvm::BasicBlock *First) {
    llvm::BasicBlock *Site = Call.getParent();
    Site->getTerminator()->eraseFromParent();
    eraseNoValueCall(Call, CallSiteAddrs);
    llvm::UncondBrInst::Create(First, Site);
  };
  auto InlineNormal = [&](const Region &R, const BlockPlan &Plan,
                          Region *Owner) {
    llvm::CallInst *Call = Plan.Call;
    llvm::BasicBlock *Site = Call->getParent();
    llvm::BasicBlock *After = Site->splitBasicBlock(
        Call->getNextNode(), Site->getName() + ".finally.after");
    if (Owner)
      Owner->Body.push_back(After);
    else
      LevelOfBlock[After] = Plan.After;
    if (R.NormalResult && Call->getType()->isIntegerTy(32))
      Call->replaceAllUsesWith(
          llvm::ConstantInt::get(Call->getType(), *R.NormalResult));
    ReplaceCall(*Call,
                CopyBody(R, After, Plan.After, ".normal", Call, Owner, &Plan));
  };
  // The outer handler executes a copy of the child on a normal exit from
  // its inner try. Expand it before making any copy of the outer handler.
  for (Region &R : Regions)
    if (R.NestedLevel) {
      auto &Child = Regions[*R.NestedLevel];
      InlineNormal(Child, *PlanOf(Child.BodyCalls.front()), &R);
      Child.BodyCalls.clear();
    }
  for (Region &R : Regions)
    for (const int Id : R.BodyCalls)
      InlineNormal(R, *PlanOf(Id), nullptr);
  for (const auto &[Id, Plan] : Plans) {
    if (!Plan.Special || !Facts.LocalUnwinds.count(Plan.Special->Addr))
      continue;
    llvm::CallInst *Call = Plan.Call;
    llvm::BasicBlock *Site = Call->getParent();
    llvm::BasicBlock *After = Site->splitBasicBlock(
        Call->getNextNode(), Site->getName() + ".unwound");
    LevelOfBlock[After] = Plan.After;
    llvm::BasicBlock *Next = After;
    for (const size_t K : llvm::reverse(Plan.UnwindScopes))
      if (Regions[K].Scope->IsFinally)
        Next = CopyBody(Regions[K], Next, Scopes[K].EnclosingLevel,
                        ".local_unwind");
    ReplaceCall(*Call, Next);
  }

  for (llvm::BasicBlock *Block : Removed) {
    for (auto &Instruction : *Block)
      if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&Instruction))
        CallSiteAddrs.erase(Call);
    Block->dropAllReferences();
  }
  for (llvm::BasicBlock *Block : Removed) {
    LevelOfBlock.erase(Block);
    Block->eraseFromParent();
  }

  llvm::Function *TryBegin = llvm::Intrinsic::getOrInsertDeclaration(
      Mod, llvm::Intrinsic::seh_try_begin);
  llvm::Function *TryEnd = llvm::Intrinsic::getOrInsertDeclaration(
      Mod, llvm::Intrinsic::seh_try_end);
  // The pads, outer scopes first so an inner one unwinds to its parent's.
  std::vector<size_t> Order(Regions.size());
  for (size_t K = 0; K < Order.size(); ++K)
    Order[K] = K;
  llvm::stable_sort(Order, [&](size_t A, size_t B) {
    return Regions[A].Depth < Regions[B].Depth;
  });
  auto *TokenNone = llvm::ConstantTokenNone::get(*Ctx);
  auto *PtrTy = llvm::PointerType::get(*Ctx, 0);
  auto ToInvoke = [&](llvm::CallInst *Call, llvm::BasicBlock *Unwind) {
    llvm::BasicBlock *Block = Call->getParent();
    llvm::BasicBlock *Next = Block->splitBasicBlock(
        Call->getNextNode(), Block->getName() + ".seh.cont");
    if (const auto Level = LevelOfBlock.find(Block);
        Level != LevelOfBlock.end())
      LevelOfBlock[Next] = Level->second;
    llvm::SmallVector<llvm::Value *, 8> Args;
    for (llvm::Use &Arg : Call->args())
      Args.push_back(Arg.get());
    llvm::SmallVector<llvm::OperandBundleDef, 2> Bundles;
    Call->getOperandBundlesAsDefs(Bundles);
    llvm::Instruction *Branch = Block->getTerminator();
    auto *Invoke = llvm::InvokeInst::Create(
        Call->getFunctionType(), Call->getCalledOperand(), Next, Unwind, Args,
        Bundles, Call->getName(), Branch->getIterator());
    Invoke->setCallingConv(Call->getCallingConv());
    Invoke->setAttributes(Call->getAttributes());
    Invoke->setDebugLoc(Call->getDebugLoc());
    Invoke->copyMetadata(*Call);
    Call->replaceAllUsesWith(Invoke);
    CallSiteAddrs.erase(Call);
    Call->eraseFromParent();
    Branch->eraseFromParent();
  };
  // The calls of \p Blocks that may unwind, in layout order.
  auto CallsIn = [&](llvm::ArrayRef<llvm::BasicBlock *> Blocks) {
    std::vector<llvm::CallInst *> Calls;
    for (llvm::BasicBlock *Block : Blocks)
      for (llvm::Instruction &Inst : *Block)
        if (auto *Call = llvm::dyn_cast<llvm::CallInst>(&Inst);
            Call && med_llvm_eh::callMayUnwind(*Call) && Call->getNextNode())
          Calls.push_back(Call);
    return Calls;
  };
  for (const size_t K : Order) {
    Region &R = Regions[K];
    llvm::BasicBlock *ParentDest =
        R.Parent >= 0 ? Regions[static_cast<size_t>(R.Parent)].UnwindDest
                      : nullptr;
    const std::string Suffix = std::to_string(K);
    if (R.Scope->IsFinally) {
      auto *PadBB = llvm::BasicBlock::Create(
          *Ctx, "seh.finally.dispatch." + Suffix, &Parent);
      llvm::IRBuilder<> B(PadBB);
      llvm::CleanupPadInst *Pad =
          B.CreateCleanupPad(TokenNone, {}, "seh.finally.pad");
      B.CreateBr(R.BodyEntry);
      if (R.NestedLevel) {
        // The same try in a normal copy runs in the parent function. Here
        // it is inside a cleanup, so it needs a distinct child pad token.
        Region &Child = Regions[*R.NestedLevel];
        auto *Dispatch = llvm::BasicBlock::Create(
            *Ctx, "seh.finally.inner." + Suffix, &Parent);
        llvm::IRBuilder<> Nested(Dispatch);
        auto *Inner = Nested.CreateCleanupPad(Pad, {}, "seh.inner.pad");
        llvm::ValueToValueMapTy Copies;
        llvm::SmallVector<llvm::BasicBlock *, 4> Cloned;
        for (auto *Block : Child.Body) {
          auto *Copy = llvm::CloneBasicBlock(Block, Copies, ".nested", &Parent);
          Copies[Block] = Copy;
          Cloned.push_back(Copy);
        }
        llvm::remapInstructionsInBlocks(Cloned, Copies);
        Nested.CreateBr(llvm::cast<llvm::BasicBlock>(Copies[Child.BodyEntry]));
        for (auto *Copy : Cloned) {
          auto *Term = Copy->getTerminator();
          if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Term))
            replaceReturn(*Ret,
                          llvm::CleanupReturnInst::Create(Inner, ParentDest));
          else if (auto *Ret = llvm::dyn_cast<llvm::CleanupReturnInst>(Term))
            Ret->setCleanupPad(Inner);
        }
        auto Mark = [&](llvm::BasicBlock *Block, llvm::Function *Marker) {
          auto *Next = Block->getSingleSuccessor();
          Block->getTerminator()->eraseFromParent();
          llvm::IRBuilder<>(Block).CreateInvoke(Marker, Next, Dispatch);
        };
        Mark(R.NestedTry->getSinglePredecessor(), TryBegin);
        Mark(R.NestedTry, TryEnd);
        med_llvm_eh::makeGuardedAccessesVolatile(
            {R.NestedTry}, FrameAlloca, med_llvm_eh::FrameReaders::Callbacks);
      }
      // The funclet follows its pad, past the function's own code.
      for (llvm::BasicBlock *Block : R.Body)
        Block->moveAfter(&Parent.back());
      std::vector<llvm::ReturnInst *> Returns;
      for (llvm::BasicBlock *Block : R.Body)
        if (auto *Ret =
                llvm::dyn_cast<llvm::ReturnInst>(Block->getTerminator()))
          Returns.push_back(Ret);
      for (llvm::ReturnInst *Ret : Returns)
        replaceReturn(*Ret, llvm::CleanupReturnInst::Create(Pad, ParentDest));
      // What the body calls unwinds where the pad does.
      if (ParentDest)
        for (llvm::CallInst *Call : CallsIn(R.Body))
          ToInvoke(Call, ParentDest);
      R.UnwindDest = PadBB;
      continue;
    }
    auto *Dispatch =
        llvm::BasicBlock::Create(*Ctx, "seh.catch.dispatch." + Suffix, &Parent);
    llvm::IRBuilder<> DB(Dispatch);
    auto *Switch =
        DB.CreateCatchSwitch(TokenNone, ParentDest, 1, "seh.catch.switch");
    auto *PadBB =
        llvm::BasicBlock::Create(*Ctx, "seh.catch.pad." + Suffix, &Parent);
    Switch->addHandler(PadBB);
    llvm::IRBuilder<> PB(PadBB);
    llvm::SmallVector<llvm::Value *, 4> Arguments;
    if (R.FilterRoot) {
      const auto &Filter = Filters.at(R.FilterRoot);
      Arguments.push_back(Filter.Function);
      Arguments.append(Filter.Captures.begin(), Filter.Captures.end());
    } else {
      Arguments.push_back(llvm::ConstantPointerNull::get(PtrTy));
    }
    llvm::CatchPadInst *Pad =
        PB.CreateCatchPad(Switch, Arguments, "seh.catch.pad.token");
    PB.CreateCatchRet(Pad, R.Handler);
    R.UnwindDest = Dispatch;
  }

  // Each call runs under the scope of its level.
  uint64_t Protected = 0;
  {
    std::vector<llvm::BasicBlock *> Guarded;
    for (llvm::BasicBlock &Block : Parent)
      if (const auto Level = LevelOfBlock.find(&Block);
          Level != LevelOfBlock.end() && Level->second >= 0)
        Guarded.push_back(&Block);
    for (llvm::CallInst *Call : CallsIn(Guarded)) {
      const int32_t Level = LevelOfBlock.at(Call->getParent());
      ToInvoke(Call, Regions[static_cast<size_t>(Level)].UnwindDest);
      ++Protected;
    }
  }

  // Each scope's blocks, bracketed as emitNativeSEH brackets a range.
  for (const auto &[Block, Level] : LevelOfBlock)
    for (const int32_t Index : scopesAt(Level, Scopes))
      Regions[static_cast<size_t>(Index)].Blocks.insert(Block);
  // Any instruction of a `__try` can raise, not only its calls, and a handler
  // sees the frame as the fault left it, while the IR draws an edge into one
  // only from the scope's markers: its accesses become volatile, as
  // emitNativeSEH makes those of a protected range.
  {
    std::set<llvm::BasicBlock *> Protected;
    for (const Region &R : Regions)
      Protected.insert(R.Blocks.begin(), R.Blocks.end());
    med_llvm_eh::makeGuardedAccessesVolatile(
        Protected, FrameAlloca, med_llvm_eh::FrameReaders::Callbacks);
  }
  auto IsNormalSuccessor = [](llvm::Instruction *Term, unsigned Index) {
    if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term))
      return Index == 0 && Invoke->getNormalDest();
    return !llvm::isa<llvm::CatchSwitchInst, llvm::CleanupReturnInst>(Term);
  };
  llvm::DenseMap<const llvm::BasicBlock *, size_t> LayoutIndex;
  for (const llvm::BasicBlock &BB : Parent)
    LayoutIndex.try_emplace(&BB, LayoutIndex.size());
  // A `__finally` body runs inside the scopes around its own: a jump out of
  // it to code of those scopes goes on inside them, entering none.
  std::map<const llvm::BasicBlock *, size_t> FuncletOf;
  for (const Region &R : Regions)
    if (R.Scope->IsFinally)
      for (const llvm::BasicBlock *Block : R.Body)
        FuncletOf.emplace(Block, R.Index);
  auto FuncletWithin = [&](const llvm::BasicBlock *Block, size_t K) {
    const auto It = FuncletOf.find(Block);
    if (It == FuncletOf.end())
      return false;
    for (int P = Regions[It->second].Parent; P >= 0;
         P = Regions[static_cast<size_t>(P)].Parent)
      if (static_cast<size_t>(P) == K)
        return true;
    return false;
  };
  for (const size_t K : Order) {
    Region &R = Regions[K];
    if (R.Blocks.empty())
      continue;
    llvm::SmallVector<llvm::BasicBlock *, 16> Blocks(R.Blocks.begin(),
                                                     R.Blocks.end());
    llvm::sort(Blocks,
               [&](const llvm::BasicBlock *A, const llvm::BasicBlock *B) {
                 return LayoutIndex.lookup(A) < LayoutIndex.lookup(B);
               });
    auto InParents = [&](llvm::BasicBlock *Marker) {
      for (int P = R.Parent; P >= 0; P = Regions[static_cast<size_t>(P)].Parent)
        Regions[static_cast<size_t>(P)].Blocks.insert(Marker);
    };
    struct Edge {
      llvm::Instruction *Term;
      llvm::BasicBlock *Target;
      unsigned Index;
    };
    unsigned Boundary = 0;
    llvm::BasicBlock *FunctionEntry = &Parent.getEntryBlock();
    llvm::SmallVector<Edge, 8> Entries;
    bool EntersAtStart = false;
    for (llvm::BasicBlock *Target : Blocks) {
      bool HasNormalPred = false;
      for (llvm::BasicBlock *Pred : llvm::predecessors(Target)) {
        llvm::Instruction *Term = Pred->getTerminator();
        for (unsigned I = 0; I < Term->getNumSuccessors(); ++I) {
          if (Term->getSuccessor(I) != Target || !IsNormalSuccessor(Term, I))
            continue;
          HasNormalPred = true;
          if (!R.Blocks.count(Pred) && !FuncletWithin(Pred, K))
            Entries.push_back({Term, Target, I});
        }
      }
      EntersAtStart |= Target == FunctionEntry && !HasNormalPred;
    }
    for (const Edge &E : Entries) {
      auto *BeginBB =
          llvm::BasicBlock::Create(*Ctx,
                                   "seh.try.begin." + std::to_string(K) + "." +
                                       std::to_string(Boundary++),
                                   &Parent, E.Target);
      E.Term->setSuccessor(E.Index, BeginBB);
      llvm::IRBuilder<>(BeginBB).CreateInvoke(TryBegin, E.Target, R.UnwindDest);
      InParents(BeginBB);
    }
    if (EntersAtStart) {
      llvm::BasicBlock *OldEntry = &Parent.getEntryBlock();
      auto *BeginBB =
          llvm::BasicBlock::Create(*Ctx,
                                   "seh.try.begin." + std::to_string(K) + "." +
                                       std::to_string(Boundary++),
                                   &Parent, OldEntry);
      llvm::IRBuilder<>(BeginBB).CreateInvoke(TryBegin, OldEntry, R.UnwindDest);
      InParents(BeginBB);
    }
    llvm::SmallVector<Edge, 8> Exits;
    llvm::SmallVector<llvm::ReturnInst *, 4> Returns;
    for (llvm::BasicBlock *From : Blocks) {
      llvm::Instruction *Term = From->getTerminator();
      if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Term)) {
        Returns.push_back(Ret);
        continue;
      }
      for (unsigned I = 0; I < Term->getNumSuccessors(); ++I)
        if (IsNormalSuccessor(Term, I) &&
            !R.Blocks.count(Term->getSuccessor(I)))
          Exits.push_back({Term, Term->getSuccessor(I), I});
    }
    for (const Edge &E : Exits) {
      auto *EndBB = llvm::BasicBlock::Create(
          *Ctx,
          "seh.try.end." + std::to_string(K) + "." + std::to_string(Boundary++),
          &Parent, E.Target);
      E.Term->setSuccessor(E.Index, EndBB);
      llvm::IRBuilder<>(EndBB).CreateInvoke(TryEnd, E.Target, R.UnwindDest);
      InParents(EndBB);
    }
    for (llvm::ReturnInst *Ret : Returns) {
      llvm::BasicBlock *From = Ret->getParent();
      auto *EndBB =
          llvm::BasicBlock::Create(*Ctx,
                                   "seh.try.end." + std::to_string(K) +
                                       ".ret." + std::to_string(Boundary++),
                                   &Parent);
      auto *RetBB = llvm::BasicBlock::Create(
          *Ctx, "seh.try.ret." + std::to_string(K), &Parent);
      llvm::Value *Value = Ret->getReturnValue();
      Ret->eraseFromParent();
      llvm::IRBuilder<>(From).CreateBr(EndBB);
      llvm::IRBuilder<>(EndBB).CreateInvoke(TryEnd, RetBB, R.UnwindDest);
      llvm::IRBuilder<> RB(RetBB);
      if (Value)
        RB.CreateRet(Value);
      else
        RB.CreateRetVoid();
      InParents(EndBB);
    }
  }

  // Only a completed source __try takes ownership of these saves. Preserve
  // an incomplete group, including a store made volatile by a protected range.
  if (SourceSaves.size() == registration_display::EH3SaveWords &&
      llvm::all_of(SourceSaves, [&](const auto &Save) {
        llvm::Value *V = Save.second;
        auto *Store = llvm::dyn_cast_or_null<llvm::StoreInst>(V);
        return Store && Store->getFunction() == &Parent && Store->isSimple() &&
               !RegistrationIncomingIR.count(Save.first);
      }))
    for (const auto &[Key, Handle] : SourceSaves) {
      llvm::Value *V = Handle;
      RegistrationMemoryIR.erase(Key);
      llvm::cast<llvm::StoreInst>(V)->eraseFromParent();
    }

  // Only a surviving ordinary call takes the place of its physical
  // argument writes. A protected, moved or partially rewritten group
  // keeps every remaining store.
  for (const auto &[Site, Out] : Facts.PrivateStackCalls) {
    const auto It = Consumers.find(Site.first);
    if (It == Consumers.end())
      continue;
    llvm::Value *V = It->second;
    auto *Call = llvm::dyn_cast_or_null<llvm::CallInst>(V);
    if (!Call || Call->getFunction() != &Parent ||
        Call->arg_size() != Out.Stores.size())
      continue;
    std::set<llvm::StoreInst *> Seen;
    if (llvm::all_of(Out.Stores, [&](const Origin &Key) {
          llvm::Value *Value = Arguments.at(Key);
          auto *Store = llvm::dyn_cast_or_null<llvm::StoreInst>(Value);
          return Store && Seen.insert(Store).second && Store->isSimple() &&
                 Store->getParent() == Call->getParent() &&
                 Store->comesBefore(Call) && !RegistrationIncomingIR.count(Key);
        }))
      for (const auto &Key : Out.Stores) {
        llvm::Value *Value = Arguments.at(Key);
        RegistrationMemoryIR.erase(Key);
        llvm::cast<llvm::StoreInst>(Value)->eraseFromParent();
      }
  }

  // Installing and removing the registration record is what `__try` says.
  for (llvm::BasicBlock &Block : Parent)
    for (llvm::Instruction &Inst : llvm::make_early_inc_range(Block))
      if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst);
          Store && isLLVMX86FSAddressSpace(Store->getPointerAddressSpace()) &&
          llvm::PatternMatch::match(Store->getPointerOperand(),
                                    llvm::PatternMatch::m_Zero())) {
        llvm::Value *Value = Store->getValueOperand();
        Store->eraseFromParent();
        llvm::RecursivelyDeleteTriviallyDeadInstructions(Value);
      }

  if (AsyncFlagState == med_llvm_eh::I32ModuleFlagState::Absent)
    Mod->addModuleFlag(llvm::Module::Warning, "eh-asynch", 1);
  exception_rewrite::setContract(
      Parent, exception_rewrite::SourceState::Complete,
      exception_rewrite::LoweringState::Complete, Protected, Protected,
      /*SkippedPads=*/0);
  return true;
}

} // namespace neverd
