//===- LLVMCDeadStoreAnalysis.cpp - Dead frame-store analysis ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Dead frame-store analysis for the LLVM-route C emitter.  Identifies
/// byte-array allocas whose stored values are never loaded.
///
//===----------------------------------------------------------------------===//

#include "LLVMCFrameAliases.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/c/pass/LLVMC/LLVMCPasses.h"
#include "neverd/ir/Limits.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

namespace {

using namespace llvmc;

bool isZeroSpillValue(const llvm::Value *V) {
  std::set<const llvm::Value *> Seen;
  std::function<bool(const llvm::Value *)> Rec =
      [&](const llvm::Value *Cur) -> bool {
    if (!Cur || !Seen.insert(Cur).second)
      return false;
    if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Cur))
      return CI->isZero();
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Cur))
      return Rec(Cast->getOperand(0));
    if (const auto *Fr = llvm::dyn_cast<llvm::FreezeInst>(Cur))
      return Rec(Fr->getOperand(0));
    const auto *LI = llvm::dyn_cast<llvm::LoadInst>(Cur);
    if (!LI)
      return false;
    const llvm::AllocaInst *Slot = asAlloca(LI->getPointerOperand());
    if (!Slot || isSyntheticFrameAlloca(Slot))
      return false;
    bool Any = false;
    for (const llvm::User *U : Slot->users()) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(U);
      if (!SI || asAlloca(SI->getPointerOperand()) != Slot)
        continue;
      const llvm::Value *Stored = SI->getValueOperand();
      if (const auto *Src = llvm::dyn_cast<llvm::LoadInst>(Stored))
        if (asAlloca(Src->getPointerOperand()) == Slot)
          continue;
      if (!Rec(Stored))
        return false;
      Any = true;
    }
    return Any;
  };
  return Rec(V);
}

using FrameAccesses = llvm::DenseMap<const llvm::Instruction *, int64_t>;

// An ABI can sign-extend a pointer in a wider argument register (MIPS
// n32). Only a known byte operation observes that argument as a pointer.
// Keep all bits for integer uses and never undo a loss of address bits.
const llvm::Value *borrowAddress(const llvm::Value *V,
                                 const llvm::DataLayout &DL) {
  if (const auto *Ext = llvm::dyn_cast<llvm::SExtInst>(V);
      Ext && Ext->getSrcTy()->isIntegerTy(DL.getPointerSizeInBits()))
    return Ext->getOperand(0);
  return V;
}

// A source-only proof for a private frame read as base + byte counter +
// constant. Keep indexed reads separate from exact slots; an indexed store
// must never serve as evidence of a complete overwrite.
struct IndexedFrameReads {
  const llvm::PHINode *Counter = nullptr;
  llvm::SmallPtrSet<const llvm::Instruction *, 8> Indexed;
};

/// Follow every use of a private frame, including the copies of its cleanup
/// on normal and exceptional paths. Raw LLVM C can carry ESP in i64 and
/// truncate it back to i32, but may never lose a pointer bit. Reject any
/// escape or unaccounted-for use.
bool privateFrameAccesses(
    const llvm::AllocaInst &Frame, FrameAccesses &Accesses, size_t &Work,
    const llvm::SmallPtrSetImpl<const llvm::Use *> *Borrows = nullptr,
    IndexedFrameReads *Reads = nullptr) {
  const auto &DL = Frame.getDataLayout();
  const auto Bytes = Frame.getAllocationSize(DL);
  if (!Frame.isStaticAlloca() || Frame.getAddressSpace() || !Bytes ||
      Bytes->isScalable() || !llvm::isInt<32>(Bytes->getFixedValue()))
    return false;
  const int64_t Size = Bytes->getFixedValue();
  struct Address {
    const llvm::Value *Base;
    int64_t Offset;
    const llvm::Value *Index;
  };
  llvm::SmallVector<Address> Pending{{&Frame, 0, nullptr}};
  while (!Pending.empty()) {
    const auto [Base, Offset, Index] = Pending.pop_back_val();
    for (const auto &Use : Base->uses()) {
      if (!Work)
        return false;
      --Work;
      if (Borrows && Borrows->contains(&Use))
        continue;
      const auto *I = llvm::dyn_cast<llvm::Instruction>(Use.getUser());
      if (!I)
        return false;
      if (llvm::isa<llvm::LoadInst, llvm::StoreInst>(I)) {
        if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(I)) {
          if (Store->getValueOperand() == Base)
            return false;
          if (Index)
            continue;
        } else if (Index) {
          const auto *Phi = llvm::dyn_cast<llvm::PHINode>(Index);
          if (!Phi || (Reads->Counter && Reads->Counter != Phi))
            return false;
          Reads->Counter = Phi;
          Reads->Indexed.insert(I);
        }
        const auto Width = DL.getTypeStoreSize(llvm::getLoadStoreType(I));
        if (Width.isScalable() ||
            Width.getFixedValue() > uint64_t(Size - Offset))
          return false;
        Accesses.try_emplace(I, Offset);
        continue;
      }
      int64_t Next = Offset;
      const llvm::Value *NextIndex = Index;
      if (const auto *GEP = llvm::dyn_cast<llvm::GetElementPtrInst>(I)) {
        llvm::APInt Delta(DL.getIndexSizeInBits(GEP->getPointerAddressSpace()),
                          0);
        if (!GEP->accumulateConstantOffset(DL, Delta) ||
            !Delta.isSignedIntN(32))
          return false;
        Next += Delta.getSExtValue();
      } else if (Borrows && borrowAddress(I, DL) != I) {
        // A terminal argument conversion, not general address arithmetic.
        for (const auto &Arg : I->uses()) {
          if (!Work || !Borrows->contains(&Arg))
            return false;
          --Work;
        }
        continue;
      } else if (llvm::isa<llvm::PtrToIntInst, llvm::TruncInst, llvm::ZExtInst>(
                     I)) {
        if (I->getType()->getIntegerBitWidth() < DL.getPointerSizeInBits())
          return false;
      } else if (llvm::isa<llvm::IntToPtrInst>(I)) {
        if (I->getType()->getPointerAddressSpace())
          return false;
      } else if (I->getOpcode() == llvm::Instruction::Add ||
                 I->getOpcode() == llvm::Instruction::Sub) {
        const auto *Delta = llvm::dyn_cast<llvm::ConstantInt>(I->getOperand(1));
        if (Delta && Delta->getValue().isSignedIntN(32)) {
          Next += I->getOpcode() == llvm::Instruction::Add
                      ? Delta->getSExtValue()
                      : -Delta->getSExtValue();
        } else if (Reads && I->getOpcode() == llvm::Instruction::Add &&
                   I->getType()->isIntegerTy(32) && Use.getOperandNo() == 0) {
          // A second variable term is only admissible for a destination
          // that is never read or used as a value.
          NextIndex = Index ? I : I->getOperand(1);
        } else {
          return false;
        }
      } else {
        return false;
      }
      if (Next < 0 || Next > Size)
        return false;
      Pending.push_back({I, Next, NextIndex});
    }
  }
  return true;
}

/// Start after the store, not at block entry. A back edge may still reach
/// an earlier read. Stop a path only at a write covering the whole word.
bool unreadBeforeOverwrite(const llvm::StoreInst &Seed, int64_t Offset,
                           const FrameAccesses &Accesses, size_t &Work) {
  const auto &DL = Seed.getDataLayout();
  const uint64_t Width = DL.getTypeStoreSize(Seed.getValueOperand()->getType());
  llvm::SmallVector<const llvm::Instruction *> Pending{Seed.getNextNode()};
  llvm::SmallPtrSet<const llvm::BasicBlock *, 8> Seen;
  while (!Pending.empty()) {
    for (const auto *I = Pending.pop_back_val(); I; I = I->getNextNode()) {
      if (!Work)
        return false;
      --Work;
      if (auto It = Accesses.find(I); It != Accesses.end()) {
        const int64_t At = It->second;
        const uint64_t Bytes = DL.getTypeStoreSize(llvm::getLoadStoreType(I));
        if (llvm::isa<llvm::LoadInst>(I)) {
          if (frameRangesOverlap(At, Bytes, Offset, Width))
            return false;
        } else if (At <= Offset && Bytes >= uint64_t(Offset - At) + Width) {
          // Only whole-byte integer writes prove coverage. An aggregate's
          // storage extent also includes the gaps between its members.
          auto *Type = llvm::getLoadStoreType(I);
          if (Type->isIntegerTy() && DL.typeSizeEqualsStoreSize(Type))
            break;
        }
      }
      if (I->isTerminator())
        for (auto *Next : llvm::successors(I->getParent())) {
          if (!Work)
            return false;
          --Work;
          if (Seen.insert(Next).second)
            Pending.push_back(&Next->front());
        }
    }
  }
  return true;
}

bool isEntrySpill(const llvm::StoreInst &Store) {
  const auto *Call = llvm::dyn_cast<llvm::CallInst>(Store.getValueOperand());
  return Call && Call->arg_empty() && Store.isSimple() &&
         !Store.hasMetadata() && Call->doesNotThrow() && Call->willReturn() &&
         Call->doesNotAccessMemory() && llvm_source_unknown::isValue(Call) &&
         Call->getParent() == &Store.getFunction()->getEntryBlock();
}

// Partial unrolling can leave reads of saved registers behind mutually
// exclusive exit tests. Walk the actual CFG with one exact counter value
// per visit, following both edges for every test we cannot decide. This is
// a may-read proof only: no write, including one through the index, kills a
// byte. If the recurrence or any frame use is unknown, retain the spill.
bool collectCounterReads(
    const FrameAccesses &Accesses, const IndexedFrameReads &Reads, int64_t Size,
    llvm::SmallVectorImpl<std::pair<int64_t, uint64_t>> &Ranges, size_t &Work) {
  const auto *Phi = Reads.Counter;
  if (Phi->getNumIncomingValues() != 2)
    return false;
  const unsigned First =
      llvm::isa<llvm::ConstantInt>(Phi->getIncomingValue(0)) ? 0 : 1;
  const auto *Start =
      llvm::dyn_cast<llvm::ConstantInt>(Phi->getIncomingValue(First));
  const auto *Step =
      llvm::dyn_cast<llvm::BinaryOperator>(Phi->getIncomingValue(1 - First));
  if (!Start || !Step || Step->getOpcode() != llvm::Instruction::Add ||
      Step->getOperand(0) != Phi)
    return false;
  const auto *Stride = llvm::dyn_cast<llvm::ConstantInt>(Step->getOperand(1));
  if (!Stride)
    return false;

  const auto &DL = Phi->getDataLayout();
  constexpr uint64_t BeforeHeader = uint64_t{1} << 32;
  using Visit = std::pair<const llvm::BasicBlock *, uint64_t>;
  llvm::SmallVector<Visit> Pending{
      {&Phi->getFunction()->getEntryBlock(), BeforeHeader}};
  llvm::DenseSet<Visit> Seen;
  while (!Pending.empty()) {
    const auto [Block, Index] = Pending.pop_back_val();
    if (!Seen.insert({Block, Index}).second)
      continue;
    for (const auto &I : *Block) {
      if (!Work)
        return false;
      --Work;
      if (!llvm::isa<llvm::LoadInst>(I))
        continue;
      auto It = Accesses.find(&I);
      if (It == Accesses.end())
        continue;
      int64_t At = It->second;
      if (Reads.Indexed.contains(&I)) {
        if (Index == BeforeHeader)
          return false;
        At += Index;
      }
      const uint64_t Bytes = DL.getTypeStoreSize(I.getType()).getFixedValue();
      if (At > Size || Bytes > uint64_t(Size - At))
        return false;
      Ranges.emplace_back(At, Bytes);
    }
    const uint64_t Sum = Index + Stride->getZExtValue();
    const uint32_t Next = uint32_t(Sum);
    // Do not prune a path using a poison-producing counter update.
    if (Index != BeforeHeader && Block == Step->getParent() &&
        ((Step->hasNoUnsignedWrap() && Sum > UINT32_MAX) ||
         (Step->hasNoSignedWrap() &&
          !llvm::isInt<32>(int64_t(int32_t(Index)) + Stride->getSExtValue()))))
      return false;
    const auto *Term = Block->getTerminator();
    const auto *Branch = llvm::dyn_cast<llvm::CondBrInst>(Term);
    const llvm::BasicBlock *Taken = nullptr;
    if (Branch && Index != BeforeHeader) {
      const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Branch->getCondition());
      if (Cmp && !Cmp->hasSameSign() &&
          (Cmp->getOperand(0) == Phi || Cmp->getOperand(0) == Step)) {
        if (const auto *K =
                llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(1))) {
          const llvm::APInt Value(32, Cmp->getOperand(0) == Phi ? Index : Next);
          const bool Result = llvm::ICmpInst::compare(Value, K->getValue(),
                                                      Cmp->getPredicate());
          Taken = Branch->getSuccessor(Result ? 0 : 1);
        }
      }
    }
    for (auto *Succ : llvm::successors(Block)) {
      if (!Work)
        return false;
      --Work;
      if (Taken && Succ != Taken)
        continue;
      uint64_t Value = Index;
      if (Succ == Phi->getParent()) {
        if (Block == Phi->getIncomingBlock(First))
          Value = Start->getZExtValue();
        else if (Block == Phi->getIncomingBlock(1 - First) &&
                 Index != BeforeHeader)
          Value = Next;
        else
          return false;
      }
      Pending.emplace_back(Succ, Value);
    }
  }
  return true;
}

void findUnreadEntrySpills(LLVMCAnalysisState &State, llvm::Function &Fn,
                           llvm::ArrayRef<const llvm::StoreInst *> Seeds) {
  const auto &Target = Fn.getParent()->getTargetTriple();
  const auto &DL = Fn.getDataLayout();
  const bool Win32 =
      Target.getArch() == llvm::Triple::x86 && Target.isOSWindows();
  if (DL.getPointerSizeInBits() != 32 || DL.getIndexSizeInBits(0) != 32 ||
      (!Win32 && State.RawFrameAllocas.empty()))
    return;
  size_t Work = limits::ir::kSourceEntrySpillWork;
  for (const auto &Inst : Fn.getEntryBlock()) {
    if (!Work)
      return;
    const auto *Frame = llvm::dyn_cast<llvm::AllocaInst>(&Inst);
    if (!isSyntheticFrameAlloca(Frame))
      continue;
    const bool Raw = State.RawFrameAllocas.count(Frame);
    if (!Win32 && !Raw)
      continue;
    FrameAccesses Accesses;
    IndexedFrameReads Reads;
    if (!privateFrameAccesses(*Frame, Accesses, Work, nullptr,
                              Raw ? &Reads : nullptr))
      continue;
    const bool Indexed = Reads.Counter != nullptr;
    if (!Win32 && !Indexed)
      continue;
    llvm::SmallVector<std::pair<int64_t, uint64_t>> Ranges;
    if (Indexed &&
        !collectCounterReads(Accesses, Reads,
                             Frame->getAllocationSize(DL)->getFixedValue(),
                             Ranges, Work))
      continue;
    // Use instruction order so exhaustion of the shared budget cannot
    // make output depend on the allocator's order of addresses.
    for (const auto *Store : Seeds) {
      if (!Work)
        return;
      --Work;
      const auto It = Accesses.find(Store);
      if (It == Accesses.end() || State.DeadFrameStores.count(Store))
        continue;
      if (Indexed) {
        if (Ranges.size() > Work)
          return;
        Work -= Ranges.size();
        const auto Width =
            DL.getTypeStoreSize(Store->getValueOperand()->getType());
        if (llvm::any_of(Ranges, [&](const auto &Read) {
              return frameRangesOverlap(Read.first, Read.second, It->second,
                                        Width.getFixedValue());
            }))
          continue;
      } else if (!unreadBeforeOverwrite(*Store, It->second, Accesses, Work)) {
        continue;
      }
      State.DeadFrameStores.insert(Store);
    }
  }
}

} // anonymous namespace

bool hasOnlyBoundedFrameAccesses(const LLVMCAnalysisState &State,
                                 const llvm::AllocaInst &Frame) {
  const auto &DL = Frame.getDataLayout();
  if (DL.getPointerSizeInBits() != DL.getIndexSizeInBits(0) ||
      (DL.getPointerSizeInBits() != 32 && DL.getPointerSizeInBits() != 64))
    return false;
  size_t Work = limits::ir::kSourceEntrySpillWork;
  // Whitelist the proved operand occurrence, not the value: the same
  // pointer can serve as a copy destination and also expose address bits.
  llvm::SmallPtrSet<const llvm::Use *, 8> Borrows;
  for (const auto &Escape : State.FrameEscapes) {
    if (!Work)
      return false;
    --Work;
    if (Escape.BorrowedBytes && Escape.Locations.begin()->first == &Frame)
      Borrows.insert(&llvm::cast<llvm::CallBase>(Escape.User)
                          ->getArgOperandUse(Escape.Operand));
  }
  FrameAccesses Accesses;
  if (!privateFrameAccesses(Frame, Accesses, Work, &Borrows))
    return false;
  for (const auto &[I, Offset] : Accesses) {
    const auto It =
        State.FramePointerLocations.find(llvm::getLoadStorePointerOperand(I));
    if (It == State.FramePointerLocations.end() ||
        It->second != llvmc::FrameLocation{&Frame, Offset})
      return false;
  }
  return true;
}

void analyzeDeadFrameStores(
    LLVMCAnalysisState &State, llvm::Function &Fn,
    llvm::function_ref<uint64_t(const llvm::CallBase &, unsigned)> Borrow) {
  using namespace llvmc;
  State.DeadFrameAllocas.clear();
  State.DeadFrameStores.clear();
  State.FramePointerLocations.clear();
  State.CarriedFrameAddresses.clear();
  State.RawFrameLocations.clear();
  State.RawFrameExtents.clear();
  State.RawFrameLocationsInRecord.clear();
  State.RawFrameAllocas.clear();
  State.FrameEscapes.clear();

  const llvm::Module *Mod = Fn.getParent();
  if (!Mod)
    return;
  // Every fact below is rooted at a byte-array alloca in this function.
  // Without one, scalar carrier graphs cannot contribute a frame location.
  // Reject that shape before following their stored values for each access.
  const bool HasFrame = llvm::any_of(Fn, [](const llvm::BasicBlock &Block) {
    return llvm::any_of(Block, [](const llvm::Instruction &Inst) {
      return isSyntheticFrameAlloca(llvm::dyn_cast<llvm::AllocaInst>(&Inst));
    });
  });
  if (!HasFrame)
    return;
  const llvm::DataLayout &DL = Mod->getDataLayout();

  llvm::SmallVector<const llvm::StoreInst *> EntrySpills;
  StoredValues Stores;
  for (auto &BB : Fn)
    for (auto &Inst : BB)
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
        if (const llvm::AllocaInst *Slot = asAlloca(SI->getPointerOperand()))
          Stores[Slot].push_back(SI->getValueOperand());
        if (isEntrySpill(*SI))
          EntrySpills.push_back(SI);
      }

  // A frame address passed to a call or stored to memory lets its consumer
  // read and write past every slot this function accesses. A returned one
  // outlives the frame, so nobody reads the bytes through it.
  llvm::DenseMap<const llvm::Use *, uint64_t> Borrowed;
  auto NoteEscape = [&](const llvm::Value *V, const llvm::Instruction &User,
                        unsigned Operand) {
    FrameAliases Aliases = peelSyntheticFrames(V, Stores, DL);
    if (Aliases.Frames.empty())
      return;
    const auto *Call = llvm::dyn_cast<llvm::CallBase>(&User);
    const uint64_t Bytes = Borrow && Call ? Borrow(*Call, Operand) : 0;
    if (Bytes && borrowAddress(V, DL) != V)
      Aliases = peelSyntheticFrames(borrowAddress(V, DL), Stores, DL);
    LLVMCAnalysisState::FrameAddressEscape Escape;
    Escape.User = &User;
    Escape.Operand = Operand;
    Escape.Locations = Aliases.Locations;
    if (Aliases.Incomplete)
      Escape.UnresolvedFrames = Aliases.Frames;
    else if (Bytes && !Aliases.HasNonFrameAlternative &&
             !Aliases.UsesCarrierLoad && Aliases.JoinLocations.empty() &&
             Aliases.Locations.size() == 1) {
      Escape.BorrowedBytes = Bytes;
      Borrowed[&Call->getArgOperandUse(Operand)] = Bytes;
    }
    State.FrameEscapes.push_back(std::move(Escape));
  };
  // The last call in each block that may read memory: one that never got a
  // frame address can still read through a pointer an earlier callee kept.
  std::map<const llvm::BasicBlock *, const llvm::Instruction *> LastReadingCall;
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
        if (llvm::isa<llvm::DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd())
          continue;
        if (CB->mayReadFromMemory())
          LastReadingCall[&BB] = CB;
        for (unsigned I = 0; I < CB->arg_size(); ++I)
          NoteEscape(CB->getArgOperand(I), *CB, I);
      } else if (const auto *Pad = llvm::dyn_cast<llvm::CatchPadInst>(&Inst)) {
        // Captured source filters read the parent through every operand
        // after the filter. A capture can also be the frame base, even when
        // the parent itself only touches its first word.
        if (Pad->arg_size() > 1)
          LastReadingCall[&BB] = Pad;
        for (unsigned I = 1; I < Pad->arg_size(); ++I)
          NoteEscape(Pad->getArgOperand(I), *Pad, I);
      } else if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
        // A scalar carrier hands the address to its reloads, which the alias
        // walk follows to their uses.
        const llvm::AllocaInst *Slot = asAlloca(SI->getPointerOperand());
        if (!Slot || isSyntheticFrameAlloca(Slot))
          NoteEscape(SI->getValueOperand(), *SI, 0);
      } else if (const auto *RMW = llvm::dyn_cast<llvm::AtomicRMWInst>(&Inst)) {
        NoteEscape(RMW->getValOperand(), *RMW, 0);
      } else if (const auto *CX =
                     llvm::dyn_cast<llvm::AtomicCmpXchgInst>(&Inst)) {
        NoteEscape(CX->getNewValOperand(), *CX, 0);
      }
    }
  }
  std::set<const llvm::AllocaInst *> AddressedFrames;
  for (const auto &Escape : State.FrameEscapes) {
    if (Escape.BorrowedBytes)
      continue;
    for (const FrameLocation &Loc : Escape.Locations)
      AddressedFrames.insert(Loc.first);
    AddressedFrames.insert(Escape.UnresolvedFrames.begin(),
                           Escape.UnresolvedFrames.end());
  }
  // Blocks from which a reading call may still run.
  std::set<const llvm::BasicBlock *> ReachCalls;
  {
    std::vector<const llvm::BasicBlock *> Work;
    for (const auto &[Block, Call] : LastReadingCall) {
      (void)Call;
      ReachCalls.insert(Block);
      Work.push_back(Block);
    }
    while (!Work.empty()) {
      const llvm::BasicBlock *Block = Work.back();
      Work.pop_back();
      for (const llvm::BasicBlock *Pred : llvm::predecessors(Block))
        if (ReachCalls.insert(Pred).second)
          Work.push_back(Pred);
    }
  }
  auto CallMayReadAfter = [&](const llvm::Instruction &Store) {
    const llvm::BasicBlock *Block = Store.getParent();
    if (const auto Last = LastReadingCall.find(Block);
        Last != LastReadingCall.end() && Store.comesBefore(Last->second))
      return true;
    return llvm::any_of(llvm::successors(Block),
                        [&](const llvm::BasicBlock *Next) {
                          return ReachCalls.count(Next) != 0;
                        });
  };

  std::set<std::pair<const llvm::AllocaInst *, int64_t>> LiveSlots;
  std::set<std::pair<const llvm::AllocaInst *, int64_t>> DirectLive;
  std::set<std::pair<const llvm::AllocaInst *, int64_t>> Plus8Live;
  std::map<FrameLocation, std::vector<const llvm::CallBase *>> Plus16Readers;
  std::map<FrameLocation, uint64_t> DirectReadSizes;
  auto OverlapsRead = [&](FrameLocation Store, uint64_t Size) {
    for (const auto &[Read, ReadSize] : DirectReadSizes)
      if (Store.first == Read.first &&
          frameRangesOverlap(Store.second, Size, Read.second, ReadSize))
        return true;
    return false;
  };
  bool UncertainFrameRead = false;
  // An access through a pointer that may name several places keeps all of
  // them in the frame's own bytes: every byte it covers at each, and the
  // place a join points at before a later offset moves it. Named C locals
  // lie wherever the compiler puts them, so `&local + 4` is not the next one.
  auto NoteRaw = [&](const FrameAliases &Aliases, uint64_t Size, bool Read) {
    for (const FrameLocation &Loc : Aliases.Locations) {
      State.RawFrameLocations.insert(Loc);
      if (Read)
        State.RawFrameLocationsInRecord.insert(Loc);
      uint64_t &Extent = State.RawFrameExtents[Loc];
      Extent = std::max({Extent, Size, uint64_t{1}});
    }
    for (const FrameLocation &Loc : Aliases.JoinLocations) {
      State.RawFrameLocations.insert(Loc);
      uint64_t &Extent = State.RawFrameExtents[Loc];
      Extent = std::max(Extent, uint64_t{1});
    }
  };
  auto Ambiguous = [](const FrameAliases &Aliases) {
    return Aliases.Locations.size() > 1 ||
           (Aliases.HasNonFrameAlternative && !Aliases.Locations.empty()) ||
           (Aliases.Incomplete && !Aliases.Frames.empty());
  };
  auto NoteAddress = [&](const llvm::Value *Ptr, const FrameAliases &Aliases) {
    // An unresolved index can reach more than any one named slot. Keeping
    // its stores live is insufficient: fixed and indexed accesses must also
    // use the same allocation in generated C, for both reads and writes.
    if (Aliases.Incomplete)
      State.RawFrameAllocas.insert(Aliases.Frames.begin(),
                                   Aliases.Frames.end());
    if (!Aliases.Incomplete && !Aliases.HasNonFrameAlternative &&
        !Aliases.UsesCarrierLoad && Aliases.Locations.size() == 1)
      State.FramePointerLocations.emplace(Ptr, *Aliases.Locations.begin());
    if (Aliases.UsesCarrierLoad && !Aliases.Frames.empty())
      State.CarriedFrameAddresses.emplace(Ptr, Aliases.Frames);
  };
  auto NoteLive = [&](const llvm::Value *Ptr, bool ExpandRecord,
                      const llvm::CallBase *Call = nullptr,
                      uint64_t ReadSize = 0) {
    FrameAliases Aliases = peelSyntheticFrames(Ptr, Stores, DL);
    NoteAddress(Ptr, Aliases);
    if (Ambiguous(Aliases))
      NoteRaw(Aliases, ReadSize, /*Read=*/true);
    if (Aliases.Incomplete && !Aliases.Frames.empty()) {
      UncertainFrameRead = true;
    }
    for (const FrameLocation &Slot : Aliases.Locations) {
      LiveSlots.insert(Slot);
      DirectLive.insert(Slot);
      if (ReadSize)
        DirectReadSizes[Slot] = std::max(DirectReadSizes[Slot], ReadSize);
      if (ExpandRecord) {
        auto Plus8 = std::make_pair(Slot.first, Slot.second + 8);
        LiveSlots.insert(Plus8);
        Plus8Live.insert(Plus8);
        auto Plus16 = std::make_pair(Slot.first, Slot.second + 16);
        LiveSlots.insert(Plus16);
        if (Call)
          Plus16Readers[Plus16].push_back(Call);
      }
    }
  };
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      if (const auto *LI = llvm::dyn_cast<llvm::LoadInst>(&Inst)) {
        const llvm::AllocaInst *Slot = asAlloca(LI->getPointerOperand());
        if (Slot && !isSyntheticFrameAlloca(Slot))
          continue;
        const llvm::TypeSize Size = DL.getTypeStoreSize(LI->getType());
        if (Size.isScalable())
          UncertainFrameRead = true;
        NoteLive(LI->getPointerOperand(), /*ExpandRecord=*/false, nullptr,
                 Size.isScalable() ? 0 : Size.getFixedValue());
      }
      if (const auto *RMW = llvm::dyn_cast<llvm::AtomicRMWInst>(&Inst))
        NoteLive(RMW->getPointerOperand(), /*ExpandRecord=*/false, nullptr,
                 DL.getTypeStoreSize(RMW->getValOperand()->getType())
                     .getFixedValue());
      if (const auto *CX = llvm::dyn_cast<llvm::AtomicCmpXchgInst>(&Inst))
        NoteLive(CX->getPointerOperand(), /*ExpandRecord=*/false, nullptr,
                 DL.getTypeStoreSize(CX->getCompareOperand()->getType())
                     .getFixedValue());
      if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
        for (const llvm::Use &U : CB->args()) {
          // A borrow observes its entire span, even on a destination:
          // it never licenses deleting a partially overwritten initializer.
          // A different unbounded escape still exposes the complete frame.
          const uint64_t Bytes = Borrowed.lookup(&U);
          NoteLive(Bytes ? borrowAddress(U.get(), DL) : U.get(),
                   /*ExpandRecord=*/!Bytes, CB, Bytes);
          if ((!Bytes && llvm::isa<llvm::MemIntrinsic>(CB)) ||
              (CB->isInlineAsm() && CB->mayReadOrWriteMemory())) {
            // Without an exact byte borrow, preserve the entire backing
            // allocation of a bulk memory operation: naming just the
            // first scalar would detach interior accesses and can turn a
            // memset or REP STOS into an out-of-bounds scalar write.
            const FrameAliases Aliases =
                peelSyntheticFrames(U.get(), Stores, DL);
            State.RawFrameAllocas.insert(Aliases.Frames.begin(),
                                         Aliases.Frames.end());
          }
        }
      }
    }
  }
  // A store through such a pointer writes the bytes a later direct read
  // takes, as a read through one takes the bytes a direct store wrote.
  for (auto &BB : Fn)
    for (auto &Inst : BB) {
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI)
        continue;
      const llvm::AllocaInst *Slot = asAlloca(SI->getPointerOperand());
      if (Slot && !isSyntheticFrameAlloca(Slot))
        continue;
      const FrameAliases Dest =
          peelSyntheticFrames(SI->getPointerOperand(), Stores, DL);
      if (!Ambiguous(Dest))
        continue;
      const llvm::TypeSize Size =
          DL.getTypeStoreSize(SI->getValueOperand()->getType());
      if (Size.isScalable())
        State.RawFrameAllocas.insert(Dest.Frames.begin(), Dest.Frames.end());
      else
        NoteRaw(Dest, Size.getFixedValue(), /*Read=*/false);
    }
  bool Grew = true;
  unsigned Guard = 0;
  while (Grew &&
         Guard++ <
             ::neverd::limits::backend::
                 kLLVMCDeadStoreAnalysisAnalyzeDeadFrameStoresGuardLimit) {
    Grew = false;
    for (auto &BB : Fn) {
      for (auto &Inst : BB) {
        const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
        if (!SI)
          continue;
        FrameAliases Dest =
            peelSyntheticFrames(SI->getPointerOperand(), Stores, DL);
        NoteAddress(SI->getPointerOperand(), Dest);
        bool DestIsLive = false;
        const llvm::TypeSize Size =
            DL.getTypeStoreSize(SI->getValueOperand()->getType());
        for (const FrameLocation &Loc : Dest.Locations)
          DestIsLive |= LiveSlots.count(Loc) != 0 || Size.isScalable() ||
                        OverlapsRead(Loc, Size.getFixedValue());
        if (!DestIsLive)
          continue;
        FrameAliases Src =
            peelSyntheticFrames(SI->getValueOperand(), Stores, DL);
        if (Src.Incomplete && !Src.Frames.empty()) {
          UncertainFrameRead = true;
          NoteRaw(Src, 0, /*Read=*/true);
        }
        for (const FrameLocation &Loc : Src.Locations) {
          bool New = LiveSlots.insert(Loc).second;
          New |= DirectLive.insert(Loc).second;
          New |= LiveSlots.insert({Loc.first, Loc.second + 8}).second;
          New |= LiveSlots.insert({Loc.first, Loc.second + 16}).second;
          if (New)
            Grew = true;
        }
      }
    }
  }

  std::set<const llvm::AllocaInst *> EscapedFrames = State.RawFrameAllocas;
  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      auto *AI = llvm::dyn_cast<llvm::AllocaInst>(&Inst);
      if (!isSyntheticFrameAlloca(AI))
        continue;
      if (UncertainFrameRead || State.RawFrameAllocas.count(AI))
        continue;

      bool HasLoad = false;
      bool Escapes = false;
      for (const auto &Slot : LiveSlots)
        if (Slot.first == AI)
          HasLoad = true;
      std::set<const llvm::Value *> Visited;
      std::function<void(const llvm::Value *)> Check =
          [&](const llvm::Value *V) {
            if (!Visited.insert(V).second)
              return;
            for (const llvm::User *User : V->users()) {
              if (llvm::isa<llvm::LoadInst>(User)) {
                HasLoad = true;
                continue;
              }
              if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(User)) {
                if (SI->isVolatile() || SI->isAtomic()) {
                  HasLoad = true;
                  Escapes |= SI->getValueOperand() == V;
                }
                if (SI->getValueOperand() == V) {
                  // Ordinary scalar allocas carry frame addresses internally.
                  // Follow their reloads, but an externally stored address lets
                  // the consumer observe every byte in the original frame.
                  const auto *Slot = asAlloca(SI->getPointerOperand());
                  if (!Slot || isSyntheticFrameAlloca(Slot)) {
                    Escapes = true;
                  } else {
                    for (const llvm::User *CarrierUser : Slot->users()) {
                      if (const auto *LI =
                              llvm::dyn_cast<llvm::LoadInst>(CarrierUser)) {
                        Check(LI);
                      } else if (const auto *Store =
                                     llvm::dyn_cast<llvm::StoreInst>(
                                         CarrierUser)) {
                        Escapes |= Store->getPointerOperand() != Slot;
                      } else {
                        Escapes = true;
                      }
                    }
                  }
                }
                if (SI->getPointerOperand() == V) {
                  const FrameAliases Dest = peelSyntheticFrames(V, Stores, DL);
                  HasLoad |= Dest.Incomplete || Dest.HasNonFrameAlternative;
                }
                continue;
              }
              if (const auto *CB = llvm::dyn_cast<llvm::CallBase>(User)) {
                for (const llvm::Use &Arg : CB->args())
                  HasLoad |= Arg.get() == V;
                continue;
              }
              if (llvm::isa<llvm::ReturnInst>(User)) {
                Escapes = true;
                continue;
              }
              if (llvm::isa<llvm::CastInst, llvm::GetElementPtrInst,
                            llvm::BinaryOperator, llvm::PHINode,
                            llvm::SelectInst, llvm::FreezeInst>(User)) {
                Check(User);
              } else {
                // Pointer identity and observable memory instructions also need
                // the allocation to remain, even without an ordinary load.
                HasLoad = true;
              }
            }
          };
      Check(AI);
      if (Escapes)
        EscapedFrames.insert(AI);
      if (!HasLoad && !Escapes)
        State.DeadFrameAllocas.insert(AI);
    }
  }

  for (auto &BB : Fn) {
    for (auto &Inst : BB) {
      auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst);
      if (!SI || SI->isVolatile() || SI->isAtomic())
        continue;
      const FrameAliases Dest =
          peelSyntheticFrames(SI->getPointerOperand(), Stores, DL);
      const bool AllFrame = !Dest.Incomplete && !Dest.HasNonFrameAlternative &&
                            !Dest.Locations.empty();
      bool Dead = AllFrame;
      bool Escapes = false;
      for (const FrameLocation &Loc : Dest.Locations) {
        Dead &= State.DeadFrameAllocas.count(Loc.first) != 0;
        Escapes |= EscapedFrames.count(Loc.first) != 0;
      }
      if (!Dead && !UncertainFrameRead && !Escapes) {
        if (AllFrame) {
          const llvm::TypeSize Size =
              DL.getTypeStoreSize(SI->getValueOperand()->getType());
          bool AllDead = !Size.isScalable();
          bool AllZeroSpillsDead = isZeroSpillValue(SI->getValueOperand());
          for (const FrameLocation &Loc : Dest.Locations) {
            const bool ReadOverlap =
                Size.isScalable() || OverlapsRead(Loc, Size.getFixedValue());
            AllDead &= LiveSlots.count(Loc) == 0 && !ReadOverlap;
            bool Plus16ObservedAfterStore = false;
            if (auto Readers = Plus16Readers.find(Loc);
                Readers != Plus16Readers.end())
              for (const llvm::CallBase *Call : Readers->second)
                if (Call->getParent() != SI->getParent() ||
                    SI->comesBefore(Call)) {
                  Plus16ObservedAfterStore = true;
                  break;
                }
            AllZeroSpillsDead &= !ReadOverlap && DirectLive.count(Loc) == 0 &&
                                 Plus8Live.count(Loc) == 0 &&
                                 !Plus16ObservedAfterStore;
          }
          Dead = AllDead || AllZeroSpillsDead;
        }
      }
      // A callee given the frame's address may read the bytes later.
      if (Dead && llvm::any_of(Dest.Locations, [&](const FrameLocation &Loc) {
            return AddressedFrames.count(Loc.first) != 0;
          }))
        Dead = !CallMayReadAfter(*SI);
      if (Dead)
        State.DeadFrameStores.insert(SI);
    }
  }

  if (!EntrySpills.empty())
    findUnreadEntrySpills(State, Fn, EntrySpills);

  if (State.DeadFrameStores.empty() && State.DeadFrameAllocas.empty())
    return;

  std::set<const llvm::Value *> DeadCheckVisited;
  std::function<bool(const llvm::Value *)> AllUsersDead =
      [&](const llvm::Value *V) -> bool {
    if (!DeadCheckVisited.insert(V).second)
      return true;
    for (auto *User : V->users()) {
      auto *UI = llvm::dyn_cast<llvm::Instruction>(User);
      if (!UI)
        return false;
      if (State.DeadFrameStores.count(UI))
        continue;
      if (State.Inlinable.count(UI) && canDropDeadFrameValue(*UI) &&
          AllUsersDead(UI))
        continue;
      const auto *SI = llvm::dyn_cast<llvm::StoreInst>(UI);
      if (SI && !SI->isVolatile() && !SI->isAtomic() &&
          SI->getValueOperand() == V) {
        const llvm::AllocaInst *Slot = asAlloca(SI->getPointerOperand());
        if (!Slot)
          return false;
        for (const llvm::User *SU : Slot->users()) {
          if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(SU)) {
            if (Store->getPointerOperand() == Slot &&
                Store->getValueOperand() != Slot)
              continue;
            return false;
          }
          const auto *LI = llvm::dyn_cast<llvm::LoadInst>(SU);
          if (!LI)
            return false;
          if (!canDropDeadFrameValue(*LI) ||
              (!State.DeadFrameStores.count(LI) && !AllUsersDead(LI)))
            return false;
        }
        continue;
      }
      return false;
    }
    return true;
  };

  auto AllocaLoadsAreDead = [&](const llvm::AllocaInst *Slot) {
    if (!Slot)
      return false;
    bool AnyLoad = false;
    for (const llvm::User *U : Slot->users()) {
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(U)) {
        if (Store->getPointerOperand() == Slot &&
            Store->getValueOperand() != Slot)
          continue;
        return false;
      }
      const auto *LI = llvm::dyn_cast<llvm::LoadInst>(U);
      if (!LI)
        return false;
      AnyLoad = true;
      if (!canDropDeadFrameValue(*LI) || !State.DeadFrameStores.count(LI))
        return false;
    }
    return AnyLoad;
  };

  bool Changed = true;
  while (Changed) {
    Changed = false;
    for (auto &BB : Fn) {
      for (auto &Inst : BB) {
        if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst)) {
          if (SI->isVolatile() || SI->isAtomic() ||
              State.DeadFrameStores.count(SI))
            continue;
          const llvm::AllocaInst *Slot = asAlloca(SI->getPointerOperand());
          if (Slot && AllocaLoadsAreDead(Slot)) {
            State.DeadFrameStores.insert(SI);
            Changed = true;
          }
          continue;
        }
        if (Inst.getType()->isVoidTy())
          continue;
        if (llvm::isa<llvm::AllocaInst>(&Inst))
          continue;
        if (!canDropDeadFrameValue(Inst))
          continue;
        if (State.DeadFrameStores.count(&Inst))
          continue;
        if (Inst.use_empty())
          continue;
        DeadCheckVisited.clear();
        if (AllUsersDead(&Inst)) {
          State.DeadFrameStores.insert(&Inst);
          Changed = true;
        }
      }
    }
  }
}

} // namespace neverd
