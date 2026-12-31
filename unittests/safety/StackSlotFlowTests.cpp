//===- StackSlotFlowTests.cpp - Reaching stack-slot values ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Test stack queries that share a function's normal and exceptional edges.
//===----------------------------------------------------------------------===//

#include "StackSlotFlow.h"
#include "gtest/gtest.h"

#include "neverd/ir/med/MedIR.h"

#include <cstdint>
#include <optional>

using namespace neverd;

namespace {

namespace flow = neverd::safety::detail;

void store(MedBlock &Block, uint64_t Offset, uint64_t Value) {
  auto &Op = Block.Ops.emplace_back();
  Op.Opcode = NdOp::STORE;
  Op.addInput(MedVar::makeConst(Offset, 8));
  Op.addInput(MedVar::makeConst(Value, 8));
}

void load(MedBlock &Block, uint64_t Offset) {
  auto &Op = Block.Ops.emplace_back();
  Op.Opcode = NdOp::LOAD;
  Op.Output.Size = 8;
  Op.addInput(MedVar::makeConst(Offset, 8));
}

flow::ReachingStackValues query(const flow::StackSlotGraph &Graph, int Block,
                                int Index, int64_t Offset, bool Preserves) {
  return flow::reachingStackValues(
      Graph, Block, Index, Offset, 8,
      [](const MedVar &V) -> std::optional<int64_t> {
        if (!V.isConst())
          return std::nullopt;
        return int64_t(V.ConstVal);
      },
      [](const MedVar &) { return true; }, [](const MedVar &) { return false; },
      true, true, [&](const MedOp &, int64_t, uint16_t) { return Preserves; });
}

TEST(StackSlotFlow, SparseBlocksShareEdgesButNotCallProofsOrSlotValues) {
  MedFunc F;
  F.Entry = 0x100;
  F.Blocks.resize(2);
  auto &Entry = F.Blocks[1];
  auto &Exit = F.Blocks[0];
  Entry.Id = 17;
  Entry.StartAddr = F.Entry;
  Exit.Id = 3;
  Entry.Succs = {3};
  Exit.Preds = {17};
  store(Entry, 8, 0x40);
  Entry.Ops.emplace_back().Opcode = NdOp::CALL;
  store(Entry, 16, 0x80);
  load(Exit, 8);
  load(Exit, 16);

  const flow::StackSlotGraph Graph(F);
  const auto First = query(Graph, 3, 0, 8, true);
  ASSERT_TRUE(First.Complete);
  ASSERT_EQ(First.Values.size(), 1u);
  EXPECT_EQ(First.Values.front(), MedVar::makeConst(0x40, 8));

  const auto Unknown = query(Graph, 3, 0, 8, false);
  EXPECT_FALSE(Unknown.Complete);
  EXPECT_TRUE(Unknown.HasUnknownWrites);
  const auto Second = query(Graph, 3, 1, 16, false);
  ASSERT_TRUE(Second.Complete);
  ASSERT_EQ(Second.Values.size(), 1u);
  EXPECT_EQ(Second.Values.front(), MedVar::makeConst(0x80, 8));
  EXPECT_FALSE(query(Graph, 0, 0, 8, true).Reachable);
}

TEST(StackSlotFlow, ExceptionalSuccessorReceivesEveryPrefix) {
  MedFunc F;
  F.Entry = 0x100;
  F.Blocks.resize(3);
  auto &Entry = F.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.Succs = {1};
  Entry.ExceptionalSuccs.emplace_back(2, 0x300);
  Entry.ExceptionalSuccs.emplace_back(-1, 0x400);
  F.Blocks[1].Id = 1;
  F.Blocks[1].Preds = {0};
  F.Blocks[2].Id = 2;
  F.Blocks[2].ExceptionalPreds.emplace_back(0, F.Entry);
  store(Entry, 8, 0x40);
  store(Entry, 8, 0x80);
  load(F.Blocks[1], 8);
  load(F.Blocks[2], 8);

  const flow::StackSlotGraph Graph(F);
  const auto Normal = query(Graph, 1, 0, 8, true);
  ASSERT_TRUE(Normal.Complete);
  ASSERT_EQ(Normal.Values.size(), 1u);
  EXPECT_EQ(Normal.Values.front(), MedVar::makeConst(0x80, 8));
  const auto Exceptional = query(Graph, 2, 0, 8, true);
  EXPECT_TRUE(Exceptional.Reachable);
  EXPECT_FALSE(Exceptional.Complete);
  EXPECT_TRUE(Exceptional.MayBeUninitialized);
  EXPECT_EQ(Exceptional.Values.size(), 2u);
}

TEST(StackSlotFlow, InvalidEdgesOrAmbiguousEntryRejectTheWholeGraph) {
  MedFunc F;
  F.Entry = 0x100;
  F.Blocks.resize(2);
  auto &Entry = F.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  auto &Exit = F.Blocks[1];
  Exit.Id = 4;
  store(Entry, 8, 0x40);
  load(Entry, 8);
  auto Reaches = [&] {
    return query(flow::StackSlotGraph(F), 0, 1, 8, true).Reachable;
  };
  EXPECT_TRUE(Reaches());
  Entry.ExceptionalSuccs.emplace_back(4, 0x200);
  EXPECT_FALSE(Reaches());
  Exit.ExceptionalPreds.emplace_back(0, F.Entry);
  EXPECT_TRUE(Reaches());
  Exit.Succs.push_back(9);
  EXPECT_FALSE(Reaches());
  Exit.Succs.clear();
  Exit.StartAddr = F.Entry;
  EXPECT_FALSE(Reaches());
  Exit.StartAddr = 0x200;
  Exit.ExceptionalPreds.clear();
  Entry.ExceptionalSuccs.clear();
  EXPECT_TRUE(Reaches());
  Exit.Id = 0;
  EXPECT_FALSE(Reaches());
}

TEST(StackSlotFlow, UniqueImplicitRootAndLoopRetainBothReachingWrites) {
  MedFunc F;
  F.Entry = 0x100;
  F.Blocks.resize(2);
  auto &Root = F.Blocks[0];
  auto &Loop = F.Blocks[1];
  Root.Id = 1;
  Loop.Id = 0;
  Root.Succs = {0};
  Loop.Preds = {1, 0};
  Loop.Succs = {0};
  store(Root, 8, 0x40);
  load(Loop, 8);
  store(Loop, 8, 0x80);
  const auto Result = query(flow::StackSlotGraph(F), 0, 0, 8, true);
  EXPECT_TRUE(Result.Complete);
  ASSERT_EQ(Result.Values.size(), 2u);
  EXPECT_EQ(Result.Values[0], MedVar::makeConst(0x40, 8));
  EXPECT_EQ(Result.Values[1], MedVar::makeConst(0x80, 8));
  F.Blocks.emplace_back().Id = 5;
  EXPECT_FALSE(query(flow::StackSlotGraph(F), 0, 0, 8, true).Reachable);
}

} // namespace
