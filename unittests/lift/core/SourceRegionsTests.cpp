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
#include <random>
#include <tuple>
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
        } while (R.K == Region::Loop || evaluate(R.Condition));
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
      unsigned Loops = 0;
      auto Count = [&](auto &&Self, const Region::List &Code) -> void {
        for (const auto &R : Code) {
          Loops += R.K == Region::Loop || R.K == Region::DoWhile;
          for (const auto &Arm : R.Arms)
            Self(Self, Arm);
        }
      };
      Count(Count, P->Code);
      EXPECT_EQ(Loops, 1u);
      compare(G, *P);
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
} // namespace
