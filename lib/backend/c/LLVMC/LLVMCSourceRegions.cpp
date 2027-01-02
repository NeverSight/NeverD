//===- LLVMCSourceRegions.cpp - Structured native C projection ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Build a complete plan before emitting any text. Keep statements, source
/// provenance, unknown inputs, and simultaneous phi transfers with the same
/// writers that own the labelled projection.
///
//===----------------------------------------------------------------------===//

#include "../CLogicalCondition.h"
#include "../CSwitchLabels.h"
#include "LLVMCWriter.h"

#include "neverd/Limits.h"
#include "neverd/backend/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceRegions.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
using namespace source_regions;
namespace {

// If one arm tests its incoming value for zero and the other has already
// proved its value nonzero, the merged value is itself the decision. The
// extra phi assignment on the zero path is local and unobservable. No test,
// volatile read or atomic attempt is repeated, and no boolean needs naming.
struct PhiGuard {
  const llvm::PHINode *Value;
  const llvm::CondBrInst *Branch;
};

const llvm::CondBrInst *nonzeroEdge(const llvm::BasicBlock *From,
                                    const llvm::BasicBlock *To,
                                    const llvm::Value *V) {
  if (!From)
    return nullptr;
  const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(From->getTerminator());
  if (!Br || Br->getSuccessor(0) == Br->getSuccessor(1))
    return nullptr;
  const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Br->getCondition());
  if (!Cmp || !Cmp->isEquality() || Cmp->hasSameSign() ||
      Cmp->getOperand(0) != V || llvm::isa<llvm::UndefValue>(V))
    return nullptr;
  const auto *C = llvm::dyn_cast<llvm::ConstantInt>(Cmp->getOperand(1));
  if (!C || !C->isZero())
    return nullptr;
  return Br->getSuccessor(Cmp->getPredicate() == llvm::CmpInst::ICMP_EQ) == To
             ? Br
             : nullptr;
}

std::optional<PhiGuard> guardedJoin(llvm::BasicBlock &BB) {
  const auto *Next = llvm::dyn_cast<llvm::UncondBrInst>(BB.getTerminator());
  if (!Next || BB.phis().empty())
    return std::nullopt;
  const auto *Phi = &*BB.phis().begin();
  if (!Phi->getType()->isIntegerTy() || Phi->getNumIncomingValues() != 2 ||
      llvm::isa<llvm::PHINode>(Phi->getNextNode()) || Phi->use_empty() ||
      !llvm::all_of(Phi->users(), [&](const llvm::User *U) {
        return llvm::cast<llvm::Instruction>(U)->getParent() == &BB;
      }))
    return std::nullopt;
  for (unsigned Side : {0u, 1u}) {
    auto *Test = Phi->getIncomingBlock(Side);
    const auto *Br = nonzeroEdge(Test, &BB, Phi->getIncomingValue(Side));
    if (!Br || !Br->getCondition()->hasOneUse() ||
        (Br->getSuccessor(0) != Next->getSuccessor(0) &&
         Br->getSuccessor(1) != Next->getSuccessor(0)))
      continue;
    const auto *Other = Phi->getIncomingBlock(!Side);
    if (nonzeroEdge(Other->getSinglePredecessor(), Other,
                    Phi->getIncomingValue(!Side)))
      return PhiGuard{Phi, Br};
  }
  return std::nullopt;
}

// A private bit test over an argument can be shared after either arm.
// Reject even identical loads: a call in one arm may change the value.
const llvm::ICmpInst *argumentBitTest(const llvm::BasicBlock &BB) {
  auto *Br = llvm::cast<llvm::CondBrInst>(BB.getTerminator());
  auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(Br->getCondition());
  if (!Cmp || Cmp->getParent() != &BB || !Cmp->hasOneUse() ||
      !Cmp->isEquality() || Cmp->hasSameSign() ||
      !llvm::isa<llvm::ConstantInt>(Cmp->getOperand(1)))
    return nullptr;
  auto *Mask = llvm::dyn_cast<llvm::BinaryOperator>(Cmp->getOperand(0));
  if (!Mask || Mask->getParent() != &BB || !Mask->hasOneUse() ||
      Mask->getOpcode() != llvm::Instruction::And ||
      !llvm::isa<llvm::Argument>(Mask->getOperand(0)) ||
      !llvm::isa<llvm::ConstantInt>(Mask->getOperand(1)))
    return nullptr;
  return Cmp;
}

// A read that may trap can make all definitions of a later use look
// unreachable in a sibling arm. Keep those entries explicit instead of
// routing live values across them with saved decisions.
struct LabeledSection {
  std::vector<unsigned> Layout;
  unsigned Size = 0;
  source_regions::Plan Control;
  unsigned Incoming = 0;

  // A guard that can trap must still run on its own path. Only a
  // pure return can take the place of an external jump.
  static bool repeatReturn(const Block &B) {
    return B.ReturnOnly && !B.KeepGuard;
  }
  bool local(unsigned I, llvm::ArrayRef<Block> Blocks) const {
    return I < Size || repeatReturn(Blocks[Layout[I]]);
  }
};

// Closing a group and folding a side arm use the same local planner,
// block positions and work budget. Neither may introduce a saved test.
struct GuardedSections {
  llvm::ArrayRef<Block> Blocks;
  std::vector<LabeledSection> &Sections;
  std::vector<unsigned> &Which;
  std::vector<unsigned> &Position;
  size_t &Transfers;
  size_t Work;

  void closeGroups();
  void foldSideArms(llvm::ArrayRef<unsigned> Next,
                    llvm::ArrayRef<unsigned> Start, auto Restore);

  static bool shallow(const Region::List &Code, unsigned Limit) {
    for (const auto &R : Code)
      for (const auto &Arm : R.Arms)
        if (!Arm.empty() && (!Limit || !shallow(Arm, Limit - 1)))
          return false;
    return true;
  }

  // Each original body keeps its own edges. For every distinct
  // external destination use a terminal, not a copy of its body.
  bool rebuild(llvm::ArrayRef<unsigned> Group, LabeledSection &Combined,
               unsigned Limit) {
    for (unsigned From : Group) {
      const auto &Part = Sections[Which[From]];
      for (unsigned B : llvm::ArrayRef(Part.Layout).take_front(Part.Size)) {
        Position[B] = Combined.Layout.size();
        Combined.Layout.push_back(B);
      }
    }
    Combined.Size = Combined.Layout.size();
    std::vector<Block> Local;
    Local.reserve(Combined.Size);
    for (unsigned I = 0; I < Combined.Size; ++I) {
      auto &B = Local.emplace_back(Blocks[Combined.Layout[I]]);
      for (auto &E : B.Edges) {
        auto &At = Position[E.Target];
        // The scratch positions are reused between individual plans.
        if (At >= Combined.Layout.size() || Combined.Layout[At] != E.Target) {
          At = Combined.Layout.size();
          Combined.Layout.push_back(E.Target);
        }
        E.Target = At;
      }
    }
    // A pure return remains local on an edge that cannot fall
    // through. Retain its block properties when planning the group.
    for (unsigned T :
         llvm::ArrayRef(Combined.Layout).drop_front(Combined.Size)) {
      if (LabeledSection::repeatReturn(Blocks[T]))
        Local.push_back(Blocks[T]);
      else
        Local.emplace_back();
    }
    // A failed read can make later definitions unavailable. No saved
    // choices or sibling-scope uses may cross it.
    auto Plan =
        source_regions::build(Local, 0, source_regions::LocalScope::Block);
    if (!Plan || Plan->Flags || !shallow(Plan->Code, Limit))
      return false;
    Combined.Control = std::move(*Plan);
    return true;
  }
};

// A group of guarded reads can retry a common header, or two
// paths can join at a private terminal. With no other entrance,
// keep the reads on their paths instead of labelling each read.
void GuardedSections::closeGroups() {
  const unsigned N = Blocks.size();
  std::vector<unsigned> Seen(N, N), Group;
  bool Changed = false;
  // Closing the retry can also absorb its last guarded arm.
  // Give it priority, regardless of the order of the blocks.
  llvm::SmallVector<unsigned> Candidates;
  for (const auto &S : Sections)
    if (S.Incoming >= 2 &&
        !LabeledSection::repeatReturn(Blocks[S.Layout.front()]))
      Candidates.push_back(S.Layout.front());
  for (const auto &S : Sections)
    if (S.Incoming == 1 && Blocks[S.Layout.front()].KeepGuard &&
        S.Layout.size() >= S.Size + 2)
      Candidates.push_back(S.Layout.front());
  for (unsigned Root : Candidates) {
    auto &S = Sections[Which[Root]];
    const bool Fork = S.Incoming == 1;
    // Do not cross a second entrance. Each section contributes its
    // distinct incoming transfers once; cancel each internal one once.
    Group.assign(1, Root);
    Seen[Root] = Root;
    unsigned Missing = 0, Back = 0, Inside = 0;
    for (size_t K = 0; K < Group.size(); ++K) {
      // Two distinct non-return successors are needed. Do not
      // grow a larger subgraph behind an unrelated guard.
      if (Fork && K && Group.size() != 3)
        break;
      const auto &Part = Sections[Which[Group[K]]];
      Work += Part.Layout.size();
      if (Work > limits::ir::kSourceRegionWork)
        return;
      for (unsigned T : llvm::ArrayRef(Part.Layout).drop_front(Part.Size)) {
        if (LabeledSection::repeatReturn(Blocks[T]))
          continue;
        ++Inside;
        if (T == Root) {
          ++Back;
          continue;
        }
        if (Seen[T] != Root) {
          Seen[T] = Root;
          Group.push_back(T);
          Missing += Sections[Which[T]].Incoming;
        }
        --Missing;
      }
    }
    // For a fork, two transfers leave the root. The only other
    // transfer must be from one arm into the other. Neither
    // can have another entrance. A retry must reach its root.
    if (Missing)
      continue;
    if (Fork) {
      if (Back || Group.size() != 3 || Inside != 3)
        continue;
    } else if (!Back) {
      continue;
    }

    LabeledSection Combined;
    if (!rebuild(Group, Combined, limits::ir::kSourceRegionGuardDepth))
      break;
    Combined.Incoming = S.Incoming - Back;
    Transfers -= Inside;
    for (unsigned From : Group)
      Sections[Which[From]].Layout.clear();
    S = std::move(Combined);
    Changed = true;
    break;
  }

  // The final test in a single-pass ladder can lead to further
  // guarded checks that all leave for the same failure path. Let
  // these checks break to it instead of labelling each next step.
  for (auto &S : Sections) {
    const auto &Code = S.Control.Code;
    if (S.Layout.empty() || S.Control.Flags || Code.size() < 2 ||
        Code.back().K != Region::Body || Code.back().Index < S.Size)
      continue;
    const auto &Scope = *std::prev(Code.end(), 2);
    if (Scope.K != Region::DoWhile || Scope.Condition.K != Test::Constant ||
        !Scope.Condition.Invert || Scope.Arms[0].empty())
      continue;
    const auto &Test = Scope.Arms[0].back();
    if (Test.K != Region::If || !Test.Arms[1].empty() || Test.Arms[0].empty())
      continue;
    const auto &Next = Test.Arms[0].back();
    if (Next.K != Region::Body || Next.Index < S.Size)
      continue;
    const unsigned Fail = S.Layout[Code.back().Index];
    if (LabeledSection::repeatReturn(Blocks[Fail]))
      continue;

    Work += S.Layout.size();
    if (Work > limits::ir::kSourceRegionWork)
      break;
    const unsigned Root = S.Layout.front();
    Group.assign(1, Root);
    unsigned At = S.Layout[Next.Index];
    while (At != Root && At != Fail && Blocks[At].KeepGuard) {
      const auto &Step = Sections[Which[At]];
      if (Step.Incoming != 1 || Step.Control.Flags ||
          Step.Layout.size() != Step.Size + 2)
        break;
      auto Exits = llvm::ArrayRef(Step.Layout).drop_front(Step.Size);
      if (Exits[0] != Fail && Exits[1] != Fail)
        break;
      Work += Step.Layout.size();
      if (Work > limits::ir::kSourceRegionWork)
        break;
      Group.push_back(At);
      At = Exits[0] == Fail ? Exits[1] : Exits[0];
    }
    if (Work > limits::ir::kSourceRegionWork)
      break;
    if (Group.size() == 1 || At == Root ||
        LabeledSection::repeatReturn(Blocks[At]) ||
        llvm::is_contained(llvm::ArrayRef(S.Layout).drop_front(S.Size), At))
      continue;

    // No deeper than the scope and its final test. Preserve the
    // fallthrough used when chaining this section to the next.
    LabeledSection Combined;
    if (!rebuild(Group, Combined, 2))
      continue;
    const auto &Plan = Combined.Control.Code;
    if (Plan.empty() || Plan.back().K != Region::Body ||
        Combined.Layout[Plan.back().Index] != Fail)
      continue;
    Combined.Incoming = S.Incoming;
    for (unsigned From : llvm::ArrayRef(Group).drop_front()) {
      Sections[Which[From]].Layout.clear();
      --Sections[Which[Fail]].Incoming;
      Transfers -= 2;
    }
    S = std::move(Combined);
    Changed = true;
  }
  if (Changed) {
    llvm::erase_if(Sections,
                   [](const auto &Part) { return Part.Layout.empty(); });
    for (unsigned I = 0; I < Sections.size(); ++I)
      Which[Sections[I].Layout.front()] = I;
  }
}

// A jump to an isolated side arm can become a jump straight to the
// shared join, after the arm's guarded read and its PHI copies. A second
// test can also share the original fallthrough. Do this after choosing
// chains: taking an arm early can cost another section its fallthrough.
void GuardedSections::foldSideArms(llvm::ArrayRef<unsigned> Next,
                                   llvm::ArrayRef<unsigned> Start,
                                   auto Restore) {
  const unsigned Count = Sections.size();
  unsigned Limit = 0;
  for (unsigned I = 0; I < Count; ++I) {
    auto &S = Sections[I];
    if (Next[I] == Count || S.Control.Flags || S.Layout.size() < S.Size + 2)
      continue;
    const unsigned Fall = Sections[Next[I]].Layout.front();
    // An earlier guard may already leave for a different destination.
    // Only a chain head with no other entry can move into this test.
    auto Targets = llvm::ArrayRef(S.Layout).drop_front(S.Size);
    auto Side = llvm::find_if(Targets, [&](unsigned T) {
      const unsigned J = Which[T];
      const auto &Part = Sections[J];
      return T != Fall && Blocks[T].KeepGuard && Start[J] == J &&
             Part.Incoming == 1 && !Part.Control.Flags && !Part.Layout.empty();
    });
    if (Side == Targets.end())
      continue;
    const unsigned At = *Side;
    const unsigned J = Which[At];
    auto &Step = Sections[J];
    auto Exits = llvm::ArrayRef(Step.Layout).drop_front(Step.Size);
    const bool Split = Exits.size() == 2;
    if (Split) {
      if (!llvm::is_contained(Exits, Fall))
        continue;
    } else if (Exits.size() != 1 || Next[J] != Count) {
      continue;
    }
    const unsigned Exit = Exits.front() == Fall ? Exits.back() : Exits.front();
    // Fall is the only exit we account for twice. Do not absorb
    // another incoming edge or introduce a new return prefix.
    if (llvm::is_contained(S.Layout, Exit) ||
        LabeledSection::repeatReturn(Blocks[Exit]))
      continue;
    Work += S.Layout.size() + Step.Layout.size();
    if (Work > limits::ir::kSourceRegionWork)
      break;
    // Never introduce a first nested guard or build a deeper ladder.
    if (!Limit)
      Limit = llvm::any_of(Sections,
                           [](const auto &Part) {
                             return !shallow(Part.Control.Code, 1);
                           })
                  ? 2
                  : 1;
    LabeledSection Combined;
    if (!rebuild({S.Layout.front(), At}, Combined, Limit))
      continue;
    const auto &Plan = Combined.Control.Code;
    if (Plan.empty() || Plan.back().K != Region::Body)
      continue;
    // The local planner can put a private read last and jump past
    // it to the reserved successor. Keep the read under its own
    // test, together with the incoming and outgoing PHI copies.
    if (Combined.Layout[Plan.back().Index] != Fall &&
        (Split || Step.Size != 1 ||
         Combined.Layout[Plan.back().Index] != Exit ||
         !Restore(Combined, At, Fall)))
      continue;
    if (Split)
      --Sections[Next[I]].Incoming;
    Transfers -= 1 + Split;
    Combined.Incoming = S.Incoming;
    S = std::move(Combined);
    Step.Layout.clear();
  }
}

// Start at the function entry and each guarded read. Two owners reaching
// the same block make that join another entry. At the fixed point no edge
// from outside can enter the middle of a section.
bool planGuardedSections(llvm::ArrayRef<Block> Blocks, size_t LabelBudget,
                         std::vector<LabeledSection> &Sections) {
  const unsigned N = Blocks.size();
  std::vector<bool> Entry(N);
  Entry[0] = true;
  std::vector<unsigned> Owner(N), Queue;
  size_t Work = 0;
  bool Changed;
  do {
    std::fill(Owner.begin(), Owner.end(), N);
    Owner[0] = 0;
    Queue.assign(1, 0);
    Changed = false;
    Work += N;
    for (size_t K = 0; K < Queue.size(); ++K) {
      unsigned I = Queue[K];
      if (Entry[I] && Owner[I] != I)
        continue;
      for (auto E : Blocks[I].Edges) {
        if (++Work > limits::ir::kSourceRegionWork)
          return false;
        unsigned T = E.Target;
        if (Owner[T] == N) {
          if (Blocks[T].KeepGuard)
            Entry[T] = true;
          Owner[T] = Entry[T] ? T : Owner[I];
          Queue.push_back(T);
        } else if (!Entry[T] && Owner[T] != Owner[I]) {
          Entry[T] = true;
          Changed = true;
        }
      }
    }
  } while (Changed);
  if (Queue.size() != N)
    return false;

  std::vector<unsigned> Which(N), Position(N);
  for (unsigned I = 0; I < N; ++I)
    if (Entry[I]) {
      Which[I] = Sections.size();
      Sections.emplace_back().Layout.push_back(I);
    }
  // A private guard chain can collapse a number of these entries.
  // Count the visible sections after closing chains and repeating returns.
  const size_t Entries = Sections.size();
  if (Entries == 1 || LabelBudget < 2)
    return false;
  for (unsigned I = 0; I < N; ++I)
    if (!Entry[I]) {
      auto &Layout = Sections[Which[Owner[I]]].Layout;
      Position[I] = Layout.size();
      Layout.push_back(I);
    }

  // Each external destination gets one terminal, not a copy of the
  // destination's body. Edge copies still refer to the real successor.
  size_t Transfers = 0;
  llvm::DenseMap<unsigned, unsigned> Exits;
  for (auto &S : Sections) {
    const unsigned Root = S.Layout.front();
    S.Size = S.Layout.size();
    std::vector<Block> Local;
    Local.reserve(S.Size);
    Exits.clear();
    for (unsigned I = 0; I < S.Size; ++I) {
      auto &B = Local.emplace_back(Blocks[S.Layout[I]]);
      for (auto &E : B.Edges) {
        unsigned T = E.Target;
        if (Owner[T] == Root) {
          E.Target = Position[T];
          continue;
        }
        if (!T || !Entry[T])
          return false;
        auto [It, New] = Exits.try_emplace(T, S.Layout.size());
        E.Target = It->second;
        if (New) {
          S.Layout.push_back(T);
          ++Sections[Which[T]].Incoming;
          if (!LabeledSection::repeatReturn(Blocks[T]))
            ++Transfers;
        }
      }
    }
    // Each section can save at most one exit by falling through.
    // Even an ideal chain cannot erase the jump on a cycle.
    if (Transfers >= LabelBudget + Sections.size() - 1)
      return false;
    Local.resize(S.Layout.size());
    auto Plan = source_regions::build(Local, 0);
    if (!Plan)
      return false;
    S.Control = std::move(*Plan);
  }

  GuardedSections Groups{Blocks, Sections, Which, Position, Transfers, Work};
  Groups.closeGroups();
  // Repeating a terminal can leave just one jump to a guarded
  // section. Count it after layout, but only accept a straight path
  // if the initial split would already exceed the label budget.
  const bool Tight =
      Sections.size() > LabelBudget && Sections.size() == Entries;
  if (Tight && Transfers != 1)
    return false;

  // The last jump can fall through when the destination is next. Form
  // chains from their heads first, without moving a branch or edge copy.
  // If chains meet, keep a jump on the later one. A cycle always keeps
  // its backedge. No edge can lead back to the function's entry section.
  const unsigned Count = Sections.size();
  std::vector<unsigned> Next(Count, Count);
  std::vector<bool> Follows(Count), Placed(Count);
  for (unsigned I = 0; I < Count; ++I) {
    const auto &S = Sections[I];
    const auto &Code = S.Control.Code;
    if (Code.empty() || Code.back().K != Region::Body ||
        Code.back().Index < S.Size)
      continue;
    const unsigned To = Which[S.Layout[Code.back().Index]];
    Next[I] = To;
    Follows[To] = true;
  }
  // The preferred successor may already have been printed. When
  // the final choice has two exits, let its other arm fall through
  // instead, provided no chain already leads there. The old continuation
  // may include one straight-line block. Keep the whole path and its
  // copies together under the inverted test.
  auto Free = [&](unsigned To) { return !Placed[To] && !Follows[To]; };
  auto Alternate = [&](LabeledSection &S, bool AllowBody, auto Accept,
                       std::optional<unsigned> PrivateRead = std::nullopt) {
    auto &Code = S.Control.Code;
    if (Code.empty() || Code.back().K != Region::Body)
      return Count;
    auto Else = std::prev(Code.end());
    const bool Local = Else->Index < S.Size;
    if (Local) {
      if (!AllowBody)
        return Count;
      const auto &Last = Blocks[S.Layout[Else->Index]];
      if (!Last.Edges.empty() || Last.MustBeLast || Last.KeepGuard)
        return Count;
    }
    auto IncludeCopies = [&] {
      while (Else != Code.begin() && std::prev(Else)->K == Region::Copies)
        --Else;
    };
    IncludeCopies();
    if (AllowBody && !Local && Else != Code.begin() &&
        std::prev(Else)->K == Region::Body) {
      --Else;
      if (Else->Index >= S.Size)
        return Count;
      const auto &Work = Blocks[S.Layout[Else->Index]];
      if (Work.Edges.size() != 1 || Work.Switch ||
          (PrivateRead ? S.Layout[Else->Index] != *PrivateRead
                       : Work.KeepGuard))
        return Count;
      IncludeCopies();
    } else if (PrivateRead) {
      return Count;
    }
    if (Else == Code.begin())
      return Count;
    auto &Choice = *std::prev(Else);
    if (Choice.K != Region::If || !Choice.Arms.back().empty())
      return Count;
    auto &Arm = Choice.Arms.front();
    if (Arm.empty() || Arm.back().K != Region::Body ||
        Arm.back().Index < S.Size)
      return Count;
    const unsigned To = Which[S.Layout[Arm.back().Index]];
    if (!Accept(To))
      return Count;
    Region::List Tail;
    Tail.splice(Tail.end(), Code, Else, Code.end());
    Code.splice(Code.end(), Arm);
    Arm.swap(Tail);
    Choice.Condition = Choice.Condition.inverted();
    return To;
  };
  // Reserve the fallthroughs that need no extra nested work first.
  // Taking another chain's head too soon can cost more jumps downstream.
  std::vector<unsigned> Heads;
  for (bool Cycles : {false, true})
    for (unsigned I = 0; I < Count; ++I) {
      if (Follows[I] != Cycles || Placed[I])
        continue;
      Heads.push_back(I);
      for (unsigned At = I; At != Count; At = Next[At]) {
        Placed[At] = true;
        auto &To = Next[At];
        if (To != Count && Placed[To])
          To = Alternate(Sections[At], false, Free);
      }
    }

  // Only an unplaced chain head can be joined to another chain's end.
  for (unsigned I : Heads)
    Placed[I] = false;
  // Do this after choosing chains. Moving terminals into the local
  // graphs earlier can disturb a different arm's fallthrough.
  auto Returns = [&](unsigned I) {
    return LabeledSection::repeatReturn(Blocks[Sections[I].Layout.front()]);
  };
  // A shared return can hide the other exit inside several tests.
  // Keep the copies on their own edges and let those tests return
  // early, but only to reach a private chain without another jump.
  auto PastReturn = [&](LabeledSection &S) {
    const auto &Code = S.Control.Code;
    if (S.Control.Flags || S.Layout.size() != S.Size + 2 || Code.empty() ||
        Code.back().K != Region::Body || Code.back().Index < S.Size)
      return Count;
    const unsigned Last = Code.back().Index;
    if (!Returns(Which[S.Layout[Last]]))
      return Count;
    const unsigned To = Which[S.Layout[S.Size + (Last == S.Size)]];
    if (!Free(To) || Returns(To) || Sections[To].Incoming != 1)
      return Count;
    Groups.Work += S.Layout.size();
    if (Groups.Work > limits::ir::kSourceRegionWork)
      return Count;
    LabeledSection Flat;
    if (!Groups.rebuild({S.Layout.front()}, Flat, /*Limit=*/1))
      return Count;
    const auto &Plan = Flat.Control.Code;
    if (Plan.empty() || Plan.back().K != Region::Body ||
        Flat.Layout[Plan.back().Index] != Sections[To].Layout.front())
      return Count;
    Flat.Incoming = S.Incoming;
    S = std::move(Flat);
    return To;
  };
  std::vector<unsigned> Start(Count, Count), Before(Count, Count);
  for (unsigned I : Heads) {
    if (Placed[I])
      continue;
    for (unsigned At = I;; At = Next[At]) {
      Placed[At] = true;
      if (Returns(At))
        break;
      Start[At] = I;
      auto &S = Sections[At];
      auto &To = Next[At];
      // A repeated return does not need the next section. Give the
      // other arm a chance to fall through to a real destination.
      if (To == Count || Returns(To))
        To = Alternate(S, true, Free);
      // Repeated returns are printed in place, after the PHI copies.
      if (To == Count || Returns(To))
        To = PastReturn(S);
      if (To != Count)
        continue;
      const auto &Code = S.Control.Code;
      if (!Code.empty() && Code.back().K == Region::Body &&
          Code.back().Index >= S.Size)
        Before[Which[S.Layout[Code.back().Index]]] = At;
      break;
    }
  }

  // If two straight paths converge and the earlier choice can instead
  // fall through to a free chain, both paths can keep going. Replace
  // A -> B with A -> C and D -> B. Use disjoint chains so no new link
  // can close a cycle. D may be the last section of C's own chain.
  std::vector<bool> Joined(Count);
  for (unsigned I : Heads) {
    if (Start[I] != I || Joined[I])
      continue;
    for (unsigned At = I; Next[At] != Count; At = Next[At]) {
      unsigned D = Before[Next[At]];
      if (D == Count || Start[D] == I || Joined[Start[D]])
        continue;
      unsigned C = Alternate(Sections[At], true, [&](unsigned To) {
        return Start[To] == To && To != I && !Joined[To];
      });
      if (C == Count)
        continue;
      Joined[I] = Joined[C] = Joined[Start[D]] = true;
      Next[D] = Next[At];
      Next[At] = C;
      Start[C] = I;
      break;
    }
  }

  Groups.foldSideArms(
      Next, Start, [&](LabeledSection &S, unsigned At, unsigned Fall) {
        return Alternate(
                   S, true, [&](unsigned To) { return To == Which[Fall]; },
                   At) != Count;
      });
  std::vector<LabeledSection> Order;
  Order.reserve(Count);
  for (unsigned I : Heads) {
    if (Start[I] != I)
      continue;
    for (unsigned At = I; At != Count; At = Next[At]) {
      if (Sections[At].Layout.empty())
        continue;
      auto &S = Order.emplace_back(std::move(Sections[At]));
      unsigned To = Next[At];
      if (To == Count)
        break;
      S.Control.Code.pop_back();
      --Sections[To].Incoming;
      --Transfers;
    }
  }
  // Compare the explicit jumps left after laying out the chains, not
  // the temporary edges used to plan each section independently.
  Sections = std::move(Order);
  if (Tight && (Transfers || llvm::any_of(Sections, [](const auto &Part) {
                  return Part.Control.Flags ||
                         !GuardedSections::shallow(Part.Control.Code, 1);
                })))
    return false;
  return Sections.size() <= LabelBudget && Transfers < LabelBudget;
}
} // namespace

void LLVMCWriter::anchorRegionValue(const llvm::Instruction *I,
                                    std::string &Text) {
  if (SourceRecorder)
    if (auto Event = SourceRecorder->instruction(*I))
      Text = SourceRecorder->begin(*Event) + Text + SourceRecorder->end(*Event);
}

const llvm::PHINode *
LLVMCWriter::tryWritePhiReturn(const llvm::BasicBlock *From,
                               llvm::BasicBlock *To, int Level) {
  auto *Phi = llvm::dyn_cast<llvm::PHINode>(&To->front());
  auto Single = [&](const llvm::PHINode *P) {
    if (!P || !P->hasOneUse() || DeferredUnknownFlags.count(P) ||
        ValueTexts.count(P))
      return false;
    const auto *Ty = P->getType();
    return Ty->isIntegerTy(8) || Ty->isIntegerTy(16) || Ty->isIntegerTy(32) ||
           Ty->isIntegerTy(64);
  };
  if (!Single(Phi) || InferredVoid || ReturnsNoValue ||
      !PointerReturnType.empty())
    return nullptr;
  auto *In = Phi->getIncomingValueForBlock(From);
  auto *Last = To;
  auto *Result = Phi;
  llvm::CastInst *View = nullptr;
  // A split SEH return can pass through a shared integer view. The
  // caller checked the scopes and excluded other work in both blocks.
  if (auto *Edge = llvm::dyn_cast<llvm::UncondBrInst>(To->getTerminator())) {
    auto *C = llvm::dyn_cast<llvm::ConstantInt>(In);
    if (!C)
      return nullptr;
    Last = Edge->getSuccessor(0);
    Result = llvm::dyn_cast<llvm::PHINode>(&Last->front());
    if (!Single(Result))
      return nullptr;
    // Prior narrowing can leave a same-width PHI copy.
    auto *Input = Result->getIncomingValueForBlock(To);
    if (Input != Phi) {
      View = llvm::dyn_cast<llvm::CastInst>(Input);
      if (!View || View->getParent() != To || View->getOperand(0) != Phi ||
          !View->hasOneUse() ||
          !llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(View) ||
          View->hasPoisonGeneratingFlags() ||
          DeferredUnknownFlags.count(View) || ValueTexts.count(View))
        return nullptr;
      const auto Width = Result->getType()->getIntegerBitWidth();
      In = llvm::ConstantInt::get(C->getContext(),
                                  llvm::isa<llvm::SExtInst>(View)
                                      ? C->getValue().sext(Width)
                                      : C->getValue().zextOrTrunc(Width));
    }
  }
  auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Last->getTerminator());
  if (!Ret || Ret->getReturnValue() != Result)
    return nullptr;
  if (!llvm::isa<llvm::ConstantInt>(In) &&
      (!ValNames.count(In) || Analysis.Inlinable.count(In) ||
       DeferredUnknownFlags.count(In) || ValueTexts.count(In)))
    return nullptr;
  clearRegionPath();
  noteLabelPlace(From);
  llvm::SaveAndRestore<const llvm::Instruction *> Context(
      EmittingInstruction, From->getTerminator());
  auto Value = argumentOperand(*Result, In);
  anchorRegionValue(Phi, Value);
  noteLabelPlace(To);
  if (View)
    anchorRegionValue(View, Value);
  if (Result != Phi) {
    anchorRegionValue(Result, Value);
    noteLabelPlace(Ret->getParent());
  }
  EmittingInstruction = Ret;
  const auto Event =
      SourceRecorder ? SourceRecorder->instruction(*Ret) : std::nullopt;
  if (Event)
    OS << SourceRecorder->begin(*Event);
  writeReturn(*Ret, Level, std::move(Value));
  if (Event)
    OS << SourceRecorder->end(*Event);
  return Phi;
}

bool LLVMCWriter::tryWriteImageRegions(llvm::Function &Fn, int Indent) {
  // For a name alone, or whole integer arguments in their original
  // order, changing the statement layout needs no ABI reconstruction.
  // Leave implicit results, split values and source prototypes to their
  // existing projection.
  auto SimpleSignature = [&] {
    if (!DebugFn)
      return true;
    const auto &D = *DebugFn;
    if (D.IsVariadic || D.NoReturn || D.CallConv != DebugCallConv::Unknown ||
        D.ExplicitEntryDeclaration || !D.PrototypeDeclaration.empty())
      return false;
    if (!D.ReturnType && D.Params.empty())
      return true;
    auto Integer = [](const TypeRef &T, llvm::Type *Value) {
      return T && T->Kind == NdTypeKind::Int && Value->isIntegerTy() &&
             T->Size && T->Size <= Value->getIntegerBitWidth() / 8;
    };
    if (!D.takesParamsInOrder() || !Integer(D.ReturnType, Fn.getReturnType()) ||
        Fn.arg_size() != D.Params.size() || Fn.isVarArg())
      return false;
    for (auto &Arg : Fn.args()) {
      unsigned I = Arg.getArgNo();
      const auto Binding = debugParamBindingOf(I);
      if (!Binding || Binding->Index != I ||
          !Integer(D.Params[I].second, Arg.getType()))
        return false;
    }
    return true;
  };
  // Do not claim scopes with alternate entries, an addressable label or a
  // layout-specific join/cursor projection. They have separate owners.
  if ((!Opts.Image && !FunctionEntry) || !SimpleSignature() ||
      Fn.hasPersonalityFn() || !AddressLabelBlocks.empty() ||
      !JoinCallArgAllocas.empty() || !ForwardedFieldArgs.empty() ||
      !InlinedFallthroughBlocks.empty() || !FoldedJoinArms.empty() ||
      Fn.size() > limits::ir::kSourceRegionBlocks)
    return false;
  const bool EdgesOnly =
      Fn.getInstructionCount() >
      limits::backend::kLLVMCScalarRegionsBuildInstructionsLimit;

  // Without scanning operands we cannot tell whether a debug local
  // crosses a trapping read. Keep its existing projection. Also avoid
  // replanning a purely inline return with no referenced labels.
  if (EdgesOnly && (DebugFn || ReferencedBlocks.empty()))
    return false;

  // The layout scan can predict an inline return, yet the ordinary
  // writer may still need a jump after PHI transfers or when a split
  // return retains unused state markers. Plan those edges too.
  auto NeedsReturnPlan = [](const llvm::BasicBlock &BB) {
    const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(BB.getTerminator());
    if (!Ret)
      return false;
    if (!BB.phis().empty())
      return BB.phis().begin()->getNumIncomingValues() > 1;
    return BB.size() > 1 && llvm::all_of(BB, [&](const auto &I) {
             return &I == Ret ||
                    (I.use_empty() && llvm_source_unknown::isValue(&I));
           });
  };
  if (ReferencedBlocks.empty() && llvm::none_of(Fn, NeedsReturnPlan))
    return false;

  std::vector<Block> Blocks(Fn.size());
  // A PHI, deferred copy or omitted conversion transports availability.
  // Keep the guard on the actual reader so its trapping expression and
  // the work that depends on it stay in the same arm.
  auto KeepReadGuards = [&](const llvm::Value &V) {
    for (const auto *User : V.users()) {
      const auto *Read = llvm::cast<llvm::Instruction>(User);
      if (!llvm::isa<llvm::PHINode>(Read) &&
          !DeferredUnknownFlags.count(Read) && !OmittedUnknowns.count(Read))
        Blocks[BlockLayout.lookup(Read->getParent())].KeepGuard = true;
    }
  };
  // A deferred value with no payload traps just like a direct marker,
  // unless all the bits its readers need are known (valueStr).
  if (!EdgesOnly)
    for (const auto &[Value, Flag] : DeferredUnknownFlags)
      if (!ObservedKnownBits.count(Value) && isDeferredUnknownInput(Value))
        KeepReadGuards(*Value);

  std::vector<llvm::BasicBlock *> Layout;
  Layout.reserve(Fn.size());
  // Null denotes default. Shared case labels (including default) have a
  // single transfer on the edge from this switch to their common successor.
  using Labels = llvm::SmallVector<const llvm::ConstantInt *, 2>;
  llvm::DenseMap<unsigned, std::vector<Labels>> Switches;
  const llvm::SwitchInst *FirstSwitch = nullptr;
  for (auto &BB : Fn) {
    auto Index = static_cast<unsigned>(Layout.size());
    Layout.push_back(&BB);
    auto &B = Blocks[Index];
    auto *Term = BB.getTerminator();
    if (BB.hasAddressTaken() || BB.isEHPad() ||
        !llvm::isa<llvm::UncondBrInst, llvm::CondBrInst, llvm::SwitchInst,
                   llvm::ReturnInst, llvm::UnreachableInst>(Term))
      return false;
    // A few large basic blocks need not hide an ordinary loop. Beyond
    // the scalar scan budget, look only at the terminators. Preserve
    // every body and guard, and ask the writer to handle every PHI edge.
    // Do not scan call users, inspect expressions or group switch cases.
    if (EdgesOnly) {
      if (llvm::isa<llvm::SwitchInst>(Term))
        return false;
      B.KeepGuard = true;
      // A PHI followed only by a return of that PHI has no work beyond
      // the edge copies. Recognize it without scanning the body: the
      // normal writer still owns the copies and any availability checks.
      if (const auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Term))
        B.ReturnOnly = llvm::isa<llvm::PHINode>(BB.front()) &&
                       BB.front().getNextNode() == Ret &&
                       Ret->getReturnValue() == &BB.front();
      for (unsigned I = 0; I < Term->getNumSuccessors(); ++I) {
        auto *To = Term->getSuccessor(I);
        B.Edges.push_back({static_cast<unsigned>(BlockLayout.lookup(To)),
                           !To->phis().empty()});
      }
      continue;
    }
    for (auto &I : BB) {
      auto *Call = llvm::dyn_cast<llvm::CallInst>(&I);
      if (Call && Call->arg_empty() && llvm_source_unknown::isValue(Call))
        KeepReadGuards(I);
    }
    // Like an inlined value, a missing-state marker has no statement
    // of its own. Consumers still own the read (including PHI edges).
    // A live value does not make a return prefix freely duplicable.
    bool PureEdge = true;
    B.Empty = llvm::isa<llvm::CondBrInst, llvm::UncondBrInst>(Term) &&
              llvm::all_of(BB, [&](const auto &I) {
                if (&I == Term || llvm::isa<llvm::PHINode>(I))
                  return true;
                if (llvm_source_unknown::isValue(&I)) {
                  PureEdge &= I.use_empty();
                  return true;
                }
                PureEdge = false;
                return Analysis.Inlinable.count(&I) && !instructionIsPrinted(I);
              });
    // A return PHI can select a small expression over the values published
    // at a loop exit. Spell it after those copies, not before the loop or
    // on its retry edge. Never duplicate a read, call or named definition.
    auto ReturnStep = [&](const llvm::Instruction &I) {
      return I.getType()->isIntegerTy() && Analysis.Inlinable.count(&I) &&
             (llvm::isa<llvm::ZExtInst, llvm::SExtInst, llvm::TruncInst>(I) ||
              I.isBitwiseLogicOp() || I.getOpcode() == llvm::Instruction::Add ||
              I.getOpcode() == llvm::Instruction::Sub);
    };
    if (llvm::isa<llvm::UncondBrInst>(Term)) {
      auto *Next = Term->getSuccessor(0);
      if (llvm::isa<llvm::ReturnInst>(Next->getTerminator())) {
        auto Phis = Next->phis();
        const auto &Value = *BB.getFirstNonPHIIt();
        B.ReturnPrefix =
            llvm::hasNItemsOrLess(Phis.begin(), Phis.end(),
                                  limits::kMaxReturnTailStatements) &&
            (PureEdge || (Value.getNextNode() == Term && ReturnStep(Value) &&
                          Value.hasOneUse() &&
                          llvm::isa<llvm::PHINode>(*Value.user_begin())));
      }
    }
    if (llvm::isa<llvm::ReturnInst>(Term)) {
      size_t Size = 0;
      B.ReturnOnly = llvm::all_of(BB, [&](const auto &I) {
        if (&I == Term || llvm::isa<llvm::PHINode>(I))
          return true;
        return ++Size <= limits::kMaxReturnTailStatements && ReturnStep(I);
      });
    }
    auto Add = [&](const llvm::BasicBlock *To) {
      // A split edge can feed a cycle of dead register PHIs. Ask the
      // parallel-copy writer before making a branch just for that edge.
      const bool Copies = llvm::any_of(To->phis(), [&](const auto &Phi) {
        return phiIncomingIsPrinted(&Phi, Phi.getIncomingValueForBlock(&BB),
                                    /*ForceMaterialized=*/true);
      });
      B.Edges.push_back(
          {static_cast<unsigned>(BlockLayout.lookup(To)), Copies});
    };
    if (auto *SW = llvm::dyn_cast<llvm::SwitchInst>(Term)) {
      if (!FirstSwitch)
        FirstSwitch = SW;
      B.Switch = true;
      auto &Groups = Switches[Index];
      llvm::DenseMap<const llvm::BasicBlock *, size_t> Seen;
      auto Label = [&](const llvm::BasicBlock *To, const llvm::ConstantInt *C) {
        auto [It, First] = Seen.try_emplace(To, Groups.size());
        if (First) {
          Add(To);
          Groups.emplace_back();
        }
        Groups[It->second].push_back(C);
      };
      for (const auto &C : SW->cases())
        Label(C.getCaseSuccessor(), C.getCaseValue());
      Label(SW->getDefaultDest(), nullptr);
    } else {
      for (unsigned I = 0; I < Term->getNumSuccessors(); ++I)
        Add(Term->getSuccessor(I));
    }
  }
  llvm::DenseMap<const llvm::BasicBlock *, PhiGuard> Guards;
  if (!EdgesOnly)
    for (auto &BB : Fn)
      if (auto Guard = guardedJoin(BB);
          Guard && !Analysis.DeadFrameStores.count(Guard->Value) &&
          !DeferredUnknownFlags.count(Guard->Value) &&
          llvm::all_of(Guard->Value->incoming_values(), [&](llvm::Value *V) {
            return phiIncomingIsPrinted(Guard->Value, V,
                                        /*ForceMaterialized=*/true);
          })) {
        auto &Test = Blocks[BlockLayout.lookup(Guard->Branch->getParent())];
        Test.Edges = {{static_cast<unsigned>(BlockLayout.lookup(&BB)), true}};
        // The continuation is reached through either the guarded block
        // or the original bypass. Both edges' transfers now belong inside
        // the guarded region, not on the plan's unconditional fallthrough.
        auto &Join = Blocks[BlockLayout.lookup(&BB)];
        // Even if all its arithmetic was inlined, the body now emits the
        // guard and both sets of PHI copies.
        Join.Empty = false;
        Join.Edges.front().HasCopies = false;
        Guards.try_emplace(&BB, *Guard);
      }

  // A sequence of optional operations can have two copies of every
  // following test, one after the call and one on its bypass. Reuse
  // the empty test block in the display plan, not in the source IR.
  // No incoming PHI, outgoing copy or guarded read may change paths.
  llvm::DenseMap<unsigned, const llvm::ICmpInst *> SharedTests;
  for (const auto &Head : Blocks) {
    if (Head.Switch || Head.Edges.size() != 2)
      continue;
    unsigned A = Head.Edges[0].Target, B = Head.Edges[1].Target;
    if (!Blocks[A].Empty)
      std::swap(A, B);
    const auto &X = Blocks[A];
    auto &Y = Blocks[B];
    if (!X.Empty || Y.Empty || X.Switch || Y.Switch || X.KeepGuard ||
        Y.KeepGuard || X.Edges.size() != 2 || Y.Edges.size() != 2 ||
        !Layout[A]->phis().empty() || SharedTests.count(A))
      continue;
    auto SameEdge = [&](unsigned I) {
      const auto &E = X.Edges[I], &F = Y.Edges[I];
      return E.Target == F.Target && E.Target != A && E.Target != B &&
             !E.HasCopies && !F.HasCopies;
    };
    if (!SameEdge(0) || !SameEdge(1))
      continue;
    const auto *L = argumentBitTest(*Layout[A]);
    const auto *R = argumentBitTest(*Layout[B]);
    if (!L || !R || L->getPredicate() != R->getPredicate() ||
        L->getOperand(1) != R->getOperand(1) ||
        !llvm::cast<llvm::Instruction>(L->getOperand(0))
             ->isIdenticalTo(llvm::cast<llvm::Instruction>(R->getOperand(0))) ||
        !Analysis.Inlinable.count(R) ||
        !Analysis.Inlinable.count(R->getOperand(0)))
      continue;
    SharedTests.try_emplace(A, R);
    Y.Edges = {{A, false}};
  }

  // A named function may have a typed local whose only apparent
  // definition lies beyond a trap. Keep these joins visible. For a
  // plain image, try the same split if the whole graph did not fit.
  const bool Guarded = !EdgesOnly && llvm::any_of(Blocks, [](const Block &B) {
    return B.KeepGuard;
  });
  std::vector<LabeledSection> Sections;
  if (!DebugFn || !Guarded) {
    if (auto Plan = source_regions::build(Blocks, 0)) {
      // With opaque statements, accept only direct control. Never
      // transport a possibly missing value across saved decisions.
      if (EdgesOnly && Plan->Flags)
        return false;
      Sections.push_back(
          {{}, static_cast<unsigned>(Blocks.size()), std::move(*Plan)});
    }
  }
  if (Sections.empty() &&
      (!Guarded ||
       !planGuardedSections(Blocks, ReferencedBlocks.size(), Sections)))
    return false;

  if (!DebugFn && FirstSwitch && tryWriteReturnSwitch(Fn, *FirstSwitch, Indent))
    return true;
  unsigned Count = 0;
  for (const auto &S : Sections)
    Count += S.Control.Flags;
  std::vector<std::string> Flags;
  if (Count) {
    reserveRegionNames(Fn);
    // Number local decisions independently of register and temporary names.
    llvm::SaveAndRestore<int> Number(NextVar, 0);
    for (unsigned I = 0; I < Count; ++I)
      Flags.push_back(freshVar("guard"));
  }
  // The region replaces the terminator, not just a subexpression.
  // Record the instruction on the finished condition so that private
  // delimiters cannot affect negation or comparison simplification.
  const LabeledSection *Active = nullptr;
  unsigned Offset = 0;
  auto Original = [&](unsigned I) {
    return Active->Layout.empty() ? I : Active->Layout[I];
  };
  auto Condition = [&](Test T) -> std::string {
    if (T.K == Test::Constant)
      return T.Invert ? "0" : "1";
    if (T.K == Test::Flag)
      return T.Invert ? "!" + Flags[Offset + T.Index] : Flags[Offset + T.Index];
    // An inline test no longer needs a Body operation, but starts a
    // distinct path just as it did when Body visited its instructions.
    T.Index = Original(T.Index);
    if (Blocks[T.Index].Empty)
      clearRegionPath();
    const auto *Br =
        llvm::cast<llvm::CondBrInst>(Layout[T.Index]->getTerminator());
    llvm::SaveAndRestore<const llvm::Instruction *> Context(EmittingInstruction,
                                                            Br);
    const auto *V = Br->getCondition();
    auto Text = condStr(V);
    if (T.Invert)
      Text = invertCondition(V, std::move(Text));
    if (!SourceRecorder)
      return Text;
    if (const auto *Other = SharedTests.lookup(T.Index)) {
      // Both paths now navigate to this spelling of the test.
      for (const auto *Cmp : {llvm::cast<llvm::ICmpInst>(V), Other}) {
        anchorRegionValue(llvm::cast<llvm::Instruction>(Cmp->getOperand(0)),
                          Text);
        anchorRegionValue(Cmp, Text);
      }
      anchorRegionValue(Other->getParent()->getTerminator(), Text);
    } else if (const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(V);
               Cmp && Analysis.Inlinable.count(Cmp) &&
               !instructionIsPrinted(*Cmp)) {
      // A comparison with no line of its own belongs to its operand of
      // the condition, even when the header carries two branches.
      anchorRegionValue(Cmp, Text);
    }
    anchorRegionValue(Br, Text);
    return Text;
  };
  auto Simple = [&](Test T) {
    if (T.K != Test::Branch)
      return T.K == Test::Flag;
    auto *Br = llvm::cast<llvm::CondBrInst>(
        Layout[Original(T.Index)]->getTerminator());
    const auto *V = Br->getCondition();
    // A value already printed on its path is as short as an
    // argument. Do not expand a deferred read or an inline definition.
    auto Name = [&](const llvm::Value *X) {
      return llvm::isa<llvm::Argument, llvm::ConstantInt,
                       llvm::ConstantPointerNull>(X) ||
             (ValNames.count(X) && !Analysis.Inlinable.count(X) &&
              !ValueTexts.count(X) && !DeferredUnknownFlags.count(X));
    };
    if (Name(V))
      return true;
    auto Operand = [&](const llvm::Value *X) {
      if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(X))
        if (Cast->isIntegerCast() && Analysis.Inlinable.count(Cast))
          X = Cast->getOperand(0);
      return Name(X);
    };
    const auto *Cmp = llvm::dyn_cast<llvm::ICmpInst>(V);
    return Cmp && Operand(Cmp->getOperand(0)) && Operand(Cmp->getOperand(1));
  };
  // bool take = false; if (p) take = q;  ->  bool take = p && q;
  // With a true default only the bypass sets the result unconditionally.
  // Keep both original tests in order, including their source locations.
  auto GuardedValue = [&](const Region &Init,
                          const Region &Gate) -> std::optional<std::string> {
    if (Init.Condition.K != Test::Constant || Gate.K != Region::If ||
        !Gate.Arms[1].empty() || Gate.Arms[0].size() != 1)
      return std::nullopt;
    const auto &Update = Gate.Arms[0].front();
    auto Operand = [&](Test T) {
      return (T.K != Test::Flag || T.Index != Init.Index) && Simple(T);
    };
    if (Update.K != Region::Set || Update.Index != Init.Index ||
        !Operand(Gate.Condition) || !Operand(Update.Condition))
      return std::nullopt;
    bool IsAnd = Init.Condition.Invert;
    auto Left = Condition(IsAnd ? Gate.Condition : Gate.Condition.inverted());
    auto Right = Condition(Update.Condition);
    return joinLogicalConditions(std::move(Left), std::move(Right), IsAnd);
  };
  auto Copies = [&](const llvm::BasicBlock *From, const llvm::BasicBlock *To,
                    int Level) {
    clearRegionPath();
    llvm::SaveAndRestore<const llvm::Instruction *> Context(
        EmittingInstruction, From->getTerminator());
    writePhiCopies(From, To, Level, /*ForceMaterialized=*/true);
  };
  // The whole join will disappear. An isolated final PHI makes its
  // local unnecessary if we can return the selected value directly.
  auto ReturnCopy = [&](llvm::BasicBlock *From, llvm::BasicBlock *To,
                        int Level) {
    if (!llvm::isa<llvm::ReturnInst>(To->getTerminator()) ||
        To->front().getNextNode() != To->getTerminator())
      return false;
    const auto *Phi = tryWritePhiReturn(From, To, Level);
    if (Phi)
      FoldedLocalNames.push_back(getName(Phi));
    return Phi != nullptr;
  };
  auto CanJoin = [](const Region::List &Arm) {
    return Arm.size() == 1 && Arm.front().K == Region::If;
  };
  // Count references only in sections with an immediate consumer. Even
  // a later write would still need the declaration in this scope.
  llvm::SmallVector<unsigned> References;
  auto SingleTest = [&](const Region &Use, unsigned Index) {
    if (Use.K != Region::If || Use.Condition.K != Test::Flag ||
        Use.Condition.Index != Index || !Use.Arms[1].empty() ||
        CanJoin(Use.Arms[0]))
      return false;
    if (References.empty()) {
      References.resize(Active->Control.Flags);
      auto Visit = [&](auto &&Self, const Region::List &Body) -> void {
        for (const auto &Step : Body) {
          if (Step.K == Region::Set)
            ++References[Step.Index];
          if (Step.Condition.K == Test::Flag)
            ++References[Step.Condition.Index];
          for (const auto &Arm : Step.Arms)
            Self(Self, Arm);
        }
      };
      Visit(Visit, Active->Control.Code);
    }
    // The initializer, the guarded assignment and this one test.
    return References[Index] == 3;
  };
  auto Write = [&](auto &&Self, const Region::List &Code, int Level) -> void {
    for (auto Pos = Code.begin(); Pos != Code.end(); ++Pos) {
      const auto &R = *Pos;
      std::optional<std::string> Direct;
      switch (R.K) {
      case Region::Body: {
        clearRegionPath();
        auto *BB = Layout[Original(R.Index)];
        if (!Active->local(R.Index, Blocks)) {
          emitIndent(Level);
          OS << "goto " << blockLabel(BB) << ";\n";
          break;
        }
        const auto It = Guards.find(BB);
        if (It != Guards.end()) {
          const auto &G = It->second;
          std::string Value = getName(G.Value);
          anchorRegionValue(G.Branch, Value);
          emitIndent(Level);
          OS << "if (" << Value << ") {\n";
        }
        for (auto I = BB->begin(); I != BB->end();) {
          auto &Inst = *I++;
          if (llvm::isa<llvm::PHINode, llvm::UncondBrInst, llvm::CondBrInst,
                        llvm::SwitchInst>(Inst))
            continue;
          // Only fuse an immediately extracted success bit into its own
          // definition. Keep a separately observed old word, a deferred
          // value, or an inlined extract on the ordinary aggregate path.
          const llvm::ExtractValueInst *Flag = nullptr;
          if (auto *CAS = llvm::dyn_cast<llvm::AtomicCmpXchgInst>(&Inst);
              CAS && CAS->hasOneUse() &&
              CAS->getCompareOperand()->getType()->isIntegerTy() &&
              !Analysis.Inlinable.count(CAS->getCompareOperand())) {
            auto *Use =
                llvm::dyn_cast<llvm::ExtractValueInst>(CAS->getNextNode());
            if (Use && Use->getAggregateOperand() == CAS &&
                Use->getNumIndices() == 1 && Use->getIndices().front() == 1 &&
                ValNames.count(Use) && !ValueTexts.count(Use) &&
                !DeferredUnknownFlags.count(Use) &&
                instructionIsPrinted(*Use)) {
              Flag = Use;
              ++I;
            }
          }
          writeInstruction(Inst, Level + (It != Guards.end()), Flag);
        }
        if (It != Guards.end()) {
          const auto *Next = BB->getTerminator()->getSuccessor(0);
          if (!Next->phis().empty()) {
            Copies(BB, Next, Level + 1);
            emitIndent(Level);
            OS << "} else {\n";
            Copies(It->second.Branch->getParent(), Next, Level + 1);
          }
          emitIndent(Level);
          OS << "}\n";
        }
        break;
      }
      case Region::Copies: {
        auto Next = std::next(Pos);
        if (!EdgesOnly && Next != Code.end() && Next->K == Region::Body &&
            Next->Index == R.Target && Active->local(R.Target, Blocks) &&
            ReturnCopy(Layout[Original(R.Index)], Layout[Original(R.Target)],
                       Level))
          ++Pos;
        else
          Copies(Layout[Original(R.Index)], Layout[Original(R.Target)], Level);
        break;
      }
      case Region::Declare: {
        std::optional<std::string> Init;
        if (auto Next = std::next(Pos); Next != Code.end() &&
                                        Next->K == Region::Set &&
                                        Next->Index == R.Index) {
          Pos = Next;
          auto Gate = std::next(Next);
          if (Gate != Code.end())
            Init = GuardedValue(*Next, *Gate);
          if (Init) {
            Pos = Gate;
            auto Use = std::next(Gate);
            if (Use != Code.end() && SingleTest(*Use, R.Index)) {
              Direct =
                  Use->Condition.Invert ? "!(" + *Init + ")" : std::move(*Init);
              Pos = Use;
            }
          } else
            Init = Condition(Next->Condition);
        }
        if (!Direct) {
          emitIndent(Level);
          // condStr may spell an i1 comparison as the original wide operand.
          // Conversion to bool tests all its bits, not just the lowest byte.
          OS << "bool " << Flags[Offset + R.Index];
          if (Init)
            OS << " = " << *Init;
          OS << ";\n";
          break;
        }
        [[fallthrough]];
      }
      case Region::If: {
        const Region *First = &*Pos;
        const Region *Current = First;
        emitIndent(Level);
        for (;;) {
          // Prefer a chain whichever successor supplied the next test.
          // An intervening statement, including a copy, still needs braces.
          const auto &Arms = Current->Arms;
          // No transfer or prefix can run between two such tests. Render
          // each condition once and retain both branch observations.
          if (Arms[1].empty() && CanJoin(Arms[0])) {
            const Region &Inner = Arms[0].front();
            if (Inner.Arms[1].empty() && Simple(Current->Condition) &&
                Simple(Inner.Condition)) {
              auto Left = Condition(Current->Condition);
              auto Right = Condition(Inner.Condition);
              OS << "if ("
                 << joinLogicalConditions(std::move(Left), std::move(Right),
                                          /*IsAnd=*/true)
                 << ") {\n";
              Self(Self, Inner.Arms[0], Level + 1);
              emitIndent(Level);
              OS << "}\n";
              break;
            }
          }
          const bool Flip =
              !Arms[1].empty() && !CanJoin(Arms[1]) && CanJoin(Arms[0]);
          Test T = Current->Condition;
          auto Text =
              Direct ? std::move(*Direct) : Condition(Flip ? T.inverted() : T);
          // No PHI, edge copy or continuation may be hidden by a
          // one-line guard. Let the normal instruction writer emit the return.
          if (Arms[1].empty() && Arms[0].size() == 1 &&
              Arms[0].front().K == Region::Body && !AfterCxxThrow &&
              WrappedFinallyNormalExit.empty() && Simple(T)) {
            const auto Id = Arms[0].front().Index;
            const auto *BB = Layout[Original(Id)];
            if (Active->local(Id, Blocks) && BB->size() == 1 &&
                llvm::isa<llvm::ReturnInst>(BB->front())) {
              writeGuardedReturn(
                  OS.stream(), Text, Level, Current != First, SourceRecorder,
                  [&](llvm::raw_ostream &Buffer) {
                    llvm::SaveAndRestore Redirect(OS, LLVMCOut(Buffer));
                    Self(Self, Arms[0], 0);
                  });
              break;
            }
          }
          // Keep short loop guards on one line. An edge copy still
          // needs the whole arm and its original scope.
          if (Arms[1].empty() && Arms[0].size() == 1 &&
              (Arms[0].front().K == Region::Break ||
               Arms[0].front().K == Region::Continue) &&
              Simple(T) &&
              fitsShortGuard(Text, Level, Current != First, SourceRecorder)) {
            OS << "if (" << Text << ") ";
            Self(Self, Arms[0], 0);
            break;
          }
          OS << "if (" << Text << ") {\n";
          Self(Self, Arms[Flip], Level + 1);
          emitIndent(Level);
          const auto &Other = Arms[!Flip];
          if (CanJoin(Other)) {
            OS << "} else ";
            Current = &Other.front();
            continue;
          }
          if (!Other.empty()) {
            OS << "} else {\n";
            Self(Self, Other, Level + 1);
            emitIndent(Level);
          }
          OS << "}\n";
          break;
        }
        break;
      }
      case Region::Switch: {
        auto *SW = llvm::cast<llvm::SwitchInst>(
            Layout[Original(R.Index)]->getTerminator());
        const auto &Groups = Switches.find(Original(R.Index))->second;
        llvm::SaveAndRestore<const llvm::Instruction *> Context(
            EmittingInstruction, SW);
        auto Selector = switchSelector(*SW);
        anchorRegionValue(SW, Selector);
        emitIndent(Level);
        OS << "switch (" << Selector << ") {\n";
        for (auto [Index, Arm] : llvm::enumerate(R.Arms)) {
          CaseLabelRow Row;
          for (auto *Value : Groups[Index]) {
            if (Value) {
              const auto Label = switchLabel(*SW, Value, /*Normalize=*/true);
              Row.start(OS.stream(), Level, Label, SourceRecorder);
              OS << "case " << Label << ":";
            } else {
              Row.start(OS.stream(), Level, {}, SourceRecorder);
              OS << "default:";
            }
          }
          OS << " {\n";
          Self(Self, Arm, Level + 1);
          emitIndent(Level);
          OS << "}\n";
        }
        emitIndent(Level);
        OS << "}\n";
        break;
      }
      case Region::Loop:
      case Region::DoWhile:
        emitIndent(Level);
        if (R.K == Region::Loop)
          OS << "while (" << Condition(R.Condition) << ") {\n";
        else
          OS << "do {\n";
        Self(Self, R.Arms.front(), Level + 1);
        emitIndent(Level);
        if (R.K == Region::Loop)
          OS << "}\n";
        else
          OS << "} while (" << Condition(R.Condition) << ");\n";
        break;
      case Region::Break:
      case Region::Continue:
        emitIndent(Level);
        OS << (R.K == Region::Break ? "break;\n" : "continue;\n");
        break;
      case Region::Set:
        emitIndent(Level);
        OS << Flags[Offset + R.Index] << " = " << Condition(R.Condition)
           << ";\n";
        break;
      }
    }
  };
  for (const auto &S : Sections) {
    Active = &S;
    References.clear();
    const auto &Code = S.Control.Code;
    const bool Label = S.Incoming != 0;
    // A label must be followed by a statement, not a declaration.
    const bool Wrap =
        Label && (Code.empty() || Code.front().K == Region::Declare);
    if (Label)
      OS << blockLabel(Layout[Original(0)]) << (Wrap ? ": {\n" : ":\n");
    Write(Write, Code, Indent + Wrap);
    if (Wrap)
      OS << "}\n";
    Offset += S.Control.Flags;
  }
  clearRegionPath();
  return true;
}
} // namespace neverd
