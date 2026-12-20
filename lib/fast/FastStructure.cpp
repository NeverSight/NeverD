//===- FastStructure.cpp - Control structure of a function ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Loops and block placement for the fast route's text.
///
//===----------------------------------------------------------------------===//

#include "FastStructure.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>

using namespace neverd;
using namespace neverd::fast;

void FunctionStructure::build(const FunctionGraph &Graph) {
  const size_t N = Graph.Blocks.size();
  Loop.assign(N, NoBlock);
  Outer.assign(N, NoBlock);
  HeadsLoop.assign(N, 0);
  OnlyFrom.assign(N, NoBlock);
  Placed.assign(N, 0);
  Seen.assign(N, NoBlock);
  auto Place = [&](uint32_t Id) { return Graph.Blocks[Id].OrderIndex; };

  // A loop's head dominates the source of an edge back to it. Heads are
  // taken innermost first: later in the order.
  for (uint32_t Id : Graph.Order)
    for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
      if (Place(Pred) != NoBlock && Place(Pred) >= Place(Id) &&
          Graph.dominates(Id, Pred))
        HeadsLoop[Id] = 1;
  for (uint32_t Head : llvm::reverse(Graph.Order)) {
    if (!HeadsLoop[Head])
      continue;
    Loop[Head] = Head;
    Seen[Head] = Head;
    Work.clear();
    for (uint32_t Pred : Graph.preds(Graph.Blocks[Head]))
      if (Place(Pred) != NoBlock && Place(Pred) >= Place(Head) &&
          Graph.dominates(Head, Pred))
        Work.push_back(Pred);
    while (!Work.empty()) {
      uint32_t Id = Work.back();
      Work.pop_back();
      // A block of a loop taken earlier stands for that whole loop.
      if (Loop[Id] != NoBlock && Loop[Id] != Head) {
        uint32_t Inner = Loop[Id];
        while (Outer[Inner] != NoBlock && Outer[Inner] != Head)
          Inner = Outer[Inner];
        if (Outer[Inner] == Head)
          continue;
        Outer[Inner] = Head;
        Id = Inner;
      } else if (Loop[Id] == NoBlock) {
        Loop[Id] = Head;
      }
      if (Seen[Id] == Head)
        continue;
      Seen[Id] = Head;
      for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
        if (Place(Pred) != NoBlock)
          Work.push_back(Pred);
    }
  }

  // The one block a block's forward edges come from.
  for (uint32_t Id : Graph.Order) {
    uint32_t From = NoBlock;
    bool Several = false;
    for (uint32_t Pred : Graph.preds(Graph.Blocks[Id])) {
      if (Place(Pred) == NoBlock || Place(Pred) >= Place(Id))
        continue;
      if (From != NoBlock && From != Pred)
        Several = true;
      From = Pred;
    }
    OnlyFrom[Id] = Several ? NoBlock : From;
  }

  // Where each block that is not written inside a branch goes: after the
  // loop it leaves, when its dominator lies in a loop that does not hold it,
  // else after its dominator.
  Pairs.clear();
  std::vector<std::pair<uint32_t, uint32_t>> ExitPairs;
  for (uint32_t Id : Graph.Order) {
    const uint32_t Dominator = Graph.Blocks[Id].Dominator;
    if (Dominator == NoBlock)
      continue;
    // The outermost loop around the dominator that does not hold the block.
    uint32_t Left = NoBlock;
    for (uint32_t L = Loop[Dominator]; L != NoBlock && !inLoop(Id, L);
         L = Outer[L])
      Left = L;
    if (Left != NoBlock) {
      // What a loop leads out to is written after it, where its `break`
      // goes. A block that one branch inside the loop alone leads to is
      // that branch's own, as the body of an `if` that ends in `break` or
      // `return` is in the source, unless the branch is the test the loop
      // goes round by: its head's, or one that jumps back to the head.
      const uint32_t From = OnlyFrom[Id];
      const uint32_t Inner = From == NoBlock ? NoBlock : Loop[From];
      if (Inner != NoBlock && From != Inner && !HeadsLoop[Id] &&
          Graph.Blocks[From].Taken != Inner &&
          Graph.Blocks[From].Next != Inner && Graph.Blocks[From].CaseCount == 0)
        continue;
      ExitPairs.emplace_back(Left, Id);
      Placed[Id] = 1;
    } else if (OnlyFrom[Id] == NoBlock) {
      Pairs.emplace_back(Dominator, Id);
      Placed[Id] = 1;
    }
  }
  auto Fill = [&](std::vector<std::pair<uint32_t, uint32_t>> &List,
                  std::vector<uint32_t> &First, std::vector<uint32_t> &Count,
                  std::vector<uint32_t> &Out) {
    llvm::stable_sort(List, [&](const auto &L, const auto &R) {
      return L.first != R.first ? L.first < R.first
                                : Place(L.second) < Place(R.second);
    });
    First.assign(N, 0);
    Count.assign(N, 0);
    Out.clear();
    for (const auto &[Owner, Id] : List) {
      if (Count[Owner] == 0)
        First[Owner] = static_cast<uint32_t>(Out.size());
      ++Count[Owner];
      Out.push_back(Id);
    }
  };
  Fill(Pairs, FirstAfter, AfterCount, After);
  Fill(ExitPairs, FirstExit, ExitCount, Exits);
}
