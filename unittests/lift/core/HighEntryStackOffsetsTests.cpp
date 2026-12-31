//===- HighEntryStackOffsetsTests.cpp - SSA frame-coordinate proofs
//--------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/high/lower/HighEntryStackOffsets.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/high/MedToHigh.h"

#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>

using namespace neverd;
using neverd::detail::HighEntryStackOffsets;

namespace {
struct Fixture {
  Arch Architecture;
  MedFunc Function;
  MedVar SP;

  explicit Fixture(Arch Architecture = Arch::X64) : Architecture(Architecture) {
    Function.Entry = 0x1000;
    Function.Name = "frame_offsets";
    Function.Blocks.resize(1);
    SP = value(0);
    SP.Kind = MedVar::Reg;
    SP.RegOff = getTargetRegInfo(Architecture).StackPointer;
  }

  MedVar value(int ID, uint16_t Width = 0) const {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = ID;
    V.SSAVer = ID ? 1 : 0;
    V.Size =
        Width ? Width : getTargetRegInfo(Architecture).addressRegisterBytes();
    V.TheArch = Architecture;
    return V;
  }

  MedVar copy(int ID, MedVar Input, uint16_t Width = 0,
              NdOp Opcode = NdOp::COPY) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = value(ID, Width);
    Op.addInput(Input);
    Function.Blocks[0].Ops.push_back(Op);
    return Op.Output;
  }

  MedVar add(int ID, MedVar Input, int64_t Delta, bool Subtract = false,
             uint16_t ConstantWidth = 0) {
    MedOp Op;
    Op.Opcode = Subtract ? NdOp::INT_SUB : NdOp::INT_ADD;
    Op.Output = value(ID, Input.Size);
    Op.addInput(Input);
    Op.addInput(MedVar::makeConst(static_cast<uint64_t>(Delta),
                                  ConstantWidth ? ConstantWidth : Input.Size));
    Function.Blocks[0].Ops.push_back(Op);
    return Op.Output;
  }

  MedVar phi(int ID, std::initializer_list<MedVar> Inputs) {
    PhiNode P;
    P.Output = value(ID);
    int Pred = 0;
    for (const MedVar &Input : Inputs)
      P.Args.emplace_back(Pred++, Input);
    Function.Blocks[0].Phis.push_back(P);
    return P.Output;
  }
};

// The previous recursive implementation, restricted to native-width small
// displacements so host overflow and width coercion are outside its oracle
// domain. Definitions are found by scanning the fixture, not the new index.
std::optional<int64_t> legacyOffset(const Fixture &F, const MedVar &Query) {
  std::map<const PhiNode *, std::optional<int64_t>> Assumed;
  std::function<std::optional<int64_t>(const MedVar &, int)> Visit =
      [&](const MedVar &V, int Depth) -> std::optional<int64_t> {
    if (Depth > limits::kCallArgStoreAddressDepth)
      return std::nullopt;
    if (V.Kind == MedVar::Reg && V.RegOff == F.SP.RegOff && V.SSAVer == 0)
      return 0;
    const PhiNode *Phi = nullptr;
    const MedOp *Definition = nullptr;
    auto Same = [&](const MedVar &O) {
      return V.Kind == O.Kind && V.Id == O.Id && V.SSAVer == O.SSAVer;
    };
    for (const MedBlock &B : F.Function.Blocks) {
      for (const PhiNode &P : B.Phis)
        if (Same(P.Output))
          Phi = &P;
      for (const MedOp &Op : B.Ops)
        if (Same(Op.Output))
          Definition = &Op;
    }
    if (Phi) {
      if (auto It = Assumed.find(Phi); It != Assumed.end())
        return It->second;
      if (Phi->ExceptionalEntry || Phi->Args.empty())
        return std::nullopt;
      Assumed.emplace(Phi, std::nullopt);
      std::optional<int64_t> Offset;
      bool Agree = true;
      for (const auto &[Pred, In] : Phi->Args)
        if (auto Incoming = Visit(In, Depth + 1)) {
          Agree &= !Offset || *Offset == *Incoming;
          Offset = Incoming;
        }
      if (!Agree)
        Offset.reset();
      if (Offset) {
        Assumed[Phi] = Offset;
        for (const auto &[Pred, In] : Phi->Args)
          if (Visit(In, Depth + 1) != Offset) {
            Offset.reset();
            break;
          }
      }
      Assumed.erase(Phi);
      return Offset;
    }
    if (!Definition || !Definition->NumInputs)
      return std::nullopt;
    const auto Base = Visit(Definition->Inputs[0], Depth + 1);
    if (!Base)
      return std::nullopt;
    if (Definition->Opcode == NdOp::COPY ||
        Definition->Opcode == NdOp::INT_ZEXT)
      return Base;
    if (Definition->NumInputs == 2 && Definition->Inputs[1].isConst()) {
      const auto Delta = static_cast<int64_t>(Definition->Inputs[1].ConstVal);
      if (Definition->Opcode == NdOp::INT_ADD)
        return *Base + Delta;
      if (Definition->Opcode == NdOp::INT_SUB)
        return *Base - Delta;
    }
    return std::nullopt;
  };
  return Visit(Query, 0);
}

// A separate path-constraint oracle: find one simple path to entry for every
// demanded node, then check every equation against those path-derived values.
// A branch into an unanchored cycle has no such path and cannot borrow the
// anchor reached by another predecessor. These small fixtures cannot overflow.
struct Equation {
  std::vector<int> Inputs;
  int Delta = 0;
};

std::optional<int64_t> pathOracle(const std::vector<Equation> &Graph,
                                  int Root) {
  std::set<int> Needed{Root};
  std::vector<int> Work{Root};
  for (size_t I = 0; I < Work.size(); ++I)
    for (int Input : Graph[Work[I]].Inputs)
      if (Needed.insert(Input).second)
        Work.push_back(Input);
  std::map<int, int64_t> Values;
  for (int Node : Needed) {
    std::set<int> Path;
    std::function<std::optional<int64_t>(int)> Anchor =
        [&](int At) -> std::optional<int64_t> {
      if (At == 0)
        return 0;
      if (!Path.insert(At).second)
        return std::nullopt;
      for (int Input : Graph[At].Inputs)
        if (auto Offset = Anchor(Input)) {
          Path.erase(At);
          return *Offset + Graph[At].Delta;
        }
      Path.erase(At);
      return std::nullopt;
    };
    const auto Value = Anchor(Node);
    if (!Value)
      return std::nullopt;
    Values[Node] = *Value;
  }
  for (int Node : Needed)
    for (int Input : Graph[Node].Inputs)
      if (Values[Node] != Values[Input] + Graph[Node].Delta)
        return std::nullopt;
  return Values[Root];
}
} // namespace

TEST(HighEntryStackOffsets, BalancedLoopKeepsEveryIntermediateOffset) {
  for (const Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64,
                       Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64,
                       Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    Fixture F(A);
    const auto Initial = F.add(1, F.SP, -32);
    const auto Header = F.phi(2, {Initial, F.value(4)});
    const auto Pushed = F.add(3, Header, 16, true);
    const auto Restored = F.add(4, Pushed, 16);
    HighEntryStackOffsets Offsets(F.Function, F.Architecture);
    for (const auto &V : {Header, Pushed, Restored, Initial}) {
      EXPECT_EQ(Offsets.offset(V), legacyOffset(F, V));
      EXPECT_EQ(Offsets.offset(V), V.Id == 3 ? -48 : -32);
    }
  }
}

TEST(HighEntryStackOffsets, UnknownConflictingAndUnanchoredPathsStayUnknown) {
  for (int Mode = 0; Mode < 4; ++Mode) {
    Fixture F;
    const auto Base = F.add(1, F.SP, -16);
    MedVar Other;
    if (Mode == 0)
      Other = F.value(99);
    else if (Mode == 1) {
      Other = F.phi(2, {F.value(3)});
      F.copy(3, Other);
    } else if (Mode == 2)
      Other = F.add(2, F.SP, -8);
    else {
      Other = F.phi(2, {Base, F.value(3)});
      F.add(3, Other, 1);
    }
    const auto Joined = F.phi(4, {Base, Other});
    const auto User = F.add(5, Joined, 16);
    HighEntryStackOffsets Offsets(F.Function, F.Architecture);
    EXPECT_EQ(Offsets.offset(Base), -16);
    EXPECT_EQ(Offsets.offset(Joined), std::nullopt) << Mode;
    EXPECT_EQ(Offsets.offset(User), std::nullopt) << Mode;
    EXPECT_EQ(Offsets.offset(Joined), legacyOffset(F, Joined)) << Mode;
  }
}

TEST(HighEntryStackOffsets, CallOffsetsAfterOneUnknownJoinKeepTheirDistances) {
  Fixture F;
  const auto First = F.add(1, F.SP, -16);
  const auto Second = F.add(2, F.SP, -32);
  const auto Join = F.phi(3, {First, Second});
  const auto EarlierPush = F.add(4, Join, 8, true);
  const auto CallSP = F.add(5, EarlierPush, 8, true);
  const auto OtherJoin = F.phi(6, {First, Second});
  HighEntryStackOffsets Offsets(F.Function, F.Architecture);
  EXPECT_FALSE(Offsets.offset(CallSP));
  EXPECT_FALSE(Offsets.offsetFrom(EarlierPush, CallSP));
  EXPECT_EQ(Offsets.callOffsetFrom(EarlierPush, CallSP), 8);
  EXPECT_EQ(Offsets.callOffsetFrom(CallSP, CallSP), 0);
  EXPECT_EQ(Offsets.callOffsetFrom(Join, CallSP), 16);
  EXPECT_FALSE(Offsets.callOffsetFrom(OtherJoin, CallSP));
  EXPECT_FALSE(Offsets.offset(Join));
}

TEST(HighEntryStackOffsets, RelativeJoinOffsetsRejectNarrowingAndOverflow) {
  Fixture F;
  const auto Join = F.phi(3, {F.add(1, F.SP, -16), F.add(2, F.SP, -32)});
  const auto Push = F.add(4, Join, 8, true);
  const auto Narrow = F.copy(5, Join, 4);
  const auto Widened = F.copy(6, Narrow, 8, NdOp::INT_ZEXT);
  const auto Boundary = F.add(7, Join, std::numeric_limits<int64_t>::max());
  const auto Overflow = F.add(8, Boundary, 1);
  const auto Cancelled = F.add(9, Overflow, -1);
  HighEntryStackOffsets Offsets(F.Function, F.Architecture);
  EXPECT_FALSE(Offsets.callOffsetFrom(Widened, Push));
  EXPECT_FALSE(Offsets.callOffsetFrom(Cancelled, Boundary));
  EXPECT_FALSE(Offsets.callOffsetFrom(Join, F.value(99)));
}

TEST(HighEntryStackOffsets, CheckedIntermediateOverflowCannotBeCancelled) {
  constexpr int64_t Max = std::numeric_limits<int64_t>::max();
  constexpr int64_t Min = std::numeric_limits<int64_t>::min();
  for (bool Negative : {false, true}) {
    Fixture F;
    const auto Boundary = F.add(1, F.SP, Negative ? Min : Max);
    const auto Overflow = F.add(2, Boundary, Negative ? -1 : 1);
    const auto Cancelled = F.add(3, Overflow, Negative ? 1 : -1);
    const auto SubOverflow = F.add(4, F.SP, Min, true);
    HighEntryStackOffsets Offsets(F.Function, F.Architecture);
    EXPECT_EQ(Offsets.offset(Boundary), Negative ? Min : Max);
    EXPECT_EQ(Offsets.offset(Overflow), std::nullopt);
    EXPECT_EQ(Offsets.offset(Cancelled), std::nullopt);
    EXPECT_EQ(Offsets.offset(SubOverflow), std::nullopt);
  }
}

TEST(HighEntryStackOffsets, DepthBoundCannotBeBypassedByWarmQueryOrder) {
  Fixture F;
  std::vector<MedVar> Values{F.SP};
  for (int I = 1; I <= limits::kCallArgStoreAddressDepth + 2; ++I)
    Values.push_back(F.copy(I, Values.back()));
  for (bool Reverse : {false, true}) {
    HighEntryStackOffsets Offsets(F.Function, F.Architecture);
    auto Order = Values;
    if (Reverse)
      std::reverse(Order.begin(), Order.end());
    for (const auto &V : Order) {
      const auto Expected = V.Id <= limits::kCallArgStoreAddressDepth
                                ? std::optional<int64_t>(0)
                                : std::nullopt;
      EXPECT_EQ(Offsets.offset(V), Expected);
      EXPECT_EQ(Offsets.offset(V), legacyOffset(F, V));
    }
  }
}

TEST(HighEntryStackOffsets, CyclicDepthIncludesNonPhiQueryPrefix) {
  const int Limit = limits::kCallArgStoreAddressDepth;
  for (int Size : {Limit - 1, Limit, Limit + 1}) {
    for (bool ReverseInputs : {false, true}) {
      Fixture F;
      const auto Header = ReverseInputs ? F.phi(1, {F.value(Size), F.SP})
                                        : F.phi(1, {F.SP, F.value(Size)});
      std::vector<MedVar> Values{Header};
      for (int I = 2; I <= Size; ++I)
        Values.push_back(F.copy(I, Values.back()));
      for (bool ReverseQueries : {false, true}) {
        HighEntryStackOffsets Offsets(F.Function, F.Architecture);
        auto Queries = Values;
        if (ReverseQueries)
          std::reverse(Queries.begin(), Queries.end());
        for (const MedVar &V : Queries) {
          SCOPED_TRACE(::testing::Message() << "size=" << Size << " id=" << V.Id
                                            << " inputs=" << ReverseInputs
                                            << " query=" << ReverseQueries);
          const auto Expected = Size + V.Id - 1 <= Limit
                                    ? std::optional<int64_t>(0)
                                    : std::nullopt;
          EXPECT_EQ(legacyOffset(F, V), Expected);
          EXPECT_EQ(Offsets.offset(V), Expected);
        }
      }
    }
  }
}

TEST(HighEntryStackOffsets, WidePhiFanoutRetainsShallowAndExternalDepth) {
  const int Limit = limits::kCallArgStoreAddressDepth;
  for (int AnchorDepth : {0, Limit - 2, Limit - 1, Limit}) {
    for (bool ReverseInputs : {false, true}) {
      Fixture F;
      MedVar Anchor = F.SP;
      for (int I = 1; I <= AnchorDepth; ++I)
        Anchor = F.copy(I, Anchor);
      const auto Header = F.phi(100, {Anchor});
      std::vector<MedVar> Branches;
      // More SCC members than the limit, but a cycle is only two edges long.
      for (int I = 0; I < Limit + 8; ++I) {
        Branches.push_back(F.copy(200 + I, Header));
        F.Function.Blocks[0].Phis[0].Args.emplace_back(I + 1, Branches.back());
      }
      if (ReverseInputs)
        std::reverse(F.Function.Blocks[0].Phis[0].Args.begin(),
                     F.Function.Blocks[0].Phis[0].Args.end());
      const auto User = F.copy(300, Branches.front());
      for (bool ReverseQueries : {false, true}) {
        HighEntryStackOffsets Offsets(F.Function, F.Architecture);
        std::vector<MedVar> Queries{Header, Branches.front(), Branches.back(),
                                    User, Anchor};
        if (ReverseQueries)
          std::reverse(Queries.begin(), Queries.end());
        for (const MedVar &V : Queries) {
          SCOPED_TRACE(::testing::Message()
                       << "anchor depth=" << AnchorDepth << " id=" << V.Id
                       << " inputs=" << ReverseInputs
                       << " query=" << ReverseQueries);
          EXPECT_EQ(Offsets.offset(V), legacyOffset(F, V));
        }
        const int PhiDepth = std::max(2, AnchorDepth + 1);
        EXPECT_EQ(Offsets.offset(Header),
                  PhiDepth <= Limit ? std::optional<int64_t>(0) : std::nullopt);
        EXPECT_EQ(Offsets.offset(Branches.front()),
                  PhiDepth + 1 <= Limit ? std::optional<int64_t>(0)
                                        : std::nullopt);
      }
    }
  }
}

TEST(HighEntryStackOffsets, MultiplePhisShareUnaryChainAtDepthBoundary) {
  const int Limit = limits::kCallArgStoreAddressDepth;
  for (int ChainLength : {Limit - 4, Limit - 3, Limit - 2}) {
    for (bool ReverseInputs : {false, true}) {
      Fixture F;
      const auto First = F.phi(100, {F.SP});
      const auto Second = F.phi(101, {F.SP, First});
      MedVar Shared = Second;
      MedVar ChainStart;
      for (int I = 0; I < ChainLength; ++I) {
        Shared = F.copy(1000 + I, Shared);
        if (!I)
          ChainStart = Shared;
      }
      MedVar Branch;
      for (int I = 0; I < Limit + 8; ++I) {
        Branch = F.copy(2000 + I, Shared);
        F.Function.Blocks[0].Phis[0].Args.emplace_back(I + 1, Branch);
      }
      if (ReverseInputs)
        for (PhiNode &Phi : F.Function.Blocks[0].Phis)
          std::reverse(Phi.Args.begin(), Phi.Args.end());
      // First -> branch -> shared chain -> Second -> First is the longest
      // PHI-rooted path. The shared chain counts once on this path even though
      // many incoming arms use it, and a non-PHI query adds its own prefix.
      const int PhiDepth = ChainLength + 3;
      for (bool ReverseQueries : {false, true}) {
        HighEntryStackOffsets Offsets(F.Function, F.Architecture);
        std::vector<MedVar> Queries{First, Second, ChainStart, Shared, Branch};
        if (ReverseQueries)
          std::reverse(Queries.begin(), Queries.end());
        for (const MedVar &V : Queries) {
          SCOPED_TRACE(::testing::Message()
                       << "chain=" << ChainLength << " id=" << V.Id
                       << " inputs=" << ReverseInputs
                       << " query=" << ReverseQueries);
          EXPECT_EQ(Offsets.offset(V), legacyOffset(F, V));
        }
        const auto PhiExpected =
            PhiDepth <= Limit ? std::optional<int64_t>(0) : std::nullopt;
        EXPECT_EQ(Offsets.offset(First), PhiExpected);
        EXPECT_EQ(Offsets.offset(Second), PhiExpected);
        EXPECT_EQ(Offsets.offset(ChainStart), PhiDepth + 1 <= Limit
                                                  ? std::optional<int64_t>(0)
                                                  : std::nullopt);
      }
    }
  }
}

TEST(HighEntryStackOffsets, CoupledPhiCyclesRequireCompleteGlobalProof) {
  for (bool ReverseInputs : {false, true}) {
    Fixture F;
    const auto Base = F.add(1, F.SP, -48);
    const auto First = ReverseInputs ? F.phi(2, {F.value(5), Base})
                                     : F.phi(2, {Base, F.value(5)});
    const auto Pushed = F.add(3, First, -16);
    const auto Second = ReverseInputs ? F.phi(4, {F.value(6), Pushed})
                                      : F.phi(4, {Pushed, F.value(6)});
    const auto Restored = F.add(5, Second, 16);
    const auto Back = F.copy(6, Second);
    const std::vector<Equation> Graph{{{}, 0},    {{0}, -48},  {{1, 5}, 0},
                                      {{2}, -16}, {{3, 6}, 0}, {{4}, 16},
                                      {{4}, 0}};
    // A cold recursive query of Second cannot validate First until Second's
    // assumption exists. It therefore misses this fully anchored solution.
    EXPECT_EQ(legacyOffset(F, First), -48);
    EXPECT_EQ(legacyOffset(F, Second), std::nullopt);
    for (bool ReverseQueries : {false, true}) {
      HighEntryStackOffsets Offsets(F.Function, F.Architecture);
      std::vector<MedVar> Queries{Base, First, Pushed, Second, Restored, Back};
      if (ReverseQueries)
        std::reverse(Queries.begin(), Queries.end());
      for (const MedVar &V : Queries) {
        EXPECT_EQ(Offsets.offset(V), pathOracle(Graph, V.Id));
        EXPECT_EQ(Offsets.offset(V),
                  V.Id == 3 || V.Id == 4 || V.Id == 6 ? -64 : -48);
      }
    }
  }
}

TEST(HighEntryStackOffsets, ScalarWidthAndNativePointerViewsStayDistinct) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64, Arch::MIPS32,
                 Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    Fixture F(A);
    const auto SmallLiteral = F.add(1, F.SP, 0xf0, false, 1);
    const auto Negative = F.add(2, F.SP, -16);
    const auto Narrow = F.copy(3, F.SP, 2);
    auto Foreign = F.SP;
    Foreign.TheArch = A == Arch::X64 ? Arch::AArch64 : Arch::X64;
    const auto ForeignCopy = F.copy(4, Foreign);
    const auto Extended = F.copy(5, F.SP, 8, NdOp::INT_ZEXT);
    auto Truncated = F.value(5, 2);
    const auto OverWide = F.copy(6, F.SP, 16, NdOp::INT_ZEXT);
    const auto ConstantRoot = F.copy(7, MedVar::makeConst(0, F.SP.Size));
    HighEntryStackOffsets Offsets(F.Function, A);
    EXPECT_EQ(Offsets.offset(SmallLiteral), 240);
    EXPECT_EQ(Offsets.offset(Negative), -16);
    EXPECT_EQ(Offsets.offset(Narrow), std::nullopt);
    EXPECT_EQ(Offsets.offset(ForeignCopy), std::nullopt);
    EXPECT_EQ(Offsets.offset(Extended), 0);
    EXPECT_EQ(Offsets.offset(Truncated), std::nullopt);
    EXPECT_EQ(Offsets.offset(OverWide), std::nullopt);
    EXPECT_EQ(Offsets.offset(ConstantRoot), std::nullopt);
    if (isMIPSN32(A)) {
      auto PointerView = F.SP;
      PointerView.Size = 4;
      EXPECT_EQ(Offsets.offset(PointerView), std::nullopt);
    }
  }
}

TEST(HighEntryStackOffsets, AmbiguousDefinitionsAndExceptionEntriesRefuse) {
  Fixture F;
  const auto Duplicate = F.copy(1, F.SP);
  F.copy(1, F.SP);
  const auto DuplicatePhi = F.phi(2, {F.SP});
  F.phi(2, {F.SP});
  const auto Both = F.phi(3, {F.SP});
  F.copy(3, F.SP);
  const auto Exceptional = F.phi(4, {F.SP});
  F.Function.Blocks[0].Phis.back().ExceptionalEntry = F.SP;
  const auto Ordered = F.copy(5, F.SP);
  F.Function.Blocks[0].Ops.back().MemoryOrdering =
      NdMemoryOrdering::SequentiallyConsistent;
  HighEntryStackOffsets Offsets(F.Function, F.Architecture);
  for (const auto &V : {Duplicate, DuplicatePhi, Both, Exceptional, Ordered})
    EXPECT_EQ(Offsets.offset(V), std::nullopt) << V.Id;
}

TEST(HighEntryStackOffsets, SharedDiamondsDoNotExpandAnExponentialTree) {
  Fixture F;
  MedVar Current = F.SP;
  // The recursive implementation visits the shared input once for discovery
  // and once for validation on each arm: 4^30 visits without a graph proof.
  for (int I = 1; I <= 30; ++I)
    Current = F.phi(I, {Current, Current});
  HighEntryStackOffsets Offsets(F.Function, F.Architecture);
  EXPECT_EQ(Offsets.offset(Current), 0);
  for (int I = 1; I <= 30; ++I)
    EXPECT_EQ(Offsets.offset(F.value(I)), 0);
}

TEST(HighEntryStackOffsets, SmallGraphsMatchIndependentPathConstraints) {
  std::mt19937 Random(0x735041);
  for (unsigned Trial = 0; Trial < 160; ++Trial) {
    Fixture F;
    std::vector<Equation> Graph(7);
    for (int I = 1; I < 7; ++I) {
      const int First = Random() % Graph.size();
      auto Value = [&](int ID) { return ID ? F.value(ID) : F.SP; };
      if (Random() % 2) {
        const int Second = Random() % Graph.size();
        Graph[I].Inputs = {First, Second};
        F.phi(I, {Value(First), Value(Second)});
      } else {
        Graph[I].Inputs = {First};
        Graph[I].Delta = int(Random() % 3) - 1;
        F.add(I, Value(First), Graph[I].Delta);
      }
    }
    HighEntryStackOffsets Forward(F.Function, F.Architecture);
    HighEntryStackOffsets Reverse(F.Function, F.Architecture);
    for (int I = 1; I < 7; ++I) {
      EXPECT_EQ(Forward.offset(F.value(I)), pathOracle(Graph, I))
          << "trial=" << Trial << " node=" << I;
      EXPECT_EQ(Reverse.offset(F.value(7 - I)), pathOracle(Graph, 7 - I))
          << "trial=" << Trial << " node=" << 7 - I;
    }
  }
}

TEST(HighEntryStackOffsets, ReliableRecursiveDomainMatchesEveryQueryOrder) {
  for (unsigned Seed = 0; Seed < 32; ++Seed) {
    Fixture F;
    std::mt19937 Random(Seed);
    std::vector<MedVar> Values{F.SP};
    for (int I = 1; I <= 9; ++I) {
      const auto First = Values[Random() % Values.size()];
      if (Random() % 2)
        Values.push_back(F.phi(I, {First, Values[Random() % Values.size()]}));
      else
        Values.push_back(F.add(I, First, int(Random() % 9) - 4));
    }
    HighEntryStackOffsets Offsets(F.Function, F.Architecture);
    std::shuffle(Values.begin(), Values.end(), Random);
    for (const auto &V : Values)
      EXPECT_EQ(Offsets.offset(V), legacyOffset(F, V)) << Seed << ':' << V.Id;
  }
}

TEST(HighEntryStackOffsets, SharedIndexesKeepDefinitionAndPhiIdentities) {
  Fixture F;
  const auto Value = F.add(1, F.SP, 8);
  const auto Join = F.phi(2, {Value, Value});
  const auto Ambiguous = F.phi(3, {Value, Value});
  F.phi(3, {F.SP, F.SP});
  auto Register = Value;
  Register.Kind = MedVar::Reg;
  Register.RegOff = getTargetRegInfo(F.Architecture).IntReturnReg;
  MedOp Copy;
  Copy.Opcode = NdOp::COPY;
  Copy.Output = Register;
  Copy.addInput(F.SP);
  F.Function.Blocks.front().Ops.push_back(Copy);
  {
    HighEntryStackOffsets Index(F.Function, F.Architecture);
    ASSERT_NE(Index.uniqueDefinition(Value), nullptr);
    EXPECT_EQ(Index.uniqueDefinition(Value)->Opcode, NdOp::INT_ADD);
    ASSERT_NE(Index.uniqueDefinition(Register), nullptr);
    EXPECT_EQ(Index.uniqueDefinition(Register)->Opcode, NdOp::COPY);
    ASSERT_NE(Index.uniquePhi(Join), nullptr);
    EXPECT_EQ(Index.uniquePhi(Join)->Args.size(), 2u);
    EXPECT_EQ(Index.uniquePhi(Ambiguous), nullptr);
    EXPECT_EQ(Index.uniqueDefinition(Join), nullptr);
  }
  // A new conversion of the same object must see its new contents.
  F.Function.Blocks.front().Phis.clear();
  HighEntryStackOffsets Next(F.Function, F.Architecture);
  EXPECT_EQ(Next.uniquePhi(Join), nullptr);
}

// A runtime decrement is a call in the source. Even when the address is
// its only user, that user must read the storage the call allocated.
TEST(HighEntryStackOffsets, ASingleAddressKeepsItsStackAllocation) {
  for (const auto &[Target, Format] :
       {std::pair{Arch::X64, BinaryFormat::ELF},
        std::pair{Arch::X64, BinaryFormat::COFF},
        std::pair{Arch::X86, BinaryFormat::ELF},
        std::pair{Arch::AArch64, BinaryFormat::ELF}}) {
    for (unsigned Uses : {1u, 2u}) {
      SCOPED_TRACE(static_cast<int>(Target));
      SCOPED_TRACE(static_cast<int>(Format));
      SCOPED_TRACE(Uses);
      Fixture F(Target);
      MedFunc &M = F.Function;
      MedBlock &Entry = M.Blocks.front();
      Entry.Id = 0;
      Entry.StartAddr = M.Entry;
      Entry.EndAddr = M.Entry + 0x20;
      MedVar Size = F.value(1);
      Size.Kind = MedVar::Param;
      Size.SSAVer = 0;
      M.Params.push_back(Size);
      MedVar Base = F.SP;
      Base.SSAVer = 1;
      MedOp Allocate;
      Allocate.Opcode = NdOp::INT_SUB;
      Allocate.Addr = M.Entry;
      Allocate.Output = Base;
      Allocate.addInput(F.SP);
      Allocate.addInput(Size);
      Entry.Ops.push_back(Allocate);
      for (unsigned I = 0; I < Uses; ++I) {
        MedVar At = F.add(2 + I, Base, (1 + I) * Size.Size);
        Entry.Ops.back().Addr = M.Entry + 4 + I * 8;
        MedOp Store;
        Store.Opcode = NdOp::STORE;
        Store.Addr = Entry.Ops.back().Addr + 4;
        Store.MemoryOrdering = NdMemoryOrdering::Release;
        Store.addInput(At);
        Store.addInput(Size);
        Entry.Ops.push_back(Store);
      }
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Entry.EndAddr - 1;
      Return.addInput(Size);
      Entry.Ops.push_back(Return);

      const auto High = MedToHighConverter().convert(M, F.Architecture);
      CEmitterOptions Options;
      Options.TheArch = F.Architecture;
      Options.Format = Format;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(HighCEmitter().emit({High}, Out, Options));
      Out.flush();
      const auto Call = Text.find("__builtin_alloca(");
      ASSERT_NE(Call, std::string::npos) << Text;
      EXPECT_EQ(Text.find("__builtin_alloca(", Call + 1), std::string::npos)
          << Text;
      EXPECT_EQ(Text.find("incoming register has no definition"),
                std::string::npos)
          << Text;
    }
  }
}

TEST(HighEntryStackOffsets, ItaniumCallFramesKeepTheMachineAddressWidth) {
  for (const Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64,
                       Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64,
                       Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    Fixture F(A);
    auto &M = F.Function;
    M.FrameSize = 64;
    M.ReturnType = NdType::makeVoid();
    M.Blocks.resize(2);
    auto &Entry = M.Blocks[0];
    auto &Pad = M.Blocks[1];
    Entry.Id = 0;
    Entry.StartAddr = M.Entry;
    Entry.EndAddr = M.Entry + 0x40;
    Pad.Id = 1;
    Pad.StartAddr = M.Entry + 0x100;
    Pad.EndAddr = Pad.StartAddr + 4;
    ExceptionalEdge ToPad;
    ToPad.BlockId = Pad.Id;
    ToPad.TargetVA = Pad.StartAddr;
    ToPad.Kind = ExceptionalEdgeKind::ItaniumCleanupPad;
    Entry.ExceptionalSuccs.push_back(ToPad);
    auto FromEntry = ToPad;
    FromEntry.BlockId = Entry.Id;
    Pad.ExceptionalPreds.push_back(FromEntry);
    const auto SP = [&](int Version) {
      auto V = F.SP;
      V.SSAVer = Version;
      return V;
    };
    MedOp Seed;
    Seed.Opcode = NdOp::COPY;
    Seed.Output = F.SP;
    Seed.addInput(F.SP);
    Entry.Ops.push_back(Seed);
    MedOp Allocate;
    Allocate.Opcode = NdOp::INT_SUB;
    Allocate.Output = SP(1);
    Allocate.addInput(F.SP);
    Allocate.addInput(MedVar::makeConst(32, F.SP.Size));
    Entry.Ops.push_back(Allocate);
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = M.Entry + 8;
    Call.addInput(MedVar::makeConst(0x2000, F.SP.Size));
    Entry.Ops.push_back(Call);
    MedCallInfo Info;
    Info.BlockId = Entry.Id;
    Info.OpIdx = 2;
    Info.TargetAddr = 0x2000;
    Info.TargetName = "observe";
    M.CallInfos.push_back(Info);
    // A range can include an epilogue whose restored register is no longer
    // an entry-frame coordinate. The landing pad needs the value at CALL.
    MedOp Restore;
    Restore.Opcode = NdOp::COPY;
    Restore.Output = SP(2);
    Restore.addInput(MedVar::makeUnspecified(F.SP.Size, A));
    Entry.Ops.push_back(Restore);
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Entry.Ops.push_back(Return);
    Pad.Ops.push_back(Return);
    PhiNode Phi;
    Phi.Output = SP(3);
    Phi.Args.emplace_back(Entry.Id, Restore.Output);
    Pad.Phis.push_back(Phi);
    M.ExceptionMetadata.emplace();
    auto &EH = *M.ExceptionMetadata;
    EH.CodeRange = {M.Entry, Pad.EndAddr};
    EH.Encoding = ExceptionEncoding::DwarfFDE;
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Personality = ExceptionPersonality::GxxPersonalityV0;
    EH.Itanium.emplace();
    EH.Itanium->IsCallSiteAddressForm = true;
    ItaniumCallSite Site;
    Site.GuardedRange = {Entry.StartAddr, Entry.EndAddr};
    Site.LandingPadVA = Pad.StartAddr;
    EH.Itanium->CallSites.push_back(Site);
    EXPECT_FALSE(HighEntryStackOffsets(M, A).offset(Phi.Output));
    auto High = MedToHighConverter().convert(M, A);
    ASSERT_EQ(High.ItaniumCallFrameOffsets.size(), 1u);
    const auto &[Value, Address] = High.ItaniumCallFrameOffsets.front();
    EXPECT_EQ(Value, Phi.Output);
    ASSERT_TRUE(Address);
    EXPECT_EQ(Address->Type->Size, F.SP.Size);
    ASSERT_EQ(Address->Operands.size(), 2u);
    EXPECT_EQ(Address->Operands[0]->Var.Size, F.SP.Size);
    EXPECT_EQ(Address->Operands[1]->ConstVal, uint64_t(int64_t(-32)));
    EXPECT_EQ(Address->Operands[1]->Type->Size, F.SP.Size);
  }
}
