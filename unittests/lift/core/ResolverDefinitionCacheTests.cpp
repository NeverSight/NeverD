//===- ResolverDefinitionCacheTests.cpp - Definition search replay --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Checks search identity and exact cold/warm evidence charges.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"
#include "jumptable/ResolverDefinitionCache.h"
#include "jumptable/ResolverExactDefinitions.h"
#include "jumptable/ResolverPrefixCache.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <tuple>
#include <vector>

using namespace neverd;
using detail::ResolverDefinitionCache;
using detail::ResolverLaneViews;

namespace {

struct Answer {
  std::optional<int> Position;
  size_t Remaining;
  bool operator==(const Answer &) const = default;
};

Answer search(ResolverDefinitionCache &Cache, llvm::ArrayRef<LowOp> Ops,
              int Before, NdVar Value, size_t Budget, int Block = 0,
              Arch Target = Arch::X64) {
  const auto &TRI = getTargetRegInfo(Target);
  ResolverLaneViews Views(TRI);
  const auto Position =
      Cache.previous(Block, Ops, Before, Value, Views.get(Value), TRI, Views,
                     [&](size_t Work) {
                       if (Work > Budget) {
                         Budget = 0;
                         return false;
                       }
                       Budget -= Work;
                       return true;
                     });
  return {Position, Budget};
}

std::vector<LowOp> operations() {
  std::vector<LowOp> Ops(34);
  const auto Write = [&](int I, NdVar V) {
    Ops[I].Opcode = NdOp::COPY;
    Ops[I].Output = V;
    Ops[I].addInput(NdVar::cst(7, V.Size));
  };
  Write(18, NdVar::tmp(7, 8));
  Write(20, NdVar::reg(0, 8));
  Write(24, NdVar::reg(1, 1)); // AH does not replace AL.
  Write(26, NdVar::reg(0, 4)); // EAX also defines the upper RAX bytes.
  Ops[30].Opcode = NdOp::CALL;
  Ops[30].Output = NdVar::reg(8, 8);
  Write(32, NdVar::reg(16, 8));
  return Ops;
}

} // namespace

TEST(ResolverDefinitionCache, ColdAndWarmPayEveryOriginalScanBoundary) {
  const auto Ops = operations();
  struct Case {
    NdVar Value;
    int Before;
    int Expected;
  };
  const Case Cases[] = {
      {NdVar::reg(0, 1), 34, 30}, {NdVar::reg(0, 1), 30, 26},
      {NdVar::reg(0, 1), 26, 24}, {NdVar::reg(1, 1), 26, 24},
      {NdVar::reg(0, 8), 30, 26}, {NdVar::reg(0, 8), 26, 24},
      {NdVar::reg(0, 8), 24, 20}, {NdVar::reg(16, 8), 34, 32},
      {NdVar::tmp(7, 8), 34, 18}, {NdVar::tmp(8, 8), 34, -1},
      {NdVar::reg(0, 8), 0, -1},  {NdVar::reg(0, 8), 15, -1},
  };
  // The AL search also returns AH as a possible writer in the same container.
  // The consuming proof owns the subsequent byte-overlap check.
  for (const auto &C : Cases) {
    SCOPED_TRACE(::testing::Message()
                 << C.Value.Offset << ':' << C.Value.Size << '@' << C.Before);
    ResolverDefinitionCache Warm;
    ASSERT_EQ(search(Warm, Ops, C.Before, C.Value, 100).Position, C.Expected);
    const size_t Work = C.Before - std::max(C.Expected, 0);
    for (size_t Budget = 0; Budget <= size_t(C.Before) + 1; ++Budget) {
      SCOPED_TRACE(Budget);
      ResolverDefinitionCache Cold;
      const Answer Expected{Budget < Work ? std::nullopt
                                          : std::optional<int>(C.Expected),
                            Budget < Work ? 0 : Budget - Work};
      EXPECT_EQ(search(Cold, Ops, C.Before, C.Value, Budget), Expected);
      EXPECT_EQ(search(Warm, Ops, C.Before, C.Value, Budget), Expected);
    }
  }
}

TEST(ResolverDefinitionCache, ReopenedWalkPaysForShortPrefixesAndMisses) {
  auto Ops = operations();
  Ops[0] = Ops[18];
  // A prefix shorter than the graph cache threshold. Test both a writer
  // at index zero and no writer: both searches must charge the whole prefix.
  for (const auto &V : {NdVar::tmp(7, 8), NdVar::tmp(8, 8)}) {
    ResolverDefinitionCache Cache;
    const auto First = search(Cache, Ops, 9, V, 9).Position;
    ASSERT_TRUE(First.has_value());
    for (size_t Work = 0; Work <= 10; ++Work) {
      const auto Cold = search(Cache, Ops, 9, V, Work);
      size_t Left = Work;
      const auto Replayed =
          ResolverDefinitionCache::replay(9, *First, [&](size_t Amount) {
            const bool Enough = Left >= Amount;
            Left = Enough ? Left - Amount : 0;
            return Enough;
          });
      EXPECT_EQ(Replayed, Cold.Position);
      EXPECT_EQ(Left, Cold.Remaining);
    }
  }
}

TEST(ResolverDefinitionCache, TemporaryWritersNeedTheSameSpaceAndOffset) {
  auto Ops = operations();
  Ops[28].Output = NdVar::reg(7, 1);
  Ops[29].Output = NdVar::tmp(7, 0);
  Ops[31].Output = NdVar::tmp(8, 1);
  // The call at 30 and a same-offset register do not write temporary 7.
  // Its 8-byte writer at 18 is a candidate even for a 1-byte read.
  ResolverDefinitionCache Cache;
  const auto Value = NdVar::tmp(7, 1);
  for (int Pass = 0; Pass != 2; ++Pass) {
    EXPECT_EQ(search(Cache, Ops, 34, Value, 15), (Answer{std::nullopt, 0}));
    EXPECT_EQ(search(Cache, Ops, 34, Value, 17), (Answer{18, 1}));
  }
}

TEST(ResolverDefinitionCache, CallsRemainCandidatesForTheAbiConsumer) {
  for (NdOp Call : {NdOp::CALL, NdOp::INDIR_CALL}) {
    auto Ops = operations();
    Ops[30].Opcode = Call;
    ResolverDefinitionCache Cache;
    // Caller-saved, callee-saved, explicit call output, and an unknown lane
    // all stop here. Only the value proof may decide whether a call preserves
    // a register. Temporaries are not implicit call definitions.
    for (NdVar V : {NdVar::reg(0, 8), NdVar::reg(24, 8), NdVar::reg(8, 8),
                    NdVar::reg(100000, 8)}) {
      EXPECT_EQ(search(Cache, Ops, 32, V, 100).Position, 30);
      EXPECT_EQ(search(Cache, Ops, 32, V, 100).Position, 30);
    }
    EXPECT_EQ(search(Cache, Ops, 32, NdVar::tmp(7, 8), 100).Position, 18);
  }
}

TEST(ResolverDefinitionCache, IncompleteSearchAndArchitectureChangesStayCold) {
  const auto Ops = operations();
  ResolverDefinitionCache Cache;
  const auto HighByte = NdVar::reg(1, 1);
  EXPECT_FALSE(search(Cache, Ops, 24, HighByte, 1).Position);
  EXPECT_EQ(search(Cache, Ops, 24, HighByte, 100).Position, 20);
  // ARM has no x86 high-byte alias at offset one. Sharing a graph does not
  // permit borrowing another architecture's register decomposition.
  EXPECT_EQ(search(Cache, Ops, 24, HighByte, 100, 0, Arch::ARM).Position, -1);
  EXPECT_EQ(search(Cache, Ops, 24, HighByte, 100).Position, 20);
}

TEST(ResolverDefinitionCache,
     EvictionAndIndependentGraphsKeepTheirOwnPositions) {
  std::array<std::vector<LowOp>, 2> Blocks = {std::vector<LowOp>(32),
                                              std::vector<LowOp>(32)};
  for (int I = 0; I != 2; ++I) {
    Blocks[I][I + 1].Opcode = NdOp::COPY;
    Blocks[I][I + 1].Output = NdVar::tmp(0, 8);
  }
  ResolverDefinitionCache Cache;
  for (int Round = 0; Round != 2; ++Round)
    for (int Block = 0; Block != 10000; ++Block)
      ASSERT_EQ(
          search(Cache, Blocks[Block % 2], 32, NdVar::tmp(0, 8), 100, Block)
              .Position,
          Block % 2 + 1);
  // Replacing a graph also replaces its cache, even if the new operations
  // have the same count, block ID and queried lane.
  ResolverDefinitionCache Replacement;
  EXPECT_EQ(search(Replacement, Blocks[1], 32, NdVar::tmp(0, 8), 100).Position,
            2);
  EXPECT_EQ(search(Cache, Blocks[0], 32, NdVar::tmp(0, 8), 100).Position, 1);
}

TEST(ResolverExactDefinitions,
     EveryColdAndWarmScanBoundaryMatchesLinearSearch) {
  std::vector<LowOp> Ops(9);
  Ops[1].Output = NdVar::reg(0, 1);
  Ops[3].Output = NdVar::tmp(0, 8);
  Ops[5].Output = NdVar::reg(0, 8);
  Ops[7].Output = NdVar::reg(16, 4);
  for (const auto Size : {size_t{0}, Ops.size()}) {
    const llvm::ArrayRef<LowOp> Prefix(Ops.data(), Size);
    detail::ResolverExactDefinitions Warm;
    detail::ResolverExactDefinitions Fallback(0);
    for (const auto Value :
         {NdVar{}, NdVar::reg(0, 1), NdVar::reg(0, 8), NdVar::reg(1, 1),
          NdVar::tmp(0, 8), NdVar::reg(16, 8)}) {
      for (int From = -2; From <= static_cast<int>(Size) + 1; ++From) {
        for (size_t Budget = 0; Budget <= Size + 1; ++Budget) {
          SCOPED_TRACE(::testing::Message()
                       << Size << ':' << From << ':' << Budget << ':'
                       << Value.Offset << ':' << Value.Size);
          auto Run = [&](auto &&Search) {
            size_t Remaining = Budget;
            bool Complete = true;
            auto Consume = [&](size_t Work) {
              if (Work > Remaining) {
                Remaining = 0;
                Complete = false;
                return false;
              }
              Remaining -= Work;
              return true;
            };
            const int Position = Search(Consume);
            return std::make_tuple(Position, Remaining, Complete);
          };
          const auto Expected = Run([&](auto &Consume) {
            for (int I = std::min(From, static_cast<int>(Size) - 1); I >= 0;
                 --I) {
              if (!Consume(1))
                return -1;
              if (Prefix[I].Output.Space == Value.Space &&
                  Prefix[I].Output.Offset == Value.Offset)
                return I;
            }
            return -1;
          });
          detail::ResolverExactDefinitions Cold;
          for (auto *Index : {&Cold, &Warm, &Fallback})
            EXPECT_EQ(Run([&](auto &Consume) {
                        return Index->previous(Prefix, From, Value, Consume);
                      }),
                      Expected);
        }
      }
    }
  }
}

namespace {
struct PrefixRecord {
  std::vector<LowOp> Ops;
};

LowOp defining(NdVar Output, NdOp Opcode = NdOp::COPY) {
  LowOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  return Op;
}

// The prefix a fresh copy holds, and the answer and evidence of the linear
// scan the index replaces.
void expectSameAsFreshCopy(detail::ResolverPrefixCache &Cache,
                           const std::map<va_t, PrefixRecord> &Records,
                           va_t Entry, va_t Last) {
  std::vector<LowOp> Fresh;
  size_t Instructions = 0;
  for (auto It = Records.lower_bound(Entry);
       It != Records.end() && It->first <= Last; ++It, ++Instructions)
    Fresh.insert(Fresh.end(), It->second.Ops.begin(), It->second.Ops.end());
  const auto Extent = Cache.update(Records, Entry, Last);
  EXPECT_EQ(Extent.Instructions, Instructions);
  ASSERT_EQ(Extent.Operations, Fresh.size());
  const auto Prefix = Cache.operations(Extent);
  for (size_t I = 0; I != Fresh.size(); ++I)
    ASSERT_EQ(Prefix[I], Fresh[I]) << I;
  for (const auto Value :
       {NdVar{}, NdVar::reg(0, 4), NdVar::reg(1, 4), NdVar::tmp(0, 4),
        NdVar::tmp(1, 4), NdVar::cst(8, 4), NdVar::reg(5, 4)}) {
    for (int From = -1; From <= static_cast<int>(Fresh.size()); ++From) {
      for (size_t Budget = 0; Budget <= Fresh.size() + 1; ++Budget) {
        auto Run = [&](auto &&Search) {
          size_t Remaining = Budget;
          bool Complete = true;
          auto Consume = [&](size_t Work) {
            if (Work > Remaining) {
              Remaining = 0;
              Complete = false;
              return false;
            }
            Remaining -= Work;
            return true;
          };
          const int Position = Search(Consume);
          return std::make_tuple(Position, Remaining, Complete);
        };
        const auto Expected = Run([&](auto &Consume) {
          for (int I = std::min(From, static_cast<int>(Fresh.size()) - 1);
               I >= 0; --I) {
            if (!Consume(1))
              return -1;
            if (Fresh[I].Output.Space == Value.Space &&
                Fresh[I].Output.Offset == Value.Offset)
              return I;
          }
          return -1;
        });
        ASSERT_EQ(Run([&](auto &Consume) {
                    return Cache.previous(Prefix, From, Value, Consume);
                  }),
                  Expected)
            << From << ':' << Budget << ':' << Value.Offset;
      }
    }
  }
}
} // namespace

TEST(ResolverPrefixCache, EveryRevalidationMatchesAFreshCopyAndLinearScan) {
  std::map<va_t, PrefixRecord> Records;
  Records[0x10].Ops = {defining(NdVar::reg(0, 4)), defining(NdVar::tmp(0, 4))};
  Records[0x14].Ops = {LowOp{}, defining(NdVar::reg(1, 4))};
  Records[0x18].Ops = {defining(NdVar::tmp(0, 4)), defining(NdVar::reg(0, 4))};
  Records[0x20].Ops = {defining(NdVar::tmp(1, 4))};
  Records[0x24].Ops = {};
  Records[0x28].Ops = {defining(NdVar::reg(1, 4)), LowOp{}};
  detail::ResolverPrefixCache Cache;
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x28);
  // A shorter query keeps the copy past its end unvalidated and unused.
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x18);
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x28);
  // An instruction decoded between two cached ones.
  Records[0x1c].Ops = {defining(NdVar::reg(0, 4)), defining(NdVar::reg(5, 4))};
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x28);
  // The same number of operations rewritten in place.
  Records[0x14].Ops[1] = defining(NdVar::tmp(1, 4), NdOp::LOAD);
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x28);
  // An operation count change and an erased instruction.
  Records[0x18].Ops.push_back(defining(NdVar::reg(1, 4)));
  Records.erase(0x20);
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x28);
  // Instructions past the earlier extent, then another function's prefix.
  Records[0x30].Ops = {defining(NdVar::cst(8, 4)), defining(NdVar::reg(0, 4))};
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x30);
  expectSameAsFreshCopy(Cache, Records, 0x14, 0x30);
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x30);
  // A query that covers no instruction.
  expectSameAsFreshCopy(Cache, Records, 0x10, 0x0f);
}

TEST(ResolverPrefixCache, AppendChargeReplaysTheGrowingCopy) {
  for (size_t Instructions = 0; Instructions != 6; ++Instructions) {
    for (size_t Operations = 0; Operations != 300; ++Operations) {
      // The two-table scan's copy: one unit per instruction, then per
      // operation one unit, the growth reservation and one more unit.
      uint64_t Charge = Instructions;
      std::vector<LowOp> Values;
      for (size_t I = 0; I != Operations; ++I) {
        Charge += 1;
        const size_t Max = std::numeric_limits<size_t>::max();
        const size_t Required = Values.size() + 1;
        if (Required > Values.capacity()) {
          const size_t Doubled =
              Values.capacity() == 0
                  ? size_t{1}
                  : (Values.capacity() > Max / 2 ? Max : Values.capacity() * 2);
          const size_t NewCapacity = std::max(Required, Doubled);
          Charge += uint64_t(NewCapacity) * 2 + Values.size();
          Values.reserve(NewCapacity);
        }
        Charge += 1;
        Values.push_back(LowOp{});
      }
      EXPECT_EQ(
          detail::ResolverPrefixCache::appendCharge(Instructions, Operations),
          Charge)
          << Instructions << ':' << Operations;
    }
  }
}
