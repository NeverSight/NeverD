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

#include "neverd/backend/Limits.h"
#include "neverd/backend/c/pass/LLVMC/LLVMCPasses.h"

#include "llvm/ADT/STLExtras.h"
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

} // anonymous namespace

void analyzeDeadFrameStores(LLVMCAnalysisState &State, llvm::Function &Fn) {
  using namespace llvmc;
  State.DeadFrameAllocas.clear();
  State.DeadFrameStores.clear();
  State.FramePointerLocations.clear();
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

  StoredValues Stores;
  for (auto &BB : Fn)
    for (auto &Inst : BB)
      if (const auto *SI = llvm::dyn_cast<llvm::StoreInst>(&Inst))
        if (const llvm::AllocaInst *Slot = asAlloca(SI->getPointerOperand()))
          Stores[Slot].push_back(SI->getValueOperand());

  // A frame address passed to a call or stored to memory lets its consumer
  // read and write past every slot this function accesses. A returned one
  // outlives the frame, so nobody reads the bytes through it.
  auto NoteEscape = [&](const llvm::Value *V, const llvm::Instruction &User,
                        unsigned Operand) {
    const FrameAliases Aliases = peelSyntheticFrames(V, Stores, DL);
    if (Aliases.Frames.empty())
      return;
    LLVMCAnalysisState::FrameAddressEscape Escape;
    Escape.User = &User;
    Escape.Operand = Operand;
    Escape.Locations = Aliases.Locations;
    if (Aliases.Incomplete)
      Escape.UnresolvedFrames = Aliases.Frames;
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
          NoteLive(U.get(), /*ExpandRecord=*/true, CB);
          if (llvm::isa<llvm::MemIntrinsic>(CB) ||
              (CB->isInlineAsm() && CB->mayReadOrWriteMemory())) {
            // Bulk memory operations address spans, possibly of dynamic
            // length. Preserve their backing allocation: naming just the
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
