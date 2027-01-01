//===- FastGraphTests.cpp - Dominance in fast control flow ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Compare block dominance with reachability after cutting each block.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastGraph.h"
#include "../../lib/fast/FastKept.h"
#include "gtest/gtest.h"

#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

// Taking a dominator out of the graph leaves the blocks below it
// unreachable even from the other entries.
void checkDominance(const fast::FunctionGraph &Graph) {
  const auto N = Graph.Blocks.size();
  auto Reach = [&](uint32_t Removed) {
    std::vector<bool> Reached(N);
    std::vector<uint32_t> Work;
    auto Visit = [&](uint32_t Id) {
      if (Id != fast::NoBlock && Id != Removed && !Reached[Id]) {
        Reached[Id] = true;
        Work.push_back(Id);
      }
    };
    Visit(Graph.Entry);
    for (uint32_t I = 0; I < N; ++I)
      if (Graph.Blocks[I].ExceptionEntry)
        Visit(I);
    while (!Work.empty()) {
      const auto Id = Work.back();
      Work.pop_back();
      Graph.forEachSuccessor(Graph.Blocks[Id], Visit);
    }
    return Reached;
  };
  const auto All = Reach(fast::NoBlock);
  for (uint32_t I = 0; I < N; ++I) {
    const auto Without = Reach(I);
    for (uint32_t J = 0; J < N; ++J)
      ASSERT_EQ(Graph.dominates(I, J), I == J || (All[J] && !Without[J]))
          << I << " over " << J;
  }
}

TEST(FastGraph, DominanceAcrossJoinsLoopsAndExceptionEntries) {
  fast::FunctionGraph Graph;
  for (unsigned Shape = 0; Shape < 64; ++Shape) {
    SCOPED_TRACE(Shape);
    fast::ExploredFunction F;
    F.Entry = 0x1000;
    const unsigned N = 32 + Shape;
    for (unsigned I = 0; I < N; ++I) {
      auto &Op = F.Instructions.emplace_back();
      Op.Address = F.Entry + I * 4;
      Op.Size = 4;
      Op.Leaves = (I + Shape) % 11 == 0 ? fast::Transfer::Jump
                                        : fast::Transfer::ConditionalJump;
      Op.Target = F.Entry + ((I * I + Shape * 7 + 3) % N) * 4;
      if (I && Shape % 3 && (Shape + I) % 19 == 0)
        F.ExceptionEntries.push_back(Op.Address);
    }
    if (Shape % 7 == 0)
      F.Entry += 4 * N;
    Graph.build(F, {});
    checkDominance(Graph);
  }
}

TEST(FastGraph, ConstantBranchRemovesTheDeadInputOfAJoin) {
  fast::ExploredFunction F;
  F.Entry = 0x1000;
  // One conditional branch and two arms that both jump to the return.
  for (unsigned I = 0; I < 4; ++I) {
    auto &Op = F.Instructions.emplace_back();
    Op.Address = F.Entry + I * 4;
    Op.Size = 4;
    Op.Leaves = I == 0   ? fast::Transfer::ConditionalJump
                : I == 3 ? fast::Transfer::Return
                         : fast::Transfer::Jump;
    Op.Target = F.Entry + (I == 0 ? 8 : 12);
  }
  fast::FunctionGraph Graph;
  for (bool Taken : {true, false}) {
    SCOPED_TRACE(Taken);
    const fast::FunctionGraph::Choice Fixed{0, Taken};
    const uint32_t Live = Taken ? 2 : 1;
    const uint32_t Dead = Taken ? 1 : 2;
    Graph.build(F, {}, false, {Fixed});
    ASSERT_EQ(Graph.Blocks.size(), 4u);
    ASSERT_EQ(Graph.Order.size(), 3u);
    EXPECT_EQ(Graph.Blocks[Dead].OrderIndex, fast::NoBlock);
    const auto Incoming = Graph.preds(Graph.Blocks[3]);
    ASSERT_EQ(Incoming.size(), 1u);
    EXPECT_EQ(Incoming.front(), Live);
    checkDominance(Graph);

    // The same arm can be reachable through a different entry.
    F.ExceptionEntries.push_back(F.Instructions[Dead].Address);
    Graph.build(F, {}, false, {Fixed});
    EXPECT_EQ(Graph.Order.size(), 4u);
    EXPECT_EQ(Graph.preds(Graph.Blocks[3]).size(), 2u);
    checkDominance(Graph);
    F.ExceptionEntries.clear();

    Graph.build(F, {});
    EXPECT_EQ(Graph.Order.size(), 4u);
    EXPECT_EQ(Graph.preds(Graph.Blocks[3]).size(), 2u);
    checkDominance(Graph);
  }
}

TEST(FastGraph, AChangedJoinInvalidatesAnEarlierJoin) {
  // The five-block graph is visited in order 0, 2, 4, 3, 1. The edge
  // 1 -> 3 removes 2 as the parent of 3. Only then can the edge 3 -> 4
  // remove 2 as the parent of 4. Extending this chain by one block used
  // to add one more pass. A prefix exercises the indexed ancestor walk.
  fast::FunctionGraph Graph;
  for (auto [Prefix, Count] :
       {std::pair{192u, 5u}, std::pair{0u, 4096u}, std::pair{0u, 5u}}) {
    SCOPED_TRACE(Prefix);
    SCOPED_TRACE(Count);
    const unsigned Taken[] = {2, 3, Count - 1, 1};
    fast::ExploredFunction F;
    F.Entry = 0x1000;
    for (unsigned I = 0; I < Prefix + Count; ++I) {
      auto &Op = F.Instructions.emplace_back();
      Op.Address = F.Entry + 4 * I;
      Op.Size = 4;
      Op.Leaves =
          I < Prefix ? fast::Transfer::Jump : fast::Transfer::ConditionalJump;
      if (I < Prefix)
        Op.Target = Op.Address + 4;
      else {
        const unsigned J = I - Prefix;
        const unsigned To = J < std::size(Taken) ? Taken[J] : J - 1;
        Op.Target = F.Entry + 4 * (Prefix + To);
      }
    }
    Graph.build(F, {});
    ASSERT_EQ(Graph.Blocks.size(), Prefix + Count);
    EXPECT_FALSE(Graph.Topological);
    for (unsigned I = 1; I < Count; ++I)
      ASSERT_EQ(Graph.Blocks[Prefix + I].Dominator, Prefix);
    if (Count == 5)
      checkDominance(Graph);
  }
}

TEST(FastGraph, ClearingTheGraphDropsTheExceptionOrder) {
  fast::FunctionGraph Graph;
  fast::ExploredFunction F;
  F.Entry = 0x1000;
  for (unsigned I = 0; I < 3; ++I) {
    auto &Op = F.Instructions.emplace_back();
    Op.Address = F.Entry + I * 4;
    Op.Size = 4;
    Op.Leaves = fast::Transfer::Jump;
    Op.Target = Op.Address;
    if (I)
      F.ExceptionEntries.push_back(Op.Address);
  }
  Graph.build(F, {});
  ASSERT_EQ(Graph.EvaluationOrder.size(), 3u);
  fast::ExploredFunction Empty;
  Graph.build(Empty, {});
  EXPECT_TRUE(Graph.evaluationOrder().empty());
  EXPECT_TRUE(Graph.Blocks.empty());
}

TEST(FastGraph, KeptGraphsAndPartialPathsReuseTheSameWorkSpace) {
  fast::ExploredFunction F;
  F.Entry = 0x1000;
  constexpr uint32_t Count = 4096;
  for (uint32_t I = 0; I < Count; ++I) {
    auto &Op = F.Instructions.emplace_back();
    Op.Address = F.Entry + I * 4;
    Op.Size = 4;
    Op.Leaves = fast::Transfer::ConditionalJump;
    Op.Target = I % 2 ? F.Entry : F.Entry + 4 * (Count - 1);
  }
  fast::FunctionGraph Graph, Short;
  Graph.build(F, {});
  ASSERT_EQ(Graph.Blocks.size(), Count);
  fast::ValueGraph Values;
  fast::FunctionBody Body;
  fast::ReadParts Parts{F, Graph, Values, Body};
  fast::KeptRoom Room;
  fast::KeptBody Kept(Parts, Room.Packed);
  for (bool Restore : {false, true}) {
    SCOPED_TRACE(Restore);
    if (Restore) {
      for (auto &Op : F.Instructions)
        Op.Target = Op.Address;
      Graph.build(F, {});
      EXPECT_TRUE(Graph.dominates(1, Count - 1));
      Kept.restore(Parts, Room.Items);
    }
    EXPECT_EQ(Graph.Blocks.back().Dominator, Graph.Entry);
    for (uint32_t I = 1; I < Count - 1; ++I) {
      ASSERT_TRUE(Graph.dominates(I, Count - 2));
      ASSERT_FALSE(Graph.dominates(I, Count - 1));
    }
    for (unsigned Length : {193u, 33u}) {
      EXPECT_TRUE(Short.wayTo(Graph, Count - 2, Length));
      ASSERT_EQ(Short.Blocks.size(), Length);
      checkDominance(Short);
    }
  }
}

} // namespace
