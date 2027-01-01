//===- HighExprUseCountsTests.cpp - Shared expression reads --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check bounded use counts against independently expanded expression trees.
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/high/HighExprUseCounts.h"
#include "gtest/gtest.h"

#include "neverd/ir/high/HighExprVisits.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

ExprPtr variable(int Id) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = 8;
  return HighExpr::makeVar(V);
}

void expandedReads(const ExprPtr &E, VarKeyMap<int> &Reads) {
  if (!E)
    return;
  if (E->Kind == ExprKind::Var)
    ++Reads[varKey(E->Var)];
  for (const auto &Child : E->Operands)
    expandedReads(Child, Reads);
  expandedReads(E->IndirectTarget, Reads);
}

TEST(HighExprUseCounts, OnlySharedEdgesNeedVisitRecords) {
  // Two operands enter a chain whose last call points back to its first
  // node through an indirect target. None of the interior nodes is shared.
  auto Chain = HighExpr::makeCall("", InvalidVA, {});
  auto *Tail = Chain.get();
  for (unsigned I = 0; I < 64; ++I)
    Chain = HighExpr::makeUnary(NdOp::INT_NEGATE, std::move(Chain));
  Tail->IndirectTarget = Chain;
  auto Root = HighExpr::makeBinop(NdOp::INT_ADD, Chain, Chain);
  HighExprSet Seen;
  unsigned Count = 0;
  const auto Visit = [&](auto &Self, const ExprPtr &E) -> void {
    if (!firstVisitThroughOwner(E, Seen))
      return;
    ++Count;
    E->forEachChildExpr([&](const ExprPtr &C) { Self(Self, C); });
  };
  Visit(Visit, Root);
  Tail->IndirectTarget.reset();
  EXPECT_EQ(Count, 66u);
  EXPECT_EQ(Seen.size(), 1u);
  EXPECT_TRUE(Seen.contains(Chain.get()));
}

TEST(HighExprUseCounts, ASharedReadCountsItsUnsharedChainTwice) {
  HighExprUseVisits Visits;
  HighVarCounts Uses;
  auto X = variable(1);
  ExprPtr Chain = X;
  for (unsigned I = 0; I < 64; ++I)
    Chain = HighExpr::makeUnary(NdOp::INT_NEGATE, std::move(Chain));
  auto Root = HighExpr::makeBinop(NdOp::INT_ADD, Chain, Chain);
  countExprVarUsesUpToTwo(Root, Uses, Visits);
  EXPECT_EQ(Uses.lookup(varKey(X->Var)), 2);
  // The two uses meet at Chain. No interior node needs its own counter.
  EXPECT_EQ(Visits.size(), 2u);
  EXPECT_TRUE(Visits.contains(Chain.get()));
  EXPECT_TRUE(Visits.contains(Root.get()));
}

TEST(HighExprUseCounts, CountsKeepFullWidthIdsAndParameterVersions) {
  constexpr int Last = std::numeric_limits<int>::max();
  auto X = variable(Last);
  auto Y = variable(Last);
  X->Var.SSAVer = Last;
  Y->Var.SSAVer = Last;
  Y->Var.Kind = MedVar::Param;
  HighVarCounts Uses;
  HighExprUseVisits Visits;
  for (const auto &E : {X, Y, X})
    countExprVarUsesUpToTwo(E, Uses, Visits);
  ASSERT_EQ(Uses.size(), 2u);
  EXPECT_EQ(Uses.lookup(varKey(X->Var)), 2);
  EXPECT_EQ(Uses.lookup(varKey(Y->Var)), 1);
}

TEST(HighExprUseCounts, LeavesRetainDistinctAndRepeatedVariableReads) {
  HighExprUseVisits Visits;
  HighVarCounts Uses;
  const auto X = variable(1);
  const auto Y = variable(2);
  std::vector<ExprPtr> Roots = {X, Y};
  for (unsigned I = 0; I < 64; ++I) {
    Roots.push_back(HighExpr::makeConst(I, 8));
    Roots.push_back(HighExpr::makeUndef(8));
    Roots.push_back(nullptr);
    Roots.push_back(X);
    Roots.push_back(variable(1));
  }
  for (const auto &Root : Roots)
    countExprVarUsesUpToTwo(Root, Uses, Visits);
  ASSERT_EQ(Uses.size(), 2u);
  EXPECT_EQ(Uses.lookup(varKey(X->Var)), 2);
  EXPECT_EQ(Uses.lookup(varKey(Y->Var)), 1);
}

TEST(HighExprUseCounts, EmptyArgumentsKeepTheIndirectTargetRead) {
  HighExprUseVisits Visits;
  HighVarCounts Uses;
  const auto Target = variable(1);
  auto Call = HighExpr::makeCall("", 0, {});
  Call->IsIndirectCall = true;
  Call->IndirectTarget = Target;
  countExprVarUsesUpToTwo(Call, Uses, Visits);
  ASSERT_EQ(Uses.size(), 1u);
  EXPECT_EQ(Uses.lookup(varKey(Target->Var)), 1);
  countExprVarUsesUpToTwo(Call, Uses, Visits);
  countExprVarUsesUpToTwo(Call, Uses, Visits);
  EXPECT_EQ(Uses.lookup(varKey(Target->Var)), 2);
}

TEST(HighExprUseCounts, SharedGraphsMatchExpandedTreeReads) {
  for (unsigned Seed = 0; Seed < 64; ++Seed) {
    SCOPED_TRACE(Seed);
    std::vector<ExprPtr> Nodes = {variable(0), variable(1), variable(2),
                                  HighExpr::makeConst(7, 8)};
    for (unsigned I = 0; I < 12; ++I) {
      auto Left = Nodes[(Seed + I * 5) % Nodes.size()];
      auto Right = Nodes[(Seed * 3 + I) % Nodes.size()];
      Nodes.push_back(HighExpr::makeBinop(NdOp::INT_ADD, Left, Right));
    }
    HighExprUseVisits Visits;
    HighVarCounts Uses;
    VarKeyMap<int> Expected;
    for (const auto &Root :
         {Nodes.back(), Nodes[Seed % Nodes.size()], Nodes.back()}) {
      expandedReads(Root, Expected);
      countExprVarUsesUpToTwo(Root, Uses, Visits);
    }
    ASSERT_EQ(Uses.size(), Expected.size());
    for (const auto &[Key, Count] : Expected)
      EXPECT_EQ(Uses.lookup(Key), std::min(2, Count));
  }
}

} // namespace
