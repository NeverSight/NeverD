//===- ResolverValueSourcesTests.cpp - Where a block's value was set -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"
#include "jumptable/ResolverValueSources.h"

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <set>
#include <utility>
#include <vector>

using namespace neverd::detail;

namespace {
struct Block {
  std::vector<int> Succs, Preds;
};

/// Blocks with edges between them. The first is entered from outside.
struct Graph {
  std::vector<Block> Blocks;
  std::vector<int> Roots = {0};
  std::set<int> Writers;

  Graph(size_t Count, std::initializer_list<std::pair<int, int>> Edges)
      : Blocks(Count) {
    for (const auto &[From, To] : Edges) {
      Blocks[From].Succs.push_back(To);
      Blocks[To].Preds.push_back(From);
    }
  }

  /// The source of each block's value, or none once \p Work is used up.
  std::optional<std::vector<ResolverValueSource>>
  sources(size_t Work = 1000) const {
    auto Consume = [&](size_t Amount) {
      if (Amount > Work)
        return false;
      Work -= Amount;
      return true;
    };
    const auto Order = resolverBlockOrder(Blocks, Roots, Consume);
    if (!Order)
      return std::nullopt;
    std::vector<bool> IsRoot(Blocks.size(), false);
    for (int Root : Roots)
      IsRoot[Root] = true;
    return resolverValueSources(
        Blocks, *Order, IsRoot,
        [&](int At) { return std::optional<bool>(Writers.count(At) != 0); },
        Consume);
  }
};

constexpr ResolverValueSource endOf(int Block) { return {Block, true}; }
constexpr ResolverValueSource startOf(int Block) { return {Block, false}; }
} // namespace

TEST(ResolverValueSources, ABlockThatLeavesItAloneHandsTheValueOn) {
  Graph G(5, {{0, 1}, {1, 2}, {2, 3}, {3, 4}});
  G.Writers = {1};
  const auto Sources = G.sources();
  ASSERT_TRUE(Sources);
  EXPECT_EQ((*Sources)[0], startOf(0));
  // What the block itself writes comes after its start.
  EXPECT_EQ((*Sources)[1], startOf(0));
  EXPECT_EQ((*Sources)[2], endOf(1));
  EXPECT_EQ((*Sources)[4], endOf(1));
}

TEST(ResolverValueSources, WaysThatBringOneValueMeetWithoutAJoin) {
  // 0 -> {1, 2} -> 3 -> 4
  Graph G(5, {{0, 1}, {0, 2}, {1, 3}, {2, 3}, {3, 4}});
  G.Writers = {0};
  auto Sources = G.sources();
  ASSERT_TRUE(Sources);
  EXPECT_EQ((*Sources)[3], endOf(0));
  EXPECT_EQ((*Sources)[4], endOf(0));
  // One way writes it: block 3 starts with either value, and so does 4.
  G.Writers = {0, 2};
  Sources = G.sources();
  ASSERT_TRUE(Sources);
  EXPECT_EQ((*Sources)[3], startOf(3));
  EXPECT_EQ((*Sources)[4], startOf(3));
}

TEST(ResolverValueSources, ALoopKeepsWhatItDoesNotWrite) {
  // 0 -> 1 -> 2 -> 1, 2 -> 3
  Graph G(4, {{0, 1}, {1, 2}, {2, 1}, {2, 3}});
  G.Writers = {0};
  auto Sources = G.sources();
  ASSERT_TRUE(Sources);
  EXPECT_EQ((*Sources)[1], endOf(0));
  EXPECT_EQ((*Sources)[3], endOf(0));
  // Written in the loop, it meets itself at the loop's first block.
  G.Writers = {0, 2};
  Sources = G.sources();
  ASSERT_TRUE(Sources);
  EXPECT_EQ((*Sources)[1], startOf(1));
  EXPECT_EQ((*Sources)[2], startOf(1));
  EXPECT_EQ((*Sources)[3], endOf(2));
}

TEST(ResolverValueSources, AValueFromOutsideStartsWhereItEnters) {
  // 0 -> 1 -> 2, and block 1 is entered from outside too.
  Graph G(3, {{0, 1}, {1, 2}});
  G.Writers = {0};
  G.Roots = {0, 1};
  const auto Sources = G.sources();
  ASSERT_TRUE(Sources);
  EXPECT_EQ((*Sources)[1], startOf(1));
  EXPECT_EQ((*Sources)[2], startOf(1));
}

TEST(ResolverValueSources, ABlockNothingReachesKeepsItsValueToItself) {
  // 0 -> 1 -> 2 and 3 -> 2, where nothing leads to 3.
  Graph G(4, {{0, 1}, {1, 2}, {3, 2}});
  G.Writers = {0};
  const auto Sources = G.sources();
  ASSERT_TRUE(Sources);
  EXPECT_EQ((*Sources)[2], startOf(2));
  EXPECT_LT((*Sources)[3].Block, 0);
}

TEST(ResolverValueSources, TooLittleWorkGivesNoSources) {
  Graph G(4, {{0, 1}, {1, 2}, {2, 1}, {2, 3}});
  ASSERT_TRUE(G.sources());
  size_t Work = 0;
  while (!G.sources(Work))
    ++Work;
  EXPECT_GT(Work, G.Blocks.size());
  EXPECT_LT(Work, 100u);
}
