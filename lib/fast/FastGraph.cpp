//===- FastGraph.cpp - Blocks of an explored function ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Block formation for the fast route.
///
//===----------------------------------------------------------------------===//

#include "FastGraph.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <numeric>

using namespace neverd;
using namespace neverd::fast;

// Combine two equal jumps and the edge to the parent into one jump.
// Their lengths are 1, 3, 7, ... so a long climb can skip most parents
// with a single link per block. Both arrays reuse the walk's scratch space.
void FunctionGraph::indexDominator(uint32_t Id) {
  auto &Length = BlockOf;
  const auto Parent = Blocks[Id].Dominator;
  if (Parent != NoBlock) {
    const auto Next = DominatorJumps[Parent];
    if (Next != NoBlock && Length[Parent] == Length[Next]) {
      DominatorJumps[Id] = DominatorJumps[Next];
      Length[Id] = 1 + 2 * Length[Parent];
      return;
    }
  }
  DominatorJumps[Id] = Parent;
  Length[Id] = Parent == NoBlock ? 0 : 1;
}

void FunctionGraph::indexDominators() {
  if (Order.size() < fast::limits::kMinDominatorJumpBlocks) {
    DominatorJumps.clear();
    return;
  }
  DominatorJumps.resize(Blocks.size());
  BlockOf.resize(Blocks.size());
  for (uint32_t Id : Order)
    indexDominator(Id);
}

// Semi-NCA for a graph whose late edges invalidate the forward solution.
// A chain of overlapping loops can otherwise require one full pass per
// block. The DFS parent is in Dominator on entry. Number zero stands for
// the common root above the function entry and all exception entries.
void FunctionGraph::resolveIrreducible(llvm::ArrayRef<uint32_t> Preorder) {
  struct Label {
    uint32_t Number = 0;
    uint32_t Ancestor = NoBlock;
    uint32_t Best = 0;
  };
  std::vector<Label> Labels(Blocks.size());
  for (uint32_t I = 0; I < Preorder.size(); ++I) {
    const uint32_t Id = Preorder[I];
    Labels[Id] = {I + 1, Blocks[Id].Dominator, 0};
  }

  // On the path from a later predecessor to the first ancestor numbered
  // at most Stop, take the minimum semidominator, excluding that ancestor.
  // Compress the path as we return. Stop only decreases, so every vertex
  // skipped by a compressed link still contributes to the next minimum.
  auto Minimum = [&](uint32_t From, uint32_t Stop) {
    if (Labels[From].Number <= Stop)
      return Labels[From].Number;
    uint32_t Id = From;
    while (Labels[Id].Ancestor != NoBlock &&
           Labels[Labels[Id].Ancestor].Number > Stop) {
      Stack.push_back(Id);
      Id = Labels[Id].Ancestor;
    }
    while (!Stack.empty()) {
      Label &L = Labels[Stack.back()];
      Stack.pop_back();
      const Label &Above = Labels[L.Ancestor];
      L.Best = std::min(L.Best, Above.Best);
      L.Ancestor = Above.Ancestor;
    }
    return Labels[From].Best;
  };
  auto &Semi = DominatorJumps;
  for (uint32_t Id : llvm::reverse(Preorder)) {
    Label &L = Labels[Id];
    if (Id != Entry && !Blocks[Id].ExceptionEntry) {
      L.Best = L.Number;
      for (uint32_t Pred : preds(Blocks[Id]))
        if (Labels[Pred].Number)
          L.Best = std::min(L.Best, Minimum(Pred, L.Number));
    }
    Semi[Id] = L.Best ? Preorder[L.Best - 1] : NoBlock;
  }

  // The immediate dominator is the common ancestor of the DFS parent
  // and the semidominator in the dominator tree. Both are on the DFS
  // path to Id. In reverse postorder every parent already has its final
  // links, and each semidominator slot can become a jump as we pass it.
  for (uint32_t Id : Order) {
    auto &Parent = Blocks[Id].Dominator;
    if (Semi[Id] == NoBlock)
      Parent = NoBlock;
    else {
      const uint32_t Stop = Blocks[Semi[Id]].OrderIndex;
      while (Parent != NoBlock && Blocks[Parent].OrderIndex > Stop)
        Parent = towardDominator(Parent, Stop);
    }
    indexDominator(Id);
  }
  if (Order.size() < fast::limits::kMinDominatorJumpBlocks)
    DominatorJumps.clear();
}

void FunctionGraph::build(const ExploredFunction &Function,
                          llvm::ArrayRef<JumpCases> CaseTargets, bool SplitGaps,
                          llvm::ArrayRef<Choice> Selected) {
  const std::vector<ExploredInstruction> &Instructions = Function.Instructions;
  const uint32_t N = static_cast<uint32_t>(Instructions.size());
  Blocks.clear();
  Preds.clear();
  Cases.clear();
  CaseIndices.clear();
  Order.clear();
  EvaluationOrder.clear();
  DominatorJumps.clear();
  Entry = NoBlock;
  Topological = true;
  if (N == 0)
    return;

  Leader.assign(N, 0);
  auto Mark = [&](va_t Address) {
    const uint32_t I = Function.indexOf(Address);
    if (I != UINT32_MAX)
      Leader[I] = 1;
    return I;
  };
  Leader[0] = 1;
  if (SplitGaps)
    for (uint32_t I = 0; I < N; ++I)
      if (Instructions[I].Gap) {
        Leader[I] = 1;
        if (I + 1 < N)
          Leader[I + 1] = 1;
      }
  const uint32_t EntryInstruction = Mark(Function.Entry);
  for (va_t Address : Function.ExceptionEntries)
    Mark(Address);
  for (const auto &[Jump, Targets] : CaseTargets)
    for (const JumpCase &C : Targets)
      Mark(C.Target);
  // Until the blocks are numbered, keep the destination index of each
  // direct jump in the slot that will hold the jump's own block number.
  BlockOf.resize(N);
  for (uint32_t I = 0; I < N; ++I) {
    const ExploredInstruction &Insn = Instructions[I];
    const bool Jumps = Insn.Leaves == Transfer::Jump ||
                       Insn.Leaves == Transfer::ConditionalJump;
    BlockOf[I] = Jumps && !Insn.LeavesFunction ? Mark(Insn.Target) : UINT32_MAX;
    // Whatever follows an instruction that can send control elsewhere, or
    // does not adjoin the next one, starts a block.
    if (I + 1 == N)
      continue;
    const va_t End = Insn.Address + Insn.Size;
    const va_t Next = Instructions[I + 1].Address;
    if (Insn.Leaves != Transfer::None || Insn.CallNeverReturns ||
        Insn.FallsIntoEntry || End != Next)
      Leader[I + 1] = 1;
    // Another stream may have any number of starts inside this
    // instruction. Its fallthrough belongs to the actual end address.
    if (End > Next && Insn.fallsThrough())
      Mark(End);
  }

  for (uint32_t I = 0; I < N;) {
    Block B;
    B.First = I;
    const uint32_t Id = static_cast<uint32_t>(Blocks.size());
    // A direct jump always ends its block. Save its target before
    // replacing instruction indices with block numbers.
    do {
      B.Taken = BlockOf[I];
      BlockOf[I++] = Id;
    } while (I < N && !Leader[I]);
    B.Count = I - B.First;
    Blocks.push_back(B);
  }
  auto BlockAt = [&](va_t Address) {
    const uint32_t I = Function.indexOf(Address);
    return I == UINT32_MAX ? NoBlock : BlockOf[I];
  };

  if (EntryInstruction != UINT32_MAX)
    Entry = BlockOf[EntryInstruction];
  for (va_t Address : Function.ExceptionEntries)
    if (const uint32_t B = BlockAt(Address); B != NoBlock)
      Blocks[B].ExceptionEntry = true;
  for (const ExploredFunction::LandingRange &Range : Function.LandingRanges)
    if (const uint32_t B = BlockAt(Range.Pad);
        B != NoBlock && Blocks[B].ExceptionEntry)
      Blocks[B].LandingPad = true;
  for (Block &B : Blocks) {
    const uint32_t LastIndex = B.First + B.Count - 1;
    const ExploredInstruction &Last = Instructions[LastIndex];
    if (B.Taken != NoBlock)
      B.Taken = BlockOf[B.Taken];
    if (Last.fallsThrough() && LastIndex + 1 < N) {
      const va_t End = Last.Address + Last.Size;
      const va_t Next = Instructions[LastIndex + 1].Address;
      if (End == Next)
        B.Next = BlockOf[LastIndex + 1];
      else if (End > Next)
        B.Next = BlockAt(End);
    }
    if (Last.Leaves == Transfer::IndirectJump)
      for (const auto &[Jump, Targets] : CaseTargets)
        if (Jump == Last.Address) {
          B.FirstCase = static_cast<uint32_t>(Cases.size());
          for (const JumpCase &C : Targets)
            if (const uint32_t Case = BlockAt(C.Target); Case != NoBlock) {
              Cases.push_back(Case);
              CaseIndices.push_back(C.Index);
            }
          B.CaseCount = static_cast<uint32_t>(Cases.size()) - B.FirstCase;
          break;
        }
  }

  for (const Choice &Test : Selected) {
    Block &B = Blocks[Test.Id];
    (Test.Taken ? B.Next : B.Taken) = NoBlock;
  }

  // Predecessors, one entry for each edge.
  for (const Block &B : Blocks)
    forEachSuccessor(B, [&](uint32_t S) { ++Blocks[S].PredCount; });
  uint32_t Total = 0;
  for (Block &B : Blocks) {
    B.FirstPred = Total;
    Total += B.PredCount;
    B.PredCount = 0;
  }
  Preds.resize(Total);
  for (uint32_t Id = 0; Id < Blocks.size(); ++Id)
    forEachSuccessor(Blocks[Id], [&](uint32_t S) {
      Block &To = Blocks[S];
      Preds[To.FirstPred + To.PredCount++] = Id;
    });

  // Walk each tree of the forest in the same order for postorder and
  // (when needed) preorder. Neither walk recurses on the host stack.
  auto &Cursor = DominatorJumps;
  Cursor.assign(Blocks.size(), 0);
  Seen.assign(Blocks.size(), 0);
  auto DepthFirst = [&](uint32_t Root, auto Enter, auto Finish) {
    if (Root == NoBlock || Seen[Root])
      return;
    Stack.clear();
    Stack.push_back(Root);
    Seen[Root] = 1;
    Enter(Root, NoBlock);
    while (!Stack.empty()) {
      const uint32_t Id = Stack.back();
      const Block &B = Blocks[Id];
      const uint32_t Successors =
          (B.Taken != NoBlock) + (B.Next != NoBlock) + B.CaseCount;
      bool Pushed = false;
      while (Cursor[Id] < Successors) {
        // The cases first and the fall-through last: what a walk visits
        // last comes first in the reversed order, right after its block.
        const uint32_t K = Cursor[Id]++;
        uint32_t S;
        if (K < B.CaseCount)
          S = Cases[B.FirstCase + K];
        else if (B.Taken != NoBlock && K == B.CaseCount)
          S = B.Taken;
        else
          S = B.Next;
        if (!Seen[S]) {
          Seen[S] = 1;
          Enter(S, Id);
          Stack.push_back(S);
          Pushed = true;
          break;
        }
      }
      if (!Pushed) {
        Finish(Id);
        Stack.pop_back();
      }
    }
  };
  auto PostOrder = [&](uint32_t Root) {
    DepthFirst(
        Root, [](uint32_t, uint32_t) {},
        [&](uint32_t Id) { Order.push_back(Id); });
  };
  PostOrder(Entry);
  std::reverse(Order.begin(), Order.end());
  const size_t FromEntry = Order.size();
  unsigned Unwinding = 0;
  for (uint32_t Id = 0; Id < Blocks.size(); ++Id)
    if (Blocks[Id].ExceptionEntry && !Seen[Id]) {
      const size_t Begin = Order.size();
      PostOrder(Id);
      std::reverse(Order.begin() + Begin, Order.end());
      ++Unwinding;
    }
  // A discarded arm can still have an edge into a reachable join.
  // A backwards walk starting there must not visit that arm.
  if (!Selected.empty() && Order.size() != Blocks.size()) {
    for (uint32_t Id : Order) {
      Block &B = Blocks[Id];
      auto Begin = Preds.begin() + B.FirstPred;
      auto End = std::remove_if(Begin, Begin + B.PredCount,
                                [&](uint32_t P) { return !Seen[P]; });
      B.PredCount = static_cast<uint32_t>(End - Begin);
    }
  }
  // The evaluation reads the blocks only exception entries reach as the
  // children of one root, the last entry first, with an edge from each
  // block to every landing pad that covers a call of it: a block two
  // entries lead to comes after both, as one two ways from the entry lead
  // to does, and a pad after the calls that tell it what the unwinder puts
  // back.
  if (Unwinding > 1) {
    Covering.clear();
    for (const ExploredFunction::LandingRange &Range : Function.LandingRanges) {
      const uint32_t Pad = BlockAt(Range.Pad);
      if (Pad == NoBlock || !Blocks[Pad].LandingPad)
        continue;
      for (auto It = llvm::lower_bound(Instructions, Range.Begin,
                                       [](const ExploredInstruction &I,
                                          va_t A) { return I.Address < A; });
           It != Instructions.end() && It->Address < Range.End; ++It)
        if (It->Calls)
          Covering.push_back({BlockOf[It - Instructions.begin()], Pad});
    }
    llvm::sort(Covering);
    Covering.erase(std::unique(Covering.begin(), Covering.end()),
                   Covering.end());
    EvaluationOrder.assign(Order.begin(), Order.begin() + FromEntry);
    std::fill(Seen.begin(), Seen.end(), 0);
    for (size_t I = 0; I < FromEntry; ++I)
      Seen[Order[I]] = 1;
    std::fill(Cursor.begin(), Cursor.end(), 0);
    const auto Walk = [&](uint32_t Root) {
      if (Seen[Root])
        return;
      Stack.clear();
      Stack.push_back(Root);
      Seen[Root] = 1;
      while (!Stack.empty()) {
        const uint32_t Id = Stack.back();
        const Block &B = Blocks[Id];
        const auto Pads = std::equal_range(
            Covering.begin(), Covering.end(), std::make_pair(Id, uint32_t(0)),
            [](const std::pair<uint32_t, uint32_t> &L,
               const std::pair<uint32_t, uint32_t> &R) {
              return L.first < R.first;
            });
        const uint32_t Thrown = static_cast<uint32_t>(Pads.second - Pads.first);
        const uint32_t Successors =
            Thrown + B.CaseCount + (B.Taken != NoBlock) + (B.Next != NoBlock);
        bool Pushed = false;
        while (Cursor[Id] < Successors) {
          // The pads first, so that they come after the block's own way on.
          const uint32_t K = Cursor[Id]++;
          uint32_t S;
          if (K < Thrown)
            S = (Pads.first + K)->second;
          else if (K - Thrown < B.CaseCount)
            S = Cases[B.FirstCase + K - Thrown];
          else if (B.Taken != NoBlock && K - Thrown == B.CaseCount)
            S = B.Taken;
          else
            S = B.Next;
          if (!Seen[S]) {
            Seen[S] = 1;
            Stack.push_back(S);
            Pushed = true;
            break;
          }
        }
        if (!Pushed) {
          EvaluationOrder.push_back(Id);
          Stack.pop_back();
        }
      }
    };
    // A pad that covers a call of a block only exception entries reach is
    // walked from that block where another entry leads to it: where the
    // block also leads back to the pad, the block is read first and assumes
    // what the pad brings it, and the pad then starts knowing what the call
    // kept. Such a pad nothing else leads to is walked last.
    Awaited.assign(Blocks.size(), 0);
    for (const auto &[From, Pad] : Covering)
      if (!Seen[From])
        Awaited[Pad] = 1;
    for (uint32_t Id = static_cast<uint32_t>(Blocks.size()); Id-- > 0;)
      if (Blocks[Id].ExceptionEntry && !Awaited[Id])
        Walk(Id);
    for (uint32_t Id = static_cast<uint32_t>(Blocks.size()); Id-- > 0;)
      if (Blocks[Id].ExceptionEntry)
        Walk(Id);
    std::reverse(EvaluationOrder.begin() + FromEntry, EvaluationOrder.end());
  }

  // The first pass of Cooper, Harvey and Kennedy over reverse postorder.
  // The entry and all exception entries have a common virtual root.
  // Joins whose immediate dominator is this root have no parent block.
  constexpr uint32_t Unset = NoBlock - 1;
  for (uint32_t I = 0; I < Order.size(); ++I) {
    Block &B = Blocks[Order[I]];
    B.OrderIndex = I;
    B.Dominator = Unset;
  }
  auto IsRoot = [&](uint32_t Id) {
    return Id == Entry || Blocks[Id].ExceptionEntry;
  };
  if (Order.size() < fast::limits::kMinDominatorJumpBlocks)
    DominatorJumps.clear();
  auto Intersect = [&](uint32_t A, uint32_t B) {
    while (A != B) {
      if (A == NoBlock || B == NoBlock)
        return NoBlock;
      if (Blocks[A].Dominator == Blocks[B].Dominator)
        return Blocks[A].Dominator;
      const auto IndexA = Blocks[A].OrderIndex;
      const auto IndexB = Blocks[B].OrderIndex;
      if (IndexA > IndexB)
        A = towardDominator(A, IndexB);
      else
        B = towardDominator(B, IndexA);
    }
    return A;
  };
  // Only edges from later in the order can invalidate an earlier answer.
  // Remember each such join once in the space used by the DFS.
  auto &Headers = Stack;
  Headers.clear();
  for (uint32_t Id : Order) {
    uint32_t New = Unset;
    if (IsRoot(Id)) {
      Topological &= Blocks[Id].PredCount == 0;
      New = NoBlock;
    } else if (Blocks[Id].PredCount == 1) {
      // A reachable non-root was reached through this predecessor.
      New = Preds[Blocks[Id].FirstPred];
    } else {
      for (uint32_t Pred : preds(Blocks[Id])) {
        if (Blocks[Pred].OrderIndex == NoBlock ||
            Blocks[Pred].Dominator == Unset) {
          Topological = false;
          if (Pred != Id && Blocks[Pred].OrderIndex != NoBlock &&
              (Headers.empty() || Headers.back() != Id))
            Headers.push_back(Id);
          continue;
        }
        New = New == Unset ? Pred : Intersect(New, Pred);
      }
      if (New == Unset)
        New = NoBlock;
    }
    Blocks[Id].Dominator = New;
    if (!DominatorJumps.empty())
      indexDominator(Id);
  }
  // A late predecessor changes a join only if the join's current
  // parent fails to dominate that predecessor.
  const bool Invalidated = llvm::any_of(Headers, [&](uint32_t Id) {
    const Block &B = Blocks[Id];
    if (B.Dominator == NoBlock)
      return false;
    for (uint32_t Pred : preds(B))
      if (Blocks[Pred].OrderIndex > B.OrderIndex &&
          Blocks[Pred].OrderIndex != NoBlock && !dominates(B.Dominator, Pred))
        return true;
    return false;
  });
  if (!Invalidated)
    return;

  // Replay the same forest only for irreducible flow. BlockOf has room
  // for the preorder until indexDominator reuses it for jump lengths.
  Cursor.assign(Blocks.size(), 0);
  Seen.assign(Blocks.size(), 0);
  size_t Count = 0;
  auto Remember = [&](uint32_t Id, uint32_t Parent) {
    Blocks[Id].Dominator = Parent;
    BlockOf[Count++] = Id;
  };
  for (uint32_t Root : Order)
    DepthFirst(Root, Remember, [](uint32_t) {});
  resolveIrreducible(llvm::ArrayRef(BlockOf).take_front(Count));
}

bool FunctionGraph::wayTo(const FunctionGraph &Whole, uint32_t Last,
                          size_t Instructions) {
  Blocks.clear();
  Preds.clear();
  Cases.clear();
  CaseIndices.clear();
  Order.clear();
  EvaluationOrder.clear();
  Entry = 0;
  Topological = true;
  // From the end back, with the numbers they have there.
  uint32_t Id = Last;
  for (size_t Taken = 0; Id != NoBlock && Taken < Instructions;
       Id = Whole.Blocks[Id].Dominator) {
    Taken += Whole.Blocks[Id].Count;
    Order.push_back(Id);
  }
  std::reverse(Order.begin(), Order.end());
  for (uint32_t I = 0; I < Order.size(); ++I) {
    const Block &From = Whole.Blocks[Order[I]];
    Block B;
    B.First = From.First;
    B.Count = From.Count;
    B.OrderIndex = I;
    B.Joined =
        I != 0 ? From.PredCount != 1 : Id != NoBlock || From.PredCount != 0;
    if (I != 0) {
      const uint32_t Before = Order[I - 1];
      Block &Way = Blocks.back();
      B.Dominator = I - 1;
      if (!B.Joined) {
        B.FirstPred = static_cast<uint32_t>(Preds.size());
        B.PredCount = 1;
        Preds.push_back(I - 1);
      }
      // What a branch tested holds only on the edge it leads here by.
      const Block &Leads = Whole.Blocks[Before];
      if (Leads.Taken == Order[I] && Leads.Next != Order[I]) {
        Way.Taken = I;
      } else if (Leads.Next == Order[I] && Leads.Taken != Order[I]) {
        Way.Next = I;
      } else {
        Way.FirstCase = static_cast<uint32_t>(Cases.size());
        Way.CaseCount = 1;
        Cases.push_back(I);
        CaseIndices.push_back(0);
      }
    }
    Blocks.push_back(B);
  }
  std::iota(Order.begin(), Order.end(), 0);
  indexDominators();
  return Id != NoBlock;
}
