//===- SymMBAHigherProductTests.cpp - Shared higher-degree cofactors ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Independent word oracles and refusal checks for higher MBA products.

#include "../../lib/symbolic/mba/SymMBADetail.h"
#include "gtest/gtest.h"

#include "neverd/solver/SymSynthVerifier.h"
#include "neverd/symbolic/SymParse.h"

#include <array>
#include <bit>
#include <random>
#include <string>

using namespace neverd;
using namespace neverd::symbolic;

namespace {

struct Expansion {
  SymRef Input;
  SymRef Expected;
};

Expansion partitioned(SymContext &C, unsigned Width, unsigned Degree,
                      unsigned Pieces, unsigned Scale = 37,
                      bool Perturbed = false) {
  auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
  auto Z = C.mkVar("z", Width), W = C.mkVar("w", Width);
  auto V = C.mkVar("v", Width);
  std::array<SymRef, 8> Words{
      C.mkXor(X, Y), C.mkOr(Y, Z),  C.mkOr(X, Z), C.mkAnd(X, Y),
      C.mkXor(X, Z), C.mkXor(Y, Z), C.mkOr(X, Y), C.mkNot(C.mkAnd(X, Z))};
  std::array<SymRef, 6> Axes{Z, X, Y, W, V, Z};
  llvm::SmallVector<SymRef, 16> Whole;
  for (unsigned I = 0; I != Degree; ++I)
    Whole.push_back(I < Words.size() ? Words[I] : X);
  llvm::SmallVector<SymRef, 64> Terms;
  SymRef Error = C.mkConst(Width, 0);
  for (unsigned Mask = 0; Mask != (1u << Pieces); ++Mask) {
    llvm::SmallVector<SymRef, 16> Factors;
    for (unsigned I = 0; I != Degree; ++I)
      Factors.push_back(
          I < Pieces
              ? C.mkAnd(Whole[I], Mask & (1u << I) ? Axes[I] : C.mkNot(Axes[I]))
              : Whole[I]);
    SymRef Term = C.mkMul(Factors);
    if (Perturbed && Mask == 0) {
      Error = C.mkMul(C.mkConst(Width, 2 * Scale), Term);
      Term = C.mkMul(C.mkConst(Width, 3), Term);
    }
    Terms.push_back(Term);
  }
  auto K = C.mkConst(Width, Scale);
  auto Residual =
      C.mkAdd(C.mkMul({C.mkConst(Width, 13), X, Y, Z}),
              C.mkAnd(X, C.mkConst(llvm::APInt::getSignMask(Width))));
  return {C.mkAdd({C.mkMul(K, C.mkAdd(Terms)), C.mkXor(X, Y),
                   C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y)), Residual}),
          C.mkAdd({C.mkMul(K, C.mkMul(Whole)), X, Y, Residual, Error})};
}

llvm::APInt oracle(llvm::ArrayRef<llvm::APInt> V, unsigned Degree,
                   unsigned Scale) {
  auto X = V[0], Y = V[1], Z = V[2];
  unsigned Width = X.getBitWidth();
  std::array<llvm::APInt, 8> Words{X ^ Y, Y | Z, X | Z, X & Y,
                                   X ^ Z, Y ^ Z, X | Y, ~(X & Z)};
  llvm::APInt Product(Width, Scale, false, true);
  for (unsigned I = 0; I != Degree; ++I)
    Product *= I < Words.size() ? Words[I] : X;
  return Product + X + Y + llvm::APInt(Width, 13, false, true) * X * Y * Z +
         (X & llvm::APInt::getSignMask(Width));
}

TEST(SymMBAHigherProduct, CertifiesRepeatedCommonFactorsAndTheWholeWeight) {
  for (unsigned W : {33u, 65u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto A = C.mkVar("a", W), B = C.mkVar("b", W);
    auto L = C.mkNot(C.mkOr(X, Y)), R = C.mkAnd(C.mkNot(X), C.mkNot(Y));
    auto H = C.mkConst(llvm::APInt::getSignMask(W));
    auto K = C.mkAdd(H, C.mkConst(W, 5));
    auto N = C.mkConst(-llvm::APInt(W, 5));
    auto T = C.mkMul(X, B);
    auto E = C.mkAdd({T, C.mkMul({A, A, B, K, L}), C.mkMul({A, B, N, R, A})});
    auto Prove = [&](SymRef F, SymRef G) {
      return detail::proveGateProductIdentity(C, F, G, MBAOptions{});
    };
    auto P = C.mkMul({A, A, B});
    auto Out = C.mkAdd(T, C.mkMul({H, P, L}));
    EXPECT_TRUE(Prove(E, Out));
    EXPECT_FALSE(Prove(E, T));
    EXPECT_FALSE(Prove(E, C.mkMul({H, P, L})));
    EXPECT_FALSE(Prove(E, C.mkAdd(T, C.mkMul({H, A, B, B, L}))));
    EXPECT_FALSE(Prove(E, C.mkAdd(T, C.mkMul({H, P, C.mkOr(X, Y)}))));
    auto F = C.mkAdd(A, X);
    auto Sum = C.mkAdd({T, C.mkMul(P, C.mkXor(F, Y)),
                        C.mkMul({P, C.mkConst(W, 2), C.mkAnd(F, Y)})});
    EXPECT_TRUE(Prove(Sum, C.mkAdd(T, C.mkMul(P, C.mkAdd(F, Y)))));
    EXPECT_FALSE(Prove(Sum, C.mkAdd(T, C.mkMul(P, C.mkAdd(X, Y)))));
    MBAOptions Tiny;
    Tiny.MaxTableBytes = 1;
    EXPECT_FALSE(detail::proveGateProductIdentity(C, E, Out, Tiny));
  }
}

TEST(SymMBAHigherProduct, RechecksDirectedColumnsAcrossUnrelatedNodes) {
  // The two shifts, their inputs and this expression can map to the
  // same proof slots. No property of the function depends on that.
  for (unsigned Gap = 119; Gap <= 131; ++Gap) {
    SCOPED_TRACE(Gap);
    SymContext C;
    auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
    auto Z = C.mkVar("z", 1), T = C.mkVar("t", 1);
    auto P = C.mkLShr(X, Y);
    for (unsigned I = 0; I < Gap; ++I)
      (void)C.mkConst(32, I);
    auto Q = C.mkShl(Z, T);
    auto F = C.mkOr({P, Q, C.mkNot(C.mkOr(Y, T))});
    auto Spread = C.mkAdd(C.mkMul(F, X), C.mkMul(F, C.mkNot(X)));
    auto Union = C.mkAdd({P, Q, C.mkMul(P, Q)});
    auto Empty = C.mkMul({C.mkNot(X), C.mkNot(Y), C.mkNot(Z), C.mkNot(T)});
    auto Corner = C.mkAdd(Union, Empty);
    MBAOptions O;
    O.VerifySamples = 0;
    O.MaxWork = 67;
    // The extra assignment at 0000 can be extended over both
    // value axes. It must not require all four complemented literals.
    for (auto E : {Spread, Corner}) {
      SCOPED_TRACE(C.toString(E));
      auto Out = simplifyMBADeep(C, E, O);
      EXPECT_LT(Out.Work, O.MaxWork);
      EXPECT_LE(Out.SizeAfter, C.readabilityCost(F));
      SymEvalPlan Plan(C, Out.Expr);
      for (unsigned I = 0; I < 16; ++I) {
        const uint64_t V[] = {I & 1u, (I >> 1) & 1u, (I >> 2) & 1u,
                              (I >> 3) & 1u};
        auto Ref = (V[0] & ~V[1]) | (V[2] & ~V[3]) | uint64_t(I == 0);
        ASSERT_EQ(Plan.evalU64(V), Ref);
      }
    }
  }
}

TEST(SymMBAHigherProduct, KeepsTheExceptionalCellOfTwoShiftedProducts) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
  auto Z = C.mkVar("z", 1), T = C.mkVar("t", 1);
  auto P = C.mkShl(X, Y), Q = C.mkLShr(Z, T);
  auto Pair = C.mkAdd(C.mkMul(C.mkNot(Y), P), C.mkMul(Z, Q));
  auto Union = C.mkAdd({P, Q, C.mkMul(P, Q)});
  auto Check = [&](SymRef E, SymRef Expected, size_t Limit) {
    SCOPED_TRACE(C.toString(E));
    MBAOptions O;
    O.VerifySamples = 0;
    O.MaxWork = 67;
    auto Out = simplifyMBADeep(C, E, O);
    EXPECT_LT(Out.Work, O.MaxWork);
    EXPECT_LT(Out.SizeAfter, Out.SizeBefore);
    EXPECT_LE(Out.SizeAfter, Limit);
    SymEvalPlan Result(C, Out.Expr), Reference(C, Expected);
    for (unsigned I = 0; I < 16; ++I) {
      const uint64_t V[] = {I & 1u, (I >> 1) & 1u, (I >> 2) & 1u,
                            (I >> 3) & 1u};
      ASSERT_EQ(Result.evalU64(V), Reference.evalU64(V));
    }
  };
  Check(C.mkMul({X, P, Q, C.mkNot(T)}), C.mkAnd(P, Q), 7);
  Check(Union, C.mkOr(P, Q), 7);
  Check(C.mkMul({X, P, C.mkNot(Q)}), C.mkAnd(P, C.mkNot(Q)), 8);
  Check(C.mkAdd(C.mkConst(1, 1), Pair), C.mkNot(C.mkXor(P, Q)), 8);
  for (unsigned Cell = 0; Cell < 16; ++Cell) {
    // In each of the two tables toggle only the named assignment.
    // Losing that product is not equivalent to the unmodified gate.
    auto Literal = [&](SymRef V, unsigned Mask) {
      return Cell & Mask ? V : C.mkNot(V);
    };
    auto D =
        C.mkMul({Literal(X, 1), Literal(Y, 2), Literal(Z, 4), Literal(T, 8)});
    Check(C.mkAdd(Pair, D), C.mkXor({P, Q, D}), 16);
    Check(C.mkAdd(Union, D), C.mkXor(C.mkOr(P, Q), D), 16);
  }
}

TEST(SymMBAHigherProduct, OneBitSquaresStillReadTheirBaseColumn) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
  auto Zero = C.mkAdd(X, C.mkMul(X, X));
  auto Gate = C.mkAdd(C.mkMul(X, Y), C.mkMul(X, C.mkNot(Y)));
  for (size_t Cap : {128u, 512u, 65536u}) {
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = Cap;
    for (auto V : {Zero, Gate}) {
      auto Square = C.mkMul(V, V);
      auto Goal = V == Zero ? C.mkZero(1) : X;
      ASSERT_NE(Square, V);
      ASSERT_NE(V, Goal);
      auto Out = simplifyMBADeep(C, Square, Opts);
      EXPECT_EQ(Out.Expr, Goal);
      EXPECT_LT(Out.Work, Cap);
    }
  }
}

TEST(SymMBAHigherProduct, CoefficientAliasesOnlySkipIndependentFlatTerms) {
  SymContext C;
  auto First = C.mkConst(8, 2);
  for (unsigned I = 3; I < 66; ++I)
    (void)C.mkConst(8, I);
  auto Other = C.mkConst(8, 66);
  ASSERT_EQ(Other.index() - First.index(), 64u);
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8);
  auto L = C.mkMul(First, X), R = C.mkMul(Other, Y);
  auto Flat = C.mkAdd(L, R);
  detail::WorkBudget Tight(8);
  detail::SolveReport Report;
  EXPECT_EQ(detail::solveCoefficientFactors(C, Flat, {}, Tight, Report), Flat);
  EXPECT_FALSE(Tight.exhausted());
  EXPECT_LT(Tight.used(), 8u);

  // The second scale aliases the first. A later true repeat of either
  // scale must still be visible, as must a shared nonconstant factor.
  for (auto K : {First, Other}) {
    detail::WorkBudget Full(4096);
    detail::SolveReport Rep;
    auto E = C.mkAdd({L, R, C.mkMul(K, Z)});
    auto A = K == First ? X : Y;
    auto B = K == First ? R : L;
    auto Expected = C.mkAdd(C.mkMul(K, C.mkAdd(A, Z)), B);
    EXPECT_EQ(detail::solveCoefficientFactors(C, E, {}, Full, Rep), Expected);
    EXPECT_FALSE(Full.exhausted());
  }
  auto E = C.mkAdd(C.mkMul(L, Z), C.mkMul(R, Z));
  detail::WorkBudget Full(4096);
  detail::SolveReport Rep;
  EXPECT_EQ(detail::solveCoefficientFactors(C, E, {}, Full, Rep),
            C.mkMul(Flat, Z));
}

TEST(SymMBAHigherProduct, PartialPairBudgetsPreserveReusedBitReadings) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
  auto A = C.mkVar("a", 1), B = C.mkVar("b", 1);
  auto Check = [&](SymRef E, SymRef Bound, unsigned Work) {
    SCOPED_TRACE(Work);
    MBAOptions Options;
    Options.VerifySamples = 0;
    Options.MaxWork = Work;
    detail::WorkBudget Budget(Work);
    auto Status = detail::ProductFold::Partial;
    auto R = detail::foldPartitionPowers(C, E, Options, Budget, Status);
    EXPECT_LE(C.readabilityCost(R), C.readabilityCost(Bound));
    EXPECT_LE(Budget.used(), Work);
    EXPECT_FALSE(Budget.exhausted());
    SymEvalPlan Before(C, E), After(C, R);
    for (unsigned V = 0; V < 16; ++V) {
      uint64_t In[] = {V & 1u, (V >> 1) & 1u, (V >> 2) & 1u, (V >> 3) & 1u};
      ASSERT_EQ(Before.evalU64(In), After.evalU64(In));
    }
  };
  auto S = C.mkLShr(X, Y);
  auto V = C.mkXor({C.mkAnd(X, Y), C.mkAnd(Y, A), C.mkAnd(A, B)});
  Check(C.mkMul(S, S), S, 27);
  Check(C.mkMul(V, V), V, 74);
  auto Pair = C.mkXor(C.mkAnd(X, C.mkNot(Y)), C.mkAnd(A, C.mkNot(B)));
  auto Direct = C.mkAdd(C.mkMul({X, X, C.mkNot(Y)}), C.mkMul(A, C.mkNot(B)));
  for (unsigned Limit = 67; Limit <= 72; ++Limit)
    Check(Direct, Pair, Limit);
  llvm::SmallVector<SymRef, 64> Many(60, X);
  Many.push_back(C.mkNot(Y));
  Check(C.mkAdd(C.mkMul(Many), C.mkMul(A, C.mkNot(B))), Pair, 128);
  Many.assign(22, X);
  Many.push_back(C.mkNot(C.mkOr(Y, A)));
  auto L = C.mkMul(Many);
  Many.back() = C.mkAnd(C.mkNot(Y), C.mkNot(A));
  Check(C.mkAdd({L, C.mkMul(Many), V}), V, 128);
  auto Mux = C.mkAdd(C.mkMul({S, A, A}), C.mkShl(B, A));
  Check(Mux, C.mkXor(B, C.mkAnd(A, C.mkXor(S, B))), 128);
}

TEST(SymMBAHigherProduct, ReusesOnlyTheDirectedShiftsOfThisOneBitRow) {
  SymContext C;
  auto A = C.mkVar("a", 1), B = C.mkVar("b", 1);
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
  // Intern both directions even for the shift-free input. A node in the
  // context is not a license to introduce an overshift into this row.
  const std::array<SymRef, 3> First{SymRef{}, C.mkShl(X, Y), C.mkLShr(X, Y)};
  const std::array<SymRef, 3> Second{SymRef{}, C.mkShl(A, B), C.mkLShr(A, B)};
  for (auto L : First)
    for (auto R : Second) {
      auto Left = L ? C.mkMul(X, L) : C.mkMul({X, X, C.mkNot(Y)});
      auto Right = R ? R : C.mkMul(A, C.mkNot(B));
      auto In = C.mkAdd(Left, Right);
      auto Bound = C.mkXor(L ? L : C.mkAnd(X, C.mkNot(Y)),
                           R ? R : C.mkAnd(A, C.mkNot(B)));
      SCOPED_TRACE(C.toString(In));
      for (size_t Cap : {67u, 68u, 69u, 70u, 71u, 72u, 128u}) {
        SCOPED_TRACE(Cap);
        MBAOptions O;
        O.VerifySamples = 0;
        O.MaxWork = Cap;
        auto Out = simplifyMBADeep(C, In, O);
        EXPECT_LT(Out.Work, Cap);
        EXPECT_LE(Out.SizeAfter, C.readabilityCost(Bound));

        // At i1, << and >> have identical truth tables. Check the supplied
        // operands and opcode by identity, not just the printed direction.
        bool SawL = false, SawR = false;
        llvm::SmallVector<SymRef, 16> Stack{Out.Expr};
        while (!Stack.empty()) {
          auto V = Stack.pop_back_val();
          if (C.op(V) == SymOp::Shl || C.op(V) == SymOp::LShr) {
            EXPECT_TRUE(V == L || V == R);
            SawL |= V == L;
            SawR |= V == R;
          }
          auto Ops = C.operands(V);
          Stack.append(Ops.begin(), Ops.end());
        }
        EXPECT_EQ(SawL, bool(L));
        EXPECT_EQ(SawR, bool(R));
        SymEvalPlan Plan(C, Out.Expr);
        for (unsigned I = 0; I < 16; ++I) {
          const uint64_t V[] = {I & 1u, (I >> 1) & 1u, (I >> 2) & 1u,
                                (I >> 3) & 1u};
          const auto Expected = (V[0] & ~V[1]) ^ (V[2] & ~V[3]);
          ASSERT_EQ(Plan.evalU64(V), Expected);
        }
      }
    }
}

TEST(SymMBAHigherProduct, ShiftReadingsUseExistingBitsAndReserveTheRecipe) {
  SymContext C;
  auto A = C.mkVar("a", 1), B = C.mkVar("b", 1);
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 128;
  auto S = C.mkLShr(X, Y);
  auto L = C.mkAnd(A, S);
  auto Input = C.mkAdd(C.mkMul({A, S, B, B}), C.mkMul({A, S, C.mkNot(B)}));
  auto Goal = C.mkXor(C.mkAnd(Y, B), L);
  auto Other = C.mkAdd(Input, C.mkMul(Y, B));
  auto Direct = C.mkAdd(C.mkMul({X, X, C.mkNot(Y)}), C.mkMul(A, C.mkNot(B)));
  for (auto In : {Input, Other, Direct}) {
    auto R = simplifyMBADeep(C, In, O);
    auto Bound = In == Input ? C.readabilityCost(L) : C.readabilityCost(Goal);
    EXPECT_LE(R.SizeAfter, Bound);
    EXPECT_LT(R.Work, O.MaxWork);
    SymEvalPlan P(C, In), Q(C, R.Expr);
    for (unsigned I = 0; I < 16; ++I) {
      uint64_t V[] = {I & 1u, (I >> 1) & 1u, (I >> 2) & 1u, (I >> 3) & 1u};
      ASSERT_EQ(P.evalU64(V), Q.evalU64(V));
    }
  }
  llvm::SmallVector<SymRef, 40> Factors(36, X);
  Factors.append({A, B});
  auto Wide = C.mkMul(Factors);
  auto Status = detail::ProductFold::Partial;
  detail::WorkBudget Budget(128);
  auto Out = detail::foldPartitionPowers(C, Wide, O, Budget, Status);
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(C.mkAnd({X, A, B})));
  EXPECT_LE(Budget.used(), 128u);
}

TEST(SymMBAHigherProduct, QuotientsOnlyEqualOneBitCofactorColumns) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1), Z = C.mkVar("z", 1);
  auto D = C.mkVar("d", 1), E = C.mkVar("e", 1), F = C.mkVar("f", 1);
  auto G = C.mkXor(D, C.mkShl(E, F));
  MBAOptions O;
  O.MaxWork = 128;
  O.VerifySamples = 0;
  auto Check = [&](SymRef Input, SymRef Bound, MBAOptions Options) {
    SCOPED_TRACE(C.toString(Input));
    const auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_LE(R.Work, Options.MaxWork);
    EXPECT_LE(R.SizeAfter, C.readabilityCost(Bound));
    SymEvalPlan Before(C, Input), After(C, R.Expr);
    for (unsigned I = 0; I < 64; ++I) {
      uint64_t V[] = {I & 1u,        (I >> 1) & 1u, (I >> 2) & 1u,
                      (I >> 3) & 1u, (I >> 4) & 1u, (I >> 5) & 1u};
      ASSERT_EQ(Before.evalU64(V), After.evalU64(V));
    }
  };
  for (auto S : {C.mkAnd(Y, Z), C.mkXor(Y, Z), C.mkOr(Y, Z), C.mkLShr(Y, Z),
                 C.mkLShr(Z, Y)}) {
    // X ^ S ^ (D & X) keeps D but discards both E and F.
    auto P = C.mkAdd(X, S);
    auto Input =
        C.mkAdd({C.mkMul(P, G), C.mkMul(P, C.mkNot(G)), C.mkAnd(D, X)});
    auto Bound = C.mkXor(C.mkAnd(X, C.mkNot(D)), S);
    Check(Input, Bound, O);
    auto Near = C.mkAdd(Input, C.mkMul({X, D, Y}));
    Check(Near, Near, O);
    auto Small = O;
    Small.MaxWork = 32;
    Check(Input, Input, Small);
    Small = O;
    Small.MaxTableBytes = 0;
    Check(Input, Input, Small);
  }
}

TEST(SymMBAHigherProduct, DistinctShiftCoordinatesRejectAOneProductReading) {
  for (unsigned W : {3u, 5u, 9u, 32u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto A = C.mkOr(C.mkOne(W), C.mkAdd(X, Y));
    auto B = C.mkOr(X, C.mkNot(Y));
    auto R = C.mkLShr(X, Y);
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    for (auto L : {C.mkAShr(C.mkNot(X), Y), C.mkLShr(C.mkNot(X), Y)}) {
      SCOPED_TRACE(W);
      auto Input = C.mkAdd(C.mkMul(A, L), C.mkMul(B, R));
      auto Reduced = simplifyMBADeep(C, Input, Opts);
      EXPECT_LT(Reduced.Work, Opts.MaxWork);
      EXPECT_NE(Reduced.Outcome, MBAOutcome::BudgetExhausted);
      SymEvalPlan Before(C, Input), After(C, Reduced.Expr);
      for (unsigned I = 0; I < 8; ++I)
        for (unsigned J : {0u, 1u, 2u, W - 1, W, W + 1}) {
          uint64_t In[] = {I, J};
          EXPECT_EQ(Before.evalU64(In), After.evalU64(In));
        }
    }
    // The two factors can still share a shift or share the gate.
    auto Q = C.mkLShr(C.mkNot(X), Y);
    for (auto E : {C.mkAdd(C.mkMul(A, R), C.mkMul(B, R)),
                   C.mkAdd(C.mkMul(A, R), C.mkMul(A, Q))}) {
      auto Full = simplifyMBADeep(C, E);
      EXPECT_LT(Full.SizeAfter, Full.SizeBefore);
    }
  }
}

TEST(SymMBAHigherProduct, IndependentOrLeavesMeetTheirBudgetedBounds) {
  for (unsigned W : {3u, 5u, 9u, 64u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Sum = C.mkOr(C.mkOne(W), C.mkAdd(X, Y));
    for (auto E : {C.mkOr(X, C.mkNot(Y)), C.mkOr(Y, C.mkNot(X)), Sum}) {
      MBAOptions Options;
      Options.VerifySamples = 0;
      if (E == Sum && W > 64) {
        EXPECT_FALSE(detail::isMinimalLeafExpression(C, E, Options));
        continue;
      }
      EXPECT_TRUE(detail::isMinimalLeafExpression(C, E, Options));
      Options.MaxWork = C.dagSize(E);
      const auto One = simplifyMBA(C, E, Options);
      EXPECT_EQ(One.Expr, E);
      EXPECT_EQ(One.Outcome, MBAOutcome::AlreadyShortest);
      EXPECT_EQ(One.Work, Options.MaxWork);
      --Options.MaxWork;
      EXPECT_EQ(simplifyMBA(C, E, Options).Outcome,
                MBAOutcome::BudgetExhausted);
      Options.MaxWork = 32;
      const auto Deep = simplifyMBADeep(C, E, Options);
      EXPECT_EQ(Deep.Expr, E);
      EXPECT_EQ(Deep.Outcome, MBAOutcome::AlreadyShortest);
      EXPECT_LT(Deep.Work, Options.MaxWork);
      Options.MaxAtoms = 1;
      EXPECT_FALSE(detail::isMinimalLeafExpression(C, E, Options));
      Options.MaxAtoms = 2;
      Options.MaxTableBytes = 0;
      EXPECT_FALSE(detail::isMinimalLeafExpression(C, E, Options));
    }
  }
}

TEST(SymMBAHigherProduct, OrLeafNeighborsKeepTheirFullSearch) {
  for (unsigned W : {2u, 5u, 32u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), One = C.mkOne(W);
    if (W == 2) {
      EXPECT_FALSE(
          detail::isMinimalLeafExpression(C, C.mkOr(X, C.mkNot(Y)), {}));
      EXPECT_FALSE(
          detail::isMinimalLeafExpression(C, C.mkOr(One, C.mkAdd(X, Y)), {}));
      continue;
    }
    auto Both = C.mkAnd(X, Y);
    auto Covered = C.mkOr(X, C.mkNot(Both));
    auto Masked = C.mkOr(One, C.mkAdd(Both, C.mkXor(X, Y)));
    for (auto Input : {Covered, Masked}) {
      EXPECT_FALSE(detail::isMinimalLeafExpression(C, Input, {}));
      auto Expected = Input == Covered ? C.mkOnes(W) : C.mkOr({One, X, Y});
      ASSERT_NE(Input, Expected);
      auto Result = simplifyMBADeep(C, Input);
      EXPECT_EQ(Result.Expr, Expected);
      EXPECT_LT(Result.SizeAfter, Result.SizeBefore);
    }
  }
}

TEST(SymMBAHigherProduct, IndependentGateProductHasOnlyOneFactorPair) {
  for (unsigned W : {2u, 7u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Gate = C.mkOr(X, Y);
    auto A = C.mkVar("a", W);
    std::array<SymRef, 3> Vars{X, Y, A};
    std::array<uint32_t, 3> Ids{C.varId(X), C.varId(Y), C.varId(A)};
    MBAOptions Options;
    Options.MaxWork = 128;
    for (auto F :
         {Gate, C.mkAnd(X, Y), C.mkOr(C.mkNot(X), Y), C.mkAnd(X, C.mkNot(Y))}) {
      auto Body = C.mkMul(A, F);
      detail::WorkBudget Small(16);
      auto R = detail::solvePolynomial(C, Body, Ids, Vars, Options, Small);
      ASSERT_TRUE(R);
      EXPECT_EQ(*R, Body);
      EXPECT_FALSE(Small.exhausted());
      ASSERT_GT(Small.used(), 0u);
      EXPECT_LT(Small.used(), 16u);

      detail::WorkBudget Tight(Small.used() - 1);
      EXPECT_FALSE(detail::solvePolynomial(C, Body, Ids, Vars, Options, Tight));
      Options.MaxSynthesisAtoms = 2;
      detail::WorkBudget Narrow(65536);
      EXPECT_FALSE(
          detail::solvePolynomial(C, Body, Ids, Vars, Options, Narrow));
      Options.MaxSynthesisAtoms = 3;
    }
  }
}

TEST(SymMBAHigherProduct, CompositeGatesAndProductSumsStillCompete) {
  SymContext C;
  auto A = C.mkVar("a", 4), X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  std::array<SymRef, 3> Vars{A, X, Y};
  std::array<uint32_t, 3> Ids{C.varId(A), C.varId(X), C.varId(Y)};
  auto Join = C.mkOr(X, Y);
  auto Composite = C.mkMul(A, C.mkAnd(Join, C.mkOr(X, C.mkNot(Y))));
  auto Sum = C.mkAdd(C.mkMul(A, X), C.mkMul(A, C.mkAnd(C.mkNot(X), Y)));
  auto AX = C.mkMul(A, X);
  ASSERT_NE(Composite, AX);
  MBAOptions Options;
  for (auto E : {Composite, Sum}) {
    detail::WorkBudget Full(65536);
    auto R = detail::solvePolynomial(C, E, Ids, Vars, Options, Full);
    ASSERT_TRUE(R);
    EXPECT_EQ(*R, E == Composite ? AX : C.mkMul(A, Join));
    EXPECT_FALSE(Full.exhausted());
  }
}

TEST(SymMBAHigherProduct, BooleanProductsNeedNoUnusedAffineTemplates) {
  for (unsigned W : {3u, 64u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Z = C.mkVar("z", W);
    auto Gate = C.mkOr(C.mkOne(W), C.mkAdd(X, Y));
    auto A = C.mkMul(C.mkAShr(Z, Y), Gate);
    auto B = C.mkMul(C.mkLShr(Z, X), C.mkAnd(X, C.mkNot(Y)));
    for (auto Input : {A, C.mkAdd(A, B)}) {
      detail::WorkBudget Budget(32);
      auto Reading = detail::abstractToMBA(C, Input, true, &Budget);
      ASSERT_TRUE(Reading);
      EXPECT_EQ(Reading->Body, Reading->IndependentBody);
      EXPECT_EQ(C.substitute(Reading->Body, Reading->Hidden), Input);
      EXPECT_FALSE(Budget.exhausted());
      EXPECT_EQ(Budget.IncompleteAbstractions, 0u);
      ASSERT_GT(Budget.used(), 0u);
      EXPECT_LT(Budget.used(), 32u);

      detail::WorkBudget Tight(Budget.used() - 1);
      auto Limited = detail::abstractToMBA(C, Input, true, &Tight);
      ASSERT_TRUE(Limited);
      EXPECT_TRUE(Tight.exhausted());
      EXPECT_EQ(Limited->Body, Reading->IndependentBody);
      EXPECT_GT(Tight.IncompleteAbstractions, 0u);
    }
  }
}

TEST(SymMBAHigherProduct, ArithmeticConsumersKeepTheirAffineAliases) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3), Z = C.mkVar("z", 3);
  // A bare variable is an arithmetic summand. A product can also be
  // the pivot if the hidden sum contains the whole product as a base.
  for (auto Pivot : {X, C.mkMul(X, Y)}) {
    auto Hidden = C.mkAdd(Pivot, C.mkOne(3));
    auto Input = C.mkAdd(Pivot, C.mkMul(Y, C.mkAnd(Z, Hidden)));
    detail::WorkBudget Budget(MBAOptions::UnlimitedWork);
    auto Reading = detail::abstractToMBA(C, Input, true, &Budget);
    ASSERT_TRUE(Reading);
    ASSERT_NE(Reading->Body, Reading->IndependentBody);
    SymEvalPlan Restored(C, C.substitute(Reading->Body, Reading->Hidden));
    for (uint64_t A = 0; A < 8; ++A)
      for (uint64_t B = 0; B < 8; ++B)
        for (uint64_t D = 0; D < 8; ++D) {
          const auto P = Pivot == X ? A : A * B;
          EXPECT_EQ(Restored.evalU64({A, B, D}), (P + B * (D & (P + 1))) & 7);
        }
  }
}

TEST(SymMBAHigherProduct, RetainsShorterOneBitShiftReadings) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1), Z = C.mkVar("z", 1);
  auto Shift = C.mkLShr(X, Y);
  auto A = C.mkMul(Z, C.mkNot(C.mkOr(X, Y)));
  auto B = C.mkMul(Z, C.mkAnd(C.mkNot(X), C.mkNot(Y)));
  MBAOptions O;
  O.MaxWork = 128;
  O.VerifySamples = 0;
  auto Pair = C.mkAdd(C.mkMul(Shift, Z), C.mkMul(Shift, C.mkNot(Z)));
  EXPECT_EQ(simplifyMBADeep(C, Pair, O).Expr, Shift);
  for (auto V : {Shift, C.mkXor(Shift, Z), C.mkLShr(X, C.mkXor(Y, Z))}) {
    auto In = C.mkAdd({V, A, B});
    auto R = simplifyMBADeep(C, In, O);
    EXPECT_LT(R.Work, O.MaxWork);
    EXPECT_EQ(R.Expr, V);
  }
}

TEST(SymMBAHigherProduct, DropsOnlyProvenDeadOneBitSelectors) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1), Z = C.mkVar("z", 1);
  auto A = C.mkVar("a", 1), B = C.mkVar("b", 1), D = C.mkVar("d", 1);
  auto Split = [&](SymRef Word, SymRef Gate) {
    return C.mkAdd(C.mkAnd(Word, Gate), C.mkAnd(Word, C.mkNot(Gate)));
  };
  auto S = C.mkAdd(X, C.mkNot(C.mkOr(X, C.mkNot(Z))));
  auto V = Split(Y, A);
  auto M = Split(X, B), N = Split(Z, D);
  auto Short = C.mkMul({X, Y, Z});
  auto Six = C.mkMul({M, V, N});
  auto Live = C.mkMul({M, V, C.mkAnd(Z, D)});
  auto Check = [&](SymRef In, SymRef Bound) {
    SCOPED_TRACE(C.toString(In));
    MBAOptions O;
    O.VerifySamples = 0;
    O.MaxWork = 128;
    const auto R = simplifyMBADeep(C, In, O);
    EXPECT_LE(R.Work, O.MaxWork);
    EXPECT_LE(R.SizeAfter, C.readabilityCost(Bound));
    SymEvalPlan Before(C, In), After(C, R.Expr);
    for (unsigned I = 0; I < 64; ++I) {
      uint64_t Inputs[] = {I & 1u,        (I >> 1) & 1u, (I >> 2) & 1u,
                           (I >> 3) & 1u, (I >> 4) & 1u, (I >> 5) & 1u};
      ASSERT_EQ(Before.evalU64(Inputs), After.evalU64(Inputs));
    }
  };
  Check(C.mkMul(S, V), C.mkMul(Y, C.mkOr(X, Z)));
  Check(Six, Short);
  Check(Live, Live);
}

TEST(SymMBAHigherProduct, FlatUnitPairsNeedNoArithmeticTable) {
  for (unsigned W : {6u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto P = C.mkMul(C.mkLShr(X, Y), C.mkOr(X, C.mkNot(Y)));
    auto Q = C.mkMul(C.mkAShr(Y, X), C.mkOr(C.mkAdd(X, Y), C.mkOne(W)));
    auto Input = C.mkAdd(P, Q);
    MBAOptions Opts;
    Opts.MaxTableBytes = 1;
    for (bool Expand : {false, true}) {
      detail::WorkBudget Budget(32);
      detail::SolveReport Report;
      EXPECT_EQ(detail::solveArithmetic(C, Input, Opts, Budget, Report, Expand),
                Input);
      EXPECT_EQ(Report.Outcome, MBAOutcome::NotApplicable);
      EXPECT_FALSE(Report.BudgetExhausted);
      ASSERT_GT(Budget.used(), 0u);
      EXPECT_LT(Budget.used(), 32u);
      detail::WorkBudget Tight(Budget.used() - 1);
      detail::SolveReport Refused;
      EXPECT_EQ(detail::solveArithmetic(C, Input, Opts, Tight, Refused, Expand),
                Input);
      EXPECT_TRUE(Refused.BudgetExhausted);
    }
  }
}

TEST(SymMBAHigherProduct, SharedAndHiddenFactorsStillNormalize) {
  SymContext C;
  auto X = C.mkVar("x", 8);
  auto Masked = C.mkAnd(X, C.mkConst(8, 0xf0));
  auto Joined = C.mkOr(C.mkOne(8), Masked);
  auto A = C.mkVar("a", 8), B = C.mkVar("b", 8);
  auto Common = C.mkMul(Masked, C.mkAdd(A, B));
  // All four raw factors differ in the second sum, but the literal OR
  // expands to 1 + Masked and exposes the same shared coordinate.
  for (auto Word : {Masked, Joined}) {
    auto Input = C.mkAdd(C.mkMul(Word, A), C.mkMul(Masked, B));
    auto Expected = Word == Masked ? Common : C.mkAdd(Common, A);
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    detail::WorkBudget Budget(65536);
    detail::SolveReport Report;
    EXPECT_EQ(detail::solveArithmetic(C, Input, Opts, Budget, Report),
              Expected);
    EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
    EXPECT_FALSE(Report.BudgetExhausted);
  }
}

TEST(SymMBAHigherProduct, PositiveOrArmsPreserveButDoNotIsolateAProduct) {
  for (unsigned W : {4u, 64u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W);
    auto D = C.mkVar("d", W), E = C.mkVar("e", W);
    std::array<SymRef, 4> Vars{A, B, D, E};
    std::array<uint32_t, 4> Ids{C.varId(A), C.varId(B), C.varId(D), C.varId(E)};
    MBAOptions Opts;
    Opts.MaxAtoms = Opts.MaxSynthesisAtoms = 4;
    Opts.VerifySamples = 0;
    auto P = C.mkMul(A, C.mkOr(D, E));
    auto Q = C.mkMul(B, C.mkOr(D, C.mkNot(E)));
    // The sum gives 2 and 1; the difference needs both isolated
    // products to give +1 and -1. No minterm tables are necessary.
    for (auto Root : {C.mkAdd(P, Q), C.mkSub(P, Q)}) {
      detail::WorkBudget Small(32);
      EXPECT_FALSE(detail::solvePolynomial(C, Root, Ids, Vars, Opts, Small));
      EXPECT_LT(Small.used(), 32u);
      EXPECT_FALSE(Small.exhausted());
    }

    // D*(A|B) - D*B really is one product. Clearing A while B is
    // still asserted cannot turn the OR off, in either ordering.
    for (auto Overlap : {A, B}) {
      auto Shared = C.mkSub(C.mkMul(D, C.mkOr(A, B)), C.mkMul(D, Overlap));
      detail::WorkBudget Full(65536);
      auto V = detail::solvePolynomial(C, Shared, Ids, Vars, Opts, Full);
      ASSERT_TRUE(V);
      SymEvalPlan Result(C, *V);
      auto M = llvm::APInt::getAllOnes(W).getZExtValue();
      std::array<uint64_t, 4> Inputs{0, 1, M >> 1, M};
      for (auto X : Inputs)
        for (auto Y : Inputs)
          for (auto Z : Inputs) {
            auto Expected = (X | Y) - (Overlap == A ? X : Y);
            ASSERT_EQ(Result.evalU64({X, Y, Z, 0}), (Expected * Z) & M);
          }
    }
  }
}

TEST(SymMBAHigherProduct, ReconstructsOneBitRowsWithoutAssumingAPartition) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
  auto A = C.mkAnd(X, Y), B = C.mkAnd(X, C.mkNot(Y));
  auto Check = [&](SymRef Input, SymRef Expected) {
    SCOPED_TRACE(C.toString(Input));
    for (size_t Limit : {size_t(128), MBAOptions{}.MaxWork}) {
      MBAOptions O;
      O.VerifySamples = 0;
      O.MaxWork = Limit;
      auto R = simplifyMBADeep(C, Input, O);
      EXPECT_TRUE(R.Changed);
      EXPECT_LT(R.Work, Limit);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected));
      SymEvalPlan Before(C, Input), After(C, R.Expr), Goal(C, Expected);
      for (unsigned I = 0; I < 4; ++I) {
        const uint64_t V[] = {I & 1u, I >> 1};
        ASSERT_EQ(Before.evalU64(V), Goal.evalU64(V));
        ASSERT_EQ(After.evalU64(V), Goal.evalU64(V));
      }
    }
  };
  auto AA = C.mkMul(A, A), BB = C.mkMul(B, B), AB = C.mkMul(A, B);
  Check(C.mkAdd({AA, BB, AB}), X);
  auto Left = C.mkMul({AA, AA, AA}), Right = C.mkMul({BB, BB, BB});
  auto Mixed = C.mkMul({AA, B});
  Check(C.mkAdd({Left, Right, Mixed, AB}), X);
  Check(C.mkAdd({Right, Mixed, AB}), B);
  // The same degrees on overlapping gates leave a real cross term.
  Check(C.mkAdd({AA, C.mkMul(X, X), C.mkMul(A, X)}), X);
  auto Parity = C.mkXor(X, Y);
  Check(C.mkMul(Parity, Parity), Parity);
  auto Top = C.mkAdd(C.mkNot(C.mkOr(X, Y)), C.mkMul(Parity, Parity));
  Check(Top, C.mkNot(A));
  Check(C.mkAdd(Top, C.mkAnd(C.mkNot(X), C.mkNot(Y))), Parity);
  auto T = C.mkMul(C.mkLShr(X, Y), C.mkOr(X, C.mkNot(Y)));
  Check(C.mkAdd(C.mkAShr(C.mkNot(X), Y), T), C.mkNot(A));
  Check(C.mkAdd(C.mkLShr(C.mkNot(X), Y), T), C.mkNot(Y));
}

TEST(SymMBAHigherProduct, RefusesUnfundedOneBitPowerReads) {
  SymContext C;
  auto X = C.mkVar("x", 1), Y = C.mkVar("y", 1);
  auto P = C.mkXor(X, Y);
  auto Input = C.mkMul(P, P);
  for (bool Tiny : {false, true}) {
    MBAOptions O;
    O.MaxWork = Tiny ? 1 : 128;
    if (!Tiny)
      O.MaxTableBytes = 1;
    detail::WorkBudget Budget(O.MaxWork);
    auto Status = detail::ProductFold::Partial;
    EXPECT_EQ(detail::foldPartitionPowers(C, Input, O, Budget, Status), Input);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
    EXPECT_LE(Budget.used(), O.MaxWork);
  }
}

TEST(SymMBAHigherProduct, RecoversPartitionsThroughTwelveFactorsAndWideWords) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u})
    for (unsigned Degree : {4u, 5u, 6u, 8u, 12u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Degree);
      SymContext C;
      auto [Input, Expected] = partitioned(C, Width, Degree, 4);
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Options.MaxWork);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected)) << C.toString(R.Expr);
      std::mt19937_64 Random(0x48494748);
      for (unsigned Sample = 0; Sample != 128; ++Sample) {
        llvm::SmallVector<llvm::APInt, 5> Values;
        for (unsigned I = 0; I != 5; ++I) {
          llvm::APInt Value(Width, 0);
          for (unsigned Bit = 0; Bit < Width; Bit += 64)
            Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
          Values.push_back(Value);
        }
        auto Want = oracle(Values, Degree, 37);
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(R.Expr, Values), Want);
      }
    }
}

TEST(SymMBAHigherProduct, SharesProvedQuotientsAcrossSixtyFourProducts) {
  for (unsigned Scale : {1u, 37u, 182u, 0x80000000u}) {
    SymContext C;
    auto [Input, Expected] = partitioned(C, 32, 8, 6, Scale);
    MBAOptions Options;
    Options.MaxWork = 65536;
    Options.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    EXPECT_LT(R.Work, Options.MaxWork);
    EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected));
  }
}

TEST(SymMBAHigherProduct, DistinctNonzeroCornersRejectOnlyOneQuadraticProduct) {
  for (unsigned W : {4u, 64u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W);
    auto D = C.mkVar("d", W), E = C.mkVar("e", W);
    std::array<SymRef, 4> Vars{A, B, D, E};
    std::array<uint32_t, 4> Ids{C.varId(A), C.varId(B), C.varId(D), C.varId(E)};
    MBAOptions Opts;
    Opts.MaxAtoms = Opts.MaxSynthesisAtoms = 4;
    Opts.VerifySamples = 0;
    auto P = C.mkMul(A, B);
    // The first two rows disagree at a corner even if their
    // coefficients sum to zero. The third has nested supports.
    for (auto Other :
         {C.mkMul(D, E), C.mkNeg(C.mkMul(D, E)), C.mkMul(C.mkAnd(A, B), D)}) {
      detail::WorkBudget Small(32);
      EXPECT_FALSE(detail::solvePolynomial(C, C.mkAdd(P, Other), Ids, Vars,
                                           Opts, Small));
      EXPECT_LT(Small.used(), 32u);
      EXPECT_FALSE(Small.exhausted());
    }
    // Shared factors still have an arithmetic reading outside this
    // single-product search. Equal and opposite nested supports can
    // also have a genuine one-product reading.
    auto Shared = C.mkAdd(P, C.mkMul(A, D));
    auto Partition =
        C.mkAdd(C.mkMul(C.mkAnd(A, B), C.mkOr(A, B)),
                C.mkMul(C.mkAnd(A, C.mkNot(B)), C.mkAnd(C.mkNot(A), B)));
    auto Product = simplifyMBADeep(C, Shared, Opts);
    EXPECT_EQ(Product.Expr, C.mkMul(A, C.mkAdd(B, D)));
    auto Nested = C.mkAdd(P, C.mkNeg(C.mkMul(A, C.mkAnd(B, D))));
    for (auto Root : {Nested, Partition}) {
      SCOPED_TRACE(C.toString(Root));
      detail::WorkBudget Budget(65536);
      auto V = detail::solvePolynomial(C, Root, Ids, Vars, Opts, Budget);
      ASSERT_TRUE(V);
      EXPECT_EQ(*V, Root == Nested ? C.mkMul(A, C.mkAnd(B, C.mkNot(D))) : P);
    }
    // Incomparable supports at the sign weight yield only
    // one nonzero value, even though their sum vanishes.
    auto H = C.mkConst(llvm::APInt::getSignMask(W));
    auto Pair = C.mkAdd(C.mkMul({H, A, B}), C.mkMul({H, A, D}));
    detail::WorkBudget Full(65536);
    auto Single = detail::solvePolynomial(C, Pair, Ids, Vars, Opts, Full);
    ASSERT_TRUE(Single);
    SymEvalPlan Plan(C, *Single);
    for (unsigned I = 0; I < 8; ++I) {
      uint64_t X = I & 1, Y = (I >> 1) & 1, Z = (I >> 2) & 1;
      EXPECT_EQ(Plan.evalU64({X, Y, Z, 0}), (X * (Y ^ Z)) << (W - 1));
    }
  }
}

// Expand each free slot as a choice of A or B, independently of any
// coefficient recurrence. Index i denotes the exponent of B.
auto powerRow(unsigned Degree, const llvm::APInt &Scale, unsigned FixedA = 0,
              unsigned FixedB = 0) {
  llvm::SmallVector<llvm::APInt, 9> Row(Degree + 1,
                                        llvm::APInt(Scale.getBitWidth(), 0));
  const unsigned Choices = 1u << (Degree - FixedA - FixedB);
  for (unsigned I = 0; I != Choices; ++I)
    Row[FixedB + std::popcount(I)] += Scale;
  return Row;
}

SymRef expandedPower(SymContext &C, SymRef A, SymRef B,
                     llvm::ArrayRef<llvm::APInt> Row) {
  llvm::SmallVector<SymRef, 9> Terms;
  for (size_t I = 0; I != Row.size(); ++I) {
    if (Row[I].isZero())
      continue;
    llvm::SmallVector<SymRef, 9> Factors{C.mkConst(Row[I])};
    Factors.append(Row.size() - 1 - I, A);
    Factors.append(I, B);
    Terms.push_back(C.mkMul(Factors));
  }
  return C.mkAdd(Terms);
}

TEST(SymMBAHigherProduct, RecoversWeightedPartitionPowersAndInnerRows) {
  for (unsigned Width : {16u, 64u, 65u, 257u})
    for (unsigned Degree = 3; Degree <= 8; ++Degree) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Degree);
      SymContext C;
      auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
      auto Z = C.mkVar("z", Width), U = C.mkVar("u", Width);
      auto V = C.mkVar("v", Width), T = C.mkVar("t", Width);
      auto S = C.mkXor(C.mkOr(X, Y), Z);
      auto Mask = C.mkXor(C.mkAnd(U, V), T);
      auto A = C.mkAnd(S, Mask), B = C.mkAnd(S, C.mkNot(Mask));
      MBAOptions Options;
      Options.VerifySamples = 0;
      Options.MaxWork = 128;
      // A and B are disjoint and A+B=S. The compact expression provides
      // an exact word-level oracle, including the two outer factors.
      auto Term = [&](const llvm::APInt &K, unsigned NA, unsigned NB,
                      unsigned Remove = 0) {
        llvm::SmallVector<SymRef, 9> Factors{C.mkConst(K)};
        Factors.append(NA, A);
        Factors.append(NB, B);
        Factors.append(Degree - NA - NB - Remove, S);
        return C.mkMul(Factors);
      };
      auto Check = [&](llvm::ArrayRef<llvm::APInt> Row, SymRef Expected) {
        auto Input = expandedPower(C, A, B, Row);
        auto R = simplifyMBADeep(C, Input, Options);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
        EXPECT_LT(R.Work, Options.MaxWork);
        EXPECT_LT(R.SizeAfter, R.SizeBefore);
        EXPECT_EQ(R.Expr, Expected) << C.toString(Input);
      };
      const auto Top = llvm::APInt::getSignMask(Width);
      const auto Odd = Top | 3;
      const llvm::APInt One(Width, 1), Even(Width, 6);
      for (const auto &K : {One, Odd, Even}) {
        Check(powerRow(Degree, K), Term(K, 0, 0));
        Check(powerRow(Degree, K, 1), Term(K, 1, 0));
        Check(powerRow(Degree, K, 1, 1), Term(K, 1, 1));
      }
      // With three low bits live, odd squares equal one modulo eight.
      // Retain at least three factors to also cover even words.
      const auto K = Top.lshr(2);
      const unsigned Remove = (Degree - 3) / 2 * 2;
      Check(powerRow(Degree, K), Term(K, 0, 0, Remove));
      Check(powerRow(Degree, K, 1), Term(K, 1, 0, Remove));
      Check(powerRow(Degree, K, 1, 1), Term(K, 1, 1, Remove));
      // A top-bit scale sees parity only; the mixed product is even.
      Check(powerRow(Degree, Top), C.mkMul(C.mkConst(Top), S));
      Check(powerRow(Degree, Top, 1, 1), C.mkZero(Width));

      const auto Full = powerRow(Degree, Odd);
      auto Sum = powerRow(Degree, Even, 1, 1);
      for (unsigned I = 0; I <= Degree; ++I)
        Sum[I] += Full[I];
      auto Base = Term(Odd, 0, 0);
      llvm::SmallVector<SymRef, 8> Combined(Degree - 2, S);
      Combined.push_back(C.mkAdd(C.mkMul({C.mkConst(Odd), S, S}),
                                 C.mkMul({C.mkConst(Even), A, B})));
      Check(Sum, C.mkMul(Combined));
      auto Perturb = [&](unsigned I, const llvm::APInt &Delta) {
        auto Row = Full;
        Row[I] += Delta;
        Check(Row, C.mkAdd(Base, Term(Delta, Degree - I, I)));
      };
      Perturb(0, One);
      Perturb(Degree / 2, llvm::APInt::getOneBitSet(Width, Width / 2));
      Perturb(Degree / 2, -Full[Degree / 2]);
      // At least floor(d/2) low bits of the central product vanish.
      // With one less shift, A=1 and B=2 leave the sign bit live.
      const auto Mid = Degree / 2;
      auto Hidden = Full;
      Hidden[Mid] += Top.lshr(Mid - 1);
      Check(Hidden, Base);
      Perturb(Mid, Top.lshr(Mid));
    }
}

TEST(SymMBAHigherProduct, OverlapsAndMissingTermsPreserveResiduals) {
  for (bool Disjoint : {false, true}) {
    SymContext C;
    auto X = C.mkVar("x", 4), M = C.mkVar("m", 4), N = C.mkVar("n", 4);
    auto A = C.mkAnd(X, M), B = C.mkAnd(X, Disjoint ? C.mkNot(M) : N);
    auto Row = powerRow(5, llvm::APInt(4, 1));
    if (Disjoint) {
      // An absent term and an implicit unit coefficient are different.
      Row[2] = 0;
      Row[3] = 1;
    }
    auto Input = expandedPower(C, A, B, Row);
    SymEvalPlan Before(C, Input);
    auto Fifth = [](uint64_t K) { return K * K * K * K * K; };
    for (size_t Work : {1u, 128u}) {
      MBAOptions Options;
      Options.VerifySamples = 0;
      Options.MaxWork = Work;
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_LE(R.Work, Work);
      SymEvalPlan After(C, R.Expr);
      bool Distinct = false;
      for (unsigned I = 0; I != 4096; ++I) {
        std::array<uint64_t, 3> V{I & 15u, (I >> 4) & 15u, I >> 8};
        auto L = V[0] & V[1], H = V[0] & (Disjoint ? ~V[1] : V[2]);
        auto Want = Fifth(L + H);
        if (Disjoint)
          Want -= (10 * L + 9 * H) * L * L * H * H;
        Distinct |= ((Want ^ Fifth(V[0])) & 15) != 0;
        EXPECT_EQ(Before.evalU64(V), Want & 15);
        EXPECT_EQ(After.evalU64(V), Want & 15);
      }
      EXPECT_TRUE(Distinct);
    }
  }
}

TEST(SymMBAHigherProduct, ImplicitUnitPreservesTheFirstFactor) {
  // The endpoint scales agree at the seven low bits observed by A*B,
  // but only one product has an explicit coefficient to remove.
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8);
  auto S = C.mkXor(X, Z);
  auto A = C.mkAnd(S, Y);
  auto B = C.mkAnd(S, C.mkNot(Y));
  for (bool Reverse : {false, true}) {
    std::array<llvm::APInt, 9> Row;
    Row.fill(llvm::APInt(8, 0));
    Row[1] = Reverse ? 1 : 129;
    Row[7] = Reverse ? 129 : 1;
    auto Input = expandedPower(C, A, B, Row);
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = 128;
    auto R = simplifyMBADeep(C, Input, Opts);
    SymEvalPlan Before(C, Input), After(C, R.Expr);
    for (unsigned I = 0; I < 65536; ++I) {
      std::array<uint64_t, 3> V{I & 255u, I >> 8, 0};
      ASSERT_EQ(After.evalU64(V), Before.evalU64(V)) << C.toString(R.Expr);
    }
  }
}

TEST(SymMBAHigherProduct, AlternatingPowerScalesAndUnseenEndpointCorrections) {
  MBAOptions Options;
  Options.VerifySamples = 0;
  Options.MaxWork = 128;

  for (unsigned Width : {513u, 1025u, 2049u, 4097u, 16385u, 16387u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto S = C.mkXor(C.mkVar("x", Width), C.mkVar("y", Width));
    auto M = C.mkVar("m", Width);
    auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
    auto Eighth = [&](const llvm::APInt &K, SymRef X) {
      llvm::SmallVector<SymRef, 9> Factors{C.mkConst(K)};
      Factors.append(8, X);
      return C.mkMul(Factors);
    };
    auto Recover = [&](llvm::ArrayRef<llvm::APInt> Row) {
      auto Input = expandedPower(C, A, B, Row);
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Options.MaxWork);
      EXPECT_LT(R.SizeAfter, R.SizeBefore);
      return R.Expr;
    };

    // A+B=S, so an unmodified row must retain exactly the original scale.
    llvm::APInt Alternating(Width, 0);
    for (unsigned I = 0; I < Width; I += 2)
      Alternating.setBit(I);
    auto Whole = Recover(powerRow(8, Alternating));
    EXPECT_EQ(Whole, Eighth(Alternating, S));

    // Change phase up to, but not including, the sign bit. The last two
    // widths put the change at bits 8191 and 8192. Both stretches span
    // many full limbs and exercise both alignments of the repeated pair.
    const unsigned Seam = Width / 2 - 1;
    const auto Phased =
        Alternating ^ llvm::APInt::getBitsSet(Width, Seam, Width - 1);
    const llvm::APInt Three(Width, 3);
    for (const auto &Delta : {Phased, ~Phased}) {
      SCOPED_TRACE(Delta.isNegative());
      auto Row = powerRow(8, Three);
      Row[0] += Delta;
      // Only the coefficient of A^8 changed. Recovering Delta requires
      // reconstructing a new full-width literal, not copying an input.
      for (const auto &K : Row)
        ASSERT_NE(K, Delta);
      auto Actual = Recover(Row);
      EXPECT_EQ(Actual, C.mkAdd(Eighth(Three, S), Eighth(Delta, A)));
    }
  }
}

TEST(SymMBAHigherProduct, UnpacksPowerCorrectionsAtTheLastPackedBit) {
  MBAOptions Options;
  Options.VerifySamples = 0;
  Options.MaxWork = 128;
  for (unsigned Width : {516u, 8452u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto A = C.mkAnd(X, Y), B = C.mkAnd(X, C.mkNot(Y));
    auto Check = [&](const llvm::APInt &M) {
      auto Row = powerRow(3, llvm::APInt(Width, 1));
      Row[1] = Row[2] = M;
      auto Input = expandedPower(C, A, B, Row);
      auto R = simplifyMBADeep(C, Input, Options);
      // The two changed cells add (M-3)AB(A+B) to (A+B)^3.
      auto Delta = C.mkMul({C.mkConst(M - 3), A, B});
      EXPECT_EQ(R.Expr, C.mkMul(X, C.mkAdd(C.mkMul(X, X), Delta)));
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Options.MaxWork);
    };
    llvm::APInt U(Width, 0);
    for (unsigned I = 0; I < Width; I += 2)
      U.setBit(I);
    // Five windows occupy exactly 11 + 12 + 18 + 13 + 10 bits.
    for (unsigned Phase : {0u, 1u}) {
      SCOPED_TRACE(Phase);
      auto M = U.shl(Phase);
      M.flipBit(63);
      M.flipBit(131);
      M.flipBit(137);
      M.flipBit(Width == 516 ? 256 : 8192);
      Check(M);
    }
    if (Width == 8452) {
      // Only the carry-in pair reveals the transition to a zero block.
      auto M = U & llvm::APInt::getLowBitsSet(Width, 8192);
      M.flipBit(63);
      Check(M);
    }
  }
}

TEST(SymMBAHigherProduct, WideGroupingRespectsWorkAndStorageLimits) {
  SymContext C;
  auto X = C.mkVar("x", 8452), Y = C.mkVar("y", 8452);
  auto A = C.mkAnd(X, Y), B = C.mkAnd(X, C.mkNot(Y));
  auto Input = expandedPower(C, A, B, powerRow(3, llvm::APInt(8452, 1)));
  auto Refuse = [&](size_t Work, size_t Bytes) {
    MBAOptions Options;
    Options.VerifySamples = 0;
    Options.MaxWork = Work;
    Options.MaxTableBytes = Bytes;
    detail::WorkBudget Budget(Work);
    auto Status = detail::ProductFold::Partial;
    const auto Nodes = C.numNodes();
    EXPECT_EQ(detail::foldPartitionPowers(C, Input, Options, Budget, Status),
              Input);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
    EXPECT_EQ(C.numNodes(), Nodes);
  };
  Refuse(1, MBAOptions{}.MaxTableBytes);
  Refuse(128, 256);
}

TEST(SymMBAHigherProduct, PartitionFoldsStillReduceNestedSelfShifts) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4), Z = C.mkVar("z", 4);
  MBAOptions Options;
  Options.VerifySamples = 0;
  Options.MaxWork = 65536; // A finite budget permits early completion.
  auto Check = [&](SymRef Input, SymRef Dead, auto Oracle) {
    SCOPED_TRACE(C.toString(Input));
    // The only use of Dead is a logical self-shift. For every unsigned
    // value v, v < 2^v, so v >> v is zero, including overshifts.
    ASSERT_TRUE(C.containsVariable(Input, C.varId(Dead)));
    auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    EXPECT_LE(R.Work, Options.MaxWork);
    EXPECT_FALSE(C.containsVariable(R.Expr, C.varId(Dead)))
        << C.toString(R.Expr);
    SymEvalPlan Before(C, Input), After(C, R.Expr);
    for (unsigned I = 0; I < 4096; ++I) {
      std::array<uint64_t, 3> V{I & 15u, (I >> 4) & 15u, I >> 8};
      const auto Want = Oracle(V) & 15u;
      ASSERT_EQ(Before.evalU64(V), Want) << I;
      ASSERT_EQ(After.evalU64(V), Want) << I;
    }
  };

  auto Row = powerRow(3, llvm::APInt(4, 1));
  auto Shift = C.mkLShr(X, X);
  auto S = C.mkAdd(C.mkXor(Shift, Z), C.mkConst(4, 1));
  auto Full = expandedPower(C, C.mkAnd(S, Y), C.mkAnd(S, C.mkNot(Y)), Row);
  Check(Full, X, [](const auto &V) {
    const auto Word = V[2] + 1;
    return Word * Word * Word;
  });
  // Even without complementary masks, (A+B)^3 contains the same shift.
  auto Overlap = expandedPower(C, C.mkAnd(Shift, Y), C.mkAnd(Shift, Z), Row);
  Check(Overlap, X, [](const auto &) { return 0u; });

  // Replace 3AB^2 by AB*((z >> z) + k). At k=1 dropping the entire
  // remainder would be wrong even though the shift must disappear.
  auto A = C.mkAnd(X, Y), B = C.mkAnd(X, C.mkNot(Y));
  Row[2] = 0;
  auto Partial = expandedPower(C, A, B, Row);
  for (unsigned K : {0u, 1u}) {
    auto Tail = C.mkAdd(C.mkLShr(Z, Z), C.mkConst(4, K));
    auto Input = C.mkAdd(Partial, C.mkMul({A, B, Tail}));
    Check(Input, Z, [K](const auto &V) {
      const auto L = V[0] & V[1], H = V[0] & ~V[1];
      return L * L * L + 3 * L * L * H + H * H * H + K * L * H;
    });
  }
}

TEST(SymMBAHigherProduct, WeightedRowsKeepTheEndpointAndEveryInteriorCell) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto A = C.mkAnd(X, Y), B = C.mkAnd(X, C.mkNot(Y)), H = C.mkAnd(X, Z);
  MBAOptions Options;
  Options.VerifySamples = 0;
  Options.MaxWork = 128;
  auto Check = [&](SymRef Input, size_t Limit, bool Disjoint) {
    SCOPED_TRACE(C.toString(Input));
    auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    EXPECT_LE(R.Work, Options.MaxWork);
    EXPECT_LE(R.SizeAfter, Limit);
    // Expand the answer in the original two coordinates. Only A and B
    // partition X; A and H may both be odd. Freeze masks during substitution.
    auto Out = R.Expr;
    if (Disjoint)
      Out = C.substitute(
          Out, {{A.index(), A}, {B.index(), B}, {X.index(), C.mkAdd(A, B)}});
    detail::WorkBudget Proof(1u << 20);
    EXPECT_TRUE(detail::proveArithmeticIdentity(C, Input, Out, Proof));
  };

  llvm::APInt U(W, 0);
  for (unsigned I = 0; I < W; I += 2)
    U.setBit(I);
  // (P*A+Q*H)*(A+H)^7. The first interior cell cancels completely.
  const auto P = (~U) | 1, Q = U - 2;
  auto Linear = powerRow(8, P, 1);
  auto Right = powerRow(8, Q, 0, 1);
  for (unsigned I = 0; I <= 8; ++I)
    Linear[I] += Right[I];
  ASSERT_TRUE(Linear[1].isZero());
  auto S = C.mkAdd(A, H);
  auto Form = C.mkAdd(C.mkMul(C.mkConst(P), A), C.mkMul(C.mkConst(Q), H));
  auto Product = C.mkMul({Form, S, S, S, S, S, S, S});
  Check(expandedPower(C, A, H, Linear), C.readabilityCost(Product), false);
  // The last interior cell is observable at X=Y=Z=1.
  Linear[7].flipBit(W - 1);
  auto Near = expandedPower(C, A, H, Linear);
  Check(Near, C.readabilityCost(Near), false);

  // An inner layer hides which endpoint carries the correction.
  // A compact reading is X^6*(K*X^2 + D*A*B) - T*A^8.
  const auto Low = llvm::APInt::getLowBitsSet(W, 32);
  const auto K = U & Low, T = U ^ ~Low, D = llvm::APInt(W, 2) - Low;
  auto Row = powerRow(8, K);
  auto Inner = powerRow(8, D, 1, 1);
  for (unsigned I = 0; I <= 8; ++I)
    Row[I] += Inner[I];
  Row[0] -= T;
  auto Core =
      C.mkAdd(C.mkMul({C.mkConst(K), X, X}), C.mkMul({C.mkConst(D), A, B}));
  auto Corrected = C.mkAdd(C.mkMul({Core, X, X, X, X, X, X}),
                           C.mkMul({C.mkConst(-T), A, A, A, A, A, A, A, A}));
  Check(expandedPower(C, A, B, Row), C.readabilityCost(Corrected), true);

  // Start at the more expensive mask. Two equal cells give L*X*B^3;
  // the remaining quadratic can use X and A instead of B and A.
  auto L = ~Low, M = Low, N = ~U;
  L.flipBit(33);
  M.flipBit(29);
  N.flipBit(29);
  Check(expandedPower(C, B, A, {L, L, N, M, L}), 46, true);
}

TEST(SymMBAHigherProduct, PreservesTheFifthPairAfterASkippedPowerLayer) {
  constexpr unsigned W = 513;
  SymContext C;
  auto X = C.mkVar("x", W), M = C.mkVar("m", W);
  auto A = C.mkAnd(X, M), B = C.mkAnd(X, C.mkNot(M));

  // The outer layers are 31*S^8 - 280*AB*S^6. The sign bit makes
  // the endpoints distinct but vanishes in every inner coefficient.
  auto Row = powerRow(8, llvm::APInt(W, 31));
  auto Inner = powerRow(8, -llvm::APInt(W, 280), 1, 1);
  for (unsigned I = 0; I <= 8; ++I)
    Row[I] += Inner[I];
  Row[8].flipBit(W - 1);
  Row[2] = 1;
  Row[6] = 2;
  Row[3] = 3;
  Row[5] = 4;
  llvm::APInt Pattern(W, 0);
  for (unsigned I = 6; I < W; I += 2)
    Pattern.setBit(I);
  // Skipping both asymmetric pairs leaves Pattern + 3430 at the centre.
  // With nine guard bits the first incorrectly repeated bit is bit 15.
  auto Centre = C.mkConst(Pattern - Row[4]);
  Row[4] = Pattern;
  auto Input = expandedPower(C, A, B, Row);
  MBAOptions Options;
  Options.VerifySamples = 0;
  Options.MaxWork = 128;
  detail::WorkBudget Budget(Options.MaxWork);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldPartitionPowers(C, Input, Options, Budget, Status);
  ASSERT_NE(Out, Input);
  EXPECT_EQ(Status, detail::ProductFold::Complete);
  EXPECT_LE(Budget.used(), Options.MaxWork);

  // Full-width peeling exceeds this budget. Regrouping the original
  // monomials alone would never produce the corrected central literal.
  auto HasCentre = [&](auto &Self, SymRef V) -> bool {
    if (V == Centre)
      return true;
    for (auto Child : C.operands(V))
      if (Self(Self, Child))
        return true;
    return false;
  };
  EXPECT_TRUE(HasCentre(HasCentre, Out));

  // A=1,B=2 and the reverse expose that bit at bit 19 of the sum.
  for (unsigned Mask : {1u, 2u}) {
    llvm::APInt Want(W, 0);
    for (unsigned I = 0; I <= 8; ++I)
      Want += Row[I].shl(Mask == 1 ? I : 8 - I);
    EXPECT_EQ(C.eval(Out, {llvm::APInt(W, 3), llvm::APInt(W, Mask)}), Want);
  }
}

TEST(SymMBAHigherProduct, OptionalBasisIsPricedForBothBranches) {
  for (auto W : {65u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), M = C.mkVar("m", W);
    auto A = C.mkAnd(X, M), B = C.mkAnd(X, C.mkNot(M));
    llvm::SmallVector<llvm::APInt, 6> Row;
    for (unsigned K : {3u, 6u, 3u, 5u, 8u, 3u})
      Row.emplace_back(W, K);
    auto Input = expandedPower(C, A, B, Row);
    auto Fold = [&](size_t Units, size_t &Used) {
      MBAOptions Options;
      Options.VerifySamples = 0;
      detail::WorkBudget Budget(Units);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldPartitionPowers(C, Input, Options, Budget, Status);
      Used = Budget.used();
      EXPECT_LE(Used, Units);
      return Out;
    };
    // The first three coefficients are 3*(A+B)^2. The last three
    // have no such reduction. One unit short must not pay for just
    // the first change of basis because that side was visited first.
    size_t Full = 0, Base = 0, Replay = 0;
    auto Compact = Fold(128, Full);
    ASSERT_GT(Full, 1u);
    auto Split = Fold(Full - 1, Base);
    EXPECT_LT(Base, Full - 1);
    EXPECT_EQ(Fold(Base, Replay), Split);
    EXPECT_EQ(Fold(Full, Replay), Compact);
    EXPECT_LT(C.readabilityCost(Compact), C.readabilityCost(Split));
    EXPECT_LT(C.readabilityCost(Split), C.readabilityCost(Input));
  }
}

TEST(SymMBAHigherProduct, ChecksTheMixedResidualAtEveryPower) {
  // The free slots are expanded independently by powerRow. Use both
  // orientations, a missing column and two exterior factors. The wide
  // periodic coefficients also exercise compression across limb edges.
  for (unsigned W : {65u, 512u, 513u})
    for (unsigned N : {3u, 6u, 8u})
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(::testing::Message() << W << '/' << N << '/' << Reverse);
        SymContext C;
        auto X = C.mkVar("x", W), M = C.mkVar("m", W);
        auto A = C.mkAnd(X, M), B = C.mkAnd(X, C.mkNot(M));
        const auto P = Reverse ? B : A, Q = Reverse ? A : B;
        const unsigned Outer = N == 6 ? 1 : 0, D = N + 2 * Outer;
        llvm::APInt Pattern(W, 0);
        for (unsigned I = 0; I < W; I += 2)
          Pattern.setBit(I);
        const auto U = Outer ? llvm::APInt(W, 1) : Pattern + 3;
        const llvm::APInt V(W, 5);
        const auto T = Outer ? -(U * (N - 1) + V) : Pattern.shl(1) + 7;
        auto Row = powerRow(D, U, Outer + 1, Outer);
        auto Right = powerRow(D, V, Outer, Outer + 1);
        auto Mixed = powerRow(D, T, Outer + 1, Outer + 1);
        for (unsigned I = 0; I <= D; ++I)
          Row[I] += Right[I] + Mixed[I];
        if (Outer)
          ASSERT_TRUE(Row[Outer + 1].isZero());
        auto Input = expandedPower(C, P, Q, Row);

        // S^(n-2) * (S*(U*P+V*Q) + T*P*Q), with S=P+Q=X.
        auto Linear =
            C.mkAdd(C.mkMul(C.mkConst(U), P), C.mkMul(C.mkConst(V), Q));
        auto Core = C.mkAdd(C.mkMul(X, Linear), C.mkMul({C.mkConst(T), P, Q}));
        llvm::SmallVector<SymRef, 9> Parts(N - 2, X);
        Parts.append(Outer, P);
        Parts.append(Outer, Q);
        Parts.push_back(Core);
        auto Expected = C.mkMul(Parts);
        auto Check = [&](SymRef Root, size_t Units) {
          MBAOptions Options;
          Options.VerifySamples = 0;
          Options.MaxWork = Units;
          detail::WorkBudget Budget(Units);
          auto Status = detail::ProductFold::Partial;
          auto Out =
              detail::foldPartitionPowers(C, Root, Options, Budget, Status);
          EXPECT_LE(Budget.used(), Units);
          if (Out != Root) {
            auto Expanded = C.substitute(
                Out,
                {{A.index(), A}, {B.index(), B}, {X.index(), C.mkAdd(A, B)}});
            detail::WorkBudget Proof(1u << 20);
            EXPECT_TRUE(
                detail::proveArithmeticIdentity(C, Root, Expanded, Proof));
          }
          return Out;
        };
        EXPECT_EQ(Check(Input, 1), Input);
        auto Out = Check(Input, W == 65 ? 512 : 128);
        EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
        auto Full = Check(Input, 65536);
        EXPECT_LE(C.readabilityCost(Full), C.readabilityCost(Expected));

        if (N == 8 && W > 65) {
          // Both endpoints, both neighbours and the low limb of every
          // coefficient are unchanged. An inner column still differs.
          Row[4].flipBit(64);
          auto Near = expandedPower(C, P, Q, Row);
          auto Changed = Check(Near, 65536);
          std::array<llvm::APInt, 2> Values{llvm::APInt(W, 3),
                                            llvm::APInt(W, 1)};
          ASSERT_NE(C.eval(Near, Values), C.eval(Expected, Values));
          EXPECT_EQ(C.eval(Changed, Values), C.eval(Near, Values));
        }
      }
}

TEST(SymMBAHigherProduct, FoldsOneIndependentPowerInsideAProductRemainder) {
  for (unsigned W : {65u, 257u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), G = C.mkVar("g", W);
    auto Y = C.mkVar("y", W), H = C.mkVar("h", W);
    auto A = C.mkAnd(X, G), B = C.mkAnd(X, C.mkNot(G));
    auto P = C.mkAnd(Y, H), Q = C.mkAnd(Y, C.mkNot(H));
    auto Check = [&](SymRef Root, size_t Units) {
      MBAOptions Options;
      Options.VerifySamples = 0;
      Options.MaxWork = Units;
      detail::WorkBudget Budget(Units);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldPartitionPowers(C, Root, Options, Budget, Status);
      EXPECT_LE(Budget.used(), Units);
      if (Out != Root) {
        // Freeze both mask pairs. Their sources expand independently.
        auto Expanded = C.substitute(Out, {{A.index(), A},
                                           {B.index(), B},
                                           {P.index(), P},
                                           {Q.index(), Q},
                                           {X.index(), C.mkAdd(A, B)},
                                           {Y.index(), C.mkAdd(P, Q)}});
        detail::WorkBudget Proof(1u << 20);
        EXPECT_TRUE(detail::proveArithmeticIdentity(C, Root, Expanded, Proof));
      }
      return Out;
    };

    // A*X*(3*X^2 + 5*A*B) leaves the B^4 slot free for a live
    // product whose last factor is the independent Y^2*(7*Y^2 + 13*P*Q).
    auto Outer = powerRow(4, llvm::APInt(W, 3), 1);
    auto Extra = powerRow(4, llvm::APInt(W, 5), 2, 1);
    auto Inner = powerRow(4, llvm::APInt(W, 7));
    auto Layer = powerRow(4, llvm::APInt(W, 13), 1, 1);
    for (unsigned I = 0; I <= 4; ++I) {
      Outer[I] += Extra[I];
      Inner[I] += Layer[I];
    }
    auto Left = expandedPower(C, A, B, Outer);
    auto Right = expandedPower(C, P, Q, Inner);
    auto Join = [&](SymRef L, SymRef R) {
      return C.mkAdd(L, C.mkMul({C.mkConst(W, 11), A, A, B, R}));
    };
    auto Root = Join(Left, Right);
    auto ShortLeft = Check(Left, 65536), ShortRight = Check(Right, 65536);
    ASSERT_NE(ShortLeft, Left);
    ASSERT_NE(ShortRight, Right);
    auto First = Join(ShortLeft, Right), Both = Join(ShortLeft, ShortRight);
    ASSERT_LT(C.readabilityCost(Both), C.readabilityCost(First));
    EXPECT_EQ(Check(Root, 1), Root);
    EXPECT_EQ(Check(Root, 32), First);
    EXPECT_EQ(Check(Root, 128), Both);
    EXPECT_EQ(Check(Root, 65536), Both);

    // A changed centre survives multiplication by all the exterior factors.
    Inner[2].flipBit(W - 8);
    auto Near = Join(Left, expandedPower(C, P, Q, Inner));
    std::array<llvm::APInt, 4> Values{llvm::APInt(W, 3), llvm::APInt(W, 1),
                                      llvm::APInt(W, 3), llvm::APInt(W, 1)};
    ASSERT_NE(C.eval(Near, Values), C.eval(Root, Values));
    auto Out = Check(Near, 128);
    EXPECT_NE(Out, Near);
    EXPECT_EQ(C.eval(Out, Values), C.eval(Near, Values));

    // A child that would itself need a remainder must stay intact.
    // Its own product contains a foldable Add, not an opaque variable.
    auto Open = expandedPower(C, P, Q, powerRow(4, llvm::APInt(W, 7), 1));
    auto Nested = C.mkAdd(Open, C.mkMul({P, P, Q, Left}));
    EXPECT_EQ(Check(Join(Left, Nested), 65536), Join(ShortLeft, Nested));
  }
}

TEST(SymMBAHigherProduct, CompressesSharedBooleanSwitchesWithinLimits) {
  SymContext C;
  std::array<SymRef, 6> Vars;
  std::array<uint64_t, 6> Values{};
  for (unsigned I = 0; I != Vars.size(); ++I) {
    Vars[I] = C.mkVar("x" + std::to_string(I), 64);
    // Bit J supplies assignment J of all six inputs in a single evaluation.
    for (unsigned J = 0; J != 64; ++J)
      Values[I] |= uint64_t((J >> I) & 1) << J;
  }
  auto Refuse = [&](SymRef Root, MBAOptions Opts = {}, size_t Work = 65536) {
    detail::WorkBudget Budget(Work);
    EXPECT_EQ(detail::foldBooleanWord(C, Root, Opts, Budget), Root);
    EXPECT_LE(Budget.used(), Work);
  };

  // Each control swaps the two words. Only the parity of the controls
  // selects which of the original XOR and AND appears at the first output.
  auto A = C.mkXor(Vars[0], Vars[1]), B = C.mkAnd(Vars[0], Vars[1]);
  uint64_t Odd = 0;
  for (unsigned I = 2; I != Vars.size(); ++I) {
    SCOPED_TRACE(I + 1);
    auto Select = [&](SymRef L, SymRef R) {
      return C.mkOr(C.mkAnd(C.mkNot(Vars[I]), L), C.mkAnd(Vars[I], R));
    };
    auto Next = Select(A, B);
    B = Select(B, A);
    A = Next;
    Odd ^= Values[I];
    if (I == 2) {
      Refuse(C.mkXor(A, B));
      continue;
    }
    const auto Want = (Values[0] ^ Values[1]) ^ (Odd & (Values[0] | Values[1]));
    detail::WorkBudget Budget(65536);
    auto Out = detail::foldBooleanWord(C, A, {}, Budget);
    ASSERT_NE(Out, A);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(A));
    EXPECT_GT(Budget.used(), 0u);
    EXPECT_FALSE(Budget.exhausted());
    EXPECT_EQ(C.evalU64(A, Values), Want);
    EXPECT_EQ(C.evalU64(Out, Values), Want);
  }

  Refuse(A, {}, 1);
  Refuse(A, {.MaxAtoms = 5});
  Refuse(A, {.MaxSynthesisAtoms = 5});
  Refuse(A, {.MaxOptimalSynthesisAtoms = 2});
  Refuse(A, {.MaxTableBytes = 0});
  Refuse(C.mkOr(A, C.mkAdd(Vars[0], Vars[1])));
  Refuse(C.mkAnd(A, C.mkConst(64, 0x55)));
  Refuse(C.mkXor(A, C.mkVar("extra", 64)));
}

SymRef foldPowerRow(SymContext &C, SymRef Root, size_t Work) {
  MBAOptions Opts;
  Opts.MaxWork = Work;
  Opts.VerifySamples = 0;
  detail::WorkBudget Budget(Work);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldPartitionPowers(C, Root, Opts, Budget, Status);
  EXPECT_LE(Budget.used(), Work);
  return Out;
}

TEST(SymMBAHigherProduct, ChecksMissingCellsBesideImplicitUnits) {
  for (unsigned W : {5u, 4097u, 32769u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), M = C.mkVar("m", W);
    auto S = C.mkLShr(X, C.mkConst(W, 2));
    auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
    // S^2 * (S * (4*A + 2*B) - 9*A*B). The middle prediction
    // 3*4 + 3*2 + 2*(-9) wraps to zero, even in a packed word.
    llvm::SmallVector<llvm::APInt, 5> Row;
    for (unsigned K : {4u, 5u, 0u, 1u, 2u})
      Row.emplace_back(W, K);
    for (bool Changed : {false, true}) {
      SCOPED_TRACE(Changed);
      if (Changed)
        Row[2].setBit(W - 3);
      auto Root = expandedPower(C, A, B, Row);
      auto Out = foldPowerRow(C, Root, 128);
      if (!Changed)
        EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Root));

      // At A=1, B=2, the extra cell changes exactly the sign bit.
      std::array<llvm::APInt, 2> V{llvm::APInt(W, 12), llvm::APInt(W, 1)};
      auto Want = llvm::APInt(W, 54, false, true);
      if (Changed)
        Want.flipBit(W - 1);
      EXPECT_EQ(C.eval(Root, V), Want);
      EXPECT_EQ(C.eval(Out, V), Want);
      if (W == 5) {
        SymEvalPlan Plan(C, Out);
        for (unsigned I = 0; I != 32; ++I)
          for (unsigned J = 0; J != 32; ++J) {
            unsigned T = I >> 2, L = T & J, H = T & ~J;
            unsigned N = T * T * (T * (4 * L + 2 * H) - 9 * L * H);
            if (Changed)
              N += 4 * L * L * H * H;
            ASSERT_EQ(Plan.evalU64({I, J}), N & 31);
          }
      }
    }
  }
}

TEST(SymMBAHigherProduct, BoundsShiftedMasksInsideAnIndependentPower) {
  constexpr unsigned W = 257;
  enum class Shape { And, Or, MaskedArm };
  for (auto Form : {Shape::And, Shape::Or, Shape::MaskedArm}) {
    SCOPED_TRACE(static_cast<unsigned>(Form));
    SymContext C;
    auto X = C.mkVar("x", W), G = C.mkVar("g", W), M = C.mkVar("m", W);
    auto A = C.mkAnd(X, G), B = C.mkAnd(X, C.mkNot(G));
    llvm::SmallVector<SymRef, 8> Inputs;
    for (unsigned I = 0; I != 256; ++I)
      Inputs.push_back(C.mkVar("p" + std::to_string(I), W));
    auto Source = Form == Shape::Or ? C.mkOr(Inputs) : C.mkAnd(Inputs);
    if (Form == Shape::MaskedArm)
      Source = C.mkOr(Source, C.mkOne(W));
    auto S = C.mkLShr(Source, C.mkConst(W, 2));
    ASSERT_EQ(C.op(S), SymOp::LShr);
    ASSERT_EQ(C.operand(S, 0), Source);
    auto P = C.mkAnd(S, M), Q = C.mkAnd(S, C.mkNot(M));

    // A*X^2 + A*B*(S^3 + 4*P*Q*S). Forming 4*S in isolation can
    // clear the low bits of Source and copy the entire conjunction,
    // including one hidden inside an OR with a discarded low bit.
    auto Outer = expandedPower(C, A, B, powerRow(3, llvm::APInt(W, 1), 1));
    auto Row = powerRow(3, llvm::APInt(W, 1));
    Row[1] = Row[2] = 7;
    auto Tail = C.mkMul({A, B, expandedPower(C, P, Q, Row)});
    auto Root = C.mkAdd(Outer, Tail);
    auto OuterOnly = C.mkAdd(C.mkMul({A, X, X}), Tail);
    const auto First = C.numNodes();
    auto Low = foldPowerRow(C, Root, 128);
    for (size_t I = First; I < C.numNodes(); ++I)
      EXPECT_LT(C.numOperands(SymRef(I)), Inputs.size());
    EXPECT_LE(C.readabilityCost(Low), C.readabilityCost(OuterOnly));
    auto High = foldPowerRow(C, Root, 65536);
    EXPECT_LT(C.readabilityCost(High), C.readabilityCost(OuterOnly));

    // Both pairs are (1,2): 9 + 2*(27 + 24).
    llvm::SmallVector<llvm::APInt, 8> V(C.numVars(), llvm::APInt(W, 12));
    V[C.varId(X)] = 3;
    V[C.varId(G)] = V[C.varId(M)] = 1;
    for (auto E : {Root, Low, High})
      EXPECT_EQ(C.eval(E, V), llvm::APInt(W, 111));
  }
}

TEST(SymMBAHigherProduct, ProvesMaskedAliasesButKeepsAnUnequalEndFactor) {
  for (unsigned W : {65u, 513u})
    for (bool Reverse : {false, true})
      for (bool Flat : {false, true})
        for (bool Near : {false, true}) {
          SCOPED_TRACE(::testing::Message()
                       << W << '/' << Reverse << '/' << Flat << '/' << Near);
          SymContext C;
          auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
          auto U = C.mkVar("u", W), V = C.mkVar("v", W), G = C.mkVar("g", W);
          auto Maj = [&](SymRef I, SymRef J, SymRef K) {
            return C.mkOr({C.mkAnd(I, J), C.mkAnd(J, K), C.mkAnd(I, K)});
          };
          auto P = Maj(X, Y, Z), Q = Maj(Y, Z, U);
          auto S = C.mkOr(C.mkAnd(V, P), C.mkAnd(V, Q));
          auto R = C.mkOr(P, Q);
          auto T =
              Flat ? C.mkAnd(V, R) : C.mkNot(C.mkOr(C.mkNot(V), C.mkNot(R)));
          auto M = Reverse ? C.mkNot(G) : G;
          // Intern the outlier and both alternate spellings first. Neither
          // the first two factor IDs nor operand zero identify the basis.
          auto D = C.mkAnd(C.mkNot(T), M);
          auto AA = C.mkAnd(T, M), BB = C.mkAnd(T, C.mkNot(M));
          auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
          ASSERT_NE(A, AA);
          ASSERT_NE(B, BB);
          if (Flat)
            ASSERT_GT(C.numOperands(AA), 2u);
          // Each bit in the low limb is a different six-input assignment.
          std::array<llvm::APInt, 6> Plane{
              llvm::APInt(W, 0xaaaaaaaaaaaaaaaaULL),
              llvm::APInt(W, 0xccccccccccccccccULL),
              llvm::APInt(W, 0xf0f0f0f0f0f0f0f0ULL),
              llvm::APInt(W, 0xff00ff00ff00ff00ULL),
              llvm::APInt(W, 0xffff0000ffff0000ULL),
              llvm::APInt(W, 0xffffffff00000000ULL)};
          ASSERT_EQ(C.eval(A, Plane), C.eval(AA, Plane));
          ASSERT_EQ(C.eval(B, Plane), C.eval(BB, Plane));
          ASSERT_NE(C.eval(D, Plane), C.eval(A, Plane));

          auto K = C.mkConst(W, 3), L = C.mkConst(W, 12);
          auto Input = C.mkAdd(
              {C.mkMul({K, A, A, A, Near ? D : AA}), C.mkMul({L, A, A, AA, B}),
               C.mkMul({C.mkConst(W, 18), A, AA, B, B}),
               C.mkMul({L, A, B, B, BB}), C.mkMul({K, B, B, B, BB})});
          auto Whole = C.mkMul({K, S, S, S, S});
          auto Check = [&](size_t Limit) {
            MBAOptions Options;
            Options.VerifySamples = 0;
            Options.MaxWork = Limit;
            detail::WorkBudget Budget(Limit);
            auto Status = detail::ProductFold::Partial;
            auto Out =
                detail::foldPartitionPowers(C, Input, Options, Budget, Status);
            EXPECT_LE(Budget.used(), Limit);
            return Out;
          };
          EXPECT_EQ(Check(1), Input);
          // Isolate the algebraic fold from optional finite-budget resynthesis.
          auto Out = Check(MBAOptions::UnlimitedWork);
          EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Input));
          if (!Near)
            EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Whole));
          auto Sum = C.mkAdd(A, B);
          auto Expand = [&](SymRef E) {
            return C.substitute(E, {{A.index(), A},
                                    {B.index(), B},
                                    {D.index(), D},
                                    {AA.index(), A},
                                    {BB.index(), B},
                                    {S.index(), Sum},
                                    {T.index(), Sum}});
          };
          detail::WorkBudget Proof(1u << 20);
          EXPECT_TRUE(detail::proveArithmeticIdentity(C, Expand(Input),
                                                      Expand(Out), Proof));
          const auto Ones = llvm::APInt::getAllOnes(W);
          Plane.fill(Ones);
          if (Reverse)
            Plane.back() = 0;
          auto Bounded = Check(65536);
          EXPECT_LT(C.readabilityCost(Bounded), C.readabilityCost(Input));
          EXPECT_EQ(C.eval(Bounded, Plane), C.eval(Input, Plane));
          if (Near)
            EXPECT_NE(C.eval(Bounded, Plane), C.eval(Whole, Plane));
        }
}

TEST(SymMBAHigherProduct, ProvesPolarizedPairsBeforeClosingAPowerRow) {
  enum Shape {
    Same,
    Opposite,
    Different,
    Even,
    BadCube,
    Arithmetic,
    Tail,
    Tree
  };
  for (auto Form :
       {Same, Opposite, Different, Even, BadCube, Arithmetic, Tail, Tree}) {
    SCOPED_TRACE(int(Form));
    SymContext C;
    std::array<SymRef, 8> V;
    for (unsigned I = 0; I < V.size(); ++I)
      V[I] = C.mkVar("v" + std::to_string(I), 64);
    const unsigned N = Form == Opposite ? 5 : Form == Even ? 4 : 3;
    auto Arm = [&](unsigned Signs, bool Gated) {
      llvm::SmallVector<SymRef, 5> L;
      for (unsigned I = 0; I < N; ++I) {
        auto X = Form == Different && Gated && I == 1 ? V[4] : V[I];
        if (Form == Arithmetic && I == 2)
          X = C.mkAdd(X, V[4]);
        L.push_back(Signs & (1u << I) ? C.mkNot(X) : X);
      }
      auto P = C.mkXor(L);
      if (Form == BadCube && Gated)
        L[1] = C.mkNot(L[1]);
      return C.mkAnd(P, C.mkNot(C.mkAnd(L)));
    };
    auto Pair = [&](unsigned Signs) {
      auto A = Arm(Signs, false);
      auto B = Arm(Signs ^ (Form == Same ? 3u : 1u), true);
      return C.mkXor(A, C.mkAnd(C.mkNot(V[N]), B));
    };
    auto S = Pair(1);
    if (Form == Tail)
      S = C.mkXor(S, C.mkAnd(V[6], C.mkXor(V[2], V[4])));
    if (Form == Tree) {
      std::array<SymRef, 8> T;
      for (unsigned I = 0; I < T.size(); ++I)
        T[I] = Pair(I);
      for (unsigned K = 4, J = 4; K; K /= 2, ++J)
        for (unsigned I = 0; I < K; ++I)
          T[I] = C.mkXor(T[2 * I], C.mkAnd(V[J], T[2 * I + 1]));
      S = T[0];
    }

    auto A = C.mkAnd(S, V[7]), B = C.mkAnd(S, C.mkNot(V[7]));
    auto Input = expandedPower(C, A, B, powerRow(3, llvm::APInt(64, 1)));
    auto Run = [&](size_t Limit, bool Closed) {
      MBAOptions Opts;
      Opts.MaxWork = Limit;
      Opts.VerifySamples = 0;
      detail::WorkBudget Budget(Limit);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldPartitionPowers(C, Input, Opts, Budget, Status);
      EXPECT_EQ(Status, Closed ? detail::ProductFold::Complete
                               : detail::ProductFold::Partial);
      EXPECT_FALSE(Budget.exhausted());
      EXPECT_LT(Budget.used(), Limit);
      return std::pair{Out, Budget.used()};
    };
    EXPECT_EQ(Run(1, false).first, Input);
    // Isolate the price of the cubic fold, then exercise the local reader
    // rather than the larger full-column search, even on the small words.
    auto [Cube, Work] = Run(MBAOptions::UnlimitedWork, false);
    ASSERT_EQ(Cube, C.mkMul({S, S, S}));
    const auto Limit =
        Form == Tree ? 512u : Work + 2 * C.readabilityCost(S) - 1;
    const bool Closed = Form == Same || Form == Opposite || Form == Tree;
    auto [Out, Used] = Run(Limit, Closed);
    EXPECT_GT(Used, Work);
    if (Closed || Form == Tail)
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Cube));
    else
      EXPECT_EQ(Out, Cube);

    // Check every Boolean assignment separately: cubing packed columns
    // would mix adjacent assignments through arithmetic carries.
    SymEvalPlan Before(C, Input), After(C, Out);
    for (unsigned Pattern = 0; Pattern < 256; ++Pattern) {
      std::array<uint64_t, 8> Values;
      for (unsigned I = 0; I < Values.size(); ++I)
        Values[I] = uint64_t{0} - ((Pattern >> I) & 1u);
      EXPECT_EQ(After.evalU64(Values), Before.evalU64(Values)) << Pattern;
    }
  }
}

TEST(SymMBAHigherProduct, KeepsCommonPowersOnMaskedShifts) {
  for (unsigned W : {32u, 257u}) {
    for (unsigned Mode : {0u, 1u, 2u}) {
      SCOPED_TRACE(W);
      SCOPED_TRACE(Mode);
      SymContext C;
      auto M = C.mkVar("m", W);
      llvm::SmallVector<SymRef, 8> Inputs;
      for (unsigned I = 0; I != 256; ++I)
        Inputs.push_back(C.mkVar("v" + std::to_string(I), W));
      auto X = C.mkAnd(Inputs);
      auto S = C.mkLShr(X, C.mkConst(W, Mode == 1 ? W - 1 : 2));
      auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
      auto K = llvm::APInt::getSignMask(W);
      llvm::SmallVector<llvm::APInt, 4> Row;
      for (unsigned V : {0u, 4u, 4u, 0u})
        Row.emplace_back(W, V);
      if (Mode == 1)
        Row = {K, llvm::APInt(W, 0), llvm::APInt(W, 0), K};
      else if (Mode == 2)
        Row = {llvm::APInt(W, 4), llvm::APInt(W, 5), llvm::APInt(W, 0),
               llvm::APInt(W, 2)};
      auto Input = expandedPower(C, A, B, Row);
      auto First = C.numNodes();
      auto Result = foldPowerRow(C, Input, 128);
      if (!Mode)
        EXPECT_EQ(Result, C.mkMul({C.mkConst(W, 4), A, B, S}));
      if (Mode == 1)
        EXPECT_EQ(Result, C.mkMul({C.mkConst(K), S, S, S}));
      for (size_t I = First; I < C.numNodes(); ++I)
        EXPECT_LT(C.numOperands(SymRef(I)), Inputs.size());
      llvm::SmallVector<llvm::APInt, 8> Args(
          C.numVars(), Mode == 1 ? K : llvm::APInt(W, 12));
      Args[C.varId(M)] = 1;
      const auto Want = Mode == 1 ? K : llvm::APInt(W, Mode == 0 ? 24 : 30);
      EXPECT_EQ(C.eval(Input, Args), Want);
      EXPECT_EQ(C.eval(Result, Args), Want);
    }
  }
}

TEST(SymMBAHigherProduct, ProvesTheChosenSplitWithOriginalColumns) {
  for (bool Complement : {true, false}) {
    SCOPED_TRACE(Complement);
    SymContext C;
    auto X = C.mkVar("x", 64);
    auto Y = C.mkVar("y", 64);
    auto Z = C.mkVar("z", 64);
    auto U = C.mkVar("u", 64);
    auto A = C.mkNot(X), B = C.mkNot(Y), D = C.mkNot(U);
    auto T = C.mkAnd(C.mkNot(Z), D);
    auto Root = Complement ? C.mkNot(C.mkXor({B, D, C.mkAnd(A, D), T}))
                           : C.mkXor({A, B, C.mkAnd(B, D), T});
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = 10000;
    auto Result = simplifyMBADeep(C, Root, Opts);
    ASSERT_TRUE(Result.Changed);
    EXPECT_LT(Result.SizeAfter, Result.SizeBefore);
    EXPECT_EQ(Result.NumAtoms, 4u);
    EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
    EXPECT_LT(Result.Work, Opts.MaxWork);
    for (unsigned I = 0; I < 16; ++I) {
      std::array<uint64_t, 4> Values{};
      for (unsigned J = 0; J != 4; ++J)
        Values[J] = 0 - uint64_t((I >> J) & 1);
      const auto [x, y, z, u] = Values;
      const uint64_t Expected =
          Complement ? y ^ ~u ^ ((x ^ z) & ~u) : x ^ z ^ ((y ^ z) & u);
      EXPECT_EQ(C.evalU64(Root, Values), Expected);
      EXPECT_EQ(C.evalU64(Result.Expr, Values), Expected);
    }
  }
}

TEST(SymMBAHigherProduct, ReusesAShiftOnlyAsAWholeWord) {
  SymContext C;
  auto X = C.mkVar("x", 64), Y = C.mkVar("y", 64), Z = C.mkVar("z", 64),
       U = C.mkVar("u", 64);
  auto S = C.mkShl(C.mkLShr(X, C.mkOne(64)), C.mkAnd(Y, C.mkConst(64, 3)));
  auto P = C.mkXor(S, Y), Q = C.mkAnd(S, Y);
  for (auto V : {Z, U}) {
    auto Select = [&](SymRef L, SymRef R) {
      return C.mkOr(C.mkAnd(C.mkNot(V), L), C.mkAnd(V, R));
    };
    const auto Next = Select(P, Q);
    Q = Select(Q, P);
    P = Next;
  }
  detail::WorkBudget Work(10000);
  auto Shorter = detail::foldBooleanWord(C, P, {}, Work);
  EXPECT_LT(C.readabilityCost(Shorter), C.readabilityCost(P));
  EXPECT_LT(Work.used(), 10000u);
  std::mt19937_64 Random(0x92ec);
  for (unsigned I = 0; I < 256; ++I) {
    std::array<uint64_t, 4> Values{Random(), Random(), Random(), Random()};
    const auto [x, y, z, u] = Values;
    auto v = (x >> 1) << (y & 3);
    const auto Want = (v ^ y) ^ ((z ^ u) & (v | y));
    EXPECT_EQ(C.evalU64(P, Values), Want);
    EXPECT_EQ(C.evalU64(Shorter, Values), Want);
  }
}

TEST(SymMBAHigherProduct, ProtectsAnAffordableWideWordFromAlternateSplits) {
  // The first split already reconstructs (A&B)^(D&F). Comparing other
  // pivots cannot displace its full-width emission and verification.
  for (bool Extra : {false, true}) {
    SCOPED_TRACE(Extra);
    SymContext C;
    constexpr unsigned W = 65537;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W),
         F = C.mkVar("f", W);
    if (Extra) {
      C.mkVar("unused", W);
      C.mkVar("unrelated", W);
    }
    auto Input = C.mkXor(
        {C.mkAnd(A, D), C.mkAnd(B, F), C.mkAnd(C.mkXor(A, F), C.mkXor(B, D))});
    C.readabilityCost(Input);
    detail::WorkBudget Work(512);
    unsigned Atoms = 0;
    auto Direct = detail::foldBooleanWord(C, Input, {}, Work, &Atoms);
    EXPECT_EQ(Atoms, 4u);
    EXPECT_LT(Work.used(), 512u);
    MBAOptions Options;
    Options.MaxWork = 512;
    Options.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Input, Options);
    auto Ref = C.mkXor(C.mkAnd(A, B), C.mkAnd(D, F));
    EXPECT_EQ(Direct, Ref);
    EXPECT_EQ(R.Expr, Ref);
    EXPECT_EQ(R.NumAtoms, 4u);
    EXPECT_LT(R.Work, Options.MaxWork);
  }
}

TEST(SymMBAHigherProduct, BoundsNarrowInputsBeforeReconstructingColumns) {
  SymContext C;
  auto Wide = [&](unsigned K) {
    llvm::SmallVector<SymRef, 8> Values;
    for (unsigned I = 0; I != 256; ++I)
      Values.push_back(C.mkVar("v" + std::to_string(K + I), 32));
    return C.mkZExt(C.mkAnd(Values), 64);
  };
  auto A = Wide(0), B = Wide(256), D = C.mkVar("d", 64), F = C.mkVar("f", 64);
  // A free-word proof can pick A&B. The constructor may then move
  // the AND below both extensions, exposing all 512 narrow operands.
  auto Input = C.mkXor(
      {C.mkAnd(A, D), C.mkAnd(B, F), C.mkAnd(C.mkXor(A, F), C.mkXor(B, D))});
  auto First = C.numNodes();
  detail::WorkBudget Budget(10000);
  EXPECT_EQ(detail::foldBooleanWord(C, Input, {}, Budget), Input);
  for (size_t I = First; I < C.numNodes(); ++I)
    EXPECT_LT(C.numOperands(SymRef(I)), 256u);
}

TEST(SymMBAHigherProduct, ProjectsShiftCountsWithoutOpeningCompositeViews) {
  for (unsigned W : {65u, 129u})
    for (unsigned N : {4u, 5u, 6u}) {
      SCOPED_TRACE(W);
      SCOPED_TRACE(N);
      SymContext C;
      const std::array<unsigned, 6> Width{W, W, W + 1, W - 1, W - 2, W};
      std::array<SymRef, 6> V;
      for (unsigned I = 0; I < N; ++I)
        V[I] = C.mkVar("v" + std::to_string(I), Width[I]);
      auto Right = C.mkLShr(V[0], C.mkAnd(V[1], C.mkConst(W, 7)));
      auto Count = C.mkAnd(C.mkConst(W, 3), C.mkLShr(V[1], C.mkOne(W)));
      auto Shift = C.mkShl(Right, Count);
      detail::WorkBudget Views(10000);
      size_t Empty = 0, Storage = 65536;
      EXPECT_EQ(detail::refineWordInput(C, Shift, Views, Empty), Shift);
      auto Window = detail::refineWordInput(C, Shift, Views, Storage);
      ASSERT_TRUE(Window);
      EXPECT_NE(Window, Shift);
      EXPECT_EQ(Window, C.mkShl(Right, C.mkZExt(C.mkExtract(V[1], 1, 2), W)));
      EXPECT_LT(Storage, 65536u);

      // Each mask exchanges the XOR and AND. The odd-mask columns select
      // the AND; the other columns retain the XOR.
      auto A = C.mkXor(Shift, V[1]), B = C.mkAnd(Shift, V[1]);
      for (unsigned I = 2; I < N; ++I) {
        auto M = I == 2   ? C.mkExtract(V[I], 1, W)
                 : I == 3 ? C.mkZExt(V[I], W)
                 : I == 4 ? C.mkSExt(V[I], W)
                          : V[I];
        auto Select = [&](SymRef L, SymRef R) {
          return C.mkOr(C.mkAnd(C.mkNot(M), L), C.mkAnd(M, R));
        };
        auto Next = Select(A, B);
        B = Select(B, A);
        A = Next;
      }
      MBAOptions Small;
      Small.MaxTableBytes = 1;
      detail::WorkBudget Denied(10000), Work(10000);
      EXPECT_EQ(detail::foldBooleanWord(C, A, Small, Denied), A);
      EXPECT_EQ(Denied.used(), 0u);
      unsigned Atoms = 0;
      auto Out = detail::foldBooleanWord(C, A, {}, Work, &Atoms);
      EXPECT_EQ(Atoms, N);
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(A));
      EXPECT_LT(Work.used(), 10000u);

      std::mt19937_64 Random(0x163);
      for (unsigned I = 0; I < 32; ++I) {
        llvm::SmallVector<llvm::APInt, 6> Args;
        for (unsigned J = 0; J < N; ++J) {
          llvm::APInt X(Width[J], 0);
          for (unsigned Bit = 0; Bit < Width[J]; Bit += 64)
            X |= llvm::APInt(Width[J], Random(), false, true).shl(Bit);
          Args.push_back(X);
        }
        Args[1].clearLowBits(3);
        Args[1] |= llvm::APInt(W, I & 7);
        auto S = Args[0].lshr(I & 7).shl((I >> 1) & 3);
        auto Mask = Args[2].extractBits(W, 1) ^ Args[3].zext(W);
        if (N >= 5)
          Mask ^= Args[4].sext(W);
        if (N == 6)
          Mask ^= Args[5];
        auto Want = (S ^ Args[1]) ^ (Mask & (S | Args[1]));
        EXPECT_EQ(C.eval(Window, Args), S);
        EXPECT_EQ(C.eval(A, Args), Want);
        EXPECT_EQ(C.eval(Out, Args), Want);
      }

      auto Sum = C.mkAdd(V[0], V[1]);
      auto Narrow = C.mkAdd(V[3], C.mkOne(W - 1));
      for (auto Bad :
           {C.mkShl(Sum, Count), C.mkShl(V[0], Sum), C.mkExtract(Sum, 1, W - 1),
            C.mkZExt(Narrow, W), C.mkSExt(Narrow, W)})
        EXPECT_FALSE(detail::refineWordInput(C, Bad, Views, Storage));
      EXPECT_FALSE(Views.exhausted());
    }
}

TEST(SymMBAHigherProduct, PricesTheWideEmissionBeforeChoosingTheFullSplit) {
  for (size_t Allowance : {302u, 303u, 512u}) {
    SCOPED_TRACE(Allowance);
    SymContext C;
    constexpr unsigned W = 24577;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W),
         F = C.mkVar("f", W);
    auto L = C.mkAnd(A, D), R = C.mkAnd(B, F);
    auto T = C.mkAnd(C.mkXor(A, F), C.mkXor(B, D));
    auto G = C.mkVar("g", W);
    auto Input = C.mkXor({L, R, T, G});
    C.readabilityCost(Input);
    detail::WorkBudget Work(Allowance);
    auto Out = detail::foldBooleanWord(C, Input, {}, Work);
    auto Want = C.mkXor({C.mkAnd(A, B), C.mkAnd(D, F), G});
    EXPECT_EQ(Out, Want);
    EXPECT_LT(Work.used(), Allowance);
  }
}

TEST(SymMBAHigherProduct, ReservesTheWideGatesOfPolarizedPlans) {
  // Straddling a split threshold must leave room for the actual
  // complement or extra gate, not only the cheapest connecting tree.
  for (bool Gated : {false, true}) {
    const unsigned W = Gated ? 102401 : 98305;
    const size_t Pivot = Gated ? 1106 : 1073;
    for (size_t Limit : {Pivot - 1, Pivot, 2 * Pivot}) {
      SCOPED_TRACE(Limit);
      SymContext C;
      auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W),
           F = C.mkVar("f", W), G = C.mkVar("g", W);
      auto L = C.mkAnd(A, D), R = C.mkAnd(B, F);
      auto T = C.mkAnd(C.mkXor(A, F), C.mkXor(B, D));
      auto Tail = Gated ? C.mkAnd(G, A) : C.mkNot(G);
      auto Input = C.mkXor({L, R, T, Tail});
      C.readabilityCost(Input);
      detail::WorkBudget Work(Limit);
      auto Out = detail::foldBooleanWord(C, Input, {}, Work);
      auto Want = C.mkXor({C.mkAnd(A, B), C.mkAnd(D, F), Tail});
      EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Want));
      EXPECT_LT(Work.used(), Limit);
      for (unsigned Bits = 0; Bits < 32; ++Bits) {
        llvm::SmallVector<llvm::APInt, 5> Args;
        for (unsigned I = 0; I < 5; ++I)
          Args.push_back(Bits & (1u << I) ? llvm::APInt::getAllOnes(W)
                                          : llvm::APInt(W, 0));
        EXPECT_EQ(C.eval(Out, Args), C.eval(Want, Args));
      }
    }
  }
}

TEST(SymMBAHigherProduct,
     ReconcilesRepeatedAliasesWithoutDroppingSignedResiduals) {
  enum Shape { Repeated, Interior, Twice, Both, Collision, Distinct };
  for (unsigned W : {17u, 65u, 513u})
    for (bool Reverse : {false, true})
      for (auto Kind : {Repeated, Interior, Twice, Both, Collision, Distinct}) {
        SCOPED_TRACE(::testing::Message()
                     << W << '/' << Reverse << '/' << Kind);
        SymContext C;
        auto A0 = C.mkVar("a", W), B0 = C.mkVar("b", W), D = C.mkVar("d", W);
        auto U = C.mkVar("u", W), V = C.mkVar("v", W);
        auto J = C.mkAnd(A0, B0), K = C.mkAnd(A0, D), L = C.mkAnd(B0, D);
        auto S = C.mkOr({J, K, L}), T = C.mkXor({J, K, L});
        auto M = C.mkXor(U, V);
        // Move exactly one truth column between the two axes.
        auto Q = C.mkAnd({A0, B0, D, U, Reverse ? V : C.mkNot(V)});
        auto G = C.mkXor(M, Q);
        auto F = C.mkAnd(T, G), H = C.mkAnd(T, C.mkNot(G));
        auto X = C.mkAnd(T, M), Y = C.mkAnd(T, C.mkNot(M));
        auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
        auto C3 = C.mkConst(W, 3), C15 = C.mkConst(W, 15),
             C30 = C.mkConst(W, 30);
        auto Row =
            Kind == Collision
                ? C.mkAdd({C.mkMul({C3, A, A, A, A, A}),
                           C.mkMul({C.mkConst(W, 12), A, A, A, A, B}),
                           C.mkMul({C.mkConst(W, 11), A, A, A, B, B}),
                           C.mkMul({C.mkConst(W, 7), X, X, A, Y, Y}),
                           C.mkMul({C.mkConst(W, 12), A, A, B, B, B}),
                           C.mkMul({C3, A, B, B, B, B})})
                : C.mkAdd(
                      {C.mkMul({C3, A, A, A, Kind == Twice ? F : A,
                                Kind == Twice || Kind == Both ? F : A}),
                       C.mkMul({C15, A, A, A, A, B}),
                       C.mkMul({C30, X,
                                Kind == Interior || Kind == Distinct ? F : X, A,
                                Y, Kind == Distinct ? H : Y}),
                       C.mkMul({C30, A, A, B, B, B}),
                       C.mkMul({C15, A, B, B, B, B}),
                       C.mkMul({C3, B, B, B, B, Kind == Both ? H : B})});
        auto Exact = foldPowerRow(C, Row, MBAOptions::UnlimitedWork);
        if (Kind != Distinct)
          EXPECT_LT(C.readabilityCost(Exact), C.readabilityCost(Row));
        if (Kind == Repeated || Kind == Collision)
          EXPECT_LE(C.readabilityCost(Exact),
                    C.readabilityCost(
                        C.mkMul({C3, S, S, S, S, Kind == Collision ? A : S})));
        auto Bounded = foldPowerRow(C, Row, 512);
        auto Low = foldPowerRow(C, Row, 128);
        std::mt19937_64 Random(0x181);
        for (unsigned I = 0; I < 24; ++I) {
          llvm::SmallVector<llvm::APInt, 5> Args;
          for (unsigned N = 0; N < 5; ++N) {
            llvm::APInt Word(W, 0);
            for (unsigned Bit = 0; Bit < W; Bit += 64)
              Word |= llvm::APInt(W, Random(), false, true).shl(Bit);
            Args.push_back(Word);
          }
          if (!I) {
            Args[0] = Args[1] = Args[2] = 3;
            Args[3] = 1;
            Args[4] = Reverse ? 3 : 0;
          }
          auto Want = C.eval(Row, Args);
          EXPECT_EQ(C.eval(Exact, Args), Want);
          EXPECT_EQ(C.eval(Bounded, Args), Want);
          EXPECT_EQ(C.eval(Low, Args), Want);
        }
      }
}

void expectBooleanColumns(SymContext &C, SymRef Input, SymRef Out) {
  ASSERT_LE(C.numVars(), 6u);
  const auto W = C.width(Input);
  for (unsigned I = 0; I < (1u << C.numVars()); ++I) {
    SCOPED_TRACE(I);
    llvm::SmallVector<llvm::APInt, 6> Args;
    for (unsigned J = 0; J < C.numVars(); ++J)
      Args.push_back(I & (1u << J) ? llvm::APInt::getAllOnes(W)
                                   : llvm::APInt(W, 0));
    EXPECT_EQ(C.eval(Out, Args), C.eval(Input, Args));
  }
}

TEST(SymMBAHigherProduct, PairsACommonLiteralBeforeSpendingTheWholeRoot) {
  constexpr unsigned W = 65;
  for (bool Negate : {false, true})
    for (bool Invert : {false, true}) {
      SymContext C;
      auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W),
           F = C.mkVar("f", W);
      auto G = Negate ? C.mkNot(F) : F;
      auto P = C.mkAnd(A, B), Q = C.mkAnd(B, D), R = C.mkAnd(A, D);
      auto E = C.mkXor(
          {A, B, D, P, Q, R, C.mkAnd(P, G), C.mkAnd(Q, G), C.mkAnd(R, G)});
      if (Invert)
        E = C.mkNot(E);
      const auto Before = C.readabilityCost(E);
      unsigned N = 0;
      detail::WorkBudget Budget(128);
      auto Out = detail::foldBooleanWord(C, E, {}, Budget, &N);
      EXPECT_LT(C.readabilityCost(Out), Before);
      EXPECT_EQ(N, 4u);
      EXPECT_LE(Budget.used(), 128u);
      expectBooleanColumns(C, E, Out);
    }
}

TEST(SymMBAHigherProduct, RetainsTheFirstGateAtTheExactWideJoinBudget) {
  constexpr unsigned W = 10753;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Z = C.mkVar("z", W), Q = C.mkVar("q", W);
  auto E =
      C.mkXor({X, C.mkAnd({X, Y, Z}), C.mkAnd(X, Q), C.mkAnd({X, Y, Z, Q})});
  // Joining X ^ (X & Y & Z) also builds the mask Y & Z. The
  // first verified gate leaves no work for a second grouping.
  auto Before = C.readabilityCost(E);
  detail::WorkBudget Work(159);
  unsigned N = 0;
  auto Out = detail::foldBooleanWord(C, E, {}, Work, &N);
  EXPECT_LT(C.readabilityCost(Out), Before);
  EXPECT_EQ(N, 4u);
  EXPECT_LE(Work.used(), 159u);
  expectBooleanColumns(C, E, Out);
}

TEST(SymMBAHigherProduct, ReusesLiteralColumnsAtThePrefixBoundary) {
  // Six singletons followed by all triples. No two supports can be
  // joined along an axis. Reading one signed triple is still enough.
  SymContext C;
  constexpr unsigned W = 513;
  std::array<SymRef, 6> X;
  for (unsigned I = 0; I < X.size(); ++I) {
    const auto V = C.mkVar("x" + std::to_string(I), W);
    X[I] = I < 2 ? C.mkNot(V) : V;
  }
  llvm::SmallVector<SymRef, 26> Terms;
  Terms.append(X.begin(), X.end());
  for (unsigned I = 0; I < 4; ++I)
    for (unsigned J = I + 1; J < 5; ++J)
      for (unsigned K = J + 1; K < 6; ++K)
        Terms.push_back(C.mkAnd({X[I], X[J], X[K]}));
  const auto In = C.mkXor(Terms);
  const auto Before = C.readabilityCost(In);
  unsigned Inputs = 0;
  detail::WorkBudget Work(100);
  const auto Out = detail::foldBooleanWord(C, In, {}, Work, &Inputs);
  EXPECT_EQ(Inputs, 6u);
  EXPECT_LT(C.readabilityCost(Out), Before);
  EXPECT_LT(Work.used(), 100u);
  expectBooleanColumns(C, In, Out);
}

TEST(SymMBAHigherProduct, VerifiesWideConstantFreeGatesAtStructuralCost) {
  // A fresh variable split and nonconstant ternary leaves need
  // no copies of a zero or all-ones accumulator at the word width.
  // The score and readback must still fit independently.
  for (unsigned W : {8193u, 32769u, 65535u}) {
    SymContext C;
    auto S = parseSymExpr(C, "(u^(z&(x^u)))^((x&u)^((x^u)&y))^(z&y)", W);
    ASSERT_TRUE(S.ok());
    const auto Cost = C.readabilityCost(S.Root);
    detail::BooleanColumns Columns;
    detail::WordBoundary Plan(C, &Columns);
    detail::WorkBudget Small(32), Work(256);
    EXPECT_EQ(Plan.fold(S.Root, {}, Small, nullptr), S.Root);
    const auto Out = Plan.fold(S.Root, {}, Work, nullptr);
    EXPECT_LT(C.readabilityCost(Out), Cost);
    EXPECT_LT(Work.used(), 256u);
    expectBooleanColumns(C, S.Root, Out);
  }
}

TEST(SymMBAHigherProduct, PricesLiteralPairsInsideAnExistingPartition) {
  constexpr unsigned W = 65535;
  SymContext C;
  auto S = parseSymExpr(C, "((u&z)|(~u&y))^((z&y)|(z&x)|(y&x))^(u&x)", W);
  ASSERT_TRUE(S.ok());
  auto V = C.mkVar("v", W);
  std::array<SymRef, 2> Words{C.mkAnd(S.Root, V), C.mkAnd(S.Root, C.mkNot(V))};
  std::array<uint64_t, 2> Truth;
  llvm::SmallVector<SymRef, 6> Atoms;
  detail::BooleanColumns Proof;
  detail::WorkBudget Read(1024);
  ASSERT_TRUE(Proof.read(C, S.Root, Words, Truth, Atoms, {}, Read));
  // This split fits only if direct variable pairs are priced without
  // limb scans. The rebuilt word still needs a fresh read and score.
  for (unsigned Limit : {128u, 768u, 2048u}) {
    SCOPED_TRACE(Limit);
    detail::WordBoundary Plan(C, &Proof);
    detail::WorkBudget Work(Limit);
    auto Out = Plan.fold(S.Root, {}, Work, nullptr);
    EXPECT_LE(Work.used(), Limit);
    if (Limit == 128)
      EXPECT_EQ(Out, S.Root);
    else
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(S.Root))
          << C.toString(Out) << " work " << Work.used();
    expectBooleanColumns(C, S.Root, Out);
  }
}

TEST(SymMBAHigherProduct, LeavesVerificationRoomWhenOnlyEmissionFits) {
  constexpr unsigned W = 65535;
  for (unsigned Limit : {426u, 427u, 512u}) {
    SCOPED_TRACE(Limit);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Z = C.mkVar("z", W), U = C.mkVar("u", W);
    auto In = C.mkXor({X, Y, C.mkOr(X, Y), C.mkAnd(Z, U)});
    auto Before = C.readabilityCost(In);
    detail::BooleanColumns Columns;
    detail::WordBoundary Plan(C, &Columns);
    detail::WorkBudget Work(Limit);
    auto Out = Plan.fold(In, {}, Work, nullptr);
    EXPECT_LE(Work.used(), Limit);
    EXPECT_LT(C.readabilityCost(Out), Before) << Work.used();
    expectBooleanColumns(C, In, Out);
  }
}

TEST(SymMBAHigherProduct, ProvesOneParityGateWithoutLosingTheUnopenedTail) {
  constexpr unsigned W = 513;
  for (bool Invert : {false, true}) {
    SymContext C;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W);
    auto Q = C.mkVar("q", W), X = C.mkVar("x", W), Y = C.mkVar("y", W);
    llvm::SmallVector<SymRef, 24> Terms;
    for (auto P : {C.mkAnd(A, B), C.mkAnd(A, D), C.mkAnd(B, D)}) {
      Terms.push_back(P);
      Terms.push_back(C.mkAnd(P, Q));
    }
    std::array<SymRef, 4> Vars{A, B, D, Q};
    for (unsigned Mask = 1; Mask != 16; ++Mask) {
      llvm::SmallVector<SymRef, 5> Product{X};
      for (unsigned J = 0; J != Vars.size(); ++J)
        if ((Mask >> J) & 1)
          Product.push_back(Vars[J]);
      Terms.push_back(C.mkAnd(Product));
    }
    // Only the final product depends on Y.
    Terms.push_back(C.mkAnd({Y, X, A, Q}));
    auto E = C.mkXor(Terms);
    if (Invert)
      E = C.mkNot(E);
    auto Before = C.readabilityCost(E);
    unsigned Inputs = 0;
    detail::WorkBudget Small(64), Work(128);
    EXPECT_EQ(detail::foldBooleanWord(C, E, {}, Small, &Inputs), E);
    auto Out = detail::foldBooleanWord(C, E, {}, Work, &Inputs);
    EXPECT_LT(C.readabilityCost(Out), Before);
    EXPECT_LE(Work.used(), 128u);
    expectBooleanColumns(C, E, Out);
  }
}

TEST(SymMBAHigherProduct, PreservesAHiddenMaskBesideIndependentPairs) {
  SymContext C;
  constexpr unsigned W = 65;
  auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W),
       F = C.mkVar("f", W);
  auto Hidden = C.mkXor(A, C.mkAnd({A, B, D}));
  ASSERT_EQ(Hidden, C.mkAnd(A, C.mkNot(C.mkAnd(B, D))));
  auto P = C.mkAnd(A, B), Q = C.mkAnd(B, D), R = C.mkAnd(A, D);
  auto In = C.mkXor({Hidden, A, B, D, F, P, Q, R, C.mkAnd(P, F), C.mkAnd(Q, F),
                     C.mkAnd(R, F)});
  const auto Size = C.readabilityCost(In);
  detail::WorkBudget Work(128);
  unsigned Inputs = 0;
  auto Out = detail::foldBooleanWord(C, In, {}, Work, &Inputs);
  EXPECT_LT(C.readabilityCost(Out), Size);
  EXPECT_TRUE(llvm::is_contained(C.operands(Out), Hidden));
  EXPECT_LE(Work.used(), 128u);
  expectBooleanColumns(C, In, Out);
}

TEST(SymMBAHigherProduct, TriesAnAxisWhenOnlyTheDirectPlanFits) {
  constexpr unsigned W = 4097;
  SymContext C;
  // An inverted six-input word with sparse high-degree products.
  // Direct emission fits, but the result and its check do not.
  std::array<SymRef, 6> X;
  for (unsigned J = 0; J < X.size(); ++J) {
    auto V = C.mkVar("x" + std::to_string(J), W);
    X[J] = (J == 1 || J == 5) ? V : C.mkNot(V);
  }
  llvm::SmallVector<SymRef, 17> Terms;
  for (unsigned Support : {6u, 7u, 10u, 12u, 13u, 17u, 18u, 22u, 24u, 26u, 30u,
                           32u, 41u, 43u, 46u, 48u, 57u}) {
    llvm::SmallVector<SymRef, 6> Product;
    for (unsigned J = 0; J < X.size(); ++J)
      if (Support & (1u << J))
        Product.push_back(X[J]);
    Terms.push_back(C.mkAnd(Product));
  }
  auto In = C.mkNot(C.mkXor(Terms));
  auto Cost = C.readabilityCost(In);
  unsigned N = 0;
  detail::WorkBudget Work(512);
  auto Out = detail::foldBooleanWord(C, In, {}, Work, &N);
  EXPECT_LT(C.readabilityCost(Out), Cost);
  EXPECT_LE(Work.used(), 512u);
  expectBooleanColumns(C, In, Out);
}

TEST(SymMBAHigherProduct, DoesNotOpenAnUncostedMaskAfterPrefixCancellation) {
  for (unsigned Arity : {2u, 5u}) {
    SymContext C;
    llvm::SmallVector<SymRef, 5> Factors;
    for (unsigned I = 0; I < Arity; ++I)
      Factors.push_back(C.mkVar("x" + std::to_string(I), 32));
    auto P = C.mkAnd(Factors);
    auto Z = C.mkVar("z", 32);
    auto Q = C.mkAnd(P, C.mkNot(Z));
    auto Gate = C.mkAnd(P, Z);
    auto R = C.mkVar("r", 32);
    llvm::SmallVector<SymRef, 16> Tail;
    for (unsigned I = 0; I < 256; ++I)
      Tail.push_back(C.mkVar("h" + std::to_string(I), 32));
    auto Mask = C.mkAnd(Tail);
    auto In = C.mkXor({P, Q, Gate, R, C.mkAnd(R, Mask)});
    // P ^ Q equals Gate. Rebuilding with the untouched Gate
    // would expose R ^ (R & Mask) and reopen all 256 factors.
    (void)C.readabilityCost(In);
    const auto Before = C.numNodes();
    unsigned Inputs = 0;
    detail::WorkBudget Work(Arity == 2 ? 55 : 62);
    EXPECT_EQ(detail::foldBooleanWord(C, In, {}, Work, &Inputs), In);
    EXPECT_EQ(C.numNodes(), Before);
  }
}

TEST(SymMBAHigherProduct, ChecksOneSignedProductWhenThePrefixHasNoPairs) {
  for (unsigned W : {129u, 513u}) {
    for (bool Invert : {false, true}) {
      SymContext C;
      std::array<SymRef, 6> X;
      for (unsigned I = 0; I < X.size(); ++I)
        X[I] = C.mkVar("x" + std::to_string(I), W);
      llvm::SmallVector<SymRef, 20> Terms;
      // All supports have size three, so no two differ by one
      // literal. An unopened term must not be dropped from the XOR.
      for (unsigned I = 0; I < 4; ++I)
        for (unsigned J = I + 1; J < 5; ++J)
          for (unsigned K = J + 1; K < 6; ++K)
            Terms.push_back(C.mkAnd(
                {C.mkNot(X[I]), C.mkNot(X[J]), Invert ? C.mkNot(X[K]) : X[K]}));
      auto In = C.mkXor(Terms);
      if (Invert)
        In = C.mkNot(In);
      auto Cost = C.readabilityCost(In);
      unsigned Arity = 0;
      detail::WorkBudget Work(128);
      auto Out = detail::foldBooleanWord(C, In, {}, Work, &Arity);
      EXPECT_LE(Work.used(), 128u);
      EXPECT_LT(C.readabilityCost(Out), Cost);
      expectBooleanColumns(C, In, Out);
      Terms.front() = Invert ? C.mkOr({X[0], X[1], X[2]})
                             : C.mkAnd(C.mkNot(C.mkOr(X[0], X[1])), X[2]);
      EXPECT_EQ(Out, C.mkXor(Terms));
    }
  }
}

TEST(SymMBAHigherProduct, PricesProofAndScoreAtTheWordSearchBoundary) {
  for (unsigned W : {9217u, 3073u, 3585u}) {
    const bool Local = W == 9217;
    const unsigned Pivot = Local ? 147 : 386;
    for (unsigned Limit : {Pivot - 1, Pivot, 2 * Pivot}) {
      SCOPED_TRACE(::testing::Message() << W << '/' << Limit);
      // Every run must pay for its own reconstruction and proof.
      SymContext C;
      SymRef In;
      if (Local) {
        auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
             U = C.mkVar("u", W);
        In = C.mkXor({X, Y, Z, C.mkAnd(X, U), C.mkAnd(Y, U)});
      } else {
        auto Expr = parseSymExpr(
            C,
            "~(~u^(~x&~u)^(~x&~y&~u)^(~z&~u)^(~y&~z&~u)^(~x&~y&~z&~u)"
            "^(~x&~y&~v)^(~y&~z&~v)^(~x&~y&~z&~v)^(~u&~v)^(~z&~u&~v)^(~x&~z&~u&"
            "~v))",
            W);
        ASSERT_TRUE(Expr.ok());
        In = Expr.Root;
      }
      C.readabilityCost(In);
      detail::WorkBudget Work(Limit);
      unsigned Inputs = 0;
      auto Out =
          detail::foldBooleanWord(C, In, {}, Work, Local ? &Inputs : nullptr);
      EXPECT_LE(C.readabilityCost(Out), Local ? 8u : 31u) << Work.used();
      EXPECT_LE(Work.used(), Limit);
      const auto N = Local ? 4u : 5u;
      if (Local)
        EXPECT_EQ(Inputs, N);
      expectBooleanColumns(C, In, Out);
    }
  }
}

TEST(SymMBAHigherProduct, FactorsOnlyTheTwoProvenEndsOnAShortAllowance) {
  for (bool Masked : {false, true}) {
    SymContext C;
    auto S = C.mkXor(C.mkVar("x", 32), C.mkVar("y", 32)), G = C.mkVar("g", 32);
    auto A = C.mkAnd(S, G), B = C.mkAnd(S, C.mkNot(G));
    llvm::SmallVector<SymRef, 8> V;
    for (unsigned I = 0; I < 24; ++I)
      V.push_back(C.mkVar("u" + std::to_string(I), 32));
    auto D = C.mkAnd(V);
    auto L = C.mkAnd(D, Masked ? C.mkConst(32, 0xaaaa) : G);
    auto H = C.mkAnd(D, Masked ? C.mkConst(32, 0x5555) : C.mkNot(G));
    auto E =
        C.mkAdd({C.mkMul({A, A, L}), C.mkMul({A, A, H}), C.mkMul({B, B, B})});
    C.readabilityCost(E);
    auto Out = foldPowerRow(C, E, 64);
    if (Masked) {
      EXPECT_EQ(Out, E);
    } else {
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E));
      EXPECT_EQ(Out,
                C.mkAdd(C.mkMul({A, A, C.mkAdd(L, H)}), C.mkMul({B, B, B})));
    }
  }
}

TEST(SymMBAHigherProduct, DefersAnInnerSumThatSortsBeforeBothEndpoints) {
  constexpr unsigned W = 4;
  SymContext C;
  auto S = C.mkVar("s", W), M = C.mkVar("m", W), G = C.mkVar("g", W);
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto P = C.mkAnd(S, G), Q = C.mkAnd(S, C.mkNot(G));
  auto Three = C.mkConst(W, 3);
  auto Inner = C.mkAdd({C.mkMul({P, P, P}), C.mkMul({Three, P, P, Q}),
                        C.mkMul({Three, P, Q, Q}), C.mkMul({Q, Q, Q})});
  // Addition orders products by unscaled base, not by insertion order.
  auto Tail = C.mkMul({A, B, Inner});
  auto Root = C.mkAdd({C.mkMul({A, A, A}), C.mkMul({C.mkConst(W, 2), A, A, B}),
                       C.mkMul({A, B, B}), Tail});
  ASSERT_EQ(C.operand(Root, 0), Tail);
  auto Out = foldPowerRow(C, Root, 512);
  auto Bound = C.mkAdd(C.mkMul({A, S, S}), C.mkMul({A, B, S, S, S}));
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Bound));
  EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Root));
  SymEvalPlan Before(C, Root), After(C, Out);
  for (unsigned I = 0; I < 16; ++I)
    for (unsigned J = 0; J < 16; ++J)
      for (unsigned K = 0; K < 16; ++K) {
        unsigned Want = (I & J) * I * I * (1 + (I & ~J) * I);
        ASSERT_EQ(Before.evalU64({I, J, K}), Want & 15);
        ASSERT_EQ(After.evalU64({I, J, K}), Want & 15);
      }
}

TEST(SymMBAHigherProduct, SharesAWordScaleAcrossSignedEndpointCorrections) {
  constexpr unsigned W = 8;
  for (unsigned Scale : {253u, 74u})
    for (bool Both : {false, true})
      for (unsigned Miss : {0u, 1u, 255u}) {
        SCOPED_TRACE(::testing::Message()
                     << Scale << '/' << Both << '/' << Miss);
        SymContext C;
        auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
        auto Z = C.mkVar("z", W), M = C.mkVar("m", W);
        auto P = C.mkAnd(X, Y), Q = C.mkAnd(Y, Z), R = C.mkAnd(X, Z);
        auto S = C.mkOr({P, Q, R}), T = C.mkXor({P, Q, R});
        auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
        auto U = C.mkAnd(T, M), V = C.mkAnd(T, C.mkNot(M));
        // D lies in B. The perturbed factors are A+D and optionally B-D.
        auto D = C.mkAnd({X, Y, Z, C.mkNot(M)});
        auto Gate = C.mkXor(M, D);
        auto F = C.mkAnd(T, Gate), H = Both ? C.mkAnd(T, C.mkNot(Gate)) : B;
        auto K = C.mkConst(W, Scale);
        // 4*74 wraps. Its neighbors are not multiples of the even scale.
        unsigned Layer = (Scale * (Both ? 4 : 2) + Miss) & 255;
        auto L = C.mkConst(W, (4 * Scale + Layer) & 255);
        auto N = C.mkConst(W, (6 * Scale + 2 * Layer) & 255);
        auto Root = C.mkAdd({C.mkMul({K, A, A, A, F}), C.mkMul({L, A, A, A, B}),
                             C.mkMul({N, U, U, V, V}), C.mkMul({L, A, B, B, B}),
                             C.mkMul({K, B, B, B, H})});
        auto Out = foldPowerRow(C, Root, 10000);
        if (!Miss) {
          auto Base =
              C.mkAdd(C.mkMul({K, S, S}), C.mkMul({C.mkConst(W, Layer), A, B}));
          auto Tail = C.mkMul({K, A, A, A});
          if (Both)
            Tail = C.mkSub(Tail, C.mkMul({K, B, B, B}));
          auto Separate = C.mkAdd(C.mkMul({S, S, Base}), C.mkMul(D, Tail));
          EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Separate));
        }
        SymEvalPlan Before(C, Root), After(C, Out);
        // Every pair of adjacent Boolean assignments, repeated across the byte.
        for (unsigned I = 0; I < 256; ++I) {
          auto Lane = [&](unsigned J) { return ((I >> J) & 3u) * 85ULL; };
          auto X0 = Lane(0), Y0 = Lane(2), Z0 = Lane(4), Gate0 = Lane(6);
          auto Word = (X0 & Y0) | (X0 & Z0) | (Y0 & Z0);
          auto Left = Word & Gate0, Right = Word & ~Gate0;
          auto Bit = X0 & Y0 & Z0 & ~Gate0;
          auto Diff = Left * Left * Left - (Both ? Right * Right * Right : 0);
          auto Want =
              Word * Word * (Scale * Word * Word + Layer * Left * Right) +
              Scale * Bit * Diff;
          ASSERT_EQ(Before.evalU64({X0, Y0, Z0, Gate0}), Want & 255);
          ASSERT_EQ(After.evalU64({X0, Y0, Z0, Gate0}), Want & 255);
        }
      }
}

TEST(SymMBAHigherProduct, KeepsTheTablePathWhenTheLocalRootDoesNotFit) {
  constexpr unsigned W = 65537;
  SymContext C;
  auto A = C.mkVar("a", W), B = C.mkVar("b", W);
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto E = C.mkXor({A, B, X, Y, C.mkAnd(A, B), C.mkAnd(X, Y)});
  C.readabilityCost(E);
  detail::WorkBudget Work(512);
  unsigned N = 0;
  auto Out = detail::foldBooleanWord(C, E, {}, Work, &N);
  EXPECT_EQ(N, 4u);
  EXPECT_LE(Work.used(), 512u);
  auto Expected = C.mkXor(C.mkOr(A, B), C.mkOr(X, Y));
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
  for (unsigned Mask = 0; Mask < 16; ++Mask) {
    llvm::SmallVector<llvm::APInt, 4> Args;
    for (unsigned I = 0; I != 4; ++I)
      Args.push_back(Mask & (1u << I) ? llvm::APInt::getAllOnes(W)
                                      : llvm::APInt(W, 0));
    EXPECT_EQ(C.eval(Out, Args), C.eval(Expected, Args));
  }
}

TEST(SymMBAHigherProduct, ProvesPolarityBeforeGroupingMatchingSupports) {
  // One input changes sign between products in the second word.
  // Equal variable sets alone do not prove equal Boolean columns.
  for (auto Text :
       {"~(y^z^(y&z)^u^(x&y&u)^(z&u)^(y&z&u)^v^(x&v)^(z&v)^(x&z&v)"
        "^(y&z&v)^(x&y&z&v)^(x&u&v)^(x&y&u&v)^(z&u&v)^(x&z&u&v)"
        "^(y&z&u&v)^(x&y&z&u&v))",
        "~(~x^(~x&y)^(~x&z)^~u^(~x&y&~u)^(z&~u)^(~x&z&~u)^(~x&y&z&~u)"
        "^~v^(~x&~v)^(~x&y&~v)^(~x&~u&~v)^(~x&y&~u&~v)^(z&~u&~v)^(~x&z&~u&~v)"
        ")"}) {
    SymContext C;
    auto Input = parseSymExpr(C, Text, 8);
    ASSERT_TRUE(Input.ok());
    auto Cost = C.readabilityCost(Input.Root);
    detail::WorkBudget Work(128);
    unsigned N = 0;
    auto Out = detail::foldBooleanWord(C, Input.Root, {}, Work, &N);
    EXPECT_EQ(N, 5u);
    EXPECT_LT(C.readabilityCost(Out), Cost);
    EXPECT_LE(Work.used(), 128u);
    for (unsigned Mask = 0; Mask < 32; ++Mask) {
      std::array<uint64_t, 5> Args{};
      for (unsigned I = 0; I < 5; ++I)
        Args[I] = (Mask & (1u << I)) ? 255 : 0;
      EXPECT_EQ(C.evalU64(Out, Args), C.evalU64(Input.Root, Args));
    }
  }
}

TEST(SymMBAHigherProduct, FailedViewRefinementCannotBorrowFromThePowerRow) {
  for (unsigned Limit = 64; Limit <= 144; ++Limit) {
    SCOPED_TRACE(Limit);
    constexpr unsigned W = 65;
    SymContext C;
    auto P = C.mkVar("p", W), Q = C.mkVar("q", W), Y = C.mkVar("y", W);
    auto U = C.mkVar("u", W), G = C.mkVar("g", W);
    // X is one column, but its nontrivial shift source is not a
    // free literal when rebuilding the single differing assignment.
    auto X = C.mkLShr(C.mkAdd(P, Q), P);
    auto S = C.mkOr({X, Y, U}),
         T = C.mkNot(C.mkAnd({C.mkNot(X), C.mkNot(Y), C.mkNot(U)}));
    auto A = C.mkAnd(S, G), B = C.mkAnd(S, C.mkNot(G));
    auto Z = C.mkAnd(C.mkOr(Y, U), G), Other = C.mkAnd(T, C.mkNot(G));
    auto K = C.mkConst(W, 3);
    auto E = C.mkAdd({C.mkMul({A, A, Z}), C.mkMul({K, A, A, B}),
                      C.mkMul({K, A, B, B}), C.mkMul({B, B, Other})});
    C.readabilityCost(E);
    detail::WorkBudget Budget(Limit);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldPartitionPowers(C, E, {}, Budget, Status);
    // An oversized child charge is clipped to the parent allowance.
    // Checking used() alone would therefore miss an overdraw.
    EXPECT_FALSE(Budget.exhausted());
    EXPECT_LE(Budget.used(), Limit);
    for (unsigned I : {0u, 1u, 64u, 65u}) {
      llvm::SmallVector<llvm::APInt, 5> Args{
          llvm::APInt(W, I), llvm::APInt::getSignMask(W), llvm::APInt(W, 0),
          llvm::APInt(W, 3), llvm::APInt::getAllOnes(W)};
      EXPECT_EQ(C.eval(Out, Args), C.eval(E, Args));
    }
  }
}

TEST(SymMBAHigherProduct, RejectsAnInvalidPivotWithoutAbandoningItsPeers) {
  for (bool Mixed : {false, true}) {
    SymContext C;
    const unsigned W = Mixed ? 64 : 4097;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W), X = C.mkVar("x", W),
         Y = C.mkVar("y", W);
    auto R = C.mkAnd(A, Y), P = C.mkAnd(B, X), Q = C.mkAnd({A, C.mkNot(B), X}),
         S = C.mkAnd({A, B, Y});
    auto E = Mixed ? C.mkXor({R, P, Q, S})
                   : C.mkXor({C.mkAnd(A, B), C.mkAnd(A, X), R});
    auto Cost = C.readabilityCost(E);
    const size_t Limit = Mixed ? 128 : 160;
    detail::WorkBudget Work(Limit);
    unsigned N = 0;
    auto Out = detail::foldBooleanWord(C, E, {}, Work, &N);
    EXPECT_EQ(N, 4u);
    EXPECT_LT(C.readabilityCost(Out), Cost);
    EXPECT_LE(Work.used(), Limit);
    expectBooleanColumns(C, E, Out);
  }
}

TEST(SymMBAHigherProduct, KeepsTheSelectorLiveWhenTheSourceIsTooWide) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
       G = C.mkVar("g", W);
  auto P = C.mkXor({X, Y, Z}), T = C.mkAnd({X, Y, Z});
  // Intern a different tail before L so the only plain arm
  // can also be the very last term of the XOR.
  auto Tail = C.mkAnd(G, C.mkXor(X, Y));
  auto L = C.mkAnd(P, C.mkNot(T));
  llvm::SmallVector<SymRef, 64> Terms;
  for (unsigned I = 0; I != 64; ++I)
    Terms.push_back(C.mkVar("s" + std::to_string(I), W));
  auto S = C.mkXor(Terms);
  for (auto M : {C.mkXor(L, C.mkAnd(G, L)), C.mkXor(L, Tail)}) {
    auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
    auto E = C.mkAdd({C.mkMul({A, A, B}), C.mkMul({C.mkConst(W, 2), A, B, B}),
                      C.mkMul({B, B, B})});
    auto Ref = C.mkMul({S, S, B});
    C.readabilityCost(E);
    auto Out = foldPowerRow(C, E, 128);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Ref));
    std::mt19937_64 Random(27);
    for (unsigned I = 0; I != 32; ++I) {
      llvm::SmallVector<llvm::APInt, 68> Args;
      for (unsigned J = 0; J != 68; ++J)
        Args.push_back(llvm::APInt(W, Random()).rotl(I));
      EXPECT_EQ(C.eval(Out, Args), C.eval(E, Args));
    }
  }
}

TEST(SymMBAHigherProduct, OpensJustTheAffordableParityArm) {
  for (bool Match : {false, true}) {
    constexpr unsigned W = 32;
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
         G = C.mkVar("g", W), H = C.mkVar("h", W);
    auto P = C.mkXor({X, Y, Z}), T = C.mkAnd({X, Y, Match ? Z : C.mkNot(Z)});
    auto L = C.mkAnd(P, C.mkNot(T));
    auto S = C.mkXor({L, C.mkAnd(G, L), C.mkAnd(H, C.mkXor(X, Y)),
                      C.mkAnd(X, C.mkXor(Y, G))});
    auto A = C.mkAnd(S, H), B = C.mkAnd(S, C.mkNot(H));
    auto E = C.mkAdd({C.mkMul({A, A, B}), C.mkMul({C.mkConst(W, 2), A, B, B}),
                      C.mkMul({B, B, B})});
    auto Ref = C.mkMul({S, S, B});
    C.readabilityCost(E);
    detail::WorkBudget Budget(40);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldPartitionPowers(C, E, {}, Budget, Status);
    EXPECT_FALSE(Budget.exhausted());
    EXPECT_EQ(Status, detail::ProductFold::Partial);
    if (Match)
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Ref));
    else
      EXPECT_EQ(Out, Ref);
    expectBooleanColumns(C, E, Out);
  }
}

TEST(SymMBAHigherProduct, ChargesWideMasksExposedByBothProductJoins) {
  for (bool Inner : {false, true}) {
    size_t Last = 0;
    for (unsigned W : {8705u, 9217u}) {
      SymContext C;
      auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W),
           F = C.mkVar("f", W), Q = C.mkVar("q", W);
      auto P = C.mkAnd({A, B, D, F}), G = C.mkNot(Q);
      auto E = Inner ? C.mkXor({A, C.mkAnd(A, G), P, C.mkAnd(P, G)})
                     : C.mkXor({A, P, C.mkAnd(P, G)});
      C.readabilityCost(E);
      unsigned N = 0;
      detail::WorkBudget Work(146);
      auto Out = detail::foldBooleanWord(C, E, {}, Work, &N);
      EXPECT_EQ(N, 5u);
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E));
      // In both joins, A ^ (A & mask) materializes the residual
      // mask and a new AND, in addition to the XOR and the gate.
      if (Last)
        EXPECT_GE(Work.used(), Last + 4);
      Last = Work.used();
      EXPECT_FALSE(Work.exhausted());
      expectBooleanColumns(C, E, Out);
    }
  }
}

TEST(SymMBAHigherProduct, GroupsDisjointProductsButNeverSpendsOneTermTwice) {
  for (bool Shared : {false, true}) {
    SymContext C;
    auto S = C.mkXor(C.mkVar("x", 32), C.mkVar("y", 32)), G = C.mkVar("g", 32);
    auto A = C.mkAnd(S, G), B = C.mkAnd(S, C.mkNot(G));
    llvm::SmallVector<SymRef, 8> V;
    for (unsigned I = 0; I < 8; ++I)
      V.push_back(C.mkVar("u" + std::to_string(I), 32));
    auto L = C.mkAnd(V);
    auto X = C.mkMul({A, A, A}), Y = C.mkMul({B, B, B});
    // A second independent summand rules out the single-remainder
    // path. Both axes then nominate the same A*B*L product.
    auto Rest = C.mkMul(
        {C.mkAnd(V[0], V[1]), C.mkAnd(V[2], V[3]), C.mkAnd(V[4], V[5])});
    auto E = Shared ? C.mkAdd({X, Y, C.mkMul({A, B, L}), Rest})
                    : C.mkAdd({X, Y, C.mkMul({A, A, L}), C.mkMul({B, B, L})});
    C.readabilityCost(E);
    auto Out = foldPowerRow(C, E, 80);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E));
    if (Shared) {
      auto U = C.mkMul(A, C.mkAdd(C.mkMul(A, A), C.mkMul(B, L)));
      auto W = C.mkMul(B, C.mkAdd(C.mkMul(B, B), C.mkMul(A, L)));
      EXPECT_TRUE(Out == C.mkAdd({U, Y, Rest}) || Out == C.mkAdd({X, W, Rest}));
    } else {
      auto U = C.mkMul({A, A, C.mkAdd(A, L)});
      auto W = C.mkMul({B, B, C.mkAdd(B, L)});
      EXPECT_EQ(Out, C.mkAdd(U, W));
    }
    SymEvalPlan Before(C, E), After(C, Out);
    for (uint64_t M : {0u, 1u, 0x55555555u, 0xffffffffu}) {
      std::array<uint64_t, 11> Args;
      Args.fill(0xffffffffu);
      Args[0] = 0x13254687;
      Args[1] = 0x21032176;
      Args[2] = M;
      EXPECT_EQ(After.evalU64(Args), Before.evalU64(Args));
    }
  }
}

TEST(SymMBAHigherProduct, TriesTheOtherEndWhenOneTailStartsWithAMask) {
  SymContext C;
  auto X = C.mkVar("x", 32), Y = C.mkVar("y", 32), M = C.mkVar("m", 32);
  auto S = C.mkXor(X, Y), A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto F = C.mkAnd(X, C.mkConst(32, 5)), G = C.mkAnd(X, Y);
  auto L = C.mkMul({A, A, A}), R = C.mkMul({A, A, F});
  auto E = C.mkAdd({L, R, C.mkMul({B, B, B}), C.mkMul({B, B, G})});
  C.readabilityCost(E);
  auto Out = foldPowerRow(C, E, 96);
  EXPECT_EQ(Out, C.mkAdd({L, R, C.mkMul({B, B, C.mkAdd(B, G)})}));
  expectBooleanColumns(C, E, Out);
}

TEST(SymMBAHigherProduct, CanFactorBothEndsWithoutPayingForUnopenedColumns) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), M = C.mkVar("m", W);
  auto S = C.mkXor(X, Y), A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto F = C.mkAnd(X, Y), G = C.mkAnd(X, M), H = C.mkAnd(Y, M);
  auto Power = [&](SymRef V, SymRef Tail) {
    return C.mkMul({V, V, V, V, V, V, V, Tail});
  };
  llvm::SmallVector<SymRef, 9> Terms{
      C.mkMul({F, F, F, F, G, G, G, G}), C.mkMul({F, F, F, F, H, H, H, H}),
      C.mkMul({G, G, G, G, H, H, H, H}), C.mkMul({F, F, F, G, G, G, H, H}),
      C.mkMul({F, F, G, G, G, H, H, H})};
  auto In = Terms;
  In.append({Power(A, A), Power(A, F), Power(B, B), Power(B, F)});
  auto E = C.mkAdd(In);
  C.readabilityCost(E);
  auto Out = foldPowerRow(C, E, 128);
  Terms.append({Power(A, C.mkAdd(A, F)), Power(B, C.mkAdd(B, F))});
  EXPECT_EQ(Out, C.mkAdd(Terms));
  expectBooleanColumns(C, E, Out);
}

TEST(SymMBAHigherProduct, SharesDenseSourceAndSelectorAcrossBudgetTiers) {
  constexpr unsigned W = 65;
  size_t Previous = 0, Small = 0;
  for (size_t Limit : {512u, 1024u, 2048u}) {
    SCOPED_TRACE(Limit);
    SymContext C;
    std::array<SymRef, 6> V;
    for (unsigned I = 0; I < V.size(); ++I)
      V[I] = C.mkVar("v" + std::to_string(I), W);
    // Each leaf selects exactly one of three signed inputs. Exchange
    // the data and control triples for the second Boolean network.
    auto Network = [&](unsigned Base, std::array<unsigned, 8> Order) {
      std::array<SymRef, 8> T;
      for (unsigned I = 0; I < T.size(); ++I) {
        std::array<SymRef, 3> L;
        for (unsigned J = 0; J < L.size(); ++J) {
          auto X = V[Base + J];
          L[J] = Order[I] & (1u << J) ? C.mkNot(X) : X;
        }
        T[I] = C.mkAnd(C.mkXor(L), C.mkNot(C.mkAnd(L)));
      }
      for (unsigned N = 4, J = 3 - Base; N; N /= 2, ++J)
        for (unsigned I = 0; I < N; ++I) {
          auto G = I & 1u ? C.mkNot(V[J]) : V[J];
          T[I] = C.mkXor(T[2 * I], C.mkAnd(G, T[2 * I + 1]));
        }
      return T[0];
    };
    auto S = Network(0, {5, 1, 6, 0, 7, 4, 2, 3});
    auto G = Network(3, {2, 7, 0, 6, 3, 5, 1, 4});
    auto A = C.mkAnd(S, G), B = C.mkAnd(S, C.mkNot(G));
    // S^3 + A*B*S keeps both arms live after the power fold.
    auto Four = C.mkConst(W, 4);
    auto Input = C.mkAdd({C.mkMul({A, A, A}), C.mkMul({B, B, B}),
                          C.mkMul({Four, A, A, B}), C.mkMul({Four, A, B, B})});
    auto Ref = C.mkMul(S, C.mkAdd(C.mkMul(S, S), C.mkMul(A, B)));
    C.readabilityCost(Input);
    MBAOptions Opts;
    Opts.MaxWork = Limit;
    Opts.VerifySamples = 0;
    detail::WorkBudget Budget(Limit);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldPartitionPowers(C, Input, Opts, Budget, Status);
    EXPECT_EQ(Status, detail::ProductFold::Complete);
    EXPECT_FALSE(Budget.exhausted());
    EXPECT_LT(Budget.used(), Limit);
    auto Cost = C.readabilityCost(Out);
    EXPECT_LT(Cost, C.readabilityCost(Ref));
    if (Previous)
      EXPECT_LE(Cost, Previous);
    else
      Small = Cost;
    Previous = Cost;
    expectBooleanColumns(C, Input, Out);
    // Mixed lanes also exercise carries between distinct assignments.
    std::array<llvm::APInt, 6> Args;
    for (unsigned J = 0; J < Args.size(); ++J) {
      Args[J] = llvm::APInt(W, 0);
      for (unsigned I = 0; I < W; ++I)
        if (I & (1u << J))
          Args[J].setBit(I);
    }
    EXPECT_EQ(C.eval(Out, Args), C.eval(Ref, Args));
  }
  EXPECT_LT(Previous, Small);
}

// Bit K selects the monomial over exactly the inputs in K's support.
// This builds a dense polynomial without relying on parsing or a solver.
SymRef booleanRow(SymContext &C, std::array<SymRef, 6> V, uint64_t Terms) {
  llvm::SmallVector<SymRef, 64> Row;
  while (Terms) {
    unsigned K = std::countr_zero(Terms);
    llvm::SmallVector<SymRef, 6> Product;
    for (unsigned I = 0; I != V.size(); ++I)
      if (K & (1u << I))
        Product.push_back(V[I]);
    Row.push_back(Product.size() == 1 ? Product.front() : C.mkAnd(Product));
    Terms &= Terms - 1;
  }
  return C.mkNot(C.mkXor(Row));
}

TEST(SymMBAHigherProduct, FactorsSignedSubgroupsOnBothSidesOfAPivot) {
  for (unsigned W : {8u, 65u, 4097u}) {
    for (unsigned Sign : {0u, 5u, 31u}) {
      SymContext C;
      std::array<SymRef, 6> V;
      for (unsigned I = 0; I != V.size(); ++I) {
        auto X = C.mkVar("v" + std::to_string(I), W);
        V[I] = Sign & (1u << I) ? X : C.mkNot(X);
      }
      // V5 times all subsets of V0..V4: the XOR factors into V5
      // and five complements. Also try two overlapping support cubes
      // and a single missing term inside the larger cube.
      for (uint64_t Mask : {0xffffffff00000000ULL, 0x00ffffff00ff0000ULL,
                            0xffffefff00000000ULL}) {
        SCOPED_TRACE(::testing::Message() << W << '/' << Sign << '/' << Mask);
        auto E = booleanRow(C, V, Mask);
        auto Before = C.readabilityCost(E);
        unsigned N = 0;
        detail::WorkBudget Work(512);
        auto T = detail::foldBooleanWord(C, E, {}, Work, &N);
        EXPECT_EQ(N, 6u);
        EXPECT_LE(Work.used(), 512u);
        if (Mask == 0xffffffff00000000ULL) {
          auto Expected =
              C.mkNot(C.mkAnd({C.mkNot(V[0]), C.mkNot(V[1]), C.mkNot(V[2]),
                               C.mkNot(V[3]), C.mkNot(V[4]), V[5]}));
          EXPECT_EQ(T, Expected);
        } else
          EXPECT_LT(3 * C.readabilityCost(T), Before);
        expectBooleanColumns(C, E, T);
      }
    }
  }
}

TEST(SymMBAHigherProduct, AllowsADirectSplitAfterRepeatedLiteralReads) {
  SymContext C;
  std::array<SymRef, 6> V;
  for (unsigned I = 0; I != V.size(); ++I)
    V[I] = C.mkNot(C.mkVar("v" + std::to_string(I), 64));
  auto E = booleanRow(C, V, 0xeeee570fea2d945aULL);
  C.readabilityCost(E);
  detail::WorkBudget Work(1024);
  unsigned N = 0;
  auto T = detail::foldBooleanWord(C, E, {}, Work, &N);
  EXPECT_EQ(N, 6u);
  EXPECT_LT(C.readabilityCost(T), C.readabilityCost(E) / 3);
  EXPECT_LT(Work.used(), 1024u);
  expectBooleanColumns(C, E, T);
}

TEST(SymMBAHigherProduct, KeepsTheWideSourceTableAfterProvingAnAlias) {
  constexpr unsigned W = 16385;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto D = C.mkVar("d", W), F = C.mkVar("f", W);
  // U implies P. A single polarized arm has no gated partner, but
  // the source column still reduces to P ^ ~D without a literal mask.
  auto P = C.mkXor({X, Y, Z}), U = C.mkAnd({X, Y, Z});
  auto S = C.mkXor({C.mkAnd(P, C.mkNot(U)), U, C.mkNot(D)});
  auto M = C.mkXor(F, C.mkAnd(X, Y));
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  // X ^ Y ^ (X | Y) = X & Y, so L replaces both copies of A in 3*A*A*B.
  auto L = C.mkAnd(S, C.mkXor({F, X, Y, C.mkOr(X, Y)}));
  auto K = C.mkConst(W, 3);
  auto In = C.mkAdd({C.mkMul({A, A, A}), C.mkMul({K, A, B, B}),
                     C.mkMul({K, L, L, B}), C.mkMul({B, B, B})});
  auto Out = foldPowerRow(C, In, 512);
  auto T = C.mkXor(P, C.mkNot(D));
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(C.mkMul({T, T, T})));
  expectBooleanColumns(C, In, Out);
  // Unlike uniform columns, A=1 and B=2 make both mixed products live.
  std::array Args{llvm::APInt(W, 3), llvm::APInt(W, 1), llvm::APInt(W, 1),
                  llvm::APInt::getAllOnes(W), llvm::APInt(W, 0)};
  EXPECT_EQ(C.eval(In, Args), llvm::APInt(W, 27));
  EXPECT_EQ(C.eval(Out, Args), C.eval(In, Args));
}

TEST(SymMBAHigherProduct, FitsSignedCarryAndMuxInOnePowerRowBudget) {
  for (unsigned W : {65u, 8193u})
    for (unsigned Fault : {0u, 1u, 2u}) {
      SCOPED_TRACE(::testing::Message() << W << '/' << Fault);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
      auto U = C.mkVar("u", W), V = C.mkVar("v", W), T = C.mkVar("t", W);

      // Break one repeated carry literal or the complementary mux selector.
      auto NX = C.mkNot(X);
      auto Carry = C.mkOr(
          {C.mkAnd(NX, Y), C.mkAnd(Fault == 1 ? X : NX, Z), C.mkAnd(Y, Z)});
      auto Mux = C.mkOr(C.mkAnd(Y, C.mkNot(U)),
                        C.mkAnd(C.mkNot(Fault == 2 ? Z : Y), V));
      auto S = C.mkXor({Carry, C.mkAnd(C.mkNot(U), C.mkNot(V)), C.mkNot(T)});
      auto M = C.mkXor({Mux, C.mkOr(NX, Z), T});
      auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));

      // S * (S*S + A*B) keeps both polarities live after the power fold.
      auto K = C.mkConst(W, 4);
      auto Input = C.mkAdd({C.mkMul({A, A, A}), C.mkMul({K, A, A, B}),
                            C.mkMul({K, A, B, B}), C.mkMul({B, B, B})});
      C.readabilityCost(Input);
      MBAOptions Opts;
      Opts.MaxWork = 256;
      Opts.VerifySamples = 0;
      detail::WorkBudget Budget(Opts.MaxWork);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldPartitionPowers(C, Input, Opts, Budget, Status);
      EXPECT_LE(Budget.used(), Opts.MaxWork);
      if (!Fault) {
        EXPECT_EQ(Status, detail::ProductFold::Complete);
        EXPECT_LT(Budget.used(), Opts.MaxWork);
        auto Word =
            C.mkXor({C.mkOr(Y, Z), C.mkAnd(X, C.mkXor(Y, Z)), C.mkOr(U, V), T});
        auto Gate = C.mkXor({U, C.mkOr(Y, C.mkXor(U, V)), C.mkOr(NX, Z), T});
        auto L = C.mkAnd(Word, Gate), R = C.mkAnd(Word, C.mkNot(Gate));
        auto Target =
            C.mkMul(Word, C.mkAdd(C.mkMul(Word, Word), C.mkMul(L, R)));
        EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Target));
      }
      expectBooleanColumns(C, Input, Out);

      // A*B vanishes on uniform columns. These lanes distinguish S=2
      // from S=3, and (A,B)=(1,2) from (0,3) at the same S=3.
      std::array<llvm::APInt, 6> Args{llvm::APInt(W, 1), llvm::APInt(W, 2),
                                      llvm::APInt(W, 1), llvm::APInt(W, 0),
                                      llvm::APInt(W, 1), llvm::APInt(W, 0)};
      llvm::APInt Want(W, Fault == 1 ? 8 : Fault == 2 ? 33 : 27);
      ASSERT_EQ(C.eval(Input, Args), Want);
      EXPECT_EQ(C.eval(Out, Args), Want);
      for (unsigned J = 0; J < Args.size(); ++J) {
        Args[J] = llvm::APInt(W, 0);
        for (unsigned I = 0; I < W; ++I)
          if (I & (1u << J))
            Args[J].setBit(I);
      }
      EXPECT_EQ(C.eval(Out, Args), C.eval(Input, Args));
    }
}

TEST(SymMBAHigherProduct, SharesOnlyAnExactXorPrefixInTheSameColumnOrder) {
  constexpr unsigned W = 65;
  SymContext C;
  std::array<SymRef, 5> V;
  for (unsigned I = 0; I < V.size(); ++I)
    V[I] = C.mkVar("x" + std::to_string(I), W);
  llvm::SmallVector<SymRef, 20> Terms;
  for (unsigned Mask = 1; Mask <= 20; ++Mask) {
    llvm::SmallVector<SymRef, 5> Factors;
    for (unsigned J = 0; J < V.size(); ++J)
      if (Mask & (1u << J))
        Factors.push_back(V[J]);
    Terms.push_back(C.mkAnd(Factors));
  }
  auto Tail = C.mkAnd(V);
  auto Word = [&](unsigned Skip, bool More) {
    auto Parts = Terms;
    Parts.erase(Parts.begin() + Skip);
    if (More)
      Parts.push_back(Tail);
    return C.mkXor(Parts);
  };
  auto S = Word(6, false), T = Word(6, true), Changed = Word(10, true);
  auto M = C.mkVar("m", W), N = C.mkNot(M);
  auto Check = [&](SymRef Base, SymRef Other, SymRef Difference, size_t Work) {
    std::array Values{C.mkAnd(Base, M), C.mkAnd(Base, N), C.mkAnd(Other, N),
                      C.mkAnd(Difference, N)};
    llvm::SmallVector<SymRef, 6> Inputs;
    std::array<uint64_t, 4> Data;
    detail::BooleanColumns Columns;
    detail::WorkBudget Budget(Work);
    ASSERT_TRUE(Columns.read(C, Base, Values, Data, Inputs, {}, Budget));
    ASSERT_NE(Data[3], 0u);
    EXPECT_EQ(Data[1] ^ Data[2], Data[3]);
    EXPECT_LE(Budget.used(), Work);
  };
  Check(S, T, Tail, 108);
  Check(T, S, Tail, 108);
  // Both endpoints of the prefix match, but a middle gate changed.
  Check(S, Changed, C.mkXor({Terms[6], Terms[10], Tail}), 144);
}

TEST(SymMBAHigherProduct, KeepsAnAffordableMaskedAliasWhenXorTermsDiffer) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), M = C.mkVar("m", W), Y = C.mkVar("y", W);
  auto YM = C.mkAnd(Y, M), XM = C.mkAnd(X, M);
  auto Z = C.mkVar("z", W), ZM = C.mkAnd(Z, M);
  auto S = C.mkXor({X, YM, Z}), T = C.mkXor({X, XM, Z, ZM});
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto L = C.mkAnd(T, C.mkNot(M));
  // L and B agree under the mask even though S and T differ.
  auto In = C.mkAdd({C.mkMul({A, A, A}), C.mkMul({C.mkConst(W, 2), A, A, B}),
                     C.mkMul({A, A, L}), C.mkMul({C.mkConst(W, 3), A, B, B}),
                     C.mkMul({B, B, B})});
  EXPECT_EQ(foldPowerRow(C, In, 72), C.mkMul({S, S, S}));
}

TEST(SymMBAHigherProduct, ReservesCrossProductsOnlyForLiveInnerLayers) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), M = C.mkVar("m", W);
  auto A = C.mkAnd(X, M), B = C.mkAnd(X, C.mkNot(M));
  auto U = llvm::APInt(W, 21), V = llvm::APInt(W, -55, true);
  auto T = llvm::APInt(W, 36);
  auto Row = powerRow(8, U, 1), Right = powerRow(8, V, 0, 1);
  auto Mixed = powerRow(8, T, 1, 1);
  for (unsigned I = 0; I <= 8; ++I)
    Row[I] += Right[I] + Mixed[I];
  auto In = expandedPower(C, A, B, Row);
  auto Out = foldPowerRow(C, In, 88);
  auto Linear = C.mkAdd(C.mkMul(C.mkConst(U), A), C.mkMul(C.mkConst(V), B));
  auto Core = C.mkAdd(C.mkMul(X, Linear), C.mkMul({C.mkConst(T), A, B}));
  auto Bound = C.mkMul({X, X, X, X, X, X, Core});
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Bound));
  auto Restored = C.substitute(
      Out, {{A.index(), A}, {B.index(), B}, {X.index(), C.mkAdd(A, B)}});
  detail::WorkBudget Proof(1u << 20);
  EXPECT_TRUE(detail::proveArithmeticIdentity(C, In, Restored, Proof));
}

TEST(SymMBAHigherProduct, SplitsOnlyAWholeWidthSmallQuadratic) {
  constexpr unsigned W = 129;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto U = C.mkVar("u", W), M = C.mkVar("m", W);
  auto S = C.mkXor({X, C.mkAnd(X, Y), C.mkAnd(Z, U), C.mkAnd(Y, Z),
                    C.mkAnd({X, Y, Z}), C.mkAnd(X, U), C.mkAnd(Y, U)});
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto Scale = [&](int K, SymRef V) {
    return C.mkMul(C.mkConst(llvm::APInt(W, K, true)), V);
  };
  // (3A+5B)(7A-11B) = S*(21A-55B)+36AB, with S=A+B.
  auto L = C.mkAdd(Scale(5, S), Scale(-2, A));
  auto R = C.mkAdd(Scale(-11, S), Scale(18, A));
  auto Expected = C.mkMul({S, S, S, S, S, S, L, R});
  for (bool High : {false, true}) {
    llvm::APInt T(W, 36);
    if (High)
      T.setBit(100);
    auto Row = powerRow(8, llvm::APInt(W, 21), 1);
    auto Right = powerRow(8, llvm::APInt(W, -55, true), 0, 1);
    auto Mixed = powerRow(8, T, 1, 1);
    for (unsigned I = 0; I <= 8; ++I)
      Row[I] += Right[I] + Mixed[I];
    auto In = expandedPower(C, A, B, Row);
    auto Out = foldPowerRow(C, In, 128);
    if (!High)
      EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
    auto Restored = C.substitute(
        Out, {{A.index(), A}, {B.index(), B}, {S.index(), C.mkAdd(A, B)}});
    detail::WorkBudget Proof(1u << 20);
    EXPECT_TRUE(detail::proveArithmeticIdentity(C, In, Restored, Proof));
    std::array Args{llvm::APInt(W, 3), llvm::APInt(W, 0), llvm::APInt(W, 0),
                    llvm::APInt(W, 0), llvm::APInt(W, 1)};
    EXPECT_EQ(C.eval(Out, Args) == C.eval(Expected, Args), !High);
  }
}

TEST(SymMBAHigherProduct, ComparesOnlyEqualSupportsAtTheSignScale) {
  for (unsigned W : {8u, 65u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto K = llvm::APInt::getSignMask(W);
    auto A = C.mkMul({C.mkConst(K + 3), X, X, Y});
    auto B = C.mkMul({C.mkConst(W, 3), X, X, Y});
    auto Right = [&](SymRef Word, const llvm::APInt &Scale) {
      return C.mkAdd(B, C.mkMul({C.mkConst(Scale), X, Word, Word}));
    };
    auto Same = Right(Y, K);
    detail::WorkBudget Enough(8192), Other(8192), Carry(8192);
    EXPECT_TRUE(detail::proveArithmeticIdentity(C, A, Same, Enough));
    EXPECT_FALSE(detail::proveArithmeticIdentity(C, A, Right(Z, K), Other));
    EXPECT_FALSE(
        detail::proveArithmeticIdentity(C, A, Right(Y, K.lshr(1)), Carry));
    ASSERT_NE(Enough.used(), 0u);
    detail::WorkBudget Short(Enough.used() - 1), NoTable(8192);
    EXPECT_FALSE(detail::proveArithmeticIdentity(C, A, Same, Short));
    EXPECT_FALSE(detail::proveArithmeticIdentity(C, A, Same, NoTable, 0));
  }
}

TEST(SymMBAHigherProduct, KeepsOnlyTheObservableParityOfInteriorErrors) {
  for (unsigned W : {8u, 65u, 4097u}) {
    SymContext C;
    auto X = C.mkVar("x", W);
    auto A = C.mkAnd(X, C.mkVar("p", W)), B = C.mkAnd(X, C.mkVar("q", W));
    auto S = C.mkAdd(A, B);
    auto High = C.mkConst(llvm::APInt::getSignMask(W));
    auto Linear =
        C.mkAdd(C.mkMul(C.mkConst(W, 3), A), C.mkMul(C.mkConst(W, 5), B));
    for (bool Mixed : {false, true}) {
      // S^6*(3A+5B), optionally plus 7*A*B*S^5. The masks
      // overlap, so an odd number of sign errors is observable.
      llvm::SmallVector<llvm::APInt, 8> Base;
      for (unsigned V : {3u, 23u, 75u, 135u, 145u, 93u, 33u, 5u})
        Base.emplace_back(W, V);
      auto Tail = C.mkMul(S, Linear);
      if (Mixed) {
        size_t I = 1;
        for (unsigned V : {7u, 35u, 70u, 70u, 35u, 7u})
          Base[I++] += V;
        Tail = C.mkAdd(Tail, C.mkMul({C.mkConst(W, 7), A, B}));
      }
      auto Clean = C.mkMul({S, S, S, S, S, Tail});
      for (unsigned Count : {1u, 2u, 3u}) {
        SCOPED_TRACE(::testing::Message() << W << '/' << Mixed << '/' << Count);
        auto Row = Base;
        for (unsigned I = 0; I < Count; ++I)
          Row[2 + 2 * I].flipBit(W - 1);
        auto Expected =
            Count % 2 ? C.mkAdd(Clean, C.mkMul({High, A, B})) : Clean;
        auto E = expandedPower(C, A, B, Row);
        auto Out = foldPowerRow(C, E, 256);
        EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
        expectBooleanColumns(C, Expected, Out);
        // One bit below the sign is not a parity correction.
        Row[4].flipBit(W - 2);
        E = expandedPower(C, A, B, Row);
        Out = foldPowerRow(C, E, 256);
        std::array<llvm::APInt, 3> Args;
        Args.fill(llvm::APInt(W, 1));
        EXPECT_NE(C.eval(Expected, Args), C.eval(E, Args));
        EXPECT_EQ(C.eval(Out, Args), C.eval(E, Args));
      }
    }
  }
}

TEST(SymMBAHigherProduct, InterleavesSignResidualsOnDifferentSupports) {
  for (unsigned W : {8u, 64u, 65u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto K = llvm::APInt::getSignMask(W);
    auto Scale = C.mkConst(K);
    auto Left = C.mkAdd(C.mkMul({Scale, X, Y}), C.mkMul({Scale, X, Z}));
    auto Right = [&](SymRef Word, SymRef Value) {
      return C.mkAdd(C.mkMul({Scale, X, X, Y}), C.mkMul({Value, X, X, Word}));
    };
    auto Other = Right(Z, Scale);
    detail::WorkBudget Proof(8192), Wrong(8192), Low(8192);
    EXPECT_TRUE(detail::proveArithmeticIdentity(C, Left, Other, Proof));
    EXPECT_FALSE(
        detail::proveArithmeticIdentity(C, Left, Right(X, Scale), Wrong));
    EXPECT_FALSE(detail::proveArithmeticIdentity(
        C, Left, Right(Z, C.mkConst(K + 1)), Low));
    ASSERT_GT(Proof.used(), 0u);
    detail::WorkBudget Short(Proof.used() - 1);
    EXPECT_FALSE(detail::proveArithmeticIdentity(C, Left, Other, Short));
  }
}

TEST(SymMBAHigherProduct, KeepsAnEndpointResidualBesideAMixedLayer) {
  for (unsigned W : {8u, 65u, 513u})
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(::testing::Message() << W << '/' << Reverse);
      SymContext C;
      auto X = C.mkVar("x", W), M = C.mkVar("m", W);
      auto A = C.mkAnd(X, M), B = C.mkAnd(X, C.mkNot(M));
      auto P = Reverse ? B : A, Q = Reverse ? A : B;
      // X^4 * (X*(13P - 5Q) - 60PQ) has no P^5 Q term. The
      // separate Q^6 residual must not change that missing column.
      auto Row = powerRow(6, llvm::APInt(W, 13), 1);
      auto Right = powerRow(6, -llvm::APInt(W, 5), 0, 1);
      auto Inner = powerRow(6, -llvm::APInt(W, 60), 1, 1);
      for (unsigned I = 0; I <= 6; ++I)
        Row[I] += Right[I] + Inner[I];
      ASSERT_TRUE(Row[1].isZero());
      auto Delta = llvm::APInt::getOneBitSet(W, W - 4);
      Row[6] -= Delta;
      auto Root = expandedPower(C, P, Q, Row);
      auto Linear = C.mkAdd(C.mkMul(C.mkConst(W, 13), P),
                            C.mkMul(C.mkConst(-llvm::APInt(W, 5)), Q));
      auto Layer = C.mkAdd(C.mkMul(X, Linear),
                           C.mkMul({C.mkConst(-llvm::APInt(W, 60)), P, Q}));
      auto Limit = C.mkAdd(C.mkMul({X, X, X, X, Layer}),
                           C.mkMul({C.mkConst(-Delta), Q, Q, Q, Q, Q, Q}));
      EXPECT_EQ(foldPowerRow(C, Root, 1), Root);
      for (auto Cap : {128u, 65536u}) {
        auto Out = foldPowerRow(C, Root, Cap);
        EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Limit));
        auto Expanded = C.substitute(
            Out, {{A.index(), A}, {B.index(), B}, {X.index(), C.mkAdd(A, B)}});
        detail::WorkBudget Proof(1u << 20);
        EXPECT_TRUE(detail::proveArithmeticIdentity(C, Root, Expanded, Proof));
      }

      // P=2 and Q=1 keep the perturbation observable. On a wide
      // word both the lowest and the highest limbs still agree.
      Row[3].flipBit(W > 128 ? 64 : W - 4);
      auto Near = expandedPower(C, P, Q, Row);
      std::array<llvm::APInt, 2> V{llvm::APInt(W, 3),
                                   llvm::APInt(W, Reverse ? 1 : 2)};
      ASSERT_NE(C.eval(Root, V), C.eval(Near, V));
      EXPECT_EQ(C.eval(foldPowerRow(C, Near, 65536), V), C.eval(Near, V));
    }
}

TEST(SymMBAHigherProduct, RefactorsSeparateRowsBeforeOpeningTheirViews) {
  for (unsigned W : {19u, 65u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto M = C.mkVar("m", W), N = C.mkVar("n", W);
    auto U = C.mkZExt(
        C.mkExtract(C.mkLShr(X, C.mkAnd(Y, C.mkConst(W, 3))), 1, W - 3), W);
    auto V = C.mkSExt(C.mkExtract(Y, 2, W - 2), W);
    auto A = C.mkAnd(U, M), B = C.mkAnd(U, C.mkNot(M));
    auto P = C.mkAnd(V, N), Q = C.mkAnd(V, C.mkNot(N));
    auto K = powerRow(3, llvm::APInt(W, 3));
    K[0] += 2;
    auto Left = expandedPower(C, A, B, K);
    auto Right = expandedPower(C, P, Q, powerRow(2, llvm::APInt(W, 1)));
    auto E = C.mkMul(Left, Right);
    auto Ref = C.mkMul({C.mkAdd(C.mkMul({C.mkConst(W, 3), U, U, U}),
                                C.mkMul({C.mkConst(W, 2), A, A, A})),
                        V, V});
    MBAOptions Opts;
    Opts.MaxWork = 128;
    auto R = simplifyMBADeep(C, E, Opts);
    EXPECT_LE(R.Work, Opts.MaxWork);
    EXPECT_LE(C.readabilityCost(R.Expr), C.readabilityCost(Ref));
    expectBooleanColumns(C, E, R.Expr);
    std::array<llvm::APInt, 4> Args;
    for (unsigned I = 0; I < 16; ++I) {
      for (unsigned J = 0; J < Args.size(); ++J)
        Args[J] = llvm::APInt::getAllOnes(W).udiv(uint64_t(2 * I + J + 3));
      EXPECT_EQ(C.eval(E, Args), C.eval(R.Expr, Args));
      EXPECT_EQ(C.eval(E, Args), C.eval(Ref, Args));
    }
    EXPECT_EQ(foldPowerRow(C, E, 2), E);
    Opts.MaxTableBytes = 0;
    detail::WorkBudget Budget(Opts.MaxWork);
    auto Status = detail::ProductFold::Partial;
    EXPECT_EQ(detail::foldPartitionPowers(C, E, Opts, Budget, Status), E);
    EXPECT_EQ(Budget.used(), 0u);
  }
}

TEST(SymMBAHigherProduct, ReservesTheProductOfTwoWideRowScales) {
  constexpr unsigned W = 4097;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto M = C.mkVar("m", W);
  auto Row = [&](SymRef S, const llvm::APInt &K) {
    return expandedPower(C, C.mkAnd(S, M), C.mkAnd(S, C.mkNot(M)),
                         powerRow(2, K));
  };
  auto K = llvm::APInt::getAllOnes(W).udiv(3);
  auto L = llvm::APInt::getAllOnes(W).udiv(5);
  auto E = C.mkMul(Row(X, K), Row(Y, L));
  auto Ref = C.mkMul({C.mkConst(K * L), X, X, Y, Y});
  auto Low = foldPowerRow(C, E, 512);
  EXPECT_NE(Low, Ref);
  EXPECT_LT(C.readabilityCost(Low), C.readabilityCost(E));
  expectBooleanColumns(C, E, Low);
  EXPECT_EQ(foldPowerRow(C, E, 8192), Ref);
  // A repeated factor reuses the row proof but not its scale product.
  auto Twice = C.mkMul(Row(X, K), Row(X, K));
  auto Square = C.mkMul({C.mkConst(K * K), X, X, X, X});
  EXPECT_NE(foldPowerRow(C, Twice, 512), Square);
  EXPECT_EQ(foldPowerRow(C, Twice, 8192), Square);
}

TEST(SymMBAHigherProduct, ChecksTheEntireParityBeforeSharingAGuardedAxis) {
  constexpr unsigned W = 17;
  enum Shape { Equivalent, WrongPolarity, WrongParity };
  for (bool Reverse : {false, true})
    for (auto Kind : {Equivalent, WrongPolarity, WrongParity}) {
      SCOPED_TRACE(::testing::Message() << Reverse << '/' << Kind);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
      auto U = C.mkVar("u", W), V = C.mkVar("v", W), T = C.mkVar("t", W);
      auto P = C.mkXor({C.mkOr(X, Y), C.mkOr(Z, U), C.mkOr(V, T)});
      auto S = C.mkXor(P, C.mkAnd(X, V));
      auto M =
          C.mkXor({C.mkAnd(X, Z), C.mkAnd(U, V), C.mkAnd(T, Y), C.mkOr(X, U),
                   C.mkOr(V, Y), C.mkOr(Z, T), C.mkOr(Y, U), C.mkOr(V, X)});
      if (Reverse)
        M = C.mkNot(M);
      auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
      auto Base = Kind == WrongParity ? C.mkXor(P, C.mkAnd(X, Y)) : S;
      auto Gate = C.mkAnd(V, Kind == WrongPolarity ? M : C.mkNot(M));
      auto F = C.mkAnd(C.mkXor(Base, Gate), M);
      // 3*(A+B)^4 + 2*(F-A)*A*B*(A+B).
      auto K = [&](unsigned N) { return C.mkConst(W, N); };
      auto Row =
          C.mkAdd({C.mkMul({K(3), A, A, A, A}), C.mkMul({K(10), A, A, A, B}),
                   C.mkMul({K(2), F, A, A, B}), C.mkMul({K(16), A, A, B, B}),
                   C.mkMul({K(2), F, A, B, B}), C.mkMul({K(12), A, B, B, B}),
                   C.mkMul({K(3), B, B, B, B})});
      auto Out = foldPowerRow(C, Row, 128);
      auto Target = C.mkMul({K(3), S, S, S, S});
      if (Kind == Equivalent)
        EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Target));
      expectBooleanColumns(C, Row, Out);
      // All-zero/all-one columns alone never activate both arms.
      std::array<llvm::APInt, 6> Args = {llvm::APInt(W, 3), llvm::APInt(W, 0),
                                         llvm::APInt(W, 0), llvm::APInt(W, 0),
                                         llvm::APInt(W, 3), llvm::APInt(W, 1)};
      EXPECT_EQ(C.eval(Row, Args) == C.eval(Target, Args), Kind == Equivalent);
      EXPECT_EQ(C.eval(Out, Args), C.eval(Row, Args));
    }
}

TEST(SymMBAHigherProduct, CountsGuardedInteriorRunsBeforeAnEndpointFallback) {
  for (unsigned W : {19u, 65u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto U = C.mkVar("u", W), V = C.mkVar("v", W);
    auto S = C.mkXor({X, Y, C.mkAnd(Y, Z)});
    auto M = C.mkXor(Z, U);
    auto A = C.mkAnd(S, M);
    auto F = C.mkAnd(C.mkXor(S, C.mkAnd(V, C.mkNot(M))), M);
    auto B = C.mkAnd(S, C.mkNot(M));
    auto K = C.mkConst(W, 3);
    auto Row = powerRow(8, llvm::APInt(W, 3));
    ++Row.front();
    Row[1] -= 2;
    Row[4] -= 2;
    auto Sum = expandedPower(C, A, B, Row);
    auto First = C.mkMul({C.mkConst(W, 2), F, A, A, A, A, A, A, B});
    auto Target = C.mkAdd(C.mkMul({K, S, S, S, S, S, S, S, S}),
                          C.mkMul({A, A, A, A, A, A, A, A}));
    for (bool Mixed : {false, true}) {
      auto Mid = Mixed ? C.mkAnd(S, V) : F;
      auto E = C.mkAdd(
          {Sum, First, C.mkMul({C.mkConst(W, 2), Mid, A, A, A, B, B, B, B})});
      auto Out = foldPowerRow(C, E, 128);
      if (!Mixed)
        EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Target));
      // Both halves must contribute. The unrelated middle factor
      // cannot hide behind the identical left and right endpoints.
      std::array<llvm::APInt, 5> Values{llvm::APInt(W, 3), llvm::APInt(W, 0),
                                        llvm::APInt(W, 1), llvm::APInt(W, 0),
                                        llvm::APInt(W, 2)};
      EXPECT_EQ(C.eval(E, Values) == C.eval(Target, Values), !Mixed);
      EXPECT_EQ(C.eval(E, Values), C.eval(Out, Values));
      expectBooleanColumns(C, E, Out);
    }
  }
}

TEST(SymMBAHigherProduct, KeepsTheSignBitInAnOverlappingQuadratic) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), M = C.mkVar("m", W), N = C.mkVar("n", W);
  auto A = C.mkAnd(X, M), B = C.mkAnd(X, N);
  // (A+B)^4 * (2A+3B) * (5A-7B) has quadratic core 10A^2+AB-21B^2.
  auto Row = powerRow(6, llvm::APInt(W, 10), 2);
  auto Cross = powerRow(6, llvm::APInt(W, 1), 1, 1);
  auto Right = powerRow(6, llvm::APInt(W, -21, true), 0, 2);
  for (unsigned I = 0; I <= 6; ++I)
    Row[I] += Cross[I] + Right[I];
  std::array Args{llvm::APInt(W, 1), llvm::APInt(W, 1), llvm::APInt(W, 1)};
  for (bool Flip : {false, true}) {
    if (Flip)
      Row[2].flipBit(W - 1);
    auto In = expandedPower(C, A, B, Row);
    auto Out = foldPowerRow(C, In, 88);
    llvm::APInt Expected(W, -160, true);
    if (Flip)
      Expected.flipBit(W - 1);
    ASSERT_EQ(C.eval(In, Args), Expected);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(In));
    EXPECT_EQ(C.eval(Out, Args), Expected);
  }
}

TEST(SymMBAHigherProduct, RecoversWrappedSmallLinearFactors) {
  for (unsigned W : {8u, 19u}) {
    SymContext C;
    auto S = C.mkXor({C.mkVar("x", W), C.mkVar("y", W), C.mkVar("z", W)});
    auto A = C.mkAnd(S, C.mkVar("m", W)), B = C.mkAnd(S, C.mkVar("n", W));
    auto K = [&](int V) { return llvm::APInt(W, V, true, true); };
    // (A+B)(3A+B)(R*A-19B). The leading coefficient wraps past
    // the sign bit, so the signed representatives do not factor.
    const int R = W == 8 ? 47 : 152911;
    auto In =
        expandedPower(C, A, B, {K(3 * R), K(4 * R - 57), K(R - 76), K(-19)});
    auto L = C.mkAdd(C.mkMul(C.mkConst(K(3)), A), B);
    auto H =
        C.mkAdd(C.mkMul(C.mkConst(K(R)), A), C.mkMul(C.mkConst(K(-19)), B));
    auto Expected = C.mkMul({C.mkAdd(A, B), L, H});
    auto Out = foldPowerRow(C, In, 88);
    EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
    detail::WorkBudget Proof(1u << 20);
    EXPECT_TRUE(detail::proveArithmeticIdentity(C, Out, Expected, Proof));
  }
}

TEST(SymMBAHigherProduct, FixesOnlyTheMissingSignInAWrappedFactor) {
  constexpr unsigned W = 8;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto S = C.mkXor({X, Y, Z, C.mkAnd(X, Y), C.mkAnd(Y, Z)});
  auto A = C.mkAnd(S, C.mkVar("m", W)), B = C.mkAnd(S, C.mkVar("n", W));
  auto K = [&](int V) { return llvm::APInt(W, V, true); };
  // Over a byte (7A + B)(99A - 49B) gets just the sign of 53A^2
  // wrong. The repaired pair preserves the middle and last coefficients.
  auto Row = powerRow(6, K(53), 0, 2);
  auto Cross = powerRow(6, K(12), 1, 1);
  auto Right = powerRow(6, K(-49), 2);
  for (unsigned I = 0; I <= 6; ++I)
    Row[I] += Cross[I] + Right[I];
  auto In = expandedPower(C, B, A, Row);
  auto L = C.mkAdd(C.mkMul(C.mkConst(K(71)), A), B);
  auto H =
      C.mkAdd(C.mkMul(C.mkConst(K(-93)), A), C.mkMul(C.mkConst(K(-49)), B));
  auto Sum = C.mkAdd(A, B);
  auto Expected = C.mkMul({Sum, Sum, Sum, Sum, L, H});
  auto Out = foldPowerRow(C, In, 128);
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
  detail::WorkBudget Proof(1u << 20);
  EXPECT_TRUE(detail::proveArithmeticIdentity(C, Out, Expected, Proof));
  // A=1,B=0 exposes the originally wrong sign bit. With more room
  // the parity inside the gates can shrink too.
  std::array Args{K(1), K(0), K(0), K(1), K(0)};
  EXPECT_EQ(C.eval(Out, Args), K(53));
  auto More = foldPowerRow(C, In, 192);
  EXPECT_LT(C.readabilityCost(More), C.readabilityCost(Out));
  EXPECT_EQ(C.eval(More, Args), K(53));
  expectBooleanColumns(C, In, More);
}

TEST(SymMBAHigherProduct, ReusesOnlyTheProvedLiteralShiftWindows) {
  constexpr unsigned W = 17;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Z = C.mkVar("z", W), U = C.mkVar("u", W);
  auto Count = [&](SymRef V, unsigned K, unsigned Mask) {
    return C.mkAnd(C.mkLShr(V, C.mkConst(W, K)), C.mkConst(W, Mask));
  };
  auto A = C.mkSExt(C.mkExtract(X, 2, 6), W);
  auto B = C.mkZExt(C.mkExtract(C.mkLShr(Y, C.mkConst(W, 2)), 0, 5), W);
  auto D = C.mkAShr(Z, Count(X, 2, 7));
  auto F = C.mkShl(U, Count(Y, 1, 3));
  auto E = C.mkXor(C.mkAnd(A, B), C.mkOr(D, F));
  MBAOptions Opts;
  Opts.MaxWork = 1024;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, E, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  EXPECT_LT(C.readabilityCost(R.Expr), C.readabilityCost(E));
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  for (unsigned I = 0; I < 64; ++I) {
    std::array<llvm::APInt, 4> Args{
        llvm::APInt(W, 37 * I), llvm::APInt(W, 13 * I),
        llvm::APInt(W, 0x10021 + I), llvm::APInt(W, 0x213 * I)};
    auto P = Args[0].extractBits(6, 2).sext(W);
    auto Q = Args[1].extractBits(5, 2).zext(W);
    auto T = Args[2].ashr((37 * I >> 2) & 7) | Args[3].shl((13 * I >> 1) & 3);
    EXPECT_EQ(C.eval(R.Expr, Args), (P & Q) ^ T);
  }
}

TEST(SymMBAHigherProduct, PreservesTheOriginalJoinAcrossAComplementedWindow) {
  constexpr unsigned W = 17;
  for (bool Nested : {false, true}) {
    SymContext C;
    // The parity can reuse the projected words. Under a second join,
    // however, the original grouping exposes (A & B) | ~(A | D | F).
    auto E = parseSymExpr(
        C,
        Nested ? "(sext(extract(x,2,6),17) | (~ashr(z,((x>>2)&7)) & "
                 "~(u<<((y>>1)&3))))"
                 " ^ (sext(extract(x,2,6),17) & ~zext(trunc((y>>2),5),17))"
               : "(~(u<<((y>>1)&3)) & ~ashr(z,((x>>2)&7)))"
                 " ^ (sext(extract(x,2,6),17) | ~zext(trunc((y>>2),5),17))",
        W);
    ASSERT_TRUE(E.ok());
    MBAOptions Opts;
    Opts.MaxWork = 1536;
    Opts.VerifySamples = 0;
    auto R = simplifyMBADeep(C, E.Root, Opts);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    EXPECT_LT(R.Work, Opts.MaxWork);
    EXPECT_LE(C.readabilityCost(R.Expr), Nested ? 24u : 21u);
    for (uint64_t I = 0; I < 64; ++I) {
      std::array<uint64_t, 4> Args{37 * I, 0x10021 + I, 0x1ffff - 13 * I,
                                   0x213 * I};
      EXPECT_EQ(C.evalU64(R.Expr, Args), C.evalU64(E.Root, Args));
    }
  }
}

TEST(SymMBAHigherProduct, KeepsAnUnboundedSumInsideThePower) {
  constexpr unsigned N = 256;
  enum Shape { NoCarry, Shared, Carry };
  for (auto Kind : {NoCarry, Shared, Carry})
    for (bool Squared : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Kind << '/' << Squared);
      const unsigned W = Kind == Shared ? 4 : 3;
      SymContext C;
      std::array<SymRef, N> Inputs;
      for (unsigned I = 0; I < N; ++I)
        Inputs[I] = C.mkVar("x" + std::to_string(I), W);
      auto S = C.mkAdd(Inputs), M = C.mkVar("m", W);
      auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
      auto K = C.mkConst(W, W == 3 ? 2 : 4);
      // S^3 can reduce to S, but joining S to another column would
      // flatten all N terms. Only the first row can discard the carry.
      auto T = [&](llvm::ArrayRef<SymRef> P) {
        llvm::SmallVector<SymRef, 8> F(P);
        if (W == 4)
          F.push_back(A);
        return C.mkMul(F);
      };
      auto Row =
          Kind == Carry
              ? C.mkAdd(
                    {T({A, A, A, A, A}), T({C.mkConst(W, 4), A, A, A, A, B}),
                     T({C.mkConst(W, 3), A, A, A, B, B}), T({A, A, B, B, B})})
              : C.mkAdd({T({A, A, A, A, B}), T({K, A, A, A, B, B}),
                         T({K, A, A, B, B, B}), T({A, B, B, B, B})});
      auto E = Squared ? C.mkMul(Row, Row) : Row;
      const auto First = C.numNodes();
      auto Out = foldPowerRow(C, E, 128);
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E));
      for (size_t I = First; I < C.numNodes(); ++I)
        EXPECT_LT(C.numOperands(SymRef(I)), N);
      std::array<llvm::APInt, N + 1> Args;
      Args.fill(llvm::APInt(W, 0));
      Args.front() = 3;
      Args.back() = 1;
      // A=1, B=2: replacing 3+2 with 3^2 in the last row would give 1.
      auto Expected = llvm::APInt(W, Kind == Carry ? 5 : 2);
      EXPECT_EQ(C.eval(Out, Args), Squared ? Expected * Expected : Expected);
    }
}

TEST(SymMBAHigherProduct, RechecksParityOnlyAfterJoiningTheRowScales) {
  for (unsigned W : {8u, 129u})
    for (bool Extra : {false, true}) {
      SCOPED_TRACE(::testing::Message() << W << '/' << Extra);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
      auto M = C.mkVar("m", W), N = C.mkVar("n", W);
      auto Square = [&](SymRef S, SymRef Mask, const llvm::APInt &Scale) {
        auto A = C.mkAnd(S, Mask), B = C.mkAnd(S, C.mkNot(Mask));
        auto K = C.mkConst(Scale), Twice = C.mkConst(Scale.shl(1));
        return C.mkAdd(
            {C.mkMul({K, A, A}), C.mkMul({Twice, A, B}), C.mkMul({K, B, B})});
      };
      auto U = llvm::APInt::getOneBitSet(W, (W - 1) / 2);
      auto V = llvm::APInt::getOneBitSet(W, W / 2);
      if (Extra)
        ++V; // At 129 bits, only the middle limb of U*V changes.
      auto E = C.mkMul(Square(X, M, U), Square(Y, N, V));
      auto Out = foldPowerRow(C, E, 512);
      auto Sign = C.mkConst(llvm::APInt::getSignMask(W));
      auto Target = C.mkMul(Sign, C.mkAnd(X, Y));
      EXPECT_EQ(Out == Target, !Extra);
      std::array<llvm::APInt, 4> Args{llvm::APInt(W, 2), llvm::APInt(W, 3),
                                      llvm::APInt(W, 1), llvm::APInt(W, 2)};
      EXPECT_EQ(C.eval(Out, Args), (U * V) * 36);
      Args[0] = 1;
      EXPECT_EQ(C.eval(Out, Args), (U * V) * 9);
    }
}

TEST(SymMBAHigherProduct, PrefersTheLargerTiedLiteralProducts) {
  constexpr unsigned W = 4097;
  for (unsigned Cap : {300u, 301u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto A = C.mkNot(X), B = C.mkNot(Y);
    std::array<SymRef, 4> V;
    for (unsigned I = 0; I < V.size(); ++I)
      V[I] = C.mkNot(C.mkVar("v" + std::to_string(I), W));
    llvm::SmallVector<SymRef, 20> T{A, B, C.mkAnd({A, B, V[0], V[1]}),
                                    C.mkAnd({A, B, V[0], V[1], V[2], V[3]})};
    auto Bound = T;
    // Both pivots match four pairs. Folding Y removes four products
    // of four literals, while X removes only two-literal products.
    for (auto P : V)
      T.append({P, C.mkAnd(A, P)});
    if (Cap == 300)
      Bound = T;
    llvm::SmallVector<SymRef, 4> Triples;
    for (unsigned I = 0; I < V.size(); ++I) {
      auto P = C.mkAnd({V[I], V[(I + 1) % 4], V[(I + 2) % 4]});
      Triples.push_back(P);
      T.append({P, C.mkAnd(B, P)});
    }
    auto In = C.mkXor(T);
    detail::WorkBudget Budget(Cap);
    unsigned Inputs = 0;
    auto Out = detail::foldBooleanWord(C, In, {}, Budget, &Inputs);
    // The next unit must still unlock the second split.
    if (Cap == 301)
      Bound.push_back(C.mkAnd(X, C.mkXor(V)));
    Bound.push_back(C.mkAnd(Y, C.mkXor(Triples)));
    EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(C.mkXor(Bound)));
    EXPECT_LE(Budget.used(), Cap);
    expectBooleanColumns(C, In, Out);
  }
}

TEST(SymMBAHigherProduct, KeepsNestedPairsOnAWidePivotTie) {
  constexpr unsigned W = 4097;
  SymContext C;
  std::array<SymRef, 6> V;
  for (unsigned I = 0; I < V.size(); ++I)
    V[I] = C.mkNot(C.mkVar("v" + std::to_string(I), W));
  // V[2] and V[4] each match eleven pairs. Switching to V[4] saves
  // nine more nodes at the root, but leaves at most two pairs for
  // the next inner split instead of three (179 nodes instead of 177).
  auto In = booleanRow(C, V, 0x84dbecff09599e3aULL);
  detail::WorkBudget Budget(487);
  unsigned Inputs = 0;
  auto Out = detail::foldBooleanWord(C, In, {}, Budget, &Inputs);
  EXPECT_EQ(Inputs, 6u);
  EXPECT_LE(C.readabilityCost(Out), 177u);
  EXPECT_LE(Budget.used(), 487u);
  expectBooleanColumns(C, In, Out);
}

TEST(SymMBAHigherProduct, ChecksEveryOverlappingArmAfterSharingWordWork) {
  for (unsigned I = 0; I != 3; ++I) {
    SCOPED_TRACE(I);
    // Different gates can leave one more pending pair of linear forms.
    const unsigned Limit = I == 0 ? 540 : 512;
    const unsigned W = I == 2 ? 4097 : 513;
    SymContext C;
    std::array<SymRef, 6> V;
    auto Var = [&](unsigned J) { return C.mkVar("v" + std::to_string(J), W); };
    V[0] = Var(0);
    V[1] = Var(1);
    // Read the leading product before z, as in a left-associated XOR.
    // In the wide row its first two summands fold to y & ~x.
    auto Head = I == 2 ? C.mkAnd(V[1], C.mkNot(V[0])) : C.mkAnd(V[0], V[1]);
    for (unsigned J = 2; J < V.size(); ++J)
      V[J] = Var(J);
    const uint64_t Supports[] = {0x0ca23b10, 0x5f5c71e007351710ULL, 0x5980b2f0};
    auto S = booleanRow(C, V, Supports[I]);
    if (I != 1)
      S = C.mkXor(Head, C.mkNot(S));
    auto M = I == 0   ? V[3]
             : I == 1 ? C.mkXor(V[4], V[0])
                      : C.mkNot(C.mkXor(V[3], V[2]));
    auto N = I == 0 ? C.mkNot(V[4]) : C.mkNot(C.mkXor(V[2], V[0]));
    auto A = C.mkAnd(S, M), B = C.mkAnd(S, N);
    // Rows 0 and 2 are pairs of linear forms times a power of A+B.
    // Row 1 has one linear form and a high bit in the mixed cell.
    const int Values[][6] = {{-713, -1591, -594, 634, 251, -99},
                             {25, 7, -61, -43},
                             {-451, -268, 622, 244, -195}};
    llvm::SmallVector<llvm::APInt, 6> Row;
    for (auto K : Values[I])
      if (K)
        Row.emplace_back(W, K, true);
    if (I == 1)
      Row[2].flipBit(W - 1);
    auto Input = expandedPower(C, A, B, Row);
    const auto Cost = C.readabilityCost(Input);
    detail::WorkBudget Work(Limit);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldPartitionPowers(C, Input, {}, Work, Status);
    EXPECT_EQ(Status, detail::ProductFold::Complete) << Work.used();
    EXPECT_LT(Work.used(), Limit);
    EXPECT_LT(C.readabilityCost(Out), Cost / 3);
    expectBooleanColumns(C, Input, Out);
  }
}

TEST(SymMBAHigherProduct, SharesTheCheckedShiftNotTheTwoOverlappingColumns) {
  constexpr unsigned W = 4097;
  SymContext C;
  std::array<SymRef, 6> V;
  for (unsigned I = 0; I != V.size(); ++I)
    V[I] = C.mkVar("v" + std::to_string(I), W);
  // The two overlapping arms need different truth columns but
  // observe exactly the same variable shift and its projected count.
  auto D = C.mkLShr(V[0], C.mkAnd(V[3], C.mkConst(W, 7)));
  auto N = C.mkAnd(C.mkLShr(V[1], C.mkOne(W)), C.mkConst(W, 3));
  V[0] = C.mkShl(D, N);
  auto S = booleanRow(C, V, 0x1ee0371c964621b0ULL);
  auto A = C.mkAnd(S, V[0]), B = C.mkAnd(S, C.mkNot(C.mkXor(V[2], V[0])));
  auto Four = C.mkConst(W, 4);
  auto E = C.mkAdd({C.mkMul({A, A, A}), C.mkMul({Four, A, A, B}),
                    C.mkMul({Four, A, B, B}), C.mkMul({B, B, B})});
  C.readabilityCost(E);
  detail::WorkBudget Work(1920);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldPartitionPowers(C, E, {}, Work, Status);
  EXPECT_EQ(Status, detail::ProductFold::Complete) << Work.used();
  EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E) / 3);
  EXPECT_LT(Work.used(), 1920u);
  expectBooleanColumns(C, E, Out);
  std::mt19937_64 R(2027);
  for (unsigned I = 0; I < 24; ++I) {
    std::array<llvm::APInt, 6> Input;
    for (auto &T : Input)
      T = llvm::APInt(W, R()) | llvm::APInt(W, R()).rotl(I * 157);
    EXPECT_EQ(C.eval(Out, Input), C.eval(E, Input));
  }
}

TEST(SymMBAHigherProduct, UsesLocalPairsWhenTheWideDirectPlanCannotEmit) {
  // At the lower limit the joins alone are too expensive; at
  // the higher one they would fit but leave no room for verification.
  for (unsigned Limit : {612u, 800u}) {
    SCOPED_TRACE(Limit);
    constexpr unsigned W = 4097;
    SymContext C;
    std::array<SymRef, 6> V;
    for (unsigned I = 0; I != V.size(); ++I)
      V[I] = C.mkVar("v" + std::to_string(I), W);
    auto S = C.mkNot(booleanRow(C, V, 0x69459effb39f521eULL));
    const auto Cost = C.readabilityCost(S);
    detail::WorkBudget Work(Limit);
    auto T = detail::foldBooleanWord(C, S, {}, Work);
    EXPECT_LT(C.readabilityCost(T), Cost * 3 / 4) << Work.used();
    EXPECT_LT(Work.used(), Limit);
    expectBooleanColumns(C, S, T);
  }
}
TEST(SymMBAHigherProduct, ReusesOnlyVerifiedDenseAxisColumns) {
  constexpr unsigned W = 4097;
  SymContext C;
  std::array<SymRef, 6> V;
  for (unsigned I = 0; I != V.size(); ++I)
    V[I] = C.mkVar("v" + std::to_string(I), W);
  auto S = C.mkNot(booleanRow(C, V, 0x69459effb39f521eULL));
  auto A = C.mkAnd(S, V[2]), B = C.mkAnd(S, C.mkNot(V[2]));
  V[0] = C.mkNot(V[0]);
  V[5] = C.mkNot(V[5]);
  auto Alias = booleanRow(C, V, 0x7d45dbaa9f9f88b0ULL);
  // Both sheets have identical truth columns but different polarity,
  // order of appearance and node identities.
  ASSERT_NE(S, Alias);
  expectBooleanColumns(C, S, Alias);
  auto X = C.mkAnd(Alias, V[2]), Y = C.mkAnd(Alias, C.mkNot(V[2]));
  auto Scale = [&](int K) { return C.mkConst(llvm::APInt(W, K, true)); };
  // (-41*A+15*B)*(-5*A+43*B)*S, with one alias in each term.
  auto E = C.mkAdd(
      {C.mkMul({Scale(645), B, B, Y}), C.mkMul({Scale(205), A, A, X}),
       C.mkMul({Scale(-1193), B, Y, A}), C.mkMul({Scale(-1633), A, B, X})});
  auto Target =
      C.mkMul({C.mkAdd(C.mkMul(Scale(-41), A), C.mkMul(Scale(15), B)),
               C.mkAdd(C.mkMul(Scale(-5), A), C.mkMul(Scale(43), B)), S});
  C.readabilityCost(E);
  detail::WorkBudget Work(1024);
  auto Status = detail::ProductFold::Partial;
  auto T = detail::foldPartitionPowers(C, E, {}, Work, Status);
  EXPECT_LE(C.readabilityCost(T), C.readabilityCost(Target)) << Work.used();
  EXPECT_LT(Work.used(), 1024u);
  expectBooleanColumns(C, E, T);
  std::mt19937_64 R(5157);
  for (unsigned I = 0; I < 16; ++I) {
    std::array<llvm::APInt, 6> Input;
    for (auto &Z : Input)
      Z = llvm::APInt(W, R()) | llvm::APInt(W, R()).rotl(I * 257);
    EXPECT_EQ(C.eval(Target, Input), C.eval(E, Input));
    EXPECT_EQ(C.eval(T, Input), C.eval(E, Input));
  }
}

TEST(SymMBAHigherProduct, KeepsSelectorOnlyBindingsOutOfTheSourcePlan) {
  SymContext C;
  constexpr unsigned W = 65;
  std::array<SymRef, 6> V;
  for (unsigned I = 0; I != 4; ++I)
    V[I] = C.mkVar("v" + std::to_string(I), W);
  auto S = booleanRow(C, V, 0x7e7e);
  V[4] = C.mkVar("m", W);
  V[5] = C.mkVar("p", W);
  auto A = C.mkAnd(S, V[4]), B = C.mkAnd(S, C.mkNot(V[4]));
  auto Z = C.mkAnd(S, V[5]);
  // Neither the fifth binding in the masks nor a sixth one in the
  // correction may change the arity of the source's own split.
  detail::BooleanColumns Proof;
  std::array<SymRef, 3> Words{A, B, Z};
  std::array<uint64_t, 3> Truth;
  llvm::SmallVector<SymRef, 6> Inputs;
  detail::WorkBudget Work(4096);
  ASSERT_EQ(C.operand(A, 0), S);
  ASSERT_TRUE(Proof.read(C, S, Words, Truth, Inputs, {}, Work));
  ASSERT_TRUE(Proof.active());
  ASSERT_EQ(Inputs.size(), 6u);
  detail::WordBoundary Boundary(C, &Proof);
  unsigned Count = 0;
  auto Out = Boundary.fold(S, {}, Work, &Count);
  EXPECT_EQ(Count, 4u);
  expectBooleanColumns(C, S, Out);
}

TEST(SymMBAHigherProduct, LeavesRoomForTheFirstPair) {
  SymContext C;
  auto u = C.mkVar("u", 32), x = C.mkVar("x", 32), v = C.mkVar("v", 32);
  auto w = C.mkVar("w", 32), t = C.mkVar("t", 32), y = C.mkVar("y", 32);
  auto E = C.mkXor(
      {u, C.mkAnd(x, u), v, C.mkAnd(x, v), t, C.mkAnd(y, t), w, C.mkAnd(y, w)});
  auto Cost = C.readabilityCost(E);
  unsigned N = 0;
  detail::WorkBudget Work(79);
  auto Out = detail::foldBooleanWord(C, E, {}, Work, &N);
  EXPECT_LT(C.readabilityCost(Out), Cost) << Work.used();
  expectBooleanColumns(C, E, Out);
}

TEST(SymMBAHigherProduct, CombinesTwoCompleteRowsBeforeCountingColumns) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
       U = C.mkVar("u", W);
  auto M = C.mkVar("m", W), T = C.mkVar("t", W);
  auto S = C.mkXor({X, Y, Z, U, C.mkAnd(X, Y), C.mkAnd(Z, U)});
  auto E = C.mkXor(C.mkOr(X, Y), C.mkOr(Z, U));
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  // Two different words agree with S only under their own masks.
  auto L = C.mkAnd(C.mkXor(E, C.mkAnd(T, C.mkNot(M))), M);
  auto R = C.mkAnd(C.mkXor(E, C.mkAnd(C.mkNot(T), M)), C.mkNot(M));
  ASSERT_NE(A, L);
  ASSERT_NE(B, R);
  auto Product = [&](int Weight, SymRef P, SymRef Q, unsigned I) {
    llvm::SmallVector<SymRef, 9> Parts{C.mkConst(llvm::APInt(W, Weight, true))};
    Parts.append(8 - I, P);
    Parts.append(I, Q);
    return C.mkMul(Parts);
  };
  // Test a complete row, no remaining columns, and a single
  // interior column with an implicit unit. All have 18 products.
  for (unsigned Case : {0u, 1u, 2u}) {
    SCOPED_TRACE(Case);
    llvm::SmallVector<SymRef, 18> Terms;
    for (int I = 0, K = 1; I <= 8; ++I) {
      Terms.push_back(
          Product(Case == 0 ? 2 * K : K + (Case == 2 && I == 4), A, B, I));
      Terms.push_back(Product(-K, L, R, I));
      K = K * (8 - I) / (I + 1);
    }
    auto Input = C.mkAdd(Terms);
    ASSERT_EQ(C.numOperands(Input), 18u);
    auto Ref = Case == 0   ? Product(1, S, S, 0)
               : Case == 1 ? C.mkZero(W)
                           : Product(1, A, B, 4);
    EXPECT_EQ(foldPowerRow(C, Input, 1), Input);
    auto Short = foldPowerRow(C, Input, 128);
    // The endpoint scan can group two disjoint pairs without
    // assuming that the two spellings agree.
    EXPECT_LE(C.numOperands(Short), 16u);
    EXPECT_LT(C.readabilityCost(Short), C.readabilityCost(Input));
    auto Out = foldPowerRow(C, Input, 512);
    EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Ref));
    expectBooleanColumns(C, Input, Out);
    std::mt19937_64 Gen(3301);
    for (unsigned I = 0; I < 16; ++I) {
      std::array<llvm::APInt, 6> V;
      for (auto &Word : V)
        Word = llvm::APInt(W, Gen()).rotl(I);
      EXPECT_EQ(C.eval(Input, V), C.eval(Ref, V));
      EXPECT_EQ(C.eval(Out, V), C.eval(Ref, V));
      EXPECT_EQ(C.eval(Short, V), C.eval(Ref, V));
    }
  }
}

TEST(SymMBAHigherProduct, PreservesTheErrorWhenAnEndpointIsRefilled) {
  auto Check = [](const llvm::APInt &Scale, bool ParityOnly) {
    const auto W = Scale.getBitWidth();
    SCOPED_TRACE(W);
    SCOPED_TRACE(ParityOnly);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), M = C.mkVar("m", W),
         T = C.mkVar("t", W);
    auto S = C.mkXor({X, Y, C.mkAnd(X, Y)});
    auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
    auto L = C.mkAnd(C.mkOr(X, Y), M), R = C.mkAnd(C.mkOr(X, Y), C.mkNot(M));
    auto Lost = C.mkAnd({X, C.mkNot(Y), M, T});
    auto Z = C.mkAnd(C.mkXor(S, C.mkAnd({X, C.mkNot(Y), T})), M);
    auto Base = C.mkMul({S, S, S, S});
    auto K = C.mkConst(Scale);
    // Split the centre between two spellings, and split the
    // endpoint into an exact alias plus K*(Z-A)*A^3.
    auto Input = C.mkAdd(
        {C.mkMul({K, Z, A, A, A}), C.mkMul({C.mkConst(-Scale), A, A, A, A}),
         C.mkMul({L, A, A, A}), C.mkMul({C.mkConst(W, 4), A, A, A, B}),
         C.mkMul({L, A, B, B}), C.mkMul({C.mkConst(W, 5), A, A, B, R}),
         C.mkMul({C.mkConst(W, 4), A, B, B, B}), C.mkMul({B, B, B, B})});
    ASSERT_EQ(C.numOperands(Input), 8u);
    auto Correction = ParityOnly ? C.mkMul(K, Lost)
                                 : C.mkMul({C.mkConst(-Scale), Lost, A, A, A});
    auto Ref = C.mkAdd(Base, Correction);
    auto Out = foldPowerRow(C, Input, 1024);
    EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Ref));
    expectBooleanColumns(C, Input, Out);
    for (unsigned I = 0; I < 16; ++I)
      for (unsigned Mask : {0u, 1u, 3u, 7u}) {
        std::array<llvm::APInt, 4> V{llvm::APInt(W, I), llvm::APInt(W, 0),
                                     llvm::APInt(W, Mask), llvm::APInt(W, 1)};
        EXPECT_EQ(C.eval(Out, V), C.eval(Input, V));
        EXPECT_EQ(C.eval(Ref, V), C.eval(Input, V));
      }
  };
  Check(llvm::APInt::getOneBitSet(65, 64), true);
  Check(llvm::APInt::getOneBitSet(65, 63), false);
  // The first and last limbs match the sign mask. The live middle
  // limb must keep the full signed correction, even for A = 1.
  Check(llvm::APInt::getOneBitSet(129, 128) |
            llvm::APInt::getOneBitSet(129, 64),
        false);
}

TEST(SymMBAHigherProduct, KeepsTheAffordablePairWhileNominatingOtherAxes) {
  SymContext C;
  auto X = C.mkVar("x", 32), Y = C.mkVar("y", 32), M = C.mkVar("m", 32);
  auto S = C.mkXor({X, Y, C.mkAnd(X, Y)}), T = C.mkOr(X, Y);
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto L = C.mkAnd(T, M), R = C.mkAnd(T, C.mkNot(M));
  // The first two pure powers need not nominate complementary halves.
  auto Input = C.mkAdd({C.mkMul({A, A, A, A}), C.mkMul({L, L, L, L}),
                        C.mkMul({B, B, B, B}), C.mkMul({R, R, R, R}),
                        C.mkMul({A, A, A, B}), C.mkMul({L, L, L, R}),
                        C.mkMul({A, A, B, B}), C.mkMul({L, L, R, R}),
                        C.mkMul({A, B, B, B}), C.mkMul({L, R, R, R})});
  ASSERT_EQ(C.numOperands(Input), 10u);
  // Fifty reads for a full scan plus twenty-five to factor a pair.
  for (unsigned Limit : {74u, 75u, 76u}) {
    SCOPED_TRACE(Limit);
    auto Out = foldPowerRow(C, Input, Limit);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Input));
    std::array<llvm::APInt, 3> Args{llvm::APInt(32, 7), llvm::APInt(32, 11),
                                    llvm::APInt(32, 5)};
    EXPECT_EQ(C.eval(Out, Args), C.eval(Input, Args));
  }
  // Even a miss has to pay for examining the ends of the runs.
  llvm::SmallVector<SymRef, 6> Separate;
  for (unsigned I = 0; I < 6; ++I) {
    auto F = C.mkAnd(C.mkVar("v" + std::to_string(I), 32), M);
    Separate.push_back(C.mkMul({F, F, F, F}));
  }
  auto Miss = C.mkAdd(Separate);
  auto Status = detail::ProductFold::Partial;
  detail::WorkBudget Work(45);
  EXPECT_EQ(detail::foldPartitionPowers(C, Miss, {}, Work, Status), Miss);
  EXPECT_GE(Work.used(), 24u);
  EXPECT_LE(Work.used(), 45u);
}

TEST(SymMBAHigherProduct, ReusesTheSourceBelowAnIndependentSelector) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto U = C.mkVar("u", W), M = C.mkVar("m", W), F = C.mkVar("f", W);
  auto S = C.mkXor({Y, C.mkAnd(X, Z), C.mkAnd(Y, Z), C.mkAnd({X, Y, Z}),
                    C.mkAnd(Y, U), C.mkAnd({X, Y, U}), C.mkAnd(Z, U),
                    C.mkAnd({Y, Z, U})});
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto L = C.mkAnd(C.mkXor(S, C.mkAnd(F, C.mkNot(M))), M);
  auto R = C.mkAnd(C.mkXor(S, C.mkAnd(F, M)), C.mkNot(M));
  auto Scale = [&](int K) { return C.mkConst(llvm::APInt(W, K, true)); };
  // S^3 * (3A - 5B). The selector is a fifth input, and
  // the sixth appears only in the alternate spellings L and R.
  auto Input = C.mkAdd(
      {C.mkMul({Scale(3), A, A, A, L}), C.mkMul({Scale(4), A, A, A, B}),
       C.mkMul({Scale(-6), A, A, B, B}), C.mkMul({Scale(-12), A, B, B, B}),
       C.mkMul({Scale(-5), B, B, B, R})});
  auto Lower = foldPowerRow(C, Input, 512);
  detail::WorkBudget Work(10000);
  auto Status = detail::ProductFold::Partial;
  auto Full = detail::foldPartitionPowers(C, Input, {}, Work, Status);
  EXPECT_LT(C.readabilityCost(Lower), C.readabilityCost(Input));
  EXPECT_LE(C.readabilityCost(Full), C.readabilityCost(Lower));
  EXPECT_LT(Work.used(), 512u);
  expectBooleanColumns(C, Input, Full);
  std::mt19937_64 Gen(509);
  for (unsigned I = 0; I < 12; ++I) {
    std::array<llvm::APInt, 6> V;
    for (auto &Arg : V)
      Arg = llvm::APInt(W, Gen()).rotl(I);
    EXPECT_EQ(C.eval(Input, V), C.eval(Full, V));
    EXPECT_EQ(C.eval(Input, V), C.eval(Lower, V));
  }
}

TEST(SymMBAHigherProduct, KeepsOffsetsOutsideEvenOverlappingPowerSums) {
  for (unsigned W : {7u, 65u, 129u, 8193u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
         M = C.mkVar("m", W);
    auto S = C.mkOr(C.mkAnd(X, Y), C.mkAnd(C.mkNot(X), Z));
    auto T = C.mkXor(Z, C.mkAnd(X, C.mkXor(Y, Z)));
    auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
    auto L = C.mkAnd(T, M), R = C.mkAnd(T, C.mkNot(M));
    auto Twice = expandedPower(C, A, B, powerRow(3, llvm::APInt(W, 2)));
    auto Once = expandedPower(C, L, R, powerRow(3, llvm::APInt::getAllOnes(W)));
    auto Sum = C.mkAdd(Twice, Once);
    ASSERT_EQ(C.numOperands(Sum), 8u);
    auto Offset =
        C.mkConst(llvm::APInt::getOneBitSet(W, W - 1) | llvm::APInt(W, 3));
    auto Input = C.mkAdd(Offset, Sum);
    auto Expected = C.mkAdd(Offset, C.mkMul({S, S, S}));
    auto Out = foldPowerRow(C, Input, 2048);
    EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
    expectBooleanColumns(C, Input, Out);
    MBAOptions Options;
    Options.MaxWork = 2048;
    auto Deep = simplifyMBADeep(C, Input, Options);
    EXPECT_LE(C.readabilityCost(Deep.Expr), C.readabilityCost(Expected));
    EXPECT_LE(Deep.Work, Options.MaxWork);
    std::mt19937_64 Gen(342);
    for (unsigned I = 0; I < 16; ++I) {
      std::array<llvm::APInt, 4> V;
      for (auto &Arg : V)
        Arg = llvm::APInt(W, Gen(), false, true).rotr(I);
      auto Value = C.eval(Expected, V);
      EXPECT_EQ(C.eval(Input, V), Value);
      EXPECT_EQ(C.eval(Out, V), Value);
      EXPECT_EQ(C.eval(Deep.Expr, V), Value);
    }
    auto Erased = C.mkAdd(
        {Offset, C.mkMul(C.mkConst(W, 2), C.mkMul({A, A, A})),
         C.mkMul(C.mkConst(llvm::APInt(W, -2, true)), C.mkMul({L, L, L})),
         C.mkMul({B, B, B}),
         C.mkMul({C.mkConst(llvm::APInt::getAllOnes(W)), R, R, R})});
    EXPECT_EQ(foldPowerRow(C, Erased, 2048), Offset);
    for (unsigned Limit : {1u, 8u, 48u, 128u, 512u}) {
      auto Short = foldPowerRow(C, Input, Limit);
      expectBooleanColumns(C, Input, Short);
      EXPECT_LE(C.readabilityCost(Short), C.readabilityCost(Input));
    }
    if (W == 65) {
      for (unsigned Bound : {72u, 73u}) {
        SCOPED_TRACE(Bound);
        auto Partial = foldPowerRow(C, Input, Bound);
        EXPECT_LT(C.readabilityCost(Partial), C.readabilityCost(Input));
        expectBooleanColumns(C, Input, Partial);
      }
    }
    Options.MaxTableBytes = 0;
    detail::WorkBudget Budget(2048);
    auto Status = detail::ProductFold::Partial;
    EXPECT_EQ(detail::foldPartitionPowers(C, Input, Options, Budget, Status),
              Input);
    EXPECT_EQ(Budget.used(), 0u);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
  }
}

TEST(SymMBAHigherProduct, RecoversWideOppositeScalesWithOneInteriorDifference) {
  for (unsigned W : {1025u, 65535u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
         U = C.mkVar("u", W);
    auto M = C.mkVar("m", W), T = C.mkVar("t", W);
    // Bind both mask polarities before the source. The selector
    // cannot be peeled off by splitting on the last input.
    auto NM = C.mkNot(M);
    auto S = C.mkXor({C.mkOr(C.mkAnd(X, Y), C.mkAnd(C.mkNot(X), Z)),
                      C.mkOr({C.mkAnd(Y, Z), C.mkAnd(Y, U), C.mkAnd(Z, U)}),
                      C.mkAnd(X, U)});
    auto Alt = C.mkXor({Z, C.mkAnd(X, C.mkXor(Y, Z)), C.mkAnd(Y, Z),
                        C.mkAnd(C.mkXor(Y, Z), U), C.mkAnd(X, U)});
    auto A = C.mkAnd(S, M), B = C.mkAnd(S, NM);
    auto L = C.mkAnd(M, C.mkXor(Alt, C.mkAnd(NM, T)));
    auto R = C.mkAnd(NM, C.mkXor(Alt, C.mkAnd(M, C.mkNot(T))));
    // Two equivalent expansions with one extra mixed monomial.
    // Keeping this term requires both arms as well as the source.
    auto Padded = powerRow(5, llvm::APInt(W, 2));
    ++Padded[2];
    auto Extra = C.mkAdd(
        expandedPower(C, A, B, Padded),
        expandedPower(C, L, R, powerRow(5, llvm::APInt::getAllOnes(W))));
    auto Expected = C.mkAdd(C.mkMul({S, S, S, S, S}), C.mkMul({A, A, A, B, B}));
    MBAOptions Limit;
    Limit.MaxWork = 2048;
    auto Folded = simplifyMBADeep(C, Extra, Limit);
    EXPECT_LT(Folded.Work, Limit.MaxWork);
    EXPECT_LT(C.readabilityCost(Folded.Expr), C.readabilityCost(Expected));
    EXPECT_TRUE(detail::provePartitionIdentity(C, Extra, Folded.Expr, Limit));
    auto One = C.mkAnd({X, Y, C.mkNot(Z), C.mkNot(U), T});
    auto Changed = C.mkAnd(C.mkXor(S, One), M), Bit = C.mkAnd(One, M);
    auto Sign = llvm::APInt::getSignMask(W);
    auto Offset = C.mkConst(Sign | llvm::APInt(W, 7));
    for (bool Full : {false, true}) {
      SCOPED_TRACE(Full);
      auto K = Full ? (Sign | llvm::APInt::getOneBitSet(W, 64)) : Sign;
      auto P = powerRow(7, llvm::APInt(W, 11));
      auto Q = powerRow(7, llvm::APInt(W, -11, true));
      P[0] = K;
      Q[0].clearAllBits();
      auto Tail = C.mkMul({C.mkConst(-K), Changed, A, A, A, A, A, A});
      auto Sum = C.mkAdd(
          {Offset, expandedPower(C, A, B, P), expandedPower(C, L, R, Q), Tail});
      auto Ref =
          C.mkAdd(Offset, Full ? C.mkMul({C.mkConst(K), Bit, A, A, A, A, A, A})
                               : C.mkMul(C.mkConst(K), Bit));
      ASSERT_EQ(C.numOperands(Sum), 17u);
      auto Short = foldPowerRow(C, Sum, 512);
      EXPECT_LE(C.readabilityCost(Short), C.readabilityCost(Ref));
      MBAOptions Opts;
      EXPECT_TRUE(detail::provePartitionIdentity(C, Sum, Short, Opts));
      if (!Full) {
        // The sign weight observes only parity. An equal offset
        // flips it, unlike Offset above, whose lower bits survive.
        auto High = C.mkConst(Sign);
        auto Same = C.mkAdd(
            {High, expandedPower(C, A, B, P), expandedPower(C, L, R, Q), Tail});
        auto Want = C.mkMul(High, C.mkNot(Bit));
        auto Out = foldPowerRow(C, Same, 512);
        EXPECT_EQ(Out, Want);
        EXPECT_TRUE(detail::provePartitionIdentity(C, Same, Out, Opts));
        EXPECT_FALSE(detail::provePartitionIdentity(C, Sum, Want, Opts));
      }
      Opts.MaxWork = 2048;
      Opts.VerifySamples = 0;
      auto Deep = simplifyMBADeep(C, Sum, Opts);
      EXPECT_LT(Deep.Work, Opts.MaxWork);
      EXPECT_LE(C.readabilityCost(Deep.Expr), C.readabilityCost(Ref));
      for (unsigned I = 0; I < 4; ++I) {
        std::array<llvm::APInt, 6> Args;
        for (auto &V : Args)
          V = llvm::APInt(W, 0);
        Args[0] = Args[1] = Args[4] = llvm::APInt(W, 3);
        Args[5] = llvm::APInt(W, I);
        auto Value = C.eval(Ref, Args);
        EXPECT_EQ(C.eval(Sum, Args), Value);
        EXPECT_EQ(C.eval(Short, Args), Value);
        EXPECT_EQ(C.eval(Deep.Expr, Args), Value);
      }
    }
  }
}
TEST(SymMBAHigherProduct, RechecksTheEmittedPolynomialAtTheOriginalWidth) {
  for (unsigned W : {65u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto U = C.mkVar("u", W), V = C.mkVar("v", W), T = C.mkVar("t", W);
    auto L = C.mkAnd(X, Y), R = C.mkAnd(X, C.mkNot(Y));
    auto Sign = llvm::APInt::getSignMask(W);
    auto Middle = llvm::APInt::getOneBitSet(W, W > 65 ? 64 : 32);
    auto K = Sign | Middle;
    auto Diff = [&](const llvm::APInt &Scale) {
      return C.mkAdd(C.mkMul({C.mkConst(Scale), X, X, X}),
                     C.mkMul({C.mkConst(-Scale), R, X, X}));
    };
    auto In = Diff(K), Out = C.mkMul({C.mkConst(K), L, X, X});
    auto Offset = C.mkConst(Sign | llvm::APInt(W, 9));
    MBAOptions O;
    auto Proves = [&](SymRef A, SymRef B) {
      return detail::provePartitionIdentity(C, A, B, O);
    };
    EXPECT_TRUE(Proves(In, Out));
    EXPECT_TRUE(Proves(C.mkAdd(In, Offset), C.mkAdd(Out, Offset)));
    EXPECT_FALSE(Proves(In, C.mkMul(C.mkConst(K), L)));
    EXPECT_FALSE(Proves(In, C.mkAdd(Out, C.mkConst(Sign))));
    EXPECT_FALSE(Proves(In, C.mkAdd(Out, C.mkConst(Middle))));
    EXPECT_TRUE(Proves(Diff(Sign), C.mkMul(C.mkConst(Sign), L)));
    EXPECT_FALSE(Proves(Diff(Sign), C.mkZero(W)));
    auto High = C.mkConst(Sign);
    auto Flip = [&](SymRef T) { return C.mkAdd(High, C.mkMul(High, T)); };
    EXPECT_TRUE(Proves(Diff(Sign), Flip(C.mkNot(L))));
    // L and R cover only X. At X=0 the offset has no cancelling term.
    EXPECT_FALSE(Proves(Diff(Sign), Flip(R)));
    EXPECT_FALSE(Proves(Diff(Sign), Flip(C.mkNot(R))));
    // A single Boolean assignment separates the six-input words.
    auto One = C.mkAnd({X, Y, Z, U, V, T});
    EXPECT_FALSE(Proves(In, C.mkAdd(Out, One)));
    auto P = C.mkMul({C.mkConst(Sign.lshr(1)), L, R});
    EXPECT_FALSE(Proves(In, C.mkAdd(Out, P)));
    auto Full = expandedPower(C, L, R, powerRow(8, llvm::APInt(W, 1)));
    auto Expected = C.mkMul({X, X, X, X, X, X, X, X});
    EXPECT_TRUE(Proves(Full, Expected));
    // Move a strict part of one arm to the other. The joint
    // partition now has three nonzero regions, not two.
    auto Shifted =
        expandedPower(C, C.mkAnd(L, C.mkNot(Z)), C.mkOr(R, C.mkAnd(L, Z)),
                      powerRow(8, llvm::APInt(W, 1)));
    EXPECT_TRUE(Proves(Full, Shifted));
    EXPECT_FALSE(Proves(Full, C.mkAdd(Shifted, One)));
    EXPECT_FALSE(Proves(Full, C.mkMul({X, X, X, X, X, X, X, Y})));
    // An input-dependent arithmetic mask, extra regions and inputs
    // beyond the truth column must defer to the regular verifier.
    auto Mask = C.mkAnd(C.mkAdd(X, Y), Z);
    auto Outside = C.mkAdd(In, Mask);
    EXPECT_FALSE(Proves(Outside, C.mkAdd(Out, Mask)));
    auto More = C.mkAdd({In, Y, Z});
    EXPECT_FALSE(Proves(More, C.mkAdd({Out, Y, Z})));
    auto Seventh = C.mkAnd(One, C.mkVar("a", W));
    EXPECT_FALSE(Proves(C.mkAdd(In, Seventh), C.mkAdd(Out, Seventh)));
    O.MaxTableBytes = 0;
    EXPECT_FALSE(Proves(In, Out));
    O = MBAOptions{};
    O.VerifySamples = 1;
    EXPECT_FALSE(Proves(In, Out));
    O = MBAOptions{};
    O.MaxSynthesisAtoms = 1;
    EXPECT_FALSE(Proves(In, Out));
  }
}

TEST(SymMBAHigherProduct, CountsOverlappingWordsAcrossFourRegions) {
  constexpr unsigned W = 129;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  // Within X all four assignments of Y and Z occur. The overlap
  // contributes twice to A + B, not once as it would to A | B.
  auto A = C.mkAnd(X, Y), B = C.mkAnd(X, Z);
  auto Either = C.mkOr(A, B), Sum = C.mkAdd(Either, C.mkAnd(A, B));
  auto High = llvm::APInt::getOneBitSet(W, 64);
  auto K = High + 3, H = High.shl(1) + 5;
  auto Sign = C.mkConst(llvm::APInt::getSignMask(W));
  auto Power = [&](SymRef V) {
    llvm::SmallVector<SymRef, 13> Factors(13, V);
    return C.mkMul(Factors);
  };
  auto Inner = C.mkAdd(C.mkMul(C.mkConst(H), B), X);
  auto Tail = C.mkAdd(C.mkMul(A, Inner), X);
  auto In = C.mkAdd(C.mkMul({C.mkConst(K), Power(C.mkAdd(A, B)), Tail}),
                    C.mkMul({Sign, X, X, X}));
  auto Proves = [&](SymRef Base, const llvm::APInt &Scale, SymRef Low) {
    auto P = Power(Base);
    auto Out = C.mkAdd({C.mkMul({C.mkConst(Scale), P, A, B}),
                        C.mkMul({C.mkConst(K), P, A, X}),
                        C.mkMul({C.mkConst(K), P, X}), C.mkMul(Sign, Low)});
    return detail::provePartitionIdentity(C, In, Out, {});
  };
  EXPECT_TRUE(Proves(Sum, K * H, X));
  // At X = Y = Z = 1 these mutations change bits 0 and 77 respectively.
  EXPECT_FALSE(Proves(Either, K * H, X));
  EXPECT_FALSE(Proves(Sum, (K * H) ^ High, X));
  // X = 1, Y = Z = 0 distinguishes the sign term alone.
  EXPECT_FALSE(Proves(Sum, K * H, Either));
}

TEST(SymMBAHigherProduct, RechecksVariableShiftsAsDistinctWholeWords) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), M = C.mkVar("m", W);
  auto Mask = C.mkConst(W, 3), Half = C.mkLShr(Y, C.mkOne(W));
  auto Count = C.mkAnd(Half, Mask), Bits = C.mkExtract(Y, 1, 2);
  auto L = C.mkShl(X, Count), R = C.mkLShr(X, Count);
  auto Projected = C.mkLShr(X, C.mkZExt(Bits, W));
  ASSERT_NE(R, Projected);
  auto Cube = [&](SymRef Right) {
    auto V = C.mkXor(L, Right);
    return C.mkMul({V, V, V});
  };
  // At Y = 13 the adjacent two-bit windows give 1, 2 and 3.
  // The odd result preserves a sign-bit error through cubing.
  std::array<llvm::APInt, 3> Args{llvm::APInt::getSignMask(W) |
                                      llvm::APInt(W, 6),
                                  llvm::APInt(W, 13), llvm::APInt(W, 3)};
  auto Word = Args[0].shl(2) ^ Args[0].lshr(2);
  auto Want = Word * Word * Word;
  auto Low = C.mkAnd(X, C.mkConst(llvm::APInt::getLowBitsSet(W, 64)));
  for (auto Right : {R, Projected}) {
    SCOPED_TRACE(Right.index());
    auto S = C.mkXor(L, Right);
    auto Input = expandedPower(C, C.mkAnd(S, M), C.mkAnd(S, C.mkNot(M)),
                               powerRow(3, llvm::APInt(W, 1)));
    ASSERT_EQ(C.eval(Input, Args), Want);
    for (auto Good : {Cube(R), Cube(Projected)}) {
      EXPECT_EQ(C.eval(Good, Args), Want);
      EXPECT_TRUE(detail::provePartitionIdentity(C, Input, Good, {}));
    }
    for (auto Bad : {L, C.mkLShr(X, C.mkAnd(Y, Mask)), C.mkLShr(M, Count),
                     C.mkLShr(Low, Count), C.mkAShr(X, Count),
                     C.mkLShr(X, C.mkZExt(C.mkExtract(M, 1, 2), W)),
                     C.mkLShr(X, C.mkZExt(C.mkExtract(Y, 2, 2), W)),
                     C.mkLShr(X, C.mkZExt(C.mkExtract(Y, 1, 1), W)),
                     C.mkLShr(X, C.mkSExt(Bits, W)),
                     C.mkLShr(X, C.mkAnd(Half, C.mkConst(W, 5)))}) {
      SCOPED_TRACE(Bad.index());
      auto Wrong = Cube(Bad);
      ASSERT_NE(C.eval(Wrong, Args), Want);
      EXPECT_FALSE(detail::provePartitionIdentity(C, Input, Wrong, {}));
    }
  }
}

TEST(SymMBAHigherProduct, RequiresEnoughLowZerosInEachDisjointProduct) {
  constexpr unsigned W = 129;
  SymContext C;
  auto X = C.mkVar("x", W), M = C.mkVar("m", W);
  auto Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto Shared = X;
  for (unsigned I = 0; I != 13; ++I)
    Shared = C.mkXor(C.mkAnd(Shared, Y), C.mkOr(Shared, Z));
  // The printed tree exceeds the visit limit, but the shared DAG does not.
  ASSERT_GT(C.readabilityCost(Shared), 32768u);
  auto K = llvm::APInt::getOneBitSet(W, W - 3);
  auto Sign = C.mkConst(llvm::APInt::getSignMask(W));
  auto Zero = C.mkZero(W);
  for (auto Word : {X, Shared}) {
    SCOPED_TRACE(Word.index());
    auto A = C.mkAnd(Word, M), B = C.mkAnd(Word, C.mkNot(M));
    MBAOptions O;
    auto Proves = [&](SymRef In, SymRef Out) {
      return detail::provePartitionIdentity(C, In, Out, O);
    };
    // At least one factor is even. X = 3, M = 2, Y = Z = 0
    // gives A = 2 and B = 1, so exactly three zeros are guaranteed.
    auto Mixed = [&](const llvm::APInt &Scale) {
      return C.mkMul({C.mkConst(Scale), A, A, A, B, B, B, B, B});
    };
    auto Product = Mixed(K);
    EXPECT_TRUE(Proves(Product, Zero));
    EXPECT_FALSE(Proves(Mixed(K.lshr(1)), Zero));
    auto Layers =
        C.mkAdd({Product, C.mkMul({Sign, A, A}), C.mkMul({Sign, B, B, B})});
    EXPECT_TRUE(Proves(Layers, C.mkMul(Sign, Word)));
    EXPECT_FALSE(Proves(Layers, C.mkMul(Sign, A)));
    if (Word == X)
      O.VerifySamples = 2;
    else
      O.MaxTableBytes = 0;
    EXPECT_FALSE(Proves(Product, Zero));
  }
}

TEST(SymMBAHigherProduct, PreservesTheOffsetWhenGroupingTwoPairsInOnePass) {
  constexpr unsigned W = 8193;
  SymContext C;
  auto X = C.mkAnd(C.mkVar("a", W), C.mkVar("b", W));
  auto Y = C.mkAnd(C.mkVar("c", W), C.mkVar("d", W));
  auto Z = C.mkAnd(C.mkVar("e", W), C.mkVar("f", W));
  llvm::SmallVector<SymRef, 14> Sum{C.mkConst(W, 5)};
  auto Add = [&](unsigned A, unsigned B, unsigned D) {
    llvm::SmallVector<SymRef, 7> Args(A, X);
    Args.append(B, Y);
    Args.append(D, Z);
    Sum.push_back(C.mkMul(Args));
  };
  Add(7, 0, 0);
  Add(6, 1, 0);
  Add(1, 6, 0);
  Add(0, 7, 0);
  for (unsigned I = 1; I <= 5; ++I)
    for (unsigned J = 1; J < 7 - I; ++J) {
      unsigned K = 7 - I - J;
      if (I >= 4 || J >= 4 || K >= 4)
        Add(I, J, K);
    }
  auto Input = C.mkAdd(Sum);
  ASSERT_EQ(C.numOperands(Input), 14u);
  auto Output = foldPowerRow(C, Input, 128);
  ASSERT_EQ(C.op(Output), SymOp::Add);
  EXPECT_EQ(C.numOperands(Output), 12u);
  EXPECT_EQ(C.operand(Output, 0), Sum.front());
  expectBooleanColumns(C, Input, Output);
}

TEST(SymMBAHigherProduct, ExtractsSharedRunsWithoutAssumingForeignAliases) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Z = C.mkVar("z", W), M = C.mkVar("m", W);
  auto S = C.mkXor(X, C.mkOr(Y, Z));
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto U = C.mkAnd(X, Y), V = C.mkAnd(X, Z);
  llvm::SmallVector<SymRef> Terms;
  // None of the foreign factors U,V needs to equal either axis.
  for (unsigned I = 0; I <= 8; ++I) {
    const unsigned K = std::min(I, 7u);
    llvm::SmallVector<SymRef> Row{C.mkConst(W, I + 2), I == 8 ? V : U};
    Row.append(K, B);
    Row.append(7 - K, A);
    Terms.push_back(C.mkMul(Row));
  }
  auto Bias = C.mkConst(W, 9);
  auto Sum = C.mkAdd(Terms);
  for (auto Input : {Sum, C.mkAdd(Bias, Sum)}) {
    auto Out = foldPowerRow(C, Input, 128);
    EXPECT_EQ(C.op(Out), SymOp::Add);
    EXPECT_LE(C.numOperands(Out) + 2, C.numOperands(Input));
    if (Input != Sum)
      EXPECT_EQ(C.operand(Out, 0), Bias);
    expectBooleanColumns(C, Input, Out);
    for (unsigned I = 0; I < 64; ++I) {
      auto Word = [&](unsigned N) { return llvm::APInt(W, N).rotr(I); };
      std::array<llvm::APInt, 4> Values{Word(I), Word(3 * I + 1), Word(I + 7),
                                        Word(I ^ 31)};
      EXPECT_EQ(C.eval(Input, Values), C.eval(Out, Values));
    }
  }
}

TEST(SymMBAHigherProduct, GroupsIndependentSquaresOnDenseCubicRows) {
  for (unsigned W : {65u, 8193u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Z = C.mkVar("z", W), U = C.mkVar("u", W);
    auto M = C.mkVar("m", W);
    auto Word = [&](SymRef P) {
      return C.mkXor({C.mkAnd(X, Y), C.mkAnd(Z, U), C.mkOr(X, Z), C.mkOr(Y, U),
                      C.mkAnd(X, U), C.mkOr(Y, Z), P});
    };
    auto L = Word(X), R = Word(Y);
    std::array<SymRef, 4> Axes{C.mkAnd(L, M), C.mkAnd(L, C.mkNot(M)),
                               C.mkAnd(R, M), C.mkAnd(R, C.mkNot(M))};
    llvm::SmallVector<SymRef, 8> Terms, Groups;
    for (unsigned I = 0; I < Axes.size(); ++I) {
      auto A = Axes[I], B = Axes[(I + 1) % Axes.size()];
      auto K = C.mkConst(W, I + 2);
      Terms.push_back(C.mkMul({A, A, A}));
      Terms.push_back(C.mkMul({K, A, A, B}));
      Groups.push_back(C.mkMul({A, A, C.mkAdd(A, C.mkMul(K, B))}));
    }
    auto Bias = C.mkConst(W, 11);
    auto In = C.mkAdd(Bias, C.mkAdd(Terms));
    auto Out = foldPowerRow(C, In, 128);
    EXPECT_EQ(Out, C.mkAdd(Bias, C.mkAdd(Groups)));
    expectBooleanColumns(C, In, Out);
    // A distinct mixed tail has no squared factor. It cannot be
    // silently absorbed by the other three groups.
    Terms.back() = C.mkMul({Axes[0], Axes[1], Axes[3]});
    auto Near = C.mkAdd(Bias, C.mkAdd(Terms));
    auto Partial = foldPowerRow(C, Near, 128);
    Groups.pop_back();
    Groups.push_back(Terms[6]);
    Groups.push_back(Terms.back());
    EXPECT_EQ(Partial, C.mkAdd(Bias, C.mkAdd(Groups)));
    expectBooleanColumns(C, Near, Partial);
    std::array<llvm::APInt, 5> Values{llvm::APInt(W, 5), llvm::APInt(W, 13),
                                      llvm::APInt(W, 7), llvm::APInt(W, 9),
                                      llvm::APInt(W, 6)};
    EXPECT_EQ(C.eval(Near, Values), C.eval(Partial, Values));
  }
}

TEST(SymMBAHigherProduct, TracksAllDisjointEndsInOneBoundedScan) {
  constexpr unsigned W = 65;
  for (bool Reopen : {false, true}) {
    SCOPED_TRACE(Reopen);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
         U = C.mkVar("u", W);
    std::array<SymRef, 4> Axes{C.mkAnd(X, Y), C.mkAnd(X, Z), C.mkAnd(X, U),
                               C.mkAnd(Z, U)};
    llvm::SmallVector<SymRef, 12> Sum, Ref;
    for (unsigned I = 0; I < Axes.size(); ++I) {
      auto A = Axes[I], B = Axes[(I + 1) % Axes.size()];
      // A second pair on the first axis fits without a literal.
      // When the offset leaves only three pairs, prefer distinct axes.
      auto Tail = A;
      if (Reopen && I == 1) {
        A = Axes[0];
        Tail = Axes[3];
      }
      Sum.push_back(C.mkMul({A, A, A, A, Tail}));
      Sum.push_back(C.mkMul({A, A, A, A, B}));
      auto Mixed = C.mkMul({A, A, A, B, B});
      Sum.push_back(Mixed);
      Ref.push_back(Mixed);
      Ref.push_back(C.mkMul({A, A, A, A, C.mkAdd(Tail, B)}));
    }
    auto In = C.mkAdd(Sum), Expected = C.mkAdd(Ref);
    ASSERT_EQ(C.numOperands(In), 12u);
    auto Out = foldPowerRow(C, In, 128);
    EXPECT_EQ(Out, Expected);
    expectBooleanColumns(C, In, Out);
    auto Bias = C.mkConst(W, 7);
    auto Offset = C.mkAdd(In, Bias);
    auto Short = foldPowerRow(C, Offset, 128);
    EXPECT_EQ(C.numOperands(Short), 10u);
    EXPECT_EQ(C.operand(Short, 0), Bias);
    if (Reopen) {
      Ref[3] = Sum[3];
      Ref.push_back(Sum[4]);
      Ref.push_back(Bias);
      EXPECT_EQ(Short, C.mkAdd(Ref));
    }
    EXPECT_EQ(foldPowerRow(C, Offset, 129), C.mkAdd(Expected, Bias));
    expectBooleanColumns(C, Offset, Short);
  }
}
TEST(SymMBAHigherProduct, KeepsTrackedPairsWhenLaterAxesDoNotFit) {
  constexpr unsigned W = 17;
  SymContext C;
  std::array<SymRef, 5> V;
  for (unsigned I = 0; I < V.size(); ++I)
    V[I] = C.mkVar("x" + std::to_string(I), W);
  auto X = C.mkAnd(V[0], V[1]), Y = C.mkAnd(V[0], V[2]);
  llvm::SmallVector<SymRef, 12> Parts{
      C.mkMul({X, X, X, X, X}), C.mkMul({X, X, X, X, Y}),
      C.mkMul({Y, Y, Y, Y, Y}), C.mkMul({Y, Y, Y, Y, X})};
  // The final pure power needs a tenth axis. It remains untouched.
  for (unsigned I = 0; I < V.size(); ++I)
    for (unsigned J = I + 1; J < V.size(); ++J) {
      auto T = C.mkAnd(V[I], V[J]);
      if (T != X && T != Y)
        Parts.push_back(C.mkMul({T, T, T, T, T}));
    }
  auto In = C.mkAdd(Parts);
  ASSERT_EQ(C.numOperands(In), 12u);
  auto Out = foldPowerRow(C, In, 128);
  EXPECT_EQ(C.numOperands(Out), 10u);
  expectBooleanColumns(C, In, Out);
}

TEST(SymMBAHigherProduct, ReservesTheSecondPairForAnotherAxis) {
  for (bool Masked : {false, true}) {
    SCOPED_TRACE(Masked);
    SymContext C;
    auto A = C.mkVar("a", 32), B = C.mkVar("b", 32), D = C.mkVar("d", 32),
         E = C.mkVar("e", 32);
    auto X = C.mkAnd(A, B), Y = C.mkAnd(B, D), Z = C.mkAnd(A, D);
    // There is room for only two groups. A second possible pair
    // on X must not displace Y. With literal masks the first two
    // X tails cannot be opened at all, so skip them before pairing.
    auto L = Masked ? C.mkAnd(D, C.mkConst(32, 1)) : C.mkAnd(E, A);
    auto R = Masked ? C.mkAnd(E, C.mkConst(32, 2)) : C.mkAnd(E, B);
    auto XXL = C.mkMul({X, X, L}), XXR = C.mkMul({X, X, R});
    auto XXX = C.mkMul({X, X, X}), XXZ = C.mkMul({X, X, Z});
    auto YYY = C.mkMul({Y, Y, Y}), YYZ = C.mkMul({Y, Y, Z});
    auto In = C.mkAdd({XXX, XXZ, XXL, XXR, YYY, YYZ});
    ASSERT_EQ(C.numOperands(In), 6u);
    // Only the first two terms fit. An ineligible pair does not
    // authorize a later pair, nor can it hide a malformed suffix.
    EXPECT_EQ(foldPowerRow(C, In, 31), In);
    auto Prefix = foldPowerRow(C, In, 32);
    EXPECT_EQ(Prefix, Masked ? In
                             : C.mkAdd({C.mkMul({X, X, C.mkAdd(L, R)}), XXX,
                                        XXZ, YYY, YYZ}));
    expectBooleanColumns(C, In, Prefix);
    auto Mixed = C.mkAdd({XXL, XXR, XXX, XXZ, YYY, C.mkMul(Y, Z)});
    EXPECT_EQ(foldPowerRow(C, Mixed, 32), Mixed);
    auto Out = foldPowerRow(C, In, 58);
    auto GroupY = C.mkMul({Y, Y, C.mkAdd(Y, Z)});
    auto Expected =
        Masked ? C.mkAdd({C.mkMul({X, X, C.mkAdd(X, Z)}), XXL, XXR, GroupY})
               : C.mkAdd({C.mkMul({X, X, C.mkAdd(L, R)}), XXX, XXZ, GroupY});
    EXPECT_EQ(Out, Expected);
    expectBooleanColumns(C, In, Out);
  }
}

TEST(SymMBAHigherProduct, ReservesTheSharedRunBeforeDecodingTheLastColumns) {
  for (unsigned W : {65u, 65536u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto S = C.mkXor(C.mkVar("a", W), C.mkVar("b", W));
    auto M = C.mkVar("m", W);
    auto X = C.mkAnd(S, M), Y = C.mkAnd(S, C.mkNot(M));
    auto Z = C.mkAnd(M, C.mkVar("z", W));
    llvm::SmallVector<SymRef, 9> Sum;
    auto Add = [&](unsigned I) {
      llvm::SmallVector<SymRef, 8> Args(7 - I, X);
      Args.append(I, Y);
      Args.push_back(Z);
      Sum.push_back(C.mkMul(Args));
    };
    Add(0);
    Add(1);
    Add(7);
    for (unsigned I = 2; I < 7; ++I)
      Add(I);
    Sum.push_back(C.mkMul(llvm::SmallVector<SymRef, 8>(8, Z)));
    auto In = C.mkAdd(Sum);
    ASSERT_EQ(C.numOperands(In), 9u);
    // A complete scan cannot also pay for a grouping. The first
    // two products already share six factors, not seven. Retain
    // both distinct tails and every term outside that pair.
    auto Tail = C.mkAdd(C.mkMul(X, Z), C.mkMul(Y, Z));
    Sum[1] = C.mkMul({X, X, X, X, X, X, Tail});
    auto Expected = C.mkAdd(llvm::ArrayRef(Sum).drop_front());
    auto Out = foldPowerRow(C, In, W == 65 ? 81 : 128);
    EXPECT_EQ(Out, Expected);
    expectBooleanColumns(C, In, Out);
  }
}

TEST(SymMBAHigherProduct, KeepsPendingWindowsInTheDeepWalk) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkVar("x", W), M = C.mkVar("m", W);
  auto Right = C.mkLShr(X, C.mkConst(W, 33));
  auto S = C.mkLShr(Right, C.mkConst(W, 32));
  auto A = C.mkAnd(S, M), B = C.mkAnd(S, C.mkNot(M));
  auto Input = expandedPower(C, A, B, powerRow(3, llvm::APInt(W, 1)));
  MBAOptions Options;
  Options.VerifySamples = 0;
  Options.MaxWork = 65536;
  EXPECT_EQ(simplifyMBADeep(C, Input, Options).Expr, C.mkZero(W));

  auto Count = C.mkAnd(X, C.mkConst(W, 3));
  auto First = C.numCachedReadabilityNodes();
  detail::WorkBudget Limited(3);
  size_t Storage = 0;
  EXPECT_EQ(detail::refineWordInput(C, Count, Limited, Storage), Count);
  EXPECT_EQ(C.numCachedReadabilityNodes(), First);
  EXPECT_LE(Limited.used(), 3u);
}

TEST(SymMBAHigherProduct, ChecksRemainingWorkAfterReadingAView) {
  SymContext C;
  auto X = C.mkVar("x", 64), Y = C.mkVar("y", 64), B = C.mkVar("b", 64);
  auto D = C.mkVar("d", 64), F = C.mkVar("f", 64);
  auto S = X;
  for (unsigned I = 0; I != 30; ++I)
    S = C.mkShl(S, Y);
  auto E = C.mkXor(
      {C.mkAnd(S, D), C.mkAnd(B, F), C.mkAnd(C.mkXor(S, F), C.mkXor(B, D))});
  detail::WorkBudget Work(95);
  EXPECT_EQ(detail::foldBooleanWord(C, E, {}, Work), E);
  EXPECT_LT(Work.used(), 95u);
  EXPECT_FALSE(Work.exhausted());
  detail::WorkBudget OneLeft(10000);
  ASSERT_TRUE(OneLeft.consume(9999));
  EXPECT_EQ(detail::foldBooleanWord(C, E, {}, OneLeft), E);
  EXPECT_EQ(OneLeft.used(), 9999u);
  size_t Storage = 65536;
  EXPECT_FALSE(detail::refineWordInput(C, S, OneLeft, Storage));
  EXPECT_EQ(OneLeft.used(), 10000u);
}

TEST(SymMBAHigherProduct, CommonFactorsExposeAnAffordableQuarticQuotient) {
  std::mt19937_64 Random(0x71756f74);
  for (unsigned Width : {8u, 32u, 64u}) {
    SymContext C;
    for (auto Name : {"x", "y", "z", "w"})
      C.mkVar(Name, Width);
    auto Input = parseSymExpr(C,
                              "37*(x&y)*(x|y)*(z&~w)*(~z&w)*(x^z)*(y^z)"
                              "+37*(x&~y)*(~x&y)*(z&~w)*(~z&w)*(x^z)*(y^z)"
                              "+37*(x&~y)*(~x&y)*(z&w)*(z|w)*(x^z)*(y^z)"
                              "+(x^y)+2*(x&y)",
                              Width);
    ASSERT_TRUE(Input.ok());
    MBAOptions Options;
    auto Result = simplifyMBADeep(C, Input.Root, Options);
    EXPECT_LT(Result.Work, Options.MaxWork / 2);
    EXPECT_LT(Result.SizeAfter, Result.SizeBefore);
    for (unsigned Sample = 0; Sample != 96; ++Sample) {
      llvm::APInt A(Width, Random(), false, true),
          B(Width, Random(), false, true);
      llvm::APInt D(Width, Random(), false, true),
          E(Width, Random(), false, true);
      auto Q =
          A * B * (D & ~E) * (~D & E) + (A & ~B) * (~A & B) * (D & E) * (D | E);
      auto Expected = A + B + llvm::APInt(Width, 37) * (A ^ D) * (B ^ D) * Q;
      llvm::SmallVector<llvm::APInt, 4> Values{A, B, D, E};
      EXPECT_EQ(C.eval(Input.Root, Values), Expected);
      EXPECT_EQ(C.eval(Result.Expr, Values), Expected);
    }
  }
}

TEST(SymMBAHigherProduct, RecoversNonlinearQuotientsAndRepeatedFactors) {
  for (unsigned Width : {3u, 8u, 32u, 64u, 257u})
    for (const char *Text :
         {"(x&y)*(x|y)*(z&w)*(z|w)+(x&~y)*(~x&y)*(z&w)*(z|w)"
          "+(x&y)*(x|y)*(z&~w)*(~z&w)+(x&~y)*(~x&y)*(z&~w)*(~z&w)",
          "182*((x&y)*(x|y)*x*x*x*x+(x&~y)*(~x&y)*x*x*x*x)"}) {
      SymContext C;
      auto Input = parseSymExpr(C, Text, Width);
      ASSERT_TRUE(Input.ok());
      auto Expected = parseSymExpr(
          C, Text[0] == '1' ? "182*x*x*x*x*x*y" : "x*y*z*w", Width);
      ASSERT_TRUE(Expected.ok());
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input.Root, Options);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Options.MaxWork);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected.Root));
      for (unsigned I = 0; I != 256; ++I) {
        std::array<llvm::APInt, 4> Values{
            llvm::APInt(Width, I, false, true),
            llvm::APInt(Width, I * 37, false, true),
            llvm::APInt(Width, I * 11, false, true),
            llvm::APInt(Width, I * 79, false, true)};
        EXPECT_EQ(C.eval(Input.Root, Values), C.eval(Expected.Root, Values));
        EXPECT_EQ(C.eval(R.Expr, Values), C.eval(Expected.Root, Values));
      }
    }
}

TEST(SymMBAHigherProduct,
     KeepsChangedCoefficientsAndPartialBudgetResultsExact) {
  for (bool Perturbed : {false, true}) {
    SymContext C;
    auto [Input, Expected] = partitioned(C, 3, 4, 4, 37, Perturbed);
    for (size_t Work : {0u, 1u, 128u, 1024u, 4096u, 65536u}) {
      detail::WorkBudget Budget(Work);
      detail::SolveReport Report;
      MBAOptions Options;
      Options.VerifySamples = 0;
      SymRef R =
          detail::solveProductCofactors(C, Input, Options, Budget, Report);
      EXPECT_LE(Budget.used(), Work);
      EXPECT_LE(C.readabilityCost(R), C.readabilityCost(Input));
      if (R != Input)
        EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
      SymEvalPlan Before(C, Input), After(C, R), Want(C, Expected);
      for (unsigned Assignment = 0; Assignment != 4096; ++Assignment) {
        std::array<uint64_t, 5> Values{Assignment & 7u, (Assignment >> 3) & 7u,
                                       (Assignment >> 6) & 7u, Assignment >> 9,
                                       0};
        EXPECT_EQ(Before.evalU64(Values), Want.evalU64(Values));
        EXPECT_EQ(After.evalU64(Values), Want.evalU64(Values));
      }
    }
  }
}

TEST(SymMBAHigherProduct, RefusesBeforeAllocationAndRequiresDistributionProof) {
  SymContext C;
  auto [Input, Expected] = partitioned(C, 32, 4, 1);
  for (size_t Bytes : {0u, 128u}) {
    MBAOptions Options;
    Options.MaxTableBytes = Bytes;
    detail::WorkBudget Budget(65536);
    detail::SolveReport Report;
    size_t Nodes = C.numNodes();
    EXPECT_EQ(detail::solveProductCofactors(C, Input, Options, Budget, Report),
              Input);
    EXPECT_EQ(C.numNodes(), Nodes);
  }
  detail::WorkBudget Full(65536);
  detail::SolveReport Report;
  auto R = detail::solveProductCofactors(C, Input, {}, Full, Report);
  ASSERT_NE(R, Input);
  for (size_t Work : {size_t(0), size_t(1), Full.used() - 1, Full.used()}) {
    detail::WorkBudget Budget(Work);
    detail::SolveReport Limited;
    auto Value = detail::solveProductCofactors(C, Input, {}, Budget, Limited);
    if (Work <= 1)
      EXPECT_EQ(Value, Input);
    else if (Work == Full.used())
      EXPECT_EQ(Value, R);
    else {
      // A complete distribution may now precede the final bookkeeping unit.
      // A partial budget may retain that proved answer, never an unproved one.
      EXPECT_TRUE(Value == Input || Value == R);
      if (Value != Input)
        EXPECT_EQ(Limited.Evidence, MBAEvidence::Derivation);
    }
    EXPECT_LE(Budget.used(), Work);
  }
}

TEST(SymMBAHigherProduct, IndependentSmallWordZ3Proofs) {
  if (!solver::proofBackendAvailable(solver::ProofBackend::Z3))
    GTEST_SKIP() << "Z3 unavailable";
  for (unsigned Width : {2u, 3u})
    for (unsigned Degree : {4u, 6u}) {
      SymContext C;
      auto [Input, Expected] = partitioned(C, Width, Degree, 3);
      MBAOptions Options;
      Options.MaxWork = 65536;
      auto R = simplifyMBADeep(C, Input, Options);
      ASSERT_NE(R.Expr, Input);
      solver::SymSynthVerifier Verifier({}, solver::ProofBackend::Z3, 5000);
      EXPECT_EQ(Verifier(C, Input, R.Expr), SynthVerification::Equivalent);
    }
}

Expansion disturbedProduct(SymContext &C, unsigned Width, unsigned Degree,
                           const llvm::APInt &Scale, const llvm::APInt &Delta,
                           bool Second = false) {
  auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
  auto Z = C.mkVar("z", Width), W = C.mkVar("w", Width);
  std::array<SymRef, 4> P{C.mkAnd(X, Y), C.mkOr(X, Y), C.mkAnd(X, C.mkNot(Y)),
                          C.mkAnd(C.mkNot(X), Y)};
  std::array<SymRef, 4> Q{C.mkAnd(Z, W), C.mkOr(Z, W), C.mkAnd(Z, C.mkNot(W)),
                          C.mkAnd(C.mkNot(Z), W)};
  std::array<SymRef, 4> Tail{C.mkXor(X, Z), C.mkXor(Y, Z), C.mkOr(X, Y),
                             C.mkNot(C.mkAnd(X, Z))};
  llvm::SmallVector<SymRef, 4> Terms, Errors;
  llvm::SmallVector<SymRef, 16> Whole{C.mkConst(Scale), X, Y, Z, W};
  for (unsigned I = 4; I < Degree; ++I)
    Whole.push_back(Tail[(I - 4) % Tail.size()]);
  for (unsigned A = 0; A != 2; ++A)
    for (unsigned B = 0; B != 2; ++B) {
      llvm::SmallVector<SymRef, 16> Factors{P[2 * A], P[2 * A + 1], Q[2 * B],
                                            Q[2 * B + 1]};
      for (unsigned I = 4; I < Degree; ++I)
        Factors.push_back(Tail[(I - 4) % Tail.size()]);
      auto Difference = A == 0 && B == 0 ? Delta
                                         : (Second && A == 1 && B == 1
                                                ? -Delta * llvm::APInt(Width, 3)
                                                : llvm::APInt(Width, 0));
      auto Product = C.mkMul(Factors);
      Terms.push_back(C.mkMul(C.mkConst(Scale + Difference), Product));
      if (!Difference.isZero())
        Errors.push_back(C.mkMul(C.mkConst(Difference), Product));
    }
  Errors.push_back(C.mkMul(Whole));
  Errors.push_back(X);
  Errors.push_back(Y);
  Terms.push_back(C.mkXor(X, Y));
  Terms.push_back(C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y)));
  return {C.mkAdd(Terms), C.mkAdd(Errors)};
}

llvm::APInt disturbedOracle(llvm::ArrayRef<llvm::APInt> Values, unsigned Degree,
                            const llvm::APInt &Scale, const llvm::APInt &Delta,
                            bool Second = false) {
  auto X = Values[0], Y = Values[1], Z = Values[2], W = Values[3];
  auto Product =
      Scale * X * Y * Z * W + Delta * (X & Y) * (X | Y) * (Z & W) * (Z | W);
  if (Second)
    Product -= llvm::APInt(X.getBitWidth(), 3) * Delta * (X & ~Y) * (~X & Y) *
               (Z & ~W) * (~Z & W);
  std::array<llvm::APInt, 4> Tail{X ^ Z, Y ^ Z, X | Y, ~(X & Z)};
  for (unsigned I = 4; I < Degree; ++I)
    Product *= Tail[(I - 4) % Tail.size()];
  return Product + X + Y;
}

TEST(SymMBAHigherProduct, SparseCoefficientDifferencesFinishBelowOriginalCap) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u})
    for (unsigned Degree : {4u, 6u, 8u, 12u, 16u, 24u, 32u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Degree);
      SymContext C;
      llvm::APInt Scale(Width, 182, false, true),
          Delta(Width, 364, false, true);
      auto [Input, Expected] = disturbedProduct(C, Width, Degree, Scale, Delta);
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Options.MaxWork);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected));
      std::mt19937_64 Random(0x434f4546);
      for (unsigned Sample = 0; Sample != 128; ++Sample) {
        std::array<llvm::APInt, 4> Values;
        for (auto &Value : Values) {
          Value = llvm::APInt(Width, 0);
          for (unsigned Bit = 0; Bit < Width; Bit += 64)
            Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        }
        auto Want = disturbedOracle(Values, Degree, Scale, Delta);
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(R.Expr, Values), Want);
      }
    }
}

TEST(SymMBAHigherProduct, CoefficientDifferencesKeepModularZerosAndHighBits) {
  for (unsigned Width : {3u, 8u, 32u, 64u, 257u})
    for (auto Scale : {llvm::APInt(Width, 37, false, true),
                       -llvm::APInt(Width, 11, false, true),
                       llvm::APInt::getOneBitSet(Width, Width - 2)})
      for (auto Delta : {-Scale, llvm::APInt::getSignMask(Width)}) {
        SymContext C;
        auto [Input, Expected] =
            disturbedProduct(C, Width, 8, Scale, Delta, true);
        MBAOptions Options;
        Options.MaxWork = 65536;
        Options.VerifySamples = 0;
        auto R = simplifyMBADeep(C, Input, Options);
        EXPECT_LE(R.SizeAfter, R.SizeBefore);
        std::mt19937_64 Random(0x44454c54);
        for (unsigned Sample = 0; Sample != 128; ++Sample) {
          std::array<llvm::APInt, 4> Values;
          for (auto &Value : Values) {
            Value = llvm::APInt(Width, 0);
            for (unsigned Bit = 0; Bit < Width; Bit += 64)
              Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
          }
          auto Want = disturbedOracle(Values, 8, Scale, Delta, true);
          EXPECT_EQ(C.eval(Input, Values), Want);
          EXPECT_EQ(C.eval(R.Expr, Values), Want);
        }
      }
}

TEST(SymMBAHigherProduct, SparseDifferencePartialProofsRemainExact) {
  for (bool Second : {false, true}) {
    SymContext C;
    llvm::APInt Scale(3, 6), Delta(3, 4);
    auto [Input, Expected] = disturbedProduct(C, 3, 4, Scale, Delta, Second);
    for (size_t Work : {0u, 1u, 128u, 1024u, 4096u, 8192u, 65536u}) {
      detail::WorkBudget Budget(Work);
      detail::SolveReport Report;
      auto R = detail::solveProductCofactors(C, Input, {}, Budget, Report);
      EXPECT_LE(Budget.used(), Work);
      EXPECT_LE(C.readabilityCost(R), C.readabilityCost(Input));
      if (R != Input)
        EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
      SymEvalPlan Before(C, Input), After(C, R);
      for (unsigned Bits = 0; Bits != 4096; ++Bits) {
        std::array<uint64_t, 4> Values{Bits & 7u, (Bits >> 3) & 7u,
                                       (Bits >> 6) & 7u, (Bits >> 9) & 7u};
        std::array<llvm::APInt, 4> Words;
        for (unsigned I = 0; I != 4; ++I)
          Words[I] = llvm::APInt(3, Values[I]);
        auto Want =
            disturbedOracle(Words, 4, Scale, Delta, Second).getZExtValue();
        EXPECT_EQ(Before.evalU64(Values), Want);
        EXPECT_EQ(After.evalU64(Values), Want);
      }
    }
  }
}

TEST(SymMBAHigherProduct, SparseDifferenceHasIndependentSMTProof) {
  if (!solver::proofBackendAvailable(solver::ProofBackend::Z3))
    GTEST_SKIP() << "Z3 unavailable";
  for (unsigned Width : {2u, 3u})
    for (unsigned Degree : {4u, 8u}) {
      SymContext C;
      auto [Input, Expected] = disturbedProduct(
          C, Width, Degree, llvm::APInt(Width, 1), llvm::APInt(Width, 2));
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input, Options);
      ASSERT_NE(R.Expr, Input);
      solver::SymSynthVerifier Verifier({}, solver::ProofBackend::Z3, 5000);
      EXPECT_EQ(Verifier(C, Input, R.Expr), SynthVerification::Equivalent);
    }
}

TEST(SymMBAHigherProduct, HighCoefficientObservesOnlyProductParity) {
  for (unsigned Width : {2u, 3u, 8u, 16u, 32u, 64u, 128u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Z = C.mkVar("z", Width);
    auto Word = C.mkXor(C.mkAdd(X, Z), C.mkMul(Y, Z));
    auto Scale = llvm::APInt::getSignMask(Width);
    auto Input = C.mkMul({C.mkConst(Scale), X, Y, Z, Word, C.mkOr(X, Y)});
    MBAOptions Options;
    Options.MaxWork = 16384;
    Options.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    EXPECT_LT(R.SizeAfter, R.SizeBefore);
    EXPECT_LT(R.Work, Options.MaxWork);
    std::mt19937_64 Random(0x50415249);
    for (unsigned Sample = 0; Sample != 256; ++Sample) {
      std::array<llvm::APInt, 3> Values;
      for (auto &Value : Values) {
        Value = llvm::APInt(Width, 0);
        for (unsigned Bit = 0; Bit < Width; Bit += 64)
          Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
      }
      auto A = Values[0], B = Values[1], D = Values[2];
      auto Want = Scale * A * B * D * ((A + D) ^ (B * D)) * (A | B);
      EXPECT_EQ(C.eval(Input, Values), Want);
      EXPECT_EQ(C.eval(R.Expr, Values), Want);
    }
  }
}

TEST(SymMBAHigherProduct, AdjacentCoefficientStillObservesCarries) {
  for (unsigned Width : {2u, 3u, 8u, 16u, 32u, 64u, 257u}) {
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Scale = llvm::APInt::getOneBitSet(Width, Width - 2);
    auto Input = C.mkMul({C.mkConst(Scale), X, Y});
    MBAOptions Options;
    Options.MaxWork = 16384;
    Options.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Input, Options);
    for (unsigned A = 0; A != 8; ++A)
      for (unsigned B = 0; B != 8; ++B) {
        std::array<llvm::APInt, 2> Values{llvm::APInt(Width, A, false, true),
                                          llvm::APInt(Width, B, false, true)};
        EXPECT_EQ(C.eval(R.Expr, Values), Scale * Values[0] * Values[1]);
      }
    std::array<llvm::APInt, 2> Counterexample{llvm::APInt(Width, 3),
                                              llvm::APInt(Width, 3)};
    EXPECT_NE(C.eval(R.Expr, Counterexample),
              Scale * (Counterexample[0] & Counterexample[1]));
  }
}

TEST(SymMBAHigherProduct, ProductParityHasIndependentFullWidthSMTProof) {
  if (!solver::proofBackendAvailable(solver::ProofBackend::Z3))
    GTEST_SKIP() << "Z3 unavailable";
  for (unsigned Width : {8u, 16u, 32u, 64u}) {
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Z = C.mkVar("z", Width);
    auto Word = C.mkXor(C.mkAdd(X, Z), C.mkMul(Y, Z));
    auto Input = C.mkMul({C.mkConst(llvm::APInt::getSignMask(Width)), X, Y, Z,
                          Word, C.mkOr(X, Y)});
    MBAOptions Options;
    Options.MaxWork = 16384;
    Options.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Input, Options);
    ASSERT_NE(R.Expr, Input);
    solver::SymSynthVerifier Verifier({}, solver::ProofBackend::Z3, 5000);
    EXPECT_EQ(Verifier(C, Input, R.Expr), SynthVerification::Equivalent);
  }
}

TEST(SymMBAHigherProduct, RefusesFlatteningAnOversizedOpaqueQuotient) {
  SymContext C;
  llvm::SmallVector<SymRef, 512> Wide;
  for (unsigned I = 0; I != 512; ++I)
    Wide.push_back(C.mkVar("v" + std::to_string(I), 32));
  auto A = C.mkVar("a", 32), B = C.mkVar("b", 32);
  auto D = C.mkVar("d", 32), X = C.mkVar("x", 32);
  auto Input =
      C.mkAdd(C.mkMul({A, B, D, C.mkAdd(Wide)}), C.mkMul({A, B, D, X}));
  size_t Nodes = C.numNodes();
  detail::WorkBudget Budget(65536);
  detail::SolveReport Report;
  EXPECT_EQ(detail::solveProductCofactors(C, Input, {}, Budget, Report), Input);
  EXPECT_TRUE(Report.BudgetExhausted);
  EXPECT_LE(C.numNodes(), Nodes + 4);
  EXPECT_LT(Budget.used(), 512u);
}

TEST(SymMBAHigherProduct, CoefficientBoundsAdmitIndependentModularExpansions) {
  std::mt19937_64 Random(0x424f554e44);
  for (unsigned Width : {2u, 8u, 32u, 64u, 257u})
    for (unsigned Degree : {4u, 5u, 6u, 8u})
      for (unsigned Sample = 0; Sample != 16; ++Sample) {
        llvm::APInt Scale = Sample % 3 == 0
                                ? llvm::APInt::getOneBitSet(Width, Width - 2)
                                : llvm::APInt(Width, Random() | 1, false, true);
        if (Sample % 3 == 2)
          Scale <<= 1;
        std::vector<unsigned> Other(Degree);
        for (auto &Value : Other)
          Value = 1 + Random() % 3;
        detail::HigherCoefficients H;
        // Enumerate choices independently of coefficient bounds or inverses.
        for (unsigned Mask = 0; Mask != (1u << Degree); ++Mask) {
          detail::Monomial Key;
          for (unsigned I = 0; I != Degree; ++I)
            Key.push_back(Mask & (1u << I) ? Other[I] : 0);
          llvm::sort(Key);
          auto [It, New] = H.try_emplace(Key, Scale);
          if (!New)
            It->second += Scale;
        }
        std::erase_if(H,
                      [](const auto &Entry) { return Entry.second.isZero(); });
        detail::WorkBudget Full(65536);
        ASSERT_TRUE(
            detail::productCoefficientsFitScale(H, Degree, Scale, Full));
        detail::WorkBudget SupportBudget(65536);
        auto Support =
            detail::recoverProductSupport(H, Degree, 2, SupportBudget, 65536);
        ASSERT_TRUE(Support);
        ASSERT_EQ(Support->size(), Degree);
        std::vector<unsigned> Actual, Expected;
        for (const auto &Factor : *Support) {
          unsigned Bits = 0;
          for (unsigned I = 0; I != 4; ++I)
            Bits |= unsigned(Factor.at(I)) << I;
          Actual.push_back(Bits);
        }
        for (auto Value : Other)
          Expected.push_back(1u | (1u << Value));
        llvm::sort(Actual);
        llvm::sort(Expected);
        EXPECT_EQ(Actual, Expected);
        detail::WorkBudget Short(Full.used() - 1);
        EXPECT_FALSE(
            detail::productCoefficientsFitScale(H, Degree, Scale, Short));
      }
  for (unsigned Scale : {1u, 2u}) {
    detail::HigherCoefficients Bad;
    Bad.try_emplace(detail::Monomial{0, 0, 0, 1}, llvm::APInt(32, 5));
    detail::WorkBudget Budget(65536);
    EXPECT_FALSE(detail::productCoefficientsFitScale(
        Bad, 4, llvm::APInt(32, Scale), Budget));
  }
}

TEST(SymMBAHigherProduct, CancelsExactResidualsBeforePolynomialProofExpansion) {
  for (unsigned Width : {8u, 32u, 64u, 257u}) {
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Z = C.mkVar("z", Width);
    llvm::SmallVector<SymRef, 16> Factors;
    for (unsigned I = 0; I != 16; ++I)
      Factors.push_back(I % 2 ? C.mkOr(Y, Z) : C.mkXor(X, Y));
    auto Residual = C.mkMul(Factors);
    auto Scale = C.mkConst(Width, 37);
    auto Input =
        C.mkMul(Scale, C.mkAdd({Residual, C.mkXor(X, Y),
                                C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y))}));
    auto Expected =
        C.mkAdd(C.mkMul(Scale, Residual), C.mkMul(Scale, C.mkAdd(X, Y)));
    detail::WorkBudget Full(4096);
    ASSERT_TRUE(detail::provePolynomialIdentity(C, Input, Expected, 3, Full));
    detail::WorkBudget Wrong(4096);
    EXPECT_FALSE(detail::provePolynomialIdentity(
        C, Input, C.mkAdd(Expected, C.mkOne(Width)), 3, Wrong));
    detail::WorkBudget NoStorage(4096);
    EXPECT_FALSE(
        detail::provePolynomialIdentity(C, Input, Expected, 3, NoStorage, 0));
  }
}

TEST(SymMBAHigherProduct,
     CubicCoordinateSlicesKeepFullWidthAndGeneralExpansion) {
  for (unsigned Width : {3u, 65u}) {
    SymContext C;
    llvm::SmallVector<SymRef, 7> Vars;
    for (unsigned I = 0; I != 7; ++I)
      Vars.push_back(C.mkVar("v" + std::to_string(I), Width));
    llvm::SmallVector<uint32_t, 7> Ids;
    C.collectVars(C.mkAdd(Vars), Ids);
    auto A = C.mkAnd({Vars[2], Vars[0], C.mkNot(Vars[1])});
    auto B = C.mkAnd({Vars[2], Vars[1], C.mkNot(Vars[0])});
    auto F = C.mkOr(A, B);
    for (auto Scale :
         {llvm::APInt(Width, 3), llvm::APInt::getSignMask(Width)}) {
      llvm::SmallVector<detail::PolyTerm, 2> Split{{Scale, {A, F, F}},
                                                   {Scale, {B, F, F}}};
      detail::WorkBudget Product(65536), General(65536);
      auto Expected = detail::expandOverMinterms(C, Split, Ids, Width, General);
      auto Actual =
          detail::expandOverMinterms(C, Split, Ids, Width, Product, true, true);
      ASSERT_TRUE(Expected && Actual);
      EXPECT_EQ(Actual->Higher, Expected->Higher);
      // Two disjoint cubes have the same scale on every diagonal. A single
      // product would also have mixed terms between these coordinates.
      llvm::SmallVector<detail::PolyTerm, 2> Cubes{{Scale, {A, A, A}},
                                                   {Scale, {B, B, B}}};
      detail::WorkBudget Impossible(16384), Unrestricted(16384);
      ASSERT_TRUE(
          detail::expandOverMinterms(C, Cubes, Ids, Width, Unrestricted));
      EXPECT_FALSE(detail::expandOverMinterms(C, Cubes, Ids, Width, Impossible,
                                              true, true));
      EXPECT_LT(Impossible.used(), Unrestricted.used());
      EXPECT_FALSE(Impossible.exhausted());
    }
  }
}

TEST(SymMBAHigherProduct, ExtremalScaleRejectionKeepsGeneralExpansionExact) {
  for (unsigned Width : {3u, 8u, 32u, 64u, 257u})
    for (unsigned Degree : {3u, 4u}) {
      SymContext C;
      auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
      llvm::SmallVector<uint32_t, 2> Ids;
      C.collectVars(C.mkAdd(X, Y), Ids);
      llvm::SmallVector<detail::PolyTerm, 3> Terms{
          {llvm::APInt(Width, 1), {X, X, X, X}},
          {llvm::APInt(Width, 3), {Y, Y, Y, Y}}};
      for (auto &Term : Terms)
        Term.Factors.resize(Degree);
      detail::WorkBudget General(4096), Single(4096);
      auto Form = detail::expandOverMinterms(C, Terms, Ids, Width, General);
      ASSERT_TRUE(Form);
      EXPECT_FALSE(detail::expandOverMinterms(C, Terms, Ids, Width, Single,
                                              /*Optional=*/true,
                                              /*SingleProduct=*/true));
      EXPECT_LT(Single.used(), 1024u);
      // Cancelling a leading coefficient makes the scale check inconclusive.
      // It must still expand the surviving polynomial with its full scale.
      Terms.push_back({llvm::APInt::getAllOnes(Width), {X, X, X, X}});
      Terms.back().Factors.resize(Degree);
      detail::WorkBudget Cancelled(4096), Unrestricted(4096);
      auto Actual = detail::expandOverMinterms(C, Terms, Ids, Width, Cancelled,
                                               true, true);
      auto Expected =
          detail::expandOverMinterms(C, Terms, Ids, Width, Unrestricted);
      ASSERT_TRUE(Actual);
      ASSERT_TRUE(Expected);
      EXPECT_EQ(Actual->Higher, Expected->Higher);
    }
}

TEST(SymMBAHigherProduct, MintermSelectionsKeepEveryBoundaryCorner) {
  for (unsigned Atoms : {0u, 1u, 3u, 6u, 7u, 8u}) {
    SCOPED_TRACE(Atoms);
    const auto Corners = size_t(1) << Atoms;
    EXPECT_TRUE(detail::selectedMinterms(TruthTable::zero(Atoms)).empty());
    llvm::SmallVector<detail::MintermIndex, 8> All;
    for (size_t M = 0; M != Corners; ++M) {
      const auto Corner = static_cast<detail::MintermIndex>(M);
      All.push_back(Corner);
      auto One = TruthTable::zero(Atoms);
      One.set(M);
      EXPECT_EQ(detail::selectedMinterms(One),
                (llvm::SmallVector<detail::MintermIndex, 8>{Corner}));
    }
    EXPECT_EQ(detail::selectedMinterms(TruthTable::ones(Atoms)), All);
  }
}

TEST(SymMBAHigherProduct, MixedDegreeExpansionPreservesIndependentWordValues) {
  for (unsigned Width : {2u, 8u, 64u, 257u})
    for (bool SingleTerm : {false, true}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(SingleTerm);
      SymContext C;
      auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
      auto Z = C.mkVar("z", Width);
      llvm::SmallVector<uint32_t, 3> Ids;
      C.collectVars({X, Y, Z}, Ids);
      const auto K =
          llvm::APInt(Width, 5, false, true) | llvm::APInt::getSignMask(Width);
      const auto Three = llvm::APInt(Width, 3, false, true);
      const auto Seven = llvm::APInt(Width, 7, false, true);
      const auto Nine = llvm::APInt(Width, 9, false, true);
      const auto Eleven = llvm::APInt(Width, 11, false, true);
      llvm::SmallVector<detail::PolyTerm, 8> Terms;
      auto XY = C.mkOr(X, Y), NotZ = C.mkNot(Z), XZ = C.mkXor(X, Z);
      if (!SingleTerm)
        Terms.push_back({Three, {XY, NotZ, XZ}});
      Terms.push_back({Eleven, {}});
      Terms.push_back({K, {XY, X}});
      if (!SingleTerm) {
        Terms.push_back({Seven, {Y}});
        Terms.push_back({-Three, {XY, NotZ, XZ}});
        Terms.push_back({Nine, {C.mkAnd(X, Y), C.mkOr(Y, Z)}});
        Terms.push_back({Three, {XY, C.mkZero(Width), XZ}});
      }
      detail::WorkBudget Budget(65536);
      auto Form = detail::expandOverMinterms(C, Terms, Ids, Width, Budget);
      ASSERT_TRUE(Form);
      ASSERT_GT(Budget.used(), 0u);
      detail::WorkBudget Short(Budget.used() - 1);
      EXPECT_FALSE(detail::expandOverMinterms(C, Terms, Ids, Width, Short));

      std::mt19937_64 Random(0x53454C454354);
      const unsigned Samples = Width == 2 ? 64 : 256;
      for (unsigned Sample = 0; Sample != Samples; ++Sample) {
        std::array<llvm::APInt, 3> Values;
        for (unsigned I = 0; I != 3; ++I) {
          Values[I] = llvm::APInt(Width, 0);
          if (Width == 2) {
            Values[I] = llvm::APInt(Width, (Sample >> (2 * I)) & 3);
          } else {
            for (unsigned Bit = 0; Bit < Width; Bit += 64)
              Values[I] |= llvm::APInt(Width, Random(), false, true).shl(Bit);
          }
        }
        auto Want = K * (Values[0] | Values[1]) * Values[0] + Eleven;
        if (!SingleTerm)
          Want += Seven * Values[1] +
                  Nine * (Values[0] & Values[1]) * (Values[1] | Values[2]);
        std::array<llvm::APInt, 8> Minterms;
        llvm::APInt Actual(Width, 0);
        for (unsigned M = 0; M != Minterms.size(); ++M) {
          Minterms[M] = llvm::APInt::getAllOnes(Width);
          for (unsigned I = 0; I != Values.size(); ++I)
            Minterms[M] &= M & (1u << I) ? Values[I] : ~Values[I];
          Actual += Form->Linear[M] * Minterms[M];
        }
        for (const auto &[Key, Coefficient] : Form->Higher) {
          auto Product = Coefficient;
          for (auto M : Key)
            Product *= Minterms[M];
          Actual += Product;
        }
        EXPECT_EQ(Actual, Want);
      }
    }
}

TEST(SymMBAHigherProduct, AvoidsExpandingTheTwoSlowMixedDegreeTails) {
  for (unsigned Width : {3u, 8u, 16u, 32u, 64u, 257u})
    for (bool FifthDegree : {false, true}) {
      SymContext C;
      const char *Tail =
          FifthDegree
              ? "182*x*y*z*w*(x^z)+364*(x&y)*(z&w)*(z|w)*(x^z)*(x|y)"
              : "19*x*x*x*x*x*y*z+7*(x^y)*(x&y)*(y|z)*(x|z)*(x^z)*(y^z)*~(x&z)";
      auto Parsed = parseSymExpr(C, Tail, Width);
      ASSERT_TRUE(Parsed.ok());
      auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
      auto Input = C.mkAdd({Parsed.Root, C.mkXor(X, Y),
                            C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y))});
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_LT(R.Work, 20000u) << Width << " " << FifthDegree;
      EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkAdd({Parsed.Root, X, Y})));
      std::mt19937_64 Random(0x45585452);
      for (unsigned Sample = 0; Sample != 128; ++Sample) {
        std::array<llvm::APInt, 4> Values;
        for (auto &Value : Values) {
          Value = llvm::APInt(Width, 0);
          for (unsigned Bit = 0; Bit < Width; Bit += 64)
            Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        }
        auto A = Values[0], B = Values[1], Z = Values[2], W = Values[3];
        auto Want = A + B;
        if (FifthDegree)
          Want +=
              llvm::APInt(Width, 182, false, true) * A * B * Z * W * (A ^ Z) +
              llvm::APInt(Width, 364, false, true) * (A & B) * (Z & W) *
                  (Z | W) * (A ^ Z) * (A | B);
        else
          Want +=
              llvm::APInt(Width, 19, false, true) * A * A * A * A * A * B * Z +
              llvm::APInt(Width, 7, false, true) * (A ^ B) * (A & B) * (B | Z) *
                  (A | Z) * (A ^ Z) * (B ^ Z) * ~(A & Z);
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(R.Expr, Values), Want);
      }
    }
}

Expansion holedPartitions(SymContext &C, unsigned Width, unsigned Degree,
                          unsigned Pieces, bool Opaque = false,
                          bool Disturbed = false) {
  auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
  auto Z = C.mkVar("z", Width), W = C.mkVar("w", Width);
  auto V = C.mkVar("v", Width);
  std::array<SymRef, 8> Words{
      C.mkXor(X, Y), C.mkOr(Y, Z),  C.mkOr(X, Z), C.mkAnd(X, Y),
      C.mkXor(X, Z), C.mkXor(Y, Z), C.mkOr(X, Y), C.mkNot(C.mkAnd(X, Z))};
  if (Opaque) {
    Words[0] = C.mkXor(C.mkAdd(X, Y), Z);
    Words[1] = C.mkOr(C.mkMul(Y, Z), X);
  }
  std::array<SymRef, 6> Axes{Z, X, Y, W, V, Z};
  llvm::SmallVector<SymRef, 16> Whole, Terms, Residuals;
  for (unsigned I = 0; I != Degree; ++I)
    Whole.push_back(Words[I % Words.size()]);
  auto Scale = C.mkConst(Width, 37);
  Residuals.push_back(C.mkMul(Scale, C.mkMul(Whole)));
  for (unsigned Mask = 0; Mask != (1u << Pieces); ++Mask) {
    llvm::SmallVector<SymRef, 16> Factors;
    for (unsigned I = 0; I != Degree; ++I)
      Factors.push_back(
          I < Pieces
              ? C.mkAnd(Whole[I], Mask & (1u << I) ? Axes[I] : C.mkNot(Axes[I]))
              : Whole[I]);
    SymRef Product = C.mkMul(Factors);
    if (Mask == 0 || Mask + 1 == (1u << Pieces)) {
      Residuals.push_back(C.mkNeg(C.mkMul(Scale, Product)));
      continue;
    }
    auto Coefficient = llvm::APInt(Width, 37, false, true);
    if (Disturbed && Mask == 1) {
      auto Delta = llvm::APInt::getSignMask(Width);
      Coefficient += Delta;
      Residuals.push_back(C.mkMul(C.mkConst(Delta), Product));
    }
    Terms.push_back(C.mkMul(C.mkConst(Coefficient), Product));
  }
  Terms.push_back(C.mkXor(X, Y));
  Terms.push_back(C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y)));
  // The cofactor stage preserves the linear tail; the later deep walk owns
  // its independent reduction to x+y.
  Residuals.push_back(C.mkXor(X, Y));
  Residuals.push_back(C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y)));
  return {C.mkAdd(Terms), C.mkAdd(Residuals)};
}

llvm::APInt holedOracle(llvm::ArrayRef<llvm::APInt> Values, unsigned Degree,
                        unsigned Pieces, bool Opaque, bool Disturbed) {
  const auto &X = Values[0], &Y = Values[1], &Z = Values[2];
  const unsigned Width = X.getBitWidth();
  std::array<llvm::APInt, 8> Words{X ^ Y, Y | Z, X | Z, X & Y,
                                   X ^ Z, Y ^ Z, X | Y, ~(X & Z)};
  if (Opaque) {
    Words[0] = (X + Y) ^ Z;
    Words[1] = (Y * Z) | X;
  }
  std::array<llvm::APInt, 6> Axes{Z, X, Y, Values[3], Values[4], Z};
  llvm::APInt Whole(Width, 37, false, true),
      MissingLow = Whole, MissingHigh = Whole,
      Difference = llvm::APInt::getSignMask(Width);
  for (unsigned I = 0; I != Degree; ++I) {
    auto Word = Words[I % Words.size()];
    Whole *= Word;
    MissingLow *= I < Pieces ? Word & ~Axes[I] : Word;
    MissingHigh *= I < Pieces ? Word & Axes[I] : Word;
    Difference *= I < Pieces ? Word & (I == 0 ? Axes[I] : ~Axes[I]) : Word;
  }
  return Whole - MissingLow - MissingHigh + X + Y +
         (Disturbed ? Difference : llvm::APInt(Width, 0));
}

TEST(SymMBAHigherProduct, CompletesMissingCornersThroughSixtyFourFactors) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u})
    for (unsigned Degree : {4u, 8u, 12u, 16u, 24u, 32u, 48u, 64u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Degree);
      SymContext C;
      auto [Input, Expected] = holedPartitions(C, Width, Degree, 3);
      MBAOptions Options;
      Options.VerifySamples = 0;
      detail::WorkBudget Budget(65536);
      detail::SolveReport Report;
      SymRef Output =
          detail::solveProductCofactors(C, Input, Options, Budget, Report);
      EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(Budget.used(), 65536u);
      EXPECT_LE(C.readabilityCost(Output), C.readabilityCost(Expected));
      std::mt19937_64 Random(0x484f4c45);
      for (unsigned Sample = 0; Sample != 128; ++Sample) {
        std::array<llvm::APInt, 5> Values;
        for (auto &Value : Values) {
          Value = llvm::APInt(Width, 0);
          for (unsigned Bit = 0; Bit < Width; Bit += 64)
            Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        }
        auto Want = holedOracle(Values, Degree, 3, false, false);
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(Output, Values), Want);
      }
    }
}

TEST(SymMBAHigherProduct, CompletionKeepsOpaqueWordsAndCoefficientDifferences) {
  for (unsigned Width : {3u, 8u, 32u, 64u, 257u})
    for (unsigned Pieces : {3u, 4u, 5u, 6u}) {
      SymContext C;
      auto [Input, Expected] =
          holedPartitions(C, Width, 12, Pieces, true, true);
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_LE(R.Work, Options.MaxWork);
      EXPECT_LE(R.SizeAfter, R.SizeBefore);
      std::mt19937_64 Random(0x434f4d50);
      for (unsigned Sample = 0; Sample != 128; ++Sample) {
        std::array<llvm::APInt, 5> Values;
        for (auto &Value : Values) {
          Value = llvm::APInt(Width, 0);
          for (unsigned Bit = 0; Bit < Width; Bit += 64)
            Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        }
        auto Want = holedOracle(Values, 12, Pieces, true, true);
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(R.Expr, Values), Want);
      }
    }
}

TEST(SymMBAHigherProduct, CompletionPartialBudgetsRemainExact) {
  SymContext C;
  auto [Input, Expected] = holedPartitions(C, 3, 4, 3, false, true);
  for (size_t Work : {0u, 1u, 128u, 1024u, 4096u, 8192u, 65536u}) {
    detail::WorkBudget Budget(Work);
    detail::SolveReport Report;
    MBAOptions Options;
    Options.VerifySamples = 0;
    auto Output =
        detail::solveProductCofactors(C, Input, Options, Budget, Report);
    EXPECT_LE(Budget.used(), Work);
    EXPECT_LE(C.readabilityCost(Output), C.readabilityCost(Input));
    SymEvalPlan Before(C, Input), After(C, Output);
    for (unsigned Bits = 0; Bits != 4096; ++Bits) {
      std::array<uint64_t, 5> Values{Bits & 7u, (Bits >> 3) & 7u,
                                     (Bits >> 6) & 7u, Bits >> 9, 0};
      std::array<llvm::APInt, 5> Words;
      for (unsigned I = 0; I != Words.size(); ++I)
        Words[I] = llvm::APInt(3, Values[I]);
      auto Want = holedOracle(Words, 4, 3, false, true).getZExtValue();
      EXPECT_EQ(Before.evalU64(Values), Want);
      EXPECT_EQ(After.evalU64(Values), Want);
    }
  }
}

TEST(SymMBAHigherProduct, CompletionWithoutALinearTailPreservesTheWordWidth) {
  for (unsigned Width : {3u, 32u, 257u}) {
    SymContext C;
    auto [Input, Expected] = holedPartitions(C, Width, 8, 3);
    auto X = C.varRef(0), Y = C.varRef(1);
    auto Linear =
        C.mkAdd(C.mkXor(X, Y), C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y)));
    Input = C.mkSub(Input, Linear);
    Expected = C.mkSub(Expected, Linear);
    detail::WorkBudget Budget(65536);
    detail::SolveReport Report;
    auto Output = detail::solveProductCofactors(C, Input, {}, Budget, Report);
    EXPECT_EQ(C.width(Output), Width);
    EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
    EXPECT_LE(C.readabilityCost(Output), C.readabilityCost(Expected));
    for (unsigned I = 0; I != 256; ++I) {
      std::array<llvm::APInt, 5> Values{llvm::APInt(Width, I, false, true),
                                        llvm::APInt(Width, I * 37, false, true),
                                        llvm::APInt(Width, I * 11, false, true),
                                        llvm::APInt(Width, I * 79, false, true),
                                        llvm::APInt(Width, 0)};
      auto Want =
          holedOracle(Values, 8, 3, false, false) - Values[0] - Values[1];
      EXPECT_EQ(C.eval(Input, Values), Want);
      EXPECT_EQ(C.eval(Output, Values), Want);
    }
  }
}

TEST(SymMBAHigherProduct, CompletionHasIndependentSmallWordSMTProof) {
  if (!solver::proofBackendAvailable(solver::ProofBackend::Z3))
    GTEST_SKIP() << "Z3 unavailable";
  for (unsigned Width : {2u, 3u}) {
    SymContext C;
    auto [Input, Expected] = holedPartitions(C, Width, 4, 3, false, true);
    detail::WorkBudget Budget(65536);
    detail::SolveReport Report;
    auto Output = detail::solveProductCofactors(C, Input, {}, Budget, Report);
    ASSERT_NE(Output, Input);
    solver::SymSynthVerifier Verifier({}, solver::ProofBackend::Z3, 5000);
    EXPECT_EQ(Verifier(C, Input, Output), SynthVerification::Equivalent);
  }
}

TEST(SymMBAHigherProduct, GeneratedParityQuotientsFinishBelowOriginalCap) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 257u}) {
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Z = C.mkVar("z", Width), W = C.mkVar("w", Width);
    auto Scale = C.mkConst(llvm::APInt::getSignMask(Width));
    auto Input =
        C.mkAdd({C.mkXor(X, Y), C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y)),
                 C.mkMul({Scale, C.mkAnd(X, Y), C.mkOr(X, Y), C.mkAnd(Z, W),
                          C.mkOr(Z, W)}),
                 C.mkMul({X, Y, Z, W})});
    MBAOptions Options;
    Options.MaxWork = 65536;
    Options.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_LT(R.Work, Options.MaxWork);
    auto Expected = C.mkAdd(
        {X, Y, C.mkMul({X, Y, Z, W}), C.mkMul(Scale, C.mkAnd({X, Y, Z, W}))});
    EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected));
  }
}

Expansion nestedMissingCorner(SymContext &C, unsigned Width, unsigned Degree) {
  auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
  auto Z = C.mkVar("z", Width);
  auto A = C.mkXor(X, Y), B = C.mkOr(Y, Z), D = C.mkOr(X, Z);
  auto First = C.mkAdd(C.mkMul(C.mkAnd(B, X), C.mkAnd(A, C.mkNot(Z))),
                       C.mkMul(C.mkAnd(B, C.mkNot(X)), A));
  auto Partial = C.mkAdd(C.mkMul(First, C.mkAnd(D, Y)),
                         C.mkMul({B, A, C.mkAnd(D, C.mkNot(Y))}));
  llvm::SmallVector<SymRef, 8> Tail{
      C.mkConst(llvm::APInt(Width, 37, false, true)), C.mkAnd(X, Y)};
  for (unsigned I = 4; I < Degree; ++I)
    Tail.push_back(I % 2 ? C.mkXor(Y, Z) : C.mkXor(X, Z));
  auto Common = C.mkMul(Tail);
  auto Linear =
      C.mkAdd({X, Y, C.mkAnd(X, C.mkConst(llvm::APInt::getSignMask(Width)))});
  // Both retained products may carry the coefficient while their word tail
  // is shared. The contract is recovery of the partitions, not scalar layout.
  auto Scale = Tail.front();
  auto Complete =
      C.mkSub(C.mkMul({Scale, A, B, D}),
              C.mkMul({Scale, C.mkAnd(A, Z), C.mkAnd(B, X), C.mkAnd(D, Y)}));
  Tail.erase(Tail.begin());
  return {C.mkAdd(Linear, C.mkMul(Common, Partial)),
          C.mkAdd(Linear, C.mkMul(C.mkMul(Tail), Complete))};
}

TEST(SymMBAHigherProduct, ReopensNestedProductPartitionsForSourceEmitters) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 257u})
    for (unsigned Degree : {4u, 6u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Degree);
      SymContext C;
      auto [Input, Expected] = nestedMissingCorner(C, Width, Degree);
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected));
      std::mt19937_64 Random(0x4e455354);
      for (unsigned Sample = 0; Sample != 128; ++Sample) {
        std::array<llvm::APInt, 3> Values;
        for (auto &Value : Values) {
          Value = llvm::APInt(Width, 0);
          for (unsigned Bit = 0; Bit < Width; Bit += 64)
            Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        }
        auto X = Values[0], Y = Values[1], Z = Values[2];
        auto A = X ^ Y, B = Y | Z, D = X | Z;
        auto Want = llvm::APInt(Width, 37, false, true) * (X & Y) *
                    (A * B * D - (A & Z) * (B & X) * (D & Y));
        for (unsigned I = 4; I < Degree; ++I)
          Want *= I % 2 ? (Y ^ Z) : (X ^ Z);
        Want += X + Y + (X & llvm::APInt::getSignMask(Width));
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(R.Expr, Values), Want);
      }
    }
}

TEST(SymMBAHigherProduct,
     NestedPartitionsKeepPartialBudgetsAndIndependentProof) {
  SymContext C;
  auto [Input, Expected] = nestedMissingCorner(C, 3, 4);
  for (size_t Bytes : {0u, 128u}) {
    MBAOptions Options;
    Options.MaxTableBytes = Bytes;
    detail::WorkBudget Budget(65536);
    detail::SolveReport Report;
    size_t Nodes = C.numNodes();
    EXPECT_EQ(detail::solveProductCofactors(C, Input, Options, Budget, Report),
              Input);
    EXPECT_EQ(C.numNodes(), Nodes);
    EXPECT_TRUE(Report.BudgetExhausted);
  }
  for (size_t Work : {0u, 1u, 128u, 1024u, 8192u, 65536u}) {
    MBAOptions Options;
    Options.MaxWork = Work;
    Options.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_LE(R.Work, Work);
    EXPECT_LE(R.SizeAfter, R.SizeBefore);
    SymEvalPlan Before(C, Input), After(C, R.Expr), Want(C, Expected);
    for (unsigned Bits = 0; Bits != 512; ++Bits) {
      std::array<uint64_t, 3> Values{Bits & 7u, (Bits >> 3) & 7u,
                                     (Bits >> 6) & 7u};
      EXPECT_EQ(Before.evalU64(Values), Want.evalU64(Values));
      EXPECT_EQ(After.evalU64(Values), Want.evalU64(Values));
    }
  }
  if (!solver::proofBackendAvailable(solver::ProofBackend::Z3))
    GTEST_SKIP() << "Z3 unavailable";
  MBAOptions Options;
  Options.MaxWork = 65536;
  auto R = simplifyMBADeep(C, Input, Options);
  ASSERT_NE(R.Expr, Input);
  solver::SymSynthVerifier Verifier({}, solver::ProofBackend::Z3, 5000);
  EXPECT_EQ(Verifier(C, Input, R.Expr), SynthVerification::Equivalent);
}

TEST(SymMBAHigherProduct, DeclinesExponentialFrontiersBeforeTheDeepWalk) {
  for (unsigned Width : {8u, 32u, 64u})
    for (unsigned Power : {7u, 16u}) {
      SymContext C;
      auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
      auto Z = C.mkVar("z", Width);
      auto Partition = C.mkAdd(C.mkAnd(X, Y), C.mkAnd(X, C.mkNot(Y)));
      llvm::SmallVector<SymRef, 32> Factors{Z}, Expected{Z};
      for (unsigned I = 0; I != Power; ++I) {
        Factors.push_back(Partition);
        Expected.push_back(X);
      }
      auto Input = C.mkMul(Factors);
      MBAOptions Options;
      Options.MaxWork = 65536;
      Options.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Input, Options);
      EXPECT_LT(R.Work, 16384u);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkMul(Expected)));
      std::mt19937_64 Random(0x504f5752);
      for (unsigned Sample = 0; Sample != 128; ++Sample) {
        std::array<llvm::APInt, 3> Values;
        for (auto &Value : Values)
          Value = llvm::APInt(Width, Random(), false, true);
        auto Want = Values[2];
        for (unsigned I = 0; I != Power; ++I)
          Want *= Values[0];
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(R.Expr, Values), Want);
      }
    }
}

} // namespace

namespace {

TEST(SymMBAHigherProduct, CorrelatedEvenFactorsProveModularZero) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u})
    for (bool Arithmetic : {false, true}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Arithmetic);
      SymContext C;
      auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
      auto A = Arithmetic ? C.mkAdd(X, Y) : C.mkXor(X, Y);
      auto B = Arithmetic ? C.mkNot(C.mkXor(X, Y)) : C.mkAnd(X, Y);
      auto Scale = llvm::APInt::getOneBitSet(Width, Width - 4);
      auto Input = C.mkMul({C.mkConst(Scale), A, A, A, A, B, B, B, B});
      size_t Storage = MBAOptions{}.MaxTableBytes;
      detail::WorkBudget Full(65536);
      auto Output = detail::foldProductValuations(C, Input, Full, Storage);
      ASSERT_TRUE(C.isConstZero(Output));
      EXPECT_LT(Full.used(), 256u);
      for (size_t Work : {size_t(0), size_t(1), Full.used() - 1, Full.used()}) {
        detail::WorkBudget Budget(Work);
        size_t Bytes = MBAOptions{}.MaxTableBytes;
        auto Actual = detail::foldProductValuations(C, Input, Budget, Bytes);
        EXPECT_EQ(Actual, Work == Full.used() ? Output : Input);
        EXPECT_LE(Budget.used(), Work);
      }
      size_t NoStorage = 0;
      detail::WorkBudget Refused(65536);
      EXPECT_EQ(detail::foldProductValuations(C, Input, Refused, NoStorage),
                Input);
      std::mt19937_64 Random(0x56414c55);
      for (unsigned I = 0; I != 256; ++I) {
        std::array<llvm::APInt, 2> Values;
        for (auto &Value : Values) {
          Value = llvm::APInt(Width, 0);
          for (unsigned Bit = 0; Bit < Width; Bit += 64)
            Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        }
        auto Left = Arithmetic ? Values[0] + Values[1] : Values[0] ^ Values[1];
        auto Right =
            Arithmetic ? ~(Values[0] ^ Values[1]) : Values[0] & Values[1];
        auto Want = Scale;
        for (unsigned J = 0; J != 4; ++J)
          Want *= Left * Right;
        EXPECT_TRUE(Want.isZero());
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(Output, Values), Want);
      }
    }
}

TEST(SymMBAHigherProduct, ParityCountsRetainCarriesAndOpaqueInputLimits) {
  for (unsigned Width : {8u, 32u, 64u, 257u}) {
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto A = C.mkXor(X, Y), B = C.mkAnd(X, Y);
    auto Scale = llvm::APInt::getOneBitSet(Width, Width - 5);
    auto Input = C.mkMul({C.mkConst(Scale), A, A, A, A, B, B, B, B});
    size_t Storage = MBAOptions{}.MaxTableBytes;
    detail::WorkBudget Budget(65536);
    EXPECT_EQ(detail::foldProductValuations(C, Input, Budget, Storage), Input);
    std::array<llvm::APInt, 2> Values{llvm::APInt(Width, 1),
                                      llvm::APInt(Width, 3)};
    EXPECT_EQ(C.eval(Input, Values), llvm::APInt::getSignMask(Width));

    llvm::SmallVector<SymRef, 16> Factors{
        C.mkConst(llvm::APInt::getSignMask(Width)), X, C.mkNot(X)};
    for (unsigned I = 0; I != 7; ++I)
      Factors.push_back(C.mkVar("opaque" + std::to_string(I), Width));
    auto WideDomain = C.mkMul(Factors);
    EXPECT_EQ(detail::foldProductValuations(C, WideDomain, Budget, Storage),
              WideDomain);
  }
}

TEST(SymMBAHigherProduct, ProductZeroProofHasIndependentFullWidthSMTCheck) {
  if (!solver::proofBackendAvailable(solver::ProofBackend::Z3))
    GTEST_SKIP() << "Z3 unavailable";
  for (unsigned Width : {8u, 16u, 32u, 64u}) {
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto A = C.mkAdd(X, Y), B = C.mkNot(C.mkXor(X, Y));
    auto Input =
        C.mkMul({C.mkConst(llvm::APInt::getOneBitSet(Width, Width - 4)), A, A,
                 A, A, B, B, B, B});
    size_t Storage = MBAOptions{}.MaxTableBytes;
    detail::WorkBudget Budget(65536);
    auto Output = detail::foldProductValuations(C, Input, Budget, Storage);
    ASSERT_TRUE(C.isConstZero(Output));
    solver::SymSynthVerifier Verifier({}, solver::ProofBackend::Z3, 5000);
    EXPECT_EQ(Verifier(C, Input, Output), SynthVerification::Equivalent);
  }
}

TEST(SymMBAHigherProduct, CancelsUnchangedSummandsBeforeDistributionProof) {
  for (unsigned Width : {3u, 8u, 16u, 32u, 64u, 65u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    const auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    const auto Z = C.mkVar("z", Width);
    llvm::SmallVector<SymRef, 40> BeforeTerms, AfterTerms;
    for (unsigned I = 0; I != 32; ++I) {
      const auto Word = C.mkVar("unrelated" + std::to_string(I), Width);
      llvm::SmallVector<SymRef, 16> Factors(12, Word);
      Factors.push_back(C.mkConst(Width, 2 * I + 3));
      BeforeTerms.push_back(C.mkMul(Factors));
    }
    AfterTerms = BeforeTerms;
    BeforeTerms.push_back(C.mkMul(X, Z));
    BeforeTerms.push_back(C.mkMul(Y, Z));
    AfterTerms.push_back(C.mkMul(C.mkAdd(X, Y), Z));
    const auto Before = C.mkAdd(BeforeTerms), After = C.mkAdd(AfterTerms);
    detail::WorkBudget Full(4096);
    ASSERT_TRUE(detail::proveArithmeticIdentity(C, Before, After, Full, 1 << 20,
                                                false));
    EXPECT_LT(Full.used(), 2048u);
    for (size_t Work : {size_t(0), Full.used() - 1}) {
      detail::WorkBudget Short(Work);
      EXPECT_FALSE(detail::proveArithmeticIdentity(C, Before, After, Short,
                                                   1 << 20, false));
    }
    detail::WorkBudget Exact(Full.used());
    EXPECT_TRUE(detail::proveArithmeticIdentity(C, Before, After, Exact,
                                                1 << 20, false));
    detail::WorkBudget NoStorage(4096), Wrong(4096);
    EXPECT_FALSE(
        detail::proveArithmeticIdentity(C, Before, After, NoStorage, 0, false));
    EXPECT_FALSE(detail::proveArithmeticIdentity(
        C, Before, C.mkAdd(After, C.mkOne(Width)), Wrong, 1 << 20, false));
  }
}

TEST(SymMBAHigherProduct, ExtractsCompleteSharedProductsBeforeQuotientSearch) {
  for (unsigned Width : {3u, 8u, 16u, 32u, 64u, 65u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    const auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    const auto Z = C.mkVar("z", Width), W = C.mkVar("w", Width);
    const auto U = C.mkVar("u", Width), Odd = C.mkOr(Z, C.mkOne(Width));
    llvm::SmallVector<SymRef, 16> Factors(8, Odd);
    Factors.append(4, W);
    const auto Common = C.mkMul(Factors), Scale = C.mkConst(Width, 37);
    const auto Input =
        C.mkAdd({C.mkMul({Scale, Common, C.mkAnd(X, Y)}),
                 C.mkMul({Scale, Common, C.mkAnd(X, C.mkNot(Y))}), U});
    const auto Expected = C.mkAdd(C.mkMul({Scale, Common, X}), U);
    MBAOptions Options;
    Options.VerifySamples = 0;
    detail::WorkBudget Budget(65536);
    detail::SolveReport Report;
    const auto Output =
        detail::solveStructuralFactors(C, Input, Options, Budget, Report);
    EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
    EXPECT_LE(C.readabilityCost(Output), C.readabilityCost(Expected));
    EXPECT_LT(Budget.used(), 8192u);
    std::mt19937_64 Random(0x434F4D4D4F4E);
    for (unsigned Sample = 0; Sample != 128; ++Sample) {
      llvm::SmallVector<llvm::APInt, 5> Values;
      for (unsigned I = 0; I != 5; ++I) {
        llvm::APInt Value(Width, 0);
        for (unsigned Bit = 0; Bit < Width; Bit += 64)
          Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        Values.push_back(Value);
      }
      auto Want = llvm::APInt(Width, 37, false, true) * Values[0];
      for (unsigned I = 0; I != 8; ++I)
        Want *= Values[2] | llvm::APInt(Width, 1);
      for (unsigned I = 0; I != 4; ++I)
        Want *= Values[3];
      Want += Values[4];
      EXPECT_EQ(C.eval(Input, Values), Want);
      EXPECT_EQ(C.eval(Output, Values), Want);
    }
  }
}

TEST(SymMBAHigherProduct, RejectsInconsistentProductDiagonalsWithoutExpansion) {
  for (unsigned Width : {3u, 8u, 16u, 32u, 64u, 65u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    const auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    const auto Z = C.mkVar("z", Width);
    const auto Input =
        C.mkAdd(C.mkMul({X, Y, Z}), C.mkMul({C.mkConst(Width, 2), C.mkOr(X, Y),
                                             C.mkOr(Y, Z), C.mkOr(X, Z)}));
    auto Terms = detail::splitIntoTerms(C, Input);
    ASSERT_TRUE(Terms);
    llvm::SmallVector<uint32_t, 3> Atoms;
    C.collectVars(Input, Atoms);
    detail::WorkBudget Search(1024), Proof(4096);
    EXPECT_FALSE(detail::expandOverMinterms(C, *Terms, Atoms, Width, Search,
                                            true, true));
    EXPECT_LT(Search.used(), 1024u);
    // This is a rejection of single-product synthesis only. General identity
    // proofs must still expand every coefficient of the original polynomial.
    auto Form = detail::expandOverMinterms(C, *Terms, Atoms, Width, Proof,
                                           false, false);
    ASSERT_TRUE(Form);
    EXPECT_FALSE(Form->Higher.empty());
  }
}

TEST(SymMBAHigherProduct, RecoversQuadraticsOverRepeatedMembershipClasses) {
  for (unsigned Width : {3u, 8u, 64u, 257u}) {
    SymContext C;
    llvm::SmallVector<SymRef, 8> Vars;
    llvm::SmallVector<uint32_t, 8> Ids;
    for (unsigned I = 0; I != 8; ++I) {
      Vars.push_back(C.mkVar("x" + std::to_string(I), Width));
      Ids.push_back(C.varId(Vars.back()));
    }
    auto A = C.mkXor({Vars[0], Vars[1], Vars[2]});
    auto B = C.mkOr({Vars[3], Vars[4], Vars[5]});
    for (auto Scale : {llvm::APInt(Width, 37, false, true),
                       llvm::APInt::getSignMask(Width)}) {
      llvm::SmallVector<detail::PolyTerm, 4> Terms;
      for (unsigned I = 0; I != 4; ++I)
        Terms.push_back({Scale,
                         {C.mkAnd(A, I & 1 ? Vars[6] : C.mkNot(Vars[6])),
                          C.mkAnd(B, I & 2 ? Vars[7] : C.mkNot(Vars[7]))}});
      detail::WorkBudget Budget(8192);
      bool Determined = false;
      auto Product = detail::recoverQuadraticTerms(
          C, Terms, Ids, Width, Budget, MBAOptions{}.MaxTableBytes, Determined);
      ASSERT_TRUE(Product);
      ASSERT_TRUE(Determined);
      EXPECT_LT(Budget.used(), 8192u);
      for (unsigned I = 0; I != 256; ++I)
        for (unsigned J = I; J != 256; ++J) {
          auto Left = [](unsigned M) { return std::popcount(M & 7) % 2 != 0; };
          auto Right = [](unsigned M) { return (M & 56) != 0; };
          unsigned Want = Left(I) && Right(J);
          unsigned Actual =
              Product->Factors[0].at(I) && Product->Factors[1].at(J);
          if (I != J) {
            Want += Left(J) && Right(I);
            Actual += Product->Factors[0].at(J) && Product->Factors[1].at(I);
          }
          EXPECT_EQ(Scale * llvm::APInt(Width, Want),
                    Product->Coefficient * llvm::APInt(Width, Actual));
        }
      Terms[0].Coeff += 1;
      detail::WorkBudget NearMiss(8192);
      Determined = false;
      EXPECT_FALSE(detail::recoverQuadraticTerms(C, Terms, Ids, Width, NearMiss,
                                                 MBAOptions{}.MaxTableBytes,
                                                 Determined));
      EXPECT_TRUE(Determined);
    }
  }
}

TEST(SymMBAHigherProduct, ReadsWideAffineSumsWithoutCornerEnumeration) {
  for (unsigned Width : {8u, 64u, 257u}) {
    SymContext C;
    llvm::SmallVector<SymRef, 16> Terms;
    for (unsigned I = 0; I != 13; ++I)
      Terms.push_back(C.mkMul(C.mkConst(Width, 2 * I + 1),
                              C.mkVar("x" + std::to_string(I), Width)));
    auto Input = C.mkAdd(Terms);
    MBAOptions Options;
    Options.VerifySamples = 0;
    Options.MaxWork = 8192;
    auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_LT(R.Work, Options.MaxWork);
    EXPECT_LE(R.SizeAfter, R.SizeBefore);
    std::mt19937_64 Random(0x41464649);
    for (unsigned Sample = 0; Sample != 128; ++Sample) {
      llvm::SmallVector<llvm::APInt, 16> Values;
      llvm::APInt Expected(Width, 0);
      for (unsigned I = 0; I != 13; ++I) {
        llvm::APInt V(Width, 0);
        for (unsigned Bit = 0; Bit < Width; Bit += 64)
          V |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        Expected += llvm::APInt(Width, 2 * I + 1) * V;
        Values.push_back(V);
      }
      EXPECT_EQ(C.eval(R.Expr, Values), Expected);
    }
  }
}

TEST(SymMBAHigherProduct,
     FinishesMixedDegreePartitionsWithChangedCoefficients) {
  for (unsigned Width : {8u, 64u, 257u}) {
    SymContext C;
    const auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width),
               Z = C.mkVar("z", Width), W = C.mkVar("w", Width),
               V = C.mkVar("v", Width);
    std::array<SymRef, 4> Words{
        C.mkXor(C.mkAdd(X, Y), Z), C.mkOr(C.mkMul(Y, Z), W),
        C.mkAnd(C.mkAdd(X, Z), C.mkOr(Y, V)), C.mkXor(C.mkAdd(W, V), X)};
    std::array<SymRef, 4> Common{C.mkOr(C.mkAdd(X, Y), C.mkOne(Width)),
                                 C.mkOr(C.mkMul(Z, W), C.mkOne(Width)),
                                 C.mkNot(C.mkAnd(C.mkXor(X, V), Z)),
                                 C.mkOr(C.mkAdd(Y, V), C.mkOne(Width))};
    std::array<SymRef, 3> Axes{X, Z, V};
    llvm::SmallVector<SymRef, 24> Terms;
    for (unsigned Block = 0; Block != 3; ++Block) {
      const unsigned Degree = 48 + 16 * Block;
      const auto Scale = Block == 0   ? llvm::APInt(Width, 1).shl(Width - 2)
                         : Block == 1 ? llvm::APInt(Width, 37)
                                      : -llvm::APInt(Width, 11);
      for (unsigned Corner = 1; Corner != 7; ++Corner) {
        auto Coefficient = Scale;
        if (Corner == 1)
          Coefficient += 13;
        if (Corner == 4)
          Coefficient -= 2 * Scale;
        if (Corner == 2)
          Coefficient += llvm::APInt::getSignMask(Width);
        llvm::SmallVector<SymRef, 96> Factors{C.mkConst(Coefficient)};
        for (unsigned I = 0; I != Degree - 3; ++I)
          Factors.push_back(Common[(I + Block) % 4]);
        for (unsigned I = 0; I != 3; ++I)
          Factors.push_back(
              C.mkAnd(Words[(I + Block) % 4],
                      Corner & (1u << I) ? Axes[I] : C.mkNot(Axes[I])));
        Terms.push_back(C.mkMul(Factors));
      }
    }
    Terms.append({C.mkXor(X, Y), C.mkMul(C.mkConst(Width, 2), C.mkAnd(X, Y)),
                  C.mkOr(Z, W), C.mkAnd(Z, W),
                  C.mkMul({C.mkConst(Width, 19), X, Y, Z})});
    const auto Input = C.mkAdd(Terms);
    MBAOptions Options;
    Options.MaxWork = Width <= 64 ? 65536 : 262144;
    Options.VerifySamples = 0;
    const auto R = simplifyMBADeep(C, Input, Options);
    EXPECT_LT(R.Work, Options.MaxWork);
    EXPECT_LT(R.SizeAfter, R.SizeBefore / 2);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    std::mt19937_64 Random(0x4D49584544);
    for (unsigned Sample = 0; Sample != 128; ++Sample) {
      llvm::SmallVector<llvm::APInt, 5> Values;
      for (unsigned I = 0; I != 5; ++I) {
        llvm::APInt Value(Width, 0);
        for (unsigned Bit = 0; Bit < Width; Bit += 64)
          Value |= llvm::APInt(Width, Random(), false, true).shl(Bit);
        if (Sample < 8)
          Value = llvm::APInt(Width, Sample);
        Values.push_back(Value);
      }
      const auto &A = Values[0], &B = Values[1], &D = Values[2], &E = Values[3],
                 &F = Values[4];
      std::array<llvm::APInt, 4> Source{(A + B) ^ D, (B * D) | E,
                                        (A + D) & (B | F), (E + F) ^ A};
      std::array<llvm::APInt, 4> Prefix{(A + B) | 1, (D * E) | 1,
                                        ~((A ^ F) & D), (B + F) | 1};
      std::array<llvm::APInt, 3> Select{A, D, F};
      llvm::APInt Expected = A + B + D + E + 19 * A * B * D;
      for (unsigned Block = 0; Block != 3; ++Block) {
        const auto Scale = Block == 0   ? llvm::APInt(Width, 1).shl(Width - 2)
                           : Block == 1 ? llvm::APInt(Width, 37)
                                        : -llvm::APInt(Width, 11);
        llvm::APInt Power(Width, 1);
        for (unsigned I = 0; I != 45 + 16 * Block; ++I)
          Power *= Prefix[(I + Block) % 4];
        for (unsigned Corner = 1; Corner != 7; ++Corner) {
          auto Product = Scale;
          if (Corner == 1)
            Product += 13;
          if (Corner == 4)
            Product -= 2 * Scale;
          if (Corner == 2)
            Product += llvm::APInt::getSignMask(Width);
          Product *= Power;
          for (unsigned I = 0; I != 3; ++I)
            Product *= Source[(I + Block) % 4] &
                       (Corner & (1u << I) ? Select[I] : ~Select[I]);
          Expected += Product;
        }
      }
      EXPECT_EQ(C.eval(R.Expr, Values), Expected);
    }
  }
}

} // namespace
