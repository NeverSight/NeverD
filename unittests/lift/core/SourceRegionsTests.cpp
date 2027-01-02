//===- SourceRegionsTests.cpp - Structured source control -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Compare the control and effect traces of CFGs and their source plans.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceRegions.h"

#include "llvm/ADT/ScopeExit.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace neverd::source_regions;

// Observable block executions, evaluations of the original branch/switch,
// and edge-specific parallel copies. A fresh decision on each visit also
// catches a condition moved across an effect or tested twice on one path.
enum Event { Body, Decide, Copy };
using Trace = std::vector<std::tuple<Event, unsigned, unsigned>>;
constexpr size_t Limit = 128;

Trace direct(const std::vector<Block> &Blocks, unsigned Seed) {
  std::minstd_rand Bits(Seed);
  Trace Out;
  for (unsigned I = 0; Out.size() < Limit;) {
    const auto &B = Blocks[I];
    if (!B.Empty)
      Out.emplace_back(Body, I, 0);
    if (B.Edges.empty())
      break;
    unsigned Arm = 0;
    if (B.Switch || B.Edges.size() > 1) {
      Arm = Bits() % B.Edges.size();
      Out.emplace_back(Decide, I, Arm);
    }
    const auto &E = B.Edges[Arm];
    if (E.HasCopies)
      Out.emplace_back(Copy, I, E.Target);
    I = E.Target;
  }
  if (Out.size() > Limit)
    Out.resize(Limit);
  return Out;
}

class Execution {
  enum Transfer { Next, Break, Continue, Stop };
  const std::vector<Block> &Graph;
  std::minstd_rand Bits;
  std::vector<int> Flags;
  Trace Out;
  unsigned Steps = 0;

  bool evaluate(Test T) {
    bool Value = true;
    if (T.K == Test::Branch) {
      unsigned Arm = Bits() % 2;
      Out.emplace_back(Decide, T.Index, Arm);
      Value = Arm == 0;
    } else if (T.K == Test::Flag) {
      EXPECT_GE(Flags.at(T.Index), 0);
      Value = Flags[T.Index];
    }
    return Value != T.Invert;
  }

  Transfer execute(const Region::List &Code) {
    std::vector<unsigned> Local;
    llvm::scope_exit Leave([&] {
      for (unsigned I : Local)
        Flags[I] = -2;
    });
    for (const Region &R : Code) {
      if (Out.size() >= Limit)
        return Stop;
      switch (R.K) {
      case Region::Body:
        Out.emplace_back(Body, R.Index, 0);
        if (Graph.at(R.Index).Edges.empty())
          return Stop;
        break;
      case Region::Copies:
        Out.emplace_back(Copy, R.Index, R.Target);
        break;
      case Region::Declare:
        EXPECT_EQ(Flags.at(R.Index), -2);
        Flags[R.Index] = -1;
        Local.push_back(R.Index);
        break;
      case Region::Set:
        EXPECT_NE(Flags.at(R.Index), -2);
        Flags[R.Index] = evaluate(R.Condition);
        break;
      case Region::If: {
        auto Exit = execute(R.Arms.at(!evaluate(R.Condition)));
        if (Exit != Next)
          return Exit;
        break;
      }
      case Region::Switch: {
        unsigned Arm = Bits() % R.Arms.size();
        Out.emplace_back(Decide, R.Index, Arm);
        auto Exit = execute(R.Arms[Arm]);
        if (Exit != Break && Exit != Next)
          return Exit;
        break;
      }
      case Region::Loop:
      case Region::DoWhile:
        if (R.K == Region::Loop && !evaluate(R.Condition))
          break;
        do {
          if (++Steps > 4096) {
            ADD_FAILURE() << "loop without observable progress";
            return Stop;
          }
          auto Exit = execute(R.Arms.at(0));
          if (Exit == Break)
            break;
          if (Exit == Stop)
            return Stop;
        } while (evaluate(R.Condition));
        break;
      case Region::Break:
        return Break;
      case Region::Continue:
        return Continue;
      }
    }
    return Next;
  }

public:
  Execution(const std::vector<Block> &Graph, const Plan &P, unsigned Seed)
      : Graph(Graph), Bits(Seed), Flags(P.Flags, -2) {
    auto Exit = execute(P.Code);
    EXPECT_TRUE(Exit == Next || Exit == Stop);
    if (Out.size() > Limit)
      Out.resize(Limit);
  }
  const Trace &trace() const { return Out; }
};

void compare(const std::vector<Block> &Graph, const Plan &P) {
  for (unsigned Seed = 1; Seed <= 16; ++Seed) {
    SCOPED_TRACE(Seed);
    Execution Structured(Graph, P, Seed);
    ASSERT_EQ(direct(Graph, Seed), Structured.trace());
  }
}

unsigned constantWrites(const Region::List &Code) {
  unsigned Count = 0;
  for (const auto &R : Code) {
    if (R.K == Region::Set &&
        R.Condition.K == neverd::source_regions::Test::Constant)
      ++Count;
    for (const auto &Arm : R.Arms)
      Count += constantWrites(Arm);
  }
  return Count;
}

TEST(SourceRegions, TwoEntryCopiesUseASingleSavedDecision) {
  // Enter at 1 or skip directly to 2. Every retry must visit 1.
  // Saving the choice once must not move either transfer to the join.
  for (unsigned Order = 0; Order != 4; ++Order) {
    SCOPED_TRACE(Order);
    std::vector<Block> G(4);
    G[0].Edges = {{1, true}, {2, true}};
    G[1].Edges = {{2, true}};
    G[2].Edges = {{1, true}, {3, true}};
    if (Order & 1)
      std::swap(G[0].Edges[0], G[0].Edges[1]);
    if (Order & 2)
      std::swap(G[2].Edges[0], G[2].Edges[1]);
    for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
      auto P = build(G, 0, Scope);
      ASSERT_TRUE(P);
      compare(G, *P);
      // Only the retry can need an unconditional assignment.
      EXPECT_LE(constantWrites(P->Code), 1u);
    }
  }
}

// A consumer of the value computed in either body must not appear
// reachable past two independent tests that skip both definitions.
bool complementaryBodies(const Region::List &Code, unsigned A, unsigned B) {
  auto Has = [](const Region::List &Arm, unsigned Id) {
    return std::any_of(Arm.begin(), Arm.end(), [&](const Region &R) {
      return R.K == Region::Body && R.Index == Id;
    });
  };
  for (const Region &R : Code) {
    if (R.K == Region::If)
      for (unsigned Side : {0u, 1u})
        if (Has(R.Arms[Side], A) && Has(R.Arms[!Side], B))
          return true;
    for (const auto &Arm : R.Arms)
      if (complementaryBodies(Arm, A, B))
        return true;
  }
  return false;
}

TEST(SourceRegions, BypassAndExplicitChoiceSupplyOneJoin) {
  // A direct bypass and the path through 4 both compute the result
  // in 5. The only alternative is 3. Keep all three edge effects.
  for (bool Copies : {false, true})
    for (unsigned Order = 0; Order < 4; ++Order) {
      SCOPED_TRACE(Copies);
      SCOPED_TRACE(Order);
      std::vector<Block> G(7);
      G[0].Edges = {{1, Copies}, {2, Copies}};
      G[1].Edges = {{3, Copies}, {4, Copies}};
      G[2].Edges = {{5, Copies}};
      G[3].Edges = {{6, Copies}};
      G[4].Edges = {{5, Copies}};
      G[5].Edges = {{6, Copies}};
      if (Order & 1)
        std::swap(G[0].Edges[0], G[0].Edges[1]);
      if (Order & 2)
        std::swap(G[1].Edges[0], G[1].Edges[1]);
      auto P = build(G, 0);
      ASSERT_TRUE(P);
      compare(G, *P);
      EXPECT_TRUE(complementaryBodies(P->Code, 3, 5));
    }
}

TEST(SourceRegions, ASharedUseCannotBypassBothGuardedReaders) {
  // Each reader has two entrances. Both supply 8, either immediately
  // or after their own value transfers. The only path around the two
  // readers also bypasses 8. Save one choice, not a test per reader.
  for (bool Indirect : {false, true})
    for (unsigned Order = 0; Order < 16; ++Order) {
      SCOPED_TRACE(Indirect);
      SCOPED_TRACE(Order);
      std::vector<Block> G(Indirect ? 13 : 11);
      G[0].Edges = {{1, true}, {2, true}};
      G[1].Edges = {{3, true}, {10, true}};
      const bool DirectCopies = Order & 8;
      G[2].Edges = {{6, true}, {7, DirectCopies}};
      G[3].Edges = {{4, true}, {5, DirectCopies}};
      G[4].Edges = {{5, true}};
      G[5].KeepGuard = G[7].KeepGuard = true;
      G[5].Edges = {{8, true}, {9, true}};
      G[6].Edges = {{7, true}};
      G[7].Edges = {{8, true}};
      G[8].Edges = {{10, true}};
      G[9].Edges = {{8, true}};
      if (Indirect) {
        G[7].Edges = {{11, true}, {12, true}};
        G[11].Edges = {{8, true}, {12, true}};
        G[12].Edges = {{8, true}};
      }
      if (Order & 1)
        std::swap(G[0].Edges[0], G[0].Edges[1]);
      if (Order & 2)
        std::swap(G[1].Edges[0], G[1].Edges[1]);
      if (Order & 4)
        std::swap(G[5].Edges[0], G[5].Edges[1]);
      for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
        auto P = build(G, 0, Scope);
        ASSERT_TRUE(P);
        compare(G, *P);
        EXPECT_TRUE(complementaryBodies(P->Code, 5, 7));
        // The two entrances to each reader agree on the selected
        // arm. Keep one write even if only one entrance has copies.
        EXPECT_LE(constantWrites(P->Code), Indirect ? 4u : 3u);
      }
    }
}

TEST(SourceRegions, SingleEntryReadersDoNotNeedASecondChoice) {
  // Each guarded read has just one entrance. The existing decision
  // suffices even when one outcome bypasses the transfer to 3.
  // Either side of 4 may reach the join directly or via a copy block.
  for (bool Via : {false, true})
    for (unsigned Order = 0; Order < 8; ++Order) {
      SCOPED_TRACE(Via);
      SCOPED_TRACE(Order);
      std::vector<Block> G(Via ? 7 : 6);
      G[0].Edges = {{1, true}, {2, true}};
      G[1].KeepGuard = G[4].KeepGuard = true;
      G[1].Edges = {{3, true}};
      G[2].Edges = {{5, true}, {4, true}};
      G[3].Edges = {{5, true}};
      G[4].Edges = {{5, true}, {Via ? 6u : 3u, true}};
      if (Via)
        G[6].Edges = {{3, true}};
      if (Order & 1)
        std::swap(G[0].Edges[0], G[0].Edges[1]);
      if (Order & 2)
        std::swap(G[2].Edges[0], G[2].Edges[1]);
      if (Order & 4)
        std::swap(G[4].Edges[0], G[4].Edges[1]);
      for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
        auto P = build(G, 0, Scope);
        ASSERT_TRUE(P);
        compare(G, *P);
        EXPECT_LE(P->Flags, 1u);
      }
    }
}

TEST(SourceRegions, ConsecutiveDiamondsReuseOneDecisionAfterItsLastTest) {
  // Each pair chooses the following pair. Edge-specific copies must
  // still use the current choice, even with the same local reused.
  for (bool Copies : {false, true})
    for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
      SCOPED_TRACE(Copies);
      std::vector<Block> G(10);
      G[0].Edges = {{1, Copies}, {2, Copies}};
      for (unsigned First : {1u, 3u, 5u})
        for (unsigned I : {First, First + 1})
          G[I].Edges = {{First + 2, Copies}, {First + 3, Copies}};
      G[7].Edges = {{9, Copies}};
      G[8].Edges = {{9, Copies}};
      auto P = build(G, 0, Scope);
      ASSERT_TRUE(P);
      compare(G, *P);
      EXPECT_EQ(P->Flags, 1u);
    }
}

TEST(SourceRegions, ALeadingExitTestsEveryEntryAndRetry) {
  // Block 3 is shared with the bypass. Only a trip around 1/2 may
  // perform the backedge copies, even on the first failed header test.
  for (bool Flip : {false, true}) {
    for (bool Prefix : {false, true}) {
      std::vector<Block> G(4);
      G[0].Edges = {{1, true}, {3, true}};
      G[1].Empty = !Prefix;
      G[1].Edges = {{2, true}, {3, true}};
      if (Flip)
        std::swap(G[1].Edges[0], G[1].Edges[1]);
      G[2].Edges = {{1, true}};
      for (auto Scope : {LocalScope::Block, LocalScope::Function}) {
        auto P = build(G, 0, Scope);
        ASSERT_TRUE(P);
        compare(G, *P);
        const Region *Loop = nullptr;
        auto Find = [&](auto &&Self, const Region::List &Code) -> void {
          for (const auto &R : Code) {
            if (R.K == Region::Loop) {
              EXPECT_FALSE(Loop);
              Loop = &R;
            }
            for (const auto &Arm : R.Arms)
              Self(Self, Arm);
          }
        };
        Find(Find, P->Code);
        ASSERT_TRUE(Loop);
        // A real header effect must still run before each test. Fast's
        // block-local expressions keep the explicit guard inside the loop.
        const auto &Tested = Loop->Condition;
        if (!Prefix && Scope == LocalScope::Function) {
          EXPECT_EQ(Tested.K, neverd::source_regions::Test::Branch);
          EXPECT_EQ(Tested.Index, 1u);
          EXPECT_EQ(Tested.Invert, Flip);
        } else {
          EXPECT_EQ(Tested.K, neverd::source_regions::Test::Constant);
        }
      }
    }
  }
}

TEST(SourceRegions, OnlyTheLastTestCanCloseARetry) {
  // The header has an effect and can stop immediately. The second
  // condition alone can be the trailing test, in either polarity.
  for (bool Flip : {false, true}) {
    for (bool Copies : {false, true}) {
      std::vector<Block> G(3);
      G[0].Edges = {{1, false}, {2, false}};
      G[1].Edges = {{0, Copies}, {2, false}};
      if (Flip) {
        std::swap(G[0].Edges[0], G[0].Edges[1]);
        std::swap(G[1].Edges[0], G[1].Edges[1]);
      }
      for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
        auto P = build(G, 0, Scope);
        ASSERT_TRUE(P);
        compare(G, *P);
        ASSERT_FALSE(P->Code.empty());
        const auto &Loop = P->Code.front();
        if (Copies || Scope == LocalScope::Block) {
          EXPECT_EQ(Loop.K, Region::Loop);
          continue;
        }
        ASSERT_EQ(Loop.K, Region::DoWhile);
        EXPECT_EQ(Loop.Condition.K, neverd::source_regions::Test::Branch);
        EXPECT_EQ(Loop.Condition.Index, 1u);
        EXPECT_EQ(Loop.Condition.Invert, Flip);
        ASSERT_FALSE(Loop.Arms.front().empty());
        EXPECT_EQ(Loop.Arms.front().back().K, Region::Body);
      }
    }
  }

  // Block 2 can jump straight to 0. A do-while continue would
  // incorrectly test block 3 even though its body did not run.
  std::vector<Block> G(5);
  G[0].Edges = {{1, false}, {2, false}};
  G[1].Edges = {{3, false}, {4, false}};
  G[2].Edges = {{0, false}, {3, false}};
  G[3].Edges = {{0, false}, {4, false}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
  ASSERT_FALSE(P->Code.empty());
  EXPECT_EQ(P->Code.front().K, Region::Loop);
}

unsigned loopCount(const Region::List &Code) {
  unsigned Count = 0;
  for (const auto &R : Code) {
    Count += R.K == Region::Loop || R.K == Region::DoWhile;
    for (const auto &Arm : R.Arms)
      Count += loopCount(Arm);
  }
  return Count;
}

TEST(SourceRegions, TwoRetriesOfOneHeaderNeedOnlyOneLoop) {
  // Block 2 can retry through 3, or through 4 after its own test.
  // Only the path through 4 can exit. Both retries start at 1.
  for (bool Flip : {false, true}) {
    for (bool SlowFirst : {false, true}) {
      std::vector<Block> G(6);
      G[0].Edges = {{1, true}, {5, true}};
      G[1].Edges = {{2, true}};
      G[2].Edges = {{3, true}, {4, true}};
      G[3].Edges = {{1, true}};
      G[4].Edges = {{1, true}, {5, true}};
      if (Flip)
        std::swap(G[4].Edges[0], G[4].Edges[1]);
      if (SlowFirst)
        std::swap(G[2].Edges[0], G[2].Edges[1]);
      for (bool Keep : {false, true}) {
        G[3].KeepGuard = Keep;
        for (auto Scope : {LocalScope::Block, LocalScope::Function}) {
          auto P = build(G, 0, Scope);
          ASSERT_TRUE(P);
          compare(G, *P);
          if (Scope == LocalScope::Function)
            EXPECT_EQ(loopCount(P->Code), Keep ? 2u : 1u);
        }
      }
    }
  }
}

TEST(SourceRegions, InternalExitsContinueOrPublishTheirOwnCopies) {
  // The head chooses one of two latches. Each has both a continue edge
  // and a distinct exit; the latter lead to different observable blocks.
  std::vector<Block> G(7);
  G[0].Edges = {{1, true}};
  G[1].Edges = {{2, true}, {3, true}};
  G[2].Edges = {{1, true}, {4, true}};
  G[3].Edges = {{5, true}, {1, true}};
  G[4].Edges = {{6, true}};
  G[5].Edges = {{6, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

TEST(SourceRegions, AlternateEntryRunsOnlyItsOwnFirstIteration) {
  // Either of the two latches may be the first block visited. Both exits
  // have copies, and the first-iteration choice is not the retry decision.
  std::vector<Block> G(4);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = {{2, true}, {3, true}};
  G[2].Edges = {{1, true}, {3, true}};
  for (bool Reverse : {false, true}) {
    if (Reverse)
      std::swap(G[0].Edges[0], G[0].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    EXPECT_EQ(P->Flags, 1u);
    compare(G, *P);
  }
}

TEST(SourceRegions, BypassingAPrefixDoesNotMakeAnotherLoop) {
  // Enter at the prefix or at its optional action. The only retry is
  // from the common latch back to the prefix, never to the action.
  std::vector<Block> G(5);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = {{2, true}, {3, true}};
  G[2].Edges = {{3, true}};
  G[3].Edges = {{1, true}, {4, true}};
  for (bool Reverse : {false, true}) {
    if (Reverse)
      std::swap(G[0].Edges[0], G[0].Edges[1]);
    for (bool SplitReturn : {false, true}) {
      G[4].ReturnOnly = SplitReturn;
      auto P = build(G, 0);
      ASSERT_TRUE(P);
      EXPECT_EQ(loopCount(P->Code), 1u);
      compare(G, *P);
    }
  }
}

TEST(SourceRegions, ALoopIsNotTheShorterOfTwoExits) {
  // The retry and its transfer take only one entry in the outer list.
  // Keep the loop in the main sequence, not inside the first branch.
  std::vector<Block> G(7);
  G[0].Edges = {{1}, {2}};
  G[1].Edges = {{1, true}, {3}};
  G[2].Edges = {{4}};
  G[4].Edges = {{5}};
  G[5].Edges = {{6}};
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::swap(G[0].Edges[0], G[0].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    compare(G, *P);
    EXPECT_TRUE(
        std::any_of(P->Code.begin(), P->Code.end(), [](const Region &R) {
          return R.K == Region::Loop || R.K == Region::DoWhile;
        }));
  }
}

TEST(SourceRegions, ABypassLiteralInitializesTheShortCircuitDecision) {
  // The outer test can go directly to 3 or let 1 make the decision.
  // The other path needs a real copy before reaching the shared return.
  std::vector<Block> G(5);
  G[2].Empty = true;
  G[2].Edges = {{4, true}};
  G[3].Edges = {{4, true}};
  for (bool Copy : {false, true}) {
    for (unsigned Order = 0; Order < 4; ++Order) {
      SCOPED_TRACE(Copy);
      SCOPED_TRACE(Order);
      G[0].Edges = {{3, Copy}, {1}};
      G[1].Edges = {{2}, {3}};
      if (Order & 1)
        std::swap(G[0].Edges[0], G[0].Edges[1]);
      if (Order & 2)
        std::swap(G[1].Edges[0], G[1].Edges[1]);
      auto P = build(G, 0);
      ASSERT_TRUE(P);
      compare(G, *P);
      const auto &Code = P->Code;
      auto Decl = std::find_if(Code.begin(), Code.end(), [](const Region &R) {
        return R.K == Region::Declare;
      });
      ASSERT_NE(Decl, Code.end());
      const auto Next = std::next(Decl);
      ASSERT_NE(Next, Code.end());
      if (!Copy) {
        EXPECT_EQ(Next->K, Region::Set);
        EXPECT_EQ(Next->Index, Decl->Index);
        EXPECT_EQ(Next->Condition.K, neverd::source_regions::Test::Constant);
      } else {
        // A real incoming transfer still has its own arm.
        ASSERT_EQ(Next->K, Region::If);
        EXPECT_FALSE(Next->Arms.front().empty());
        EXPECT_FALSE(Next->Arms.back().empty());
      }
    }
  }
}

TEST(SourceRegions, ABypassNeedsOnlyOneDefaultPerIteration) {
  // Both 1 and 2 can bypass the decision in 5. A retry must start
  // with a fresh default, not a copy of the previous iteration's test.
  for (bool Copy : {false, true}) {
    for (unsigned Order = 0; Order < 8; ++Order) {
      SCOPED_TRACE(Copy);
      SCOPED_TRACE(Order);
      std::vector<Block> G(7);
      G[0].Edges = {{1, true}, {6, true}};
      G[1].Edges = {{2}, {3}};
      G[2].Edges = {{5}, {3, Copy}};
      G[3].Edges = {{4, true}};
      G[4].Edges = {{1, true}, {6, true}};
      G[5].Edges = {{4, true}, {3}};
      G[6].ReturnOnly = true;
      for (unsigned I : {1u, 2u, 5u})
        if (Order & (I == 5 ? 4 : I))
          std::swap(G[I].Edges[0], G[I].Edges[1]);

      for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
        auto P = build(G, 0, Scope);
        ASSERT_TRUE(P);
        compare(G, *P);
        // An actual transfer on the short edge is not just a default.
        if (Copy)
          continue;
        EXPECT_LE(constantWrites(P->Code), 1u);
      }
    }
  }
}

TEST(SourceRegions, OnlyOneCaseNeedsToClearTheOuterExit) {
  // The first three cases leave the loop. Only the last one reaches
  // a test that can retry it. Keep edge copies on both sides.
  std::vector<Block> G(6);
  G[0].Switch = true;
  G[0].Edges = {{1, true}, {2, true}, {3, true}, {4, true}};
  for (unsigned I : {1u, 2u, 3u})
    G[I].Edges = {{5, true}};
  G[4].Edges = {{0, true}, {5, true}};
  for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
    auto P = build(G, 0, Scope);
    ASSERT_TRUE(P);
    compare(G, *P);
    // One default before the switch and at most one exception.
    EXPECT_LE(constantWrites(P->Code), 2u);
  }
}

TEST(SourceRegions, AnInitializerDoesNotBreakAnElseIfChain) {
  // Test 1 is the only work on the other path. Keep it at the level
  // of test 0, whether or not it sends a copy directly to 4.
  std::vector<Block> G(6);
  G[1].Empty = true;
  G[2].Edges = {{3, true}, {4}};
  G[3].Empty = true;
  G[3].Edges = {{5, true}};
  G[4].Edges = {{5, true}};
  for (bool Copy : {false, true}) {
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Copy);
      SCOPED_TRACE(Reverse);
      G[0].Edges = {{4}, {1}};
      G[1].Edges = {{2}, {4, Copy}};
      if (Reverse)
        std::swap(G[0].Edges[0], G[0].Edges[1]);
      auto P = build(G, 0);
      ASSERT_TRUE(P);
      compare(G, *P);
      auto First =
          std::find_if(P->Code.begin(), P->Code.end(),
                       [](const Region &R) { return R.K == Region::If; });
      ASSERT_NE(First, P->Code.end());
      EXPECT_TRUE(std::any_of(
          First->Arms.begin(), First->Arms.end(), [](const Region::List &Arm) {
            return Arm.size() == 1 && Arm.front().K == Region::If;
          }));
      EXPECT_FALSE(First->Arms[0].empty());
      EXPECT_FALSE(First->Arms[1].empty());
    }
  }
}

TEST(SourceRegions, CrossedChoicesReuseTheLongerArmDecision) {
  // The right subtree has already saved which exit to take. Its sibling
  // can publish into that same flag, even with opposite edge order.
  std::vector<Block> G(6);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = {{5, true}, {4, true}};
  G[2].Edges = {{3, true}, {4, true}};
  G[3].Edges = {{4, true}, {5, true}};
  for (bool Reverse : {false, true}) {
    if (Reverse)
      std::swap(G[0].Edges[0], G[0].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    EXPECT_EQ(P->Flags, 1u);
    compare(G, *P);
  }
}

TEST(SourceRegions, CrossedChoicesPreserveEdgeOrder) {
  std::vector<Block> G(7);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = {{3, true}, {4, true}};
  G[2].Edges = {{4, true}, {3, true}};
  G[3].Edges = {{5, true}};
  G[4].Edges = {{5, true}};
  G[5].Edges = {{6, true}, {0, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

TEST(SourceRegions, SharedExitHasNoIndependentFallthrough) {
  // Two shared tails run on to a common return. The two different ways to
  // select one must not be split into disconnected terminal fragments.
  std::vector<Block> G(9);
  G[0].Edges = {{6, true}, {1, true}};
  G[1].Edges = {{5, true}, {2, true}};
  G[2].Edges = {{6, true}, {3, true}};
  G[3].Edges = {{5, true}, {4, true}};
  G[4].Edges = {{6, true}, {7, true}};
  G[5].Edges = {{7, true}, {6, true}};
  G[6].Edges = {{8, true}};
  G[7].Edges = {{8, true}};
  for (bool PureReturn : {false, true}) {
    SCOPED_TRACE(PureReturn);
    // Duplicating a short return is optional, not a reason to lose the
    // common continuation needed to recover the preceding branches.
    G[8].ReturnOnly = PureReturn;
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    compare(G, *P);
  }
}

unsigned depth(const Region::List &Code) {
  unsigned Result = 0;
  for (const auto &Op : Code)
    for (const auto &Arm : Op.Arms)
      Result = std::max(Result, 1 + depth(Arm));
  return Result;
}

TEST(SourceRegions, AConsumedEntryGateCanTestTheRetryItself) {
  // Both switches can take 2 with a copy or bypass it for 3. Once
  // entered, 2 can repeat with another copy, independently of how
  // it was reached. Block 3 can dispatch again or leave.
  std::vector<Block> G(5);
  G[0].Switch = G[1].Switch = true;
  G[0].Edges = {{0}, {3}, {2, true}, {1}};
  G[1].Edges = {{3}, {2, true}, {0}};
  G[2].Edges = {{2, true}, {3}};
  G[3].Edges = {{4}, {1}};
  G[4].ReturnOnly = true;
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::swap(G[3].Edges[0], G[3].Edges[1]);
    for (bool Protected : {false, true}) {
      SCOPED_TRACE(Protected);
      G[2].KeepGuard = Protected;
      auto P = build(G, 0);
      ASSERT_TRUE(P);
      compare(G, *P);
      if (!Protected)
        EXPECT_LE(depth(P->Code), 4u);
    }
  }
}

TEST(SourceRegions, SavedGateSelectsRetryOrShortLatch) {
  // 2 can restart at 1 (with a copy on its self edge), stay at 2
  // or leave for 3. From 3-6 one path loops back into that retry.
  // A saved decision already tells us whether to run the short
  // latch at 3. Don't add a loop around both alternatives.
  std::vector<Block> G(8);
  G[0].Edges = {{1}};
  G[1].Edges = {{1, true}, {2}};
  G[2].Switch = true;
  G[2].Edges = {{3}, {2}, {1}};
  G[3].Edges = {{2}, {4}};
  G[4].Edges = {{3}, {5}};
  G[5].Switch = true;
  G[5].Edges = {{6}, {3}, {0}};
  G[6].Edges = {{3}, {7}};
  G[7].MustBeLast = true;
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
  EXPECT_LE(loopCount(P->Code), 5u);
  EXPECT_LE(depth(P->Code), 6u);
}

TEST(SourceRegions, TwoDispatchesShareRetryTestsWithoutRepeatingThem) {
  // The inner switch retries 1 or resumes at 0. Both switches can
  // instead request 3 or 4, whose tests also choose between 0 and the
  // common finish. Copies on the way in and out must not trade places.
  for (unsigned Order = 0; Order != 8; ++Order) {
    SCOPED_TRACE(Order);
    std::vector<Block> G(6);
    G[0].Switch = true;
    G[0].Edges = {{1, true}, {3, true}, {4, true}};
    G[1].Edges = {{2, true}, {0, true}};
    G[2].Switch = true;
    G[2].Edges = {{0, true}, {3, true}, {4, true}, {1, true}};
    G[3].Edges = {{0, true}, {5, true}};
    G[4].Edges = {{5, true}, {0, true}};
    if (Order & 1)
      std::swap(G[3].Edges[0], G[3].Edges[1]);
    if (Order & 2)
      std::swap(G[4].Edges[0], G[4].Edges[1]);
    if (Order & 4)
      std::swap(G[1].Edges[0], G[1].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    compare(G, *P);
    EXPECT_TRUE(complementaryBodies(P->Code, 3, 4));
    EXPECT_LE(loopCount(P->Code), 2u);
  }
}

TEST(SourceRegions, KnownExitDoesNotBuryTheOtherRetryLoop) {
  // Enter 4 from 3 or 9. Its first edge leads back to 2, while
  // the other enters the nested retries at 5. A guard shared with
  // other exits must not add another level around those retries.
  std::vector<Block> G(10);
  G[0].Edges = {{1}};
  G[1].Edges = {{9}, {2}};
  G[2].Edges = {{3}, {9}};
  G[3].Edges = {{4}, {1}};
  G[4].Edges = {{2}, {5}};
  G[5].Edges = {{5, true}, {6}};
  G[6].Edges = {{5}, {7}};
  G[7].Edges = {{8}, {9}};
  G[8].KeepGuard = true;
  G[8].Edges = {{6}, {4}};
  G[9].Edges = {{4}, {3}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
  EXPECT_LE(depth(P->Code), 8u);
}

TEST(SourceRegions, APrivateLoopExitDoesNotNeedAnotherSavedTest) {
  // The first pass can start at 1 or 3. Inside the cycle, 2 can
  // retry 1 directly. Keep the outgoing test at its definition, not
  // a second test of a shared temporary after both arms.
  std::vector<Block> G(5);
  G[0].Edges = {{1}, {3}};
  G[1].Edges = {{4}, {2}};
  G[2].Edges = {{3}, {1}};
  G[3].Edges = {{4}};
  G[4].Edges = {{1}};
  for (auto Scope : {LocalScope::Block, LocalScope::Function}) {
    auto P = build(G, 0, Scope);
    ASSERT_TRUE(P);
    compare(G, *P);
    EXPECT_LE(P->Flags, 2u);
    EXPECT_LE(depth(P->Code), 4u);
  }
}

TEST(SourceRegions, TheSavedDecisionChoosesBothIncomingCopies) {
  // 0 can bypass 1. Only 1 can select 2, and 2 and 3 have distinct
  // copies into 4. Use both arms of the same top-level test of the flag.
  for (bool Empty : {false, true}) {
    for (unsigned Order = 0; Order < 4; ++Order) {
      std::vector<Block> G(5);
      G[0].Edges = {{3}, {1}};
      G[1].Edges = {{2}, {3}};
      G[2].Empty = Empty;
      G[2].Edges = {{4, true}};
      G[3].Edges = {{4, true}};
      if (Order & 1)
        std::swap(G[0].Edges[0], G[0].Edges[1]);
      if (Order & 2)
        std::swap(G[1].Edges[0], G[1].Edges[1]);
      for (bool Keep : {false, true}) {
        G[1].KeepGuard = Keep;
        for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
          auto P = build(G, 0, Scope);
          ASSERT_TRUE(P);
          compare(G, *P);
          // A failure before the edge or a block-local value keeps the
          // original transfer in the arm that establishes its inputs.
          if (!Keep && Scope == LocalScope::Function)
            EXPECT_LE(depth(P->Code), 1u);
        }
      }
    }
  }
}

TEST(SourceRegions, AFinalLoopCanUseTheSavedChoiceThatEntersIt) {
  // The choice at 3 can enter a smaller loop through 4.
  // Its incoming transfers must run once, not on every trip through 5.
  std::vector<Block> G(7);
  G[0].Edges = {{2, true}, {1, true}};
  G[1].Edges = {{3, true}, {2, true}};
  G[2].Edges = {{0, true}, {3, true}};
  G[3].Edges = {{1, true}, {4, true}};
  G[4].Edges = {{5, true}};
  G[5].Edges = {{4, true}, {6, true}};
  for (bool Keep : {false, true}) {
    G[4].KeepGuard = Keep;
    for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
      auto P = build(G, 0, Scope);
      ASSERT_TRUE(P);
      compare(G, *P);
      if (!Keep && Scope == LocalScope::Function) {
        EXPECT_LE(depth(P->Code), 5u);
        EXPECT_LE(P->Flags, 3u);
      }
    }
  }
}

TEST(SourceRegions, AConsumedEntryChoiceCannotGuardARetry) {
  // Two switch arms enter the 2-3 cycle. Its entrance flag is cleared
  // on the way in. Testing it again would skip the loop on both paths.
  std::vector<Block> G(7);
  G[0].Edges = {{1, true}, {4, true}};
  G[1].Switch = true;
  G[1].Edges = {{4, true}, {6, true}, {5, true}, {3, true}, {2, true}};
  G[2].Edges = {{3, true}};
  G[3].Edges = {{4, true}, {2, true}};
  G[4].Edges = {{0, true}};
  G[5].Edges = {{4, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

// Each outer choice owns a different suffix. Returning early, testing a
// skipped predicate, or not running a suffix would all change the trace.
TEST(SourceRegions, LongNestedArmsRunOnlyAfterTheirOwnTest) {
  constexpr unsigned Layers = 8;
  // Even a short innermost arm can bury several copies under every test.
  for (unsigned End : {2 * Layers + 1, 36u})
    for (bool Cases : {false, true})
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(End);
        SCOPED_TRACE(Cases);
        SCOPED_TRACE(Reverse);
        std::vector<Block> G(End + 1);
        for (unsigned I = 0; I < Layers; ++I) {
          G[I].Edges = {{I + 1, true}, {End - 1 - I, true}};
          if (Reverse)
            std::swap(G[I].Edges[0], G[I].Edges[1]);
          G[End - 1 - I].Edges = {{End - I, true}};
        }
        for (unsigned I = Layers; I < End - Layers; ++I)
          G[I].Edges = {{I + 1, true}};
        if (Cases) {
          G[1].Switch = true;
          G[1].Edges.push_back({End + 1, true});
          G.emplace_back().Edges = {{End - 2, true}};
        }
        auto P = build(G, 0);
        ASSERT_TRUE(P);
        EXPECT_LE(depth(P->Code), 5u);
        EXPECT_LE(P->Flags, Layers);
        for (unsigned Seed = 1; Seed <= 512; ++Seed) {
          SCOPED_TRACE(Seed);
          Execution Structured(G, *P, Seed);
          ASSERT_EQ(direct(G, Seed), Structured.trace());
        }
      }
}

TEST(SourceRegions, StandaloneCasesCanFinishOutsideTheSwitch) {
  // The long arm either returns or retries the dispatch. The other arms
  // either end separately or share a continuation. Only a competing
  // fallthrough needs a saved choice.
  constexpr unsigned Last = 40;
  for (bool Shared : {false, true})
    for (bool Retry : {false, true}) {
      SCOPED_TRACE(Shared);
      SCOPED_TRACE(Retry);
      std::vector<Block> G(Last + 3);
      G[0].Switch = true;
      G[0].Edges = {{1, true}, {Last + 1, true}, {Last + 2, true}};
      for (unsigned I = 1; I < Last; ++I)
        G[I].Edges = {{I + 1, true}};
      G[1].Edges.push_back({3, true});
      if (Shared)
        G[Last + 1].Edges = {{Last + 2, true}};
      if (Retry)
        G[Last].Edges = {{0, true}};
      auto Inside = [](auto &&Self, const Region::List &Code,
                       bool Case = false) -> bool {
        for (const auto &R : Code) {
          if (Case && R.K == Region::Body && R.Index == 1)
            return true;
          for (const auto &Arm : R.Arms)
            if (Self(Self, Arm, Case || R.K == Region::Switch))
              return true;
        }
        return false;
      };
      auto P = build(G, 0);
      ASSERT_TRUE(P);
      EXPECT_FALSE(Inside(Inside, P->Code));
      if (!Shared)
        EXPECT_EQ(P->Flags, 0u);
      compare(G, *P);
      auto Local = build(G, 0, LocalScope::Block);
      ASSERT_TRUE(Local);
      EXPECT_TRUE(Inside(Inside, Local->Code));
      compare(G, *Local);
    }
}

TEST(SourceRegions, ShallowChoicesKeepANaturalSharedContinuation) {
  // A small diamond and its suffix are optional. They fit in three
  // levels already; do not manufacture a loop just for its break.
  std::vector<Block> G(7);
  G[0].Edges = {{1, true}, {6, true}};
  G[1].Edges = {{2, true}, {6, true}};
  G[2].Edges = {{3, true}, {4, true}};
  G[3].Edges = {{5, true}};
  G[4].Edges = {{5, true}};
  G[5].Edges = {{6, true}};
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::swap(G[1].Edges[0], G[1].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    EXPECT_EQ(P->Flags, 0u);
    EXPECT_LE(depth(P->Code), 3u);
    for (const auto &R : P->Code)
      EXPECT_NE(R.K, Region::DoWhile);
    compare(G, *P);
  }
}

TEST(SourceRegions, SimpleLaddersNeedNoSavedChoices) {
  constexpr unsigned End = 35;
  std::vector<Block> G(End + 1);
  for (unsigned I = 0; I < End - 1; ++I)
    G[I].Edges = {{I + 1, true}, {End, true}};
  G[End - 1].Edges = {{End, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  EXPECT_EQ(P->Flags, 0u);
  EXPECT_LE(depth(P->Code), 2u);
  compare(G, *P);
}

TEST(SourceRegions, APostTestAtTheEndOfALadderNeedsNoSavedChoice) {
  // Each test can leave for the same join. The long path has a private
  // retry followed by a choice of returning or reaching that join.
  // Vary the order of every exit so the trace check also reaches the retry.
  constexpr unsigned Retry = 5, Join = 9;
  for (unsigned Order = 0; Order < (1u << Retry); ++Order) {
    SCOPED_TRACE(Order);
    std::vector<Block> G(Join + 1);
    for (unsigned I = 0; I < Retry; ++I) {
      G[I].Edges = {{I + 1, true}, {Join, true}};
      if (Order & (1u << I))
        std::swap(G[I].Edges[0], G[I].Edges[1]);
    }
    G[Retry].Edges = {{Retry}, {6}};
    G[6].Edges = {{7, true}, {8}};
    G[8].Edges = {{Join, true}};
    for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
      auto P = build(G, 0, Scope);
      ASSERT_TRUE(P);
      EXPECT_EQ(P->Flags, 0u);
      EXPECT_LE(depth(P->Code), 3u);
      compare(G, *P);
    }
  }
}

TEST(SourceRegions, AnOptionalInnerLoopDoesNotRepeatTheOuterDecision) {
  // With copies on retry, the inner loop needs an explicit exit.
  // Without them, its post-test must not run if the loop was skipped.
  constexpr unsigned Layers = 3, Leave = 22;
  std::vector<Block> G(Leave + Layers + 2);
  for (unsigned I = 0; I < Layers; ++I) {
    G[I].Edges = {{I + 1, true}};
    G[Leave + 1 + I].Edges = {{Layers - 1 - I, true}, {Leave + 2 + I, true}};
  }
  G[Layers].Edges = {{Layers + 1, true}, {Leave, true}};
  for (unsigned I = Layers + 1; I < Leave - 1; ++I)
    G[I].Edges = {{I + 1, true}};
  G[Leave - 1].Edges = {{Layers + 1, true}, {Leave, true}};
  G[Leave].Edges = {{Leave + 1, true}};
  for (bool Reverse : {false, true}) {
    if (Reverse)
      std::swap(G[Layers].Edges[0], G[Layers].Edges[1]);
    for (bool Copies : {false, true}) {
      SCOPED_TRACE(Reverse);
      SCOPED_TRACE(Copies);
      G[Leave - 1].Edges[0].HasCopies = Copies;
      auto P = build(G, 0);
      ASSERT_TRUE(P);
      EXPECT_LE(depth(P->Code), 5u);
      EXPECT_EQ(P->Flags, 1u);
      compare(G, *P);
      // A block-local definition in the selected prefix must stay in the
      // scope from which the loop and its suffix read it.
      auto Local = build(G, 0, LocalScope::Block);
      ASSERT_TRUE(Local);
      EXPECT_EQ(Local->Flags, 0u);
      compare(G, *Local);
    }
  }
}

TEST(SourceRegions, GuardLadderKeepsTheSwitchBreakInsideItsCase) {
  // Entries 0..3 can each skip to the one common tail. The switch owns
  // its breaks even when the ladder itself gets a one-pass scope.
  std::vector<Block> G(10);
  for (unsigned I = 0; I != 4; ++I)
    G[I].Edges = {{I + 1, true}, {9, true}};
  G[4].Switch = true;
  G[4].Edges = {{5, true}, {6, true}, {7, true}};
  for (unsigned I = 5; I != 8; ++I)
    G[I].Edges = {{8, true}};
  G[8].Edges = {{9, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  EXPECT_LE(depth(P->Code), 3u);
  EXPECT_EQ(P->Flags, 0u);
  for (unsigned Seed = 1; Seed <= 512; ++Seed) {
    SCOPED_TRACE(Seed);
    Execution Structured(G, *P, Seed);
    ASSERT_EQ(direct(G, Seed), Structured.trace());
  }
}

TEST(SourceRegions, SwitchAndBranchChooseBetweenTheSameTwoContinuations) {
  // The terminal case needs neither continuation. The other two cases
  // publish different values from the branch on the opposite path.
  std::vector<Block> G(6);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = {{3, true}, {4, true}};
  G[2].Switch = true;
  G[2].Edges = {{4, true}, {3, true}, {5, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  EXPECT_LE(P->Flags, 1u);
  EXPECT_LE(depth(P->Code), 2u);
  compare(G, *P);
}

TEST(SourceRegions, CaseExitLeavesTheLoopBeforeTheSharedLatch) {
  // Some cases can skip the latch entirely. A break from the switch alone
  // would perform extra work at 4 before retesting or leaving the loop.
  std::vector<Block> G(7);
  G[0].Switch = true;
  G[0].Edges = {{1, true}, {2, true}, {3, true}};
  G[1].Edges = {{4, true}, {6, true}};
  G[2].Edges = {{4, true}, {5, true}};
  G[3].Edges = {{4, true}, {0, true}};
  G[4].Edges = {{0, true}, {6, true}};
  G[5].Edges = {{0, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  for (unsigned Seed = 1; Seed <= 512; ++Seed) {
    SCOPED_TRACE(Seed);
    Execution Structured(G, *P, Seed);
    ASSERT_EQ(direct(G, Seed), Structured.trace());
  }
}

TEST(SourceRegions, SharedTerminalChoicesAreNotFallthroughs) {
  // None of 5, 6 and 7 can be copied to its users. Paths can select the
  // same finish with different incoming values, even in different switches.
  std::vector<Block> G(8);
  G[0].Switch = G[3].Switch = true;
  G[0].Edges = {{5, true}, {2, true}, {1, true}};
  G[1].Edges = {{6, true}, {3, true}};
  G[2].Edges = {{4, true}, {7, true}};
  G[3].Edges = {{7, true}, {4, true}, {5, true}};
  G[4].Edges = {{7, true}, {6, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

TEST(SourceRegions, SelfRetryCanPrecedeTwoOtherSwitchExits) {
  std::vector<Block> G(4);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = {{2, true}, {3, true}};
  G[2].Switch = true;
  G[2].Edges = {{3, true}, {2, true}, {0, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

TEST(SourceRegions, TwoSwitchesShareActionsOnlyOnTheFirstTrip) {
  // The first dispatch can enter an action directly. After its copies
  // a retry always evaluates the second switch, never another shortcut.
  for (unsigned Count : {2u, 3u, 4u}) {
    SCOPED_TRACE(Count);
    const unsigned Finish = Count + 2;
    std::vector<Block> G(Finish + 1);
    for (unsigned Head : {0u, 1u}) {
      G[Head].Switch = true;
      for (unsigned I = 1; I < Finish; ++I)
        G[Head].Edges.push_back({I, true});
    }
    for (unsigned I = 2; I < Finish; ++I)
      G[I].Edges = {{1, true}, {Finish, true}};
    for (auto Scope : {LocalScope::Block, LocalScope::Function}) {
      auto P = build(G, 0, Scope);
      ASSERT_TRUE(P);
      compare(G, *P);
    }
  }
}

TEST(SourceRegions, InnerLoopOwnsItsPrivateExitTest) {
  // 1/2 retry at 1. Only that loop can reach the test at 3; it can go to
  // the outer latch or leave without executing the latch. Entry can also
  // reach 4 directly, so 4 itself must stay outside the inner loop.
  std::vector<Block> G(6);
  G[0].Edges = {{1, true}, {4, true}};
  G[1].Switch = true;
  G[1].Edges = {{2, true}, {0, true}, {4, true}};
  G[2].Edges = {{3, true}, {1, true}};
  G[3].Edges = {{4, true}, {5, true}};
  G[4].Edges = {{5, true}, {0, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

TEST(SourceRegions, TerminalAndRetryNeverBorrowEachOthersTransfers) {
  std::vector<Block> G(5);
  G[0].Edges = {{1, true}, {4, true}};
  G[1].Edges = {{2, true}, {4, true}};
  G[2].Switch = G[3].Switch = true;
  G[2].Edges = {{3, true}, {0, true}, {1, true}};
  G[3].Edges = {{4, true}, {2, true}, {1, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  for (unsigned Seed = 1; Seed <= 512; ++Seed) {
    SCOPED_TRACE(Seed);
    Execution Structured(G, *P, Seed);
    ASSERT_EQ(direct(G, Seed), Structured.trace());
  }
}

TEST(SourceRegions, ADirectEdgeSkipsTheEarlierOfTwoSharedTests) {
  // Several different entries can reach a shared comparison without
  // executing its predecessor. Only an edge through 2 evaluates its test.
  std::vector<Block> G(6);
  G[0].Edges = {{1, true}, {3, true}};
  G[1].Edges = {{2, true}, {4, true}};
  G[2].Edges = {{3, true}, {5, true}};
  G[3].Edges = {{4, true}, {0, true}};
  G[4].Edges = {{5, true}, {2, true}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

TEST(SourceRegions, OnlyEntranceToTheFunctionEndNeedsNoGuard) {
  // There are several paths to 5, but none can reach 6 without 5.
  // A conditional around 5 would introduce apparent fallthrough if
  // its last action were a non-returning call.
  std::vector<Block> G(7);
  G[0].Edges = {{3, true}, {1, true}};
  G[1].Edges = {{4, true}, {2, true}};
  G[2].Edges = {{5, true}, {3, true}};
  G[3].Edges = {{5, true}, {4, true}};
  G[4].Edges = {{5, true}};
  G[5].Edges = {{6, true}};
  G[6].MustBeLast = true;
  for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
    SCOPED_TRACE(static_cast<int>(Scope));
    auto P = build(G, 0, Scope);
    ASSERT_TRUE(P);
    compare(G, *P);
    ASSERT_GE(P->Code.size(), 3u);
    auto I = P->Code.rbegin();
    EXPECT_EQ(I->K, Region::Body);
    EXPECT_EQ(I->Index, 6u);
    ++I;
    EXPECT_EQ(I->K, Region::Copies);
    EXPECT_EQ(I->Index, 5u);
    EXPECT_EQ(I->Target, 6u);
    ++I;
    EXPECT_EQ(I->K, Region::Body);
    EXPECT_EQ(I->Index, 5u);

    // A genuine bypass must still skip the body and its transfer.
    auto Bypass = G;
    Bypass[2].Edges[0].Target = 6;
    P = build(Bypass, 0, Scope);
    ASSERT_TRUE(P);
    compare(Bypass, *P);
  }
}

TEST(SourceRegions, ALoopWithCrossingRetriesStillFallsThroughAtTheEnd) {
  std::vector<Block> G(7);
  G[0].Edges = {{2, false}};
  G[1].Edges = {{2, false}, {5, false}};
  G[2].Edges = {{1, false}, {3, false}};
  G[3].Edges = {{4, false}, {0, false}};
  G[4].Edges = {{1, false}, {5, false}};
  G[5].Edges = {{3, false}, {6, false}};
  G[6].MustBeLast = true;
  for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
    SCOPED_TRACE(static_cast<int>(Scope));
    auto P = build(G, 0, Scope);
    ASSERT_TRUE(P);
    compare(G, *P);
    ASSERT_FALSE(P->Code.empty());
    EXPECT_EQ(P->Code.back().K, Region::Body);
    EXPECT_EQ(P->Code.back().Index, 6u);
  }
}

TEST(SourceRegions, OneFunctionEndStaysOutsideTheReturningArm) {
  std::vector<Block> G(4);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].MustBeLast = true;
  G[2].Edges = {{3, true}};
  G[3].ReturnOnly = true;
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::swap(G[0].Edges[0], G[0].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    ASSERT_FALSE(P->Code.empty());
    EXPECT_EQ(P->Code.back().K, Region::Body);
    EXPECT_EQ(P->Code.back().Index, 1u);
    compare(G, *P);
  }
  G[3].ReturnOnly = false;
  G[3].MustBeLast = true;
  EXPECT_FALSE(build(G, 0));
  G[3].MustBeLast = false;
  G[1].MustBeLast = false;
  G[2].MustBeLast = true;
  EXPECT_FALSE(build(G, 0));
}

TEST(SourceRegions, ASharedLatchFollowsTheCasesThatFeedIt) {
  // Each retry executes 7. Keep it after its incoming definitions, not
  // before 1 with an extra test that skips it on the first iteration.
  // Both exits lead to 8, which belongs after the loop.
  std::vector<Block> G(9);
  G[0].Edges = {{1}};
  G[1].Edges = {{2, true}, {8, true}};
  G[2].Switch = true;
  G[2].Edges = {{3}, {4}, {5}};
  G[3].Edges = {{7, true}};
  G[4].Edges = {{6, true}};
  G[5].Edges = {{6, true}, {7, true}};
  G[6].Edges = {{7, true}, {8, true}};
  G[7].Edges = {{1}};
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
  auto Loop = std::find_if(P->Code.begin(), P->Code.end(),
                           [](const Region &R) { return R.K == Region::Loop; });
  ASSERT_NE(Loop, P->Code.end());
  const auto &Body = Loop->Arms.front();
  ASSERT_FALSE(Body.empty());
  EXPECT_EQ(Body.front().K, Region::Body);
  EXPECT_EQ(Body.front().Index, 1u);
  EXPECT_EQ(Body.back().K, Region::Body);
  EXPECT_EQ(Body.back().Index, 7u);
  EXPECT_EQ(P->Code.back().K, Region::Body);
  EXPECT_EQ(P->Code.back().Index, 8u);
  EXPECT_LE(depth(P->Code), 3u);
}

TEST(SourceRegions, RetryingACaseSkipsTheSharedLatch) {
  // 1 retries directly. Only 2 and 3 run the latch; 4 terminates.
  // The two kinds of backedge publish different copies.
  std::vector<Block> G(6);
  G[0].Switch = true;
  G[0].Edges = {{1, true}, {2, true}, {3, true}, {4, true}};
  G[1].Edges = {{0, true}};
  G[2].Edges = {{3, true}};
  G[3].Edges = {{5, true}, {0, true}};
  for (bool Reverse : {false, true}) {
    if (Reverse)
      std::reverse(G[0].Edges.begin(), G[0].Edges.end());
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    EXPECT_EQ(P->Flags, 0u);
    compare(G, *P);
  }
}

TEST(SourceRegions, AShortDiamondDoesNotBuryTheRestOfALadder) {
  // The second early exit also chooses a value on its way to 7. It must
  // evaluate that extra test only on that exit, before the common tail.
  std::vector<Block> G(8);
  G[0].Edges = {{1, true}, {7, true}};
  G[1].Edges = {{2, true}, {5, true}};
  G[2].Edges = {{3, true}, {7, true}};
  G[3].Edges = {{4, true}, {7, true}};
  G[4].Edges = {{7, true}};
  G[5].Edges = {{6, true}, {7, true}};
  G[6].Edges = {{7, true}};
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::swap(G[1].Edges[0], G[1].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    EXPECT_LE(depth(P->Code), 3u);
    EXPECT_EQ(P->Flags, 0u);
    compare(G, *P);
  }
}

TEST(SourceRegions, ASavedPostTestStaysInScope) {
  // Both exits can set the final decision. A continue owned by an
  // inner loop does not bypass it, even from inside a switch.
  std::vector<Block> Shared(4);
  Shared[0].Edges = {{1}, {3}};
  Shared[1].Edges = {{2}, {0}};
  Shared[2].Edges = {{3}, {1}};
  std::vector<Block> Cases(3);
  Cases[0].Edges = {{1}, {2, true}};
  Cases[1].Switch = true;
  Cases[1].Edges = {{2}, {0}, {1}};
  for (const auto &G : {Shared, Cases}) {
    SCOPED_TRACE(G.size());
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    compare(G, *P);
    ASSERT_GE(P->Code.size(), 2u);
    const auto &Decl = P->Code.front();
    const auto &Loop = *std::next(P->Code.begin());
    ASSERT_EQ(Decl.K, Region::Declare);
    ASSERT_EQ(Loop.K, Region::DoWhile);
    ASSERT_EQ(Loop.Condition.K, neverd::source_regions::Test::Flag);
    EXPECT_EQ(Decl.Index, Loop.Condition.Index);

    auto Local = build(G, 0, LocalScope::Block);
    ASSERT_TRUE(Local);
    compare(G, *Local);
    ASSERT_FALSE(Local->Code.empty());
    EXPECT_EQ(Local->Code.front().K, Region::Loop);
  }
}

TEST(SourceRegions, AContinueThroughASwitchStillSkipsTheLatch) {
  // Each loop can restart before the flag is written. A post-test
  // would examine a stale decision on that path.
  std::vector<Block> Avoid(3);
  Avoid[0].Switch = Avoid[1].Switch = true;
  Avoid[0].Edges = {{1, true}, {2}, {0}};
  Avoid[1].Edges = {{2}, {1, true}, {0}};
  std::vector<Block> Outer(5);
  Outer[0].Edges = {{1}, {4}};
  Outer[1].Edges = {{2}, {0}};
  Outer[2].Edges = {{3}, {0}};
  Outer[3].Edges = {{4}, {2}};
  for (const auto &G : {Avoid, Outer}) {
    SCOPED_TRACE(G.size());
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    compare(G, *P);
    ASSERT_FALSE(P->Code.empty());
    ASSERT_EQ(P->Code.front().K, Region::Loop);
    const auto &Body = P->Code.front().Arms.front();
    ASSERT_FALSE(Body.empty());
    EXPECT_EQ(Body.back().K, Region::If);
    EXPECT_EQ(Body.back().Condition.K, neverd::source_regions::Test::Flag);
  }
}

TEST(SourceRegions, TheRetryCopiesCanFollowAnExitGuard) {
  // 0 can restart directly or via 2. Only the latter reaches the
  // copy on 2 -> 0. Leaving via 3 must skip that copy.
  std::vector<Block> G(5);
  G[0].Switch = true;
  G[0].Edges = {{1}, {3}, {0, true}};
  G[1].Edges = {{2}, {3}};
  G[2].Edges = {{3}, {0, true}};
  G[3].Edges = {{4}};
  G[4].ReturnOnly = true;
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
  ASSERT_FALSE(P->Code.empty());
  ASSERT_EQ(P->Code.front().K, Region::Loop);
  const auto &Body = P->Code.front().Arms.front();
  ASSERT_GE(Body.size(), 2u);
  const auto &Exit = *std::prev(Body.end(), 2);
  ASSERT_EQ(Exit.K, Region::If);
  ASSERT_EQ(Exit.Arms[0].size(), 1u);
  EXPECT_EQ(Exit.Arms[0].front().K, Region::Break);
  EXPECT_TRUE(Exit.Arms[1].empty());
  ASSERT_EQ(Body.back().K, Region::Copies);
  EXPECT_EQ(Body.back().Index, 2u);
  EXPECT_EQ(Body.back().Target, 0u);
}

TEST(SourceRegions, AFinalRetryCanLeaveItsExitCopiesAfterTheLoop) {
  // The switch can restart before reaching 1. On the other path only
  // the final decision selects the copy for 1 -> 0 or the one for 1 -> 2.
  std::vector<Block> G(3);
  G[0].Switch = true;
  G[0].Empty = true;
  G[0].Edges = {{1}, {0}};
  G[1].Edges = {{0, true}, {2, true}};
  G[2].MustBeLast = true;
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
  ASSERT_GE(P->Code.size(), 2u);
  ASSERT_EQ(P->Code.front().K, Region::Loop);
  const auto &Body = P->Code.front().Arms.front();
  ASSERT_GE(Body.size(), 2u);
  const auto &Guard = *std::prev(Body.end(), 2);
  ASSERT_EQ(Guard.K, Region::If);
  ASSERT_EQ(Guard.Arms.front().size(), 1u);
  EXPECT_EQ(Guard.Arms.front().front().K, Region::Break);
  EXPECT_TRUE(Guard.Arms.back().empty());
  ASSERT_EQ(Body.back().K, Region::Copies);
  EXPECT_EQ(Body.back().Index, 1u);
  EXPECT_EQ(Body.back().Target, 0u);
  const auto &Leave = *std::next(P->Code.begin());
  ASSERT_EQ(Leave.K, Region::Copies);
  EXPECT_EQ(Leave.Index, 1u);
  EXPECT_EQ(Leave.Target, 2u);

  // A direct exit from the switch would bypass both copies at 1.
  G[0].Edges.push_back({2});
  P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
  for (const auto &R : P->Code)
    EXPECT_FALSE(R.K == Region::Copies && R.Index == 1 && R.Target == 2);
}

TEST(SourceRegions, AGuardWithAnExitAssignmentCanStillReleaseTheNextCopy) {
  // The edge from 3 to 5 saves the exit decision and breaks. Only
  // 3 -> 4 should copy, at the same depth as the switch it feeds.
  std::vector<Block> G(6);
  G[0].Switch = true;
  G[0].Edges = {{5}, {1}, {2}};
  G[1].Edges = {{2}, {0}};
  G[2].Edges = {{3}, {5}};
  G[3].Edges = {{5}, {4, true}};
  G[4].Switch = true;
  G[4].Empty = true;
  G[4].Edges = {{5}, {1}, {0}};
  auto Together = [](auto &&Self, const Region::List &Code) -> bool {
    for (auto I = Code.begin(); I != Code.end(); ++I) {
      if (I->K == Region::Copies && I->Index == 3 && I->Target == 4) {
        auto Next = std::next(I);
        return Next != Code.end() && Next->K == Region::Switch &&
               Next->Index == 4;
      }
      for (const auto &Arm : I->Arms)
        if (Self(Self, Arm))
          return true;
    }
    return false;
  };
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::swap(G[3].Edges[0], G[3].Edges[1]);
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    compare(G, *P);
    EXPECT_TRUE(Together(Together, P->Code));
  }
}

TEST(SourceRegions, ExitCopiesCanStayWithTheirCaseBreak) {
  // In the middle case, 2 -> 5 copies and leaves the switch. Put
  // that path under the guard so the choice at 3 is not nested in
  // it. A retry must still reach its loop, not the next case.
  std::vector<Block> G(6);
  G[0].Edges = {{4}, {1}};
  G[1].Switch = true;
  G[1].Edges = {{5}, {2}, {4}};
  G[2].Edges = {{5, true}, {3}};
  G[3].Edges = {{4}, {0}};
  G[4].Edges = {{1}, {5}};
  for (unsigned Arm : {0u, 1u}) {
    SCOPED_TRACE(Arm);
    if (Arm)
      std::reverse(G[2].Edges.begin(), G[2].Edges.end());
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    EXPECT_LE(depth(P->Code), 5u);
    compare(G, *P);
  }
}

TEST(SourceRegions, LoopEndCanGuardTheShortArm) {
  // Both edges of the nested test lead back to the head. There is no
  // extra step at the latch, so 1 can continue without enclosing 2/3.
  std::vector<Block> G(5);
  G[0].Edges = {{1}, {2}};
  G[1].Edges = {{4, true}};
  G[2].Edges = {{3}, {4, true}};
  G[3].Edges = {{4, true}};
  G[4].Edges = {{0}};
  G[4].Empty = true;
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  EXPECT_LE(depth(P->Code), 2u);
  compare(G, *P);
}

TEST(SourceRegions, FailedChecksSkipToTheLatchButAnExitLeavesTheLoop) {
  // Checks 2..5 can all skip to 9, the common latch. A different decision
  // at 6 leaves the loop (or in the second version, starts a new iteration
  // directly). A new local break scope must not capture either transfer.
  for (unsigned Exit : {11u, 1u}) {
    SCOPED_TRACE(Exit);
    std::vector<Block> G(12);
    G[0].Edges = {{1, true}};
    G[1].Edges = {{2, true}, {11, true}};
    for (unsigned I = 2; I <= 5; ++I)
      G[I].Edges = {{I + 1, true}, {9, true}};
    G[6].Edges = {{7, true}, {Exit, true}};
    G[7].Edges = {{8, true}, {9, true}};
    G[8].Edges = {{9, true}};
    G[9].Edges = {{1, true}, {10, true}};
    G[10].Edges = {{11, true}};
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    if (Exit == 11)
      EXPECT_LE(depth(P->Code), 4u);
    for (unsigned Seed = 1; Seed <= 512; ++Seed) {
      SCOPED_TRACE(Seed);
      Execution Structured(G, *P, Seed);
      ASSERT_EQ(direct(G, Seed), Structured.trace());
    }
  }
}

TEST(SourceRegions, ABypassWithNoWorkIsJustAnotherRestart) {
  // Block 2 can retry via 1. Block 3 can retry 2 directly. They
  // restart at the same test only if the bypass carries no transfers
  // or effects. Also exercise copies on the direct retry and exit.
  for (auto Scope : {LocalScope::Function, LocalScope::Block})
    for (bool Empty : {false, true})
      for (bool Copy : {false, true})
        for (bool Flip : {false, true}) {
          SCOPED_TRACE(Empty);
          SCOPED_TRACE(Copy);
          SCOPED_TRACE(Flip);
          std::vector<Block> G(5);
          G[0].Edges = {{1}, {4}};
          G[1].Empty = Empty;
          G[1].Edges = {{2, Copy}};
          G[2].Edges = {{3}, {1}};
          G[3].Empty = true;
          G[3].Edges = {{4, Flip}, {2, Flip}};
          if (Flip)
            std::swap(G[2].Edges[0], G[2].Edges[1]);
          auto P = build(G, 0, Scope);
          ASSERT_TRUE(P);
          if (Empty && !Copy && !Flip && Scope == LocalScope::Function)
            EXPECT_EQ(P->Flags, 0u);
          for (unsigned Seed = 1; Seed <= 512; ++Seed) {
            SCOPED_TRACE(Seed);
            Execution Structured(G, *P, Seed);
            ASSERT_EQ(direct(G, Seed), Structured.trace());
          }
        }
}

TEST(SourceRegions, CompletePlansMatchOriginalControlTraces) {
  // Generate small reachable graphs, including retries, multi-way switches,
  // terminal phi transfers, self-edges and cycles with multiple entrances.
  // A graph outside the recognizer's proof is allowed to stay labelled.
  std::minstd_rand Rng(97531);
  unsigned Accepted = 0;
  for (unsigned I = 0; I < 1000; ++I) {
    SCOPED_TRACE(I);
    const unsigned Count = 3 + Rng() % 11;
    std::vector<Block> Graph(Count);
    for (unsigned N = 0; N + 1 < Count; ++N) {
      auto &B = Graph[N];
      B.Edges.push_back({N + 1, bool(Rng() % 2)});
      B.Switch = Rng() % 8 == 0;
      const unsigned More = B.Switch ? 2 : Rng() % 2;
      for (unsigned J = 0; J < More; ++J) {
        unsigned To = Rng() % Count;
        if (B.Switch && (To == N + 1 || To == B.Edges.back().Target))
          continue;
        B.Edges.push_back({To, bool(Rng() % 2)});
      }
    }
    Graph.back().ReturnOnly = Rng() % 2;
    if (auto P = build(Graph, 0)) {
      ++Accepted;
      ASSERT_NO_FATAL_FAILURE(compare(Graph, *P));
    }
  }
  EXPECT_GT(Accepted, 500u);
}

TEST(SourceRegions, CopiesThroughEmptyBlocksStayOnTheirOwnPath) {
  // No-opt LLVM often splits a critical edge with a block that only
  // publishes its PHI transfers. Direct and split entries to a retry must
  // agree even when the split block does not have a body to print.
  std::vector<Block> G(9);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = {{3, true}};
  G[2].Edges = {{4, true}};
  G[3].Edges = {{5, true}, {6, true}};
  G[4].Edges = {{3, true}};
  G[5].Edges = {{7, true}};
  G[6].Edges = {{8, true}};
  G[7].Edges = {{4, true}, {6, true}};
  for (unsigned I : {1u, 2u, 4u, 5u, 6u})
    G[I].Empty = true;
  G[8].ReturnOnly = true;
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  compare(G, *P);
}

TEST(SourceRegions, ReturnPrefixesKeepBothTransfersWithoutExtraFlags) {
  // Both arms select one of two tiny register updates before a return.
  // The split block at 3 only publishes copies; 4 updates a register too.
  std::vector<Block> G(6);
  G[0].Edges = {{1}, {2}};
  G[1].Edges = {{3, true}, {4, true}};
  G[2].Edges = {{4, true}, {3, true}};
  G[3].Empty = true;
  for (unsigned I : {3u, 4u}) {
    G[I].Edges = {{5, true}};
    G[I].ReturnPrefix = true;
  }
  for (bool Pure : {false, true}) {
    G[5].ReturnOnly = Pure;
    auto P = build(G, 0);
    ASSERT_TRUE(P);
    compare(G, *P);
    EXPECT_EQ(P->Flags == 0, Pure);
  }
}

TEST(SourceRegions, IncompleteOrOversizedInputStaysLabelled) {
  std::vector<Block> G(2);
  EXPECT_FALSE(build(G, 0));
  EXPECT_FALSE(build(G, 2));
  G[0].Edges = {{2}};
  EXPECT_FALSE(build(G, 0));
  G[0].Edges = {{1}, {1}, {1}};
  EXPECT_FALSE(build(G, 0));
  G.assign(neverd::limits::ir::kSourceRegionBlocks + 1, Block{});
  for (unsigned I = 1; I < G.size(); ++I)
    G[I - 1].Edges.push_back({I});
  EXPECT_FALSE(build(G, 0));
}

// A plan only identifies an edge. Give those edges simultaneous assignments
// and observe the values at their uses, not how many copies spelled them.
// Each nonterminal body writes X and calls an observer with Y. A decision
// consumes one external input (the existing trace's next random draw).
namespace values {
using Graph = std::vector<Block>;
using Link = std::pair<unsigned, unsigned>;
struct Observation {
  std::string_view Kind;
  uint32_t A, B;
  std::optional<Link> Incoming; // Last transfer, not part of equality.
};
using Log = std::vector<Observation>;

// Distinct operands for distinct predecessors of the same join.
uint32_t literal(Link E) { return 17 * E.first + E.second + 1; }

Log reference(const Graph &G, unsigned Seed) {
  Log Out;
  uint32_t X = Seed, Y = Seed + 29;
  std::optional<Link> Edge;
  for (auto [Kind, I, J] : direct(G, Seed)) {
    if (Kind == Copy) {
      Edge = Link{I, J};
      const uint32_t OldX = X;
      X = Y + literal(*Edge);
      Y = OldX;
    } else if (Kind == Decide) {
      Out.push_back({"eval", I, J, Edge});
    } else {
      Out.push_back({"live", X, Y, Edge});
      if (G[I].Edges.empty())
        Out.push_back({"return", X + 3 * Y, 0, Edge});
      else {
        Out.push_back({"write", X, 0, Edge});
        Out.push_back({"call", Y, 0, Edge});
      }
    }
  }
  return Out;
}

// All moves in a bundle read the same snapshot. Only a later bundle can
// see their writes. Slot 2 retains the entry definition of Y; slot 3 is dead.
struct Lowering {
  struct Move {
    unsigned Dst, Src;
    uint32_t Add;
  };
  using Bundle = std::vector<Move>;
  std::map<Link, std::vector<Bundle>> Copies;
  unsigned X, Y;
  std::vector<std::pair<std::string_view, unsigned>> Effects;

  explicit Lowering(const Graph &G, unsigned X = 0, unsigned Y = 1)
      : X(X), Y(Y), Effects{{"write", X}, {"call", Y}} {
    for (unsigned I = 0; I < G.size(); ++I)
      for (auto E : G[I].Edges)
        if (E.HasCopies) {
          Link L{I, E.Target};
          // Both arms can name the same successor. The predecessor
          // still supplies just one bundle, not one per arm.
          Copies[L] = {{{X, Y, literal(L)}, {Y, X, 0}, {3, X, 0}}};
        }
  }

  Log run(const Graph &G, const Plan &P, unsigned Seed) const {
    const Execution Structured(G, P, Seed);
    std::array<uint32_t, 4> Reg{};
    Reg[X] = Seed;
    Reg[Y] = Reg[2] = Seed + 29;
    std::optional<Link> Edge;
    Log Out;
    for (auto [Kind, I, J] : Structured.trace()) {
      if (Kind == Copy) {
        Edge = Link{I, J};
        for (const Bundle &Group : Copies.at(*Edge)) {
          const auto Before = Reg;
          for (auto M : Group)
            Reg[M.Dst] = Before[M.Src] + M.Add;
        }
      } else if (Kind == Decide) {
        Out.push_back({"eval", I, J, Edge});
      } else {
        Out.push_back({"live", Reg[X], Reg[Y], Edge});
        if (G[I].Edges.empty())
          Out.push_back({"return", Reg[X] + 3 * Reg[Y], 0, Edge});
        else
          for (auto [Action, Src] : Effects)
            Out.push_back({Action, Reg[Src], 0, Edge});
      }
    }
    return Out;
  }
};

std::string difference(const Log &A, const Log &B) {
  const auto [Want, Got] = std::mismatch(
      A.begin(), A.end(), B.begin(), B.end(), [](const auto &L, const auto &R) {
        return L.Kind == R.Kind && L.A == R.A && L.B == R.B;
      });
  if (Want == A.end() && Got == B.end()) {
    if (A.empty() || A.back().Kind != "return")
      return "trace ended before return";
    return {};
  }
  auto Show = [](auto It, auto End) {
    if (It == End)
      return std::string("end");
    const auto &Edge = It->Incoming;
    const std::string Where =
        Edge ? std::to_string(Edge->first) + "->" + std::to_string(Edge->second)
             : "entry";
    return Where + " " + std::string(It->Kind) + "(" + std::to_string(It->A) +
           "," + std::to_string(It->B) + ")";
  };
  return "event " + std::to_string(Want - A.begin()) + ": expected " +
         Show(Want, A.end()) + ", got " + Show(Got, B.end());
}

Graph diamond() {
  Graph G(4);
  G[0].Edges = {{1, true}, {2, true}};
  G[1].Edges = G[2].Edges = {{3, true}};
  return G;
}

TEST(SourceRegionValues, ParallelInputsComeFromTheSelectedPredecessor) {
  const Graph G = diamond();
  const auto P = build(G, 0);
  ASSERT_TRUE(P);
  const Lowering L(G);
  for (unsigned Seed = 1; Seed <= 16; ++Seed) {
    SCOPED_TRACE(Seed);
    ASSERT_EQ(difference(reference(G, Seed), L.run(G, *P, Seed)), "");
  }
}

TEST(SourceRegionValues, BothArmsToOneJoinReadOneBundle) {
  Graph G(2);
  G[0].Edges = {{1, true}, {1, true}};
  const auto P = build(G, 0);
  ASSERT_TRUE(P);
  const Lowering L(G);
  // The first draws for seeds 1 and 2 select opposite arms.
  for (unsigned Seed : {1u, 2u}) {
    SCOPED_TRACE(Seed);
    EXPECT_EQ(difference(reference(G, Seed), L.run(G, *P, Seed)), "");
  }
}

TEST(SourceRegionValues, FirstDifferentValueOrEffectCanBeReplayed) {
  auto G = diamond();
  auto P = build(G, 0);
  ASSERT_TRUE(P);
  const Lowering Original(G);
  // minstd_rand(2) takes the first arm: both definitions must change on 1->3.
  constexpr unsigned Seed = 2;
  const auto Expected = reference(G, Seed);
  // (2,31) -> (33,2) -> (23,33). The serial second move would read 23.
  ASSERT_EQ(Expected.back().Kind, "return");
  ASSERT_EQ(Expected.back().A, 122u);
  auto Check = [&](const char *Name, const Lowering &L, const Plan &Candidate,
                   std::string_view First) {
    SCOPED_TRACE(Name);
    const auto D = difference(Expected, L.run(G, Candidate, Seed));
    EXPECT_NE(D.find(First), std::string::npos) << D;
    testing::Test::RecordProperty(Name, "seed=2 " + D);
  };
  const Link Join{1, 3};
  auto Lost = Original;
  auto &Incoming = Lost.Copies.at(Join).front();
  Incoming.erase(Incoming.begin());
  Check("lost", Lost, *P, "got 1->3 live(33,33)");
  auto Stale = Original;
  Stale.Copies.at(Join)[0][0].Src = 2;
  Check("stale", Stale, *P, "got 1->3 live(52,33)");
  auto Serial = Original;
  auto &Groups = Serial.Copies.at(Join);
  const auto Moves = Groups.front();
  Groups = {{Moves[0], Moves[2]}, {Moves[1]}};
  Check("serialized", Serial, *P, "got 1->3 live(23,23)");

  auto Dropped = Original;
  Dropped.Effects.erase(Dropped.Effects.begin());
  Check("dropped", Dropped, *P,
        "expected entry write(2,0), got entry call(31,0)");
  auto Reordered = Original;
  std::reverse(Reordered.Effects.begin(), Reordered.Effects.end());
  Check("reordered", Reordered, *P,
        "expected entry write(2,0), got entry call(31,0)");

  auto If = std::find_if(P->Code.begin(), P->Code.end(),
                         [](const Region &R) { return R.K == Region::If; });
  ASSERT_NE(If, P->Code.end());
  ASSERT_EQ(If->Condition.K, neverd::source_regions::Test::Branch);
  auto Again = P->Code.emplace(If, Region::If);
  Again->Condition = If->Condition;
  Again->Arms.resize(2);
  Check("duplicate", Original, *P, "got entry eval(0,0)");
  P->Code.erase(Again);
  If->Condition = If->Condition.inverted();
  Check("polarity", Original, *P, "got 0->2 live(34,2)");
  std::swap(If->Arms[0], If->Arms[1]);
  for (unsigned S = 1; S <= 16; ++S)
    ASSERT_EQ(difference(reference(G, S), Original.run(G, *P, S)), "") << S;
}

TEST(SourceRegionValues, NamesDeadMovesAndAnEmptyEdgeAreNotObservations) {
  auto G = diamond();
  // Two logical inputs to the same join must have distinct predecessors,
  // even when the arms contain no statements.
  G[1].Empty = G[2].Empty = true;
  const auto P = build(G, 0);
  ASSERT_TRUE(P);
  const Lowering Renamed(G, 1, 0);
  Lowering LiveOnly(G);
  for (auto &Item : LiveOnly.Copies)
    Item.second.front().pop_back();

  auto Split = G;
  Split.emplace_back().Empty = true;
  Split[4].Edges = {{3, true}};
  Split[1].Edges = {{4}};
  const auto Q = build(Split, 0);
  ASSERT_TRUE(Q);
  Lowering Moved = LiveOnly;
  Moved.Copies[{4, 3}] = Moved.Copies.at({1, 3});
  Moved.Copies.erase({1, 3});
  for (unsigned Seed = 1; Seed <= 16; ++Seed) {
    SCOPED_TRACE(Seed);
    const auto Expected = reference(G, Seed);
    ASSERT_EQ(difference(Expected, Renamed.run(G, *P, Seed)), "");
    ASSERT_EQ(difference(Expected, LiveOnly.run(G, *P, Seed)), "");
    ASSERT_EQ(difference(Expected, Moved.run(Split, *Q, Seed)), "");
  }
}

// For these graphs every target has a use. Check the input set actually
// exercises every transfer, including those on retries and switch arms.
testing::AssertionResult coversTransfers(const Graph &G, const Plan &P,
                                         unsigned Inputs) {
  const Lowering L(G);
  std::set<Link> Visited;
  for (unsigned Seed = 1; Seed <= Inputs; ++Seed) {
    SCOPED_TRACE(Seed);
    const auto Expected = reference(G, Seed);
    const auto First = difference(Expected, L.run(G, P, Seed));
    if (!First.empty())
      return testing::AssertionFailure() << "seed=" << Seed << " " << First;
    for (const auto &O : Expected)
      if (O.Kind == "live" && O.Incoming)
        Visited.insert(*O.Incoming);
  }
  for (const auto &Item : L.Copies)
    if (!Visited.contains(Item.first))
      return testing::AssertionFailure()
             << "unvisited transfer " << Item.first.first << "->"
             << Item.first.second;
  return testing::AssertionSuccess();
}

TEST(SourceRegionValues, ShortCircuitBackedgeAndNestedSwitchesShareAnExit) {
  // A false first guard skips the second one. The inner switch can retry
  // from the second guard without re-evaluating the first one.
  Graph G(8);
  G[0].Edges = {{1, true}, {7, true}};
  G[1].Edges = {{2, true}, {7, true}};
  G[2].Switch = G[3].Switch = true;
  G[2].Edges = {{3, true}, {4, true}, {7, true}};
  G[3].Edges = {{5, true}, {6, true}, {7, true}};
  G[4].Edges = G[5].Edges = {{7, true}};
  G[6].Edges = {{1, true}};
  G[7].ReturnOnly = true;
  for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
    SCOPED_TRACE(unsigned(Scope));
    const auto P = build(G, 0, Scope);
    ASSERT_TRUE(P);
    EXPECT_TRUE(coversTransfers(G, *P, 256));
  }
  // A truncated prefix must not pass even if the other side is identical.
  Graph Forever(1);
  Forever[0].Edges = {{0, true}};
  const auto Prefix = reference(Forever, 1);
  EXPECT_NE(difference(Prefix, Prefix), "");
}

TEST(SourceRegionValues, GeneratedPlansPreserveValues) {
  for (auto Scope : {LocalScope::Function, LocalScope::Block}) {
    std::minstd_rand Rng(3326);
    constexpr unsigned Attempts = 256;
    unsigned Admitted = 0, Rejected = 0;
    SCOPED_TRACE(unsigned(Scope));
    for (unsigned Case = 0; Case < Attempts; ++Case) {
      SCOPED_TRACE(Case);
      const unsigned N = 4 + Rng() % 8;
      Graph G(N);
      for (unsigned I = 0; I + 1 < N; ++I) {
        auto &B = G[I];
        B.Edges.push_back({I + 1, bool(Rng() % 2)});
        if (I + 2 < N && Rng() % 3) {
          B.Edges.push_back({I + 2, true});
          if (I + 3 < N && Rng() % 3 == 0) {
            B.Switch = true;
            B.Edges.push_back({I + 3 + unsigned(Rng() % (N - I - 3)), true});
          }
        }
      }
      G.back().ReturnOnly = true;
      // In the second half, let the final switch retry an earlier block
      // or take either of two exits, each with its own incoming values.
      if (Case >= Attempts / 2) {
        G[N - 2].Switch = true;
        G[N - 2].Edges.push_back({unsigned(Rng() % (N - 2)), true});
        G[N - 2].Edges.push_back({N, true});
        G.emplace_back().ReturnOnly = true;
      }
      auto P = build(G, 0, Scope);
      if (!P)
        continue; // The caller keeps its labelled CFG, not a passed plan.
      ++Admitted;
      const auto Check = coversTransfers(G, *P, 64);
      EXPECT_TRUE(Check);
      if (!Check)
        ++Rejected;
    }
    const std::string Prefix =
        Scope == LocalScope::Function ? "function_" : "block_";
    RecordProperty(Prefix + "attempted", Attempts);
    RecordProperty(Prefix + "admitted", Admitted);
    RecordProperty(Prefix + "checked", Admitted - Rejected);
    RecordProperty(Prefix + "rejected", Rejected);
    RecordProperty(Prefix + "skipped", 0);
    RecordProperty(Prefix + "fallback", Attempts - Admitted);
    // The two families are equally large. A strict majority guarantees
    // that at least one acyclic graph and one retry graph were admitted.
    EXPECT_GT(Admitted, Attempts / 2);
  }
}
} // namespace values
} // namespace
