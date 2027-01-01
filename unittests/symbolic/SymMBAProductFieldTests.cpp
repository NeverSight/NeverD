//===- SymMBAProductFieldTests.cpp - Mixed native product fields ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Literal gates, scaled digits, sign copies and carry boundaries. Exercise
/// the solver without sample verification and check the results separately.
///
//===----------------------------------------------------------------------===//

#include "../../lib/symbolic/mba/SymMBADetail.h"
#include "../../lib/symbolic/mba/SymMBAProductDetail.h"
#include "gtest/gtest.h"

#include "neverd/symbolic/SymExpr.h"
#include "neverd/symbolic/SymMBA.h"

#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

using namespace neverd::symbolic;

TEST(SymMBAProductField, AlignsSplitProductsBeforeProjectingTheHighColumn) {
  for (unsigned W : {8u, 12u, 32u, 64u}) {
    const unsigned D = W / 2;
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), T = C.mkVar("t", W);
    auto Mask = C.mkConst(W, (uint64_t{1} << D) - 1);
    auto Count = C.mkConst(W, D);
    auto Extend = [&](SymRef V) { return C.mkZExt(C.mkExtract(V, 0, D), W); };
    for (auto A : {X, C.mkXor(X, T)}) {
      auto Goal = C.mkMul(A, Y);
      auto Low = C.mkMul(Extend(A), C.mkAnd(Mask, Y));
      for (bool Narrow : {false, true}) {
        for (bool Perturbed : {false, true}) {
          auto N = Perturbed ? C.mkConst(W, D - 1) : Count;
          auto Cross = C.mkAdd(C.mkMul(C.mkLShr(A, N), Y),
                               C.mkMul(A, C.mkAShr(Y, Count)));
          auto Field = Narrow ? Extend(Cross) : C.mkAnd(Mask, Cross);
          auto E = C.mkAdd(Low, C.mkShl(Field, Count));
          MBAOptions O;
          O.VerifySamples = 0;
          O.MaxWork = A == X ? 72 : 96;
          auto R = simplifyMBADeep(C, E, O);
          if (!Perturbed) {
            EXPECT_EQ(R.Expr, Goal) << C.toString(E);
            EXPECT_LT(R.Work, O.MaxWork);
          }
          // A one-bit displacement of the first high digit is
          // observable even though the shapes are otherwise identical.
          const llvm::APInt Inputs[] = {llvm::APInt::getOneBitSet(W, D - 1),
                                        llvm::APInt(W, 1), llvm::APInt(W, 0)};
          EXPECT_EQ(C.eval(E, Inputs), C.eval(R.Expr, Inputs));
          EXPECT_EQ(C.eval(E, Inputs) != C.eval(Goal, Inputs), Perturbed);
        }
      }
    }
  }
}

TEST(SymMBAProductField, FoldsIntactCrossDigitsWithinSmallBudgets) {
  for (unsigned W : {4u, 7u, 8u, 31u, 63u, 64u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    // Only W-D bits of either cross product reach the result.
    const unsigned D = (W + 1) / 2, Live = W - D;
    auto Count = C.mkConst(W, D), Scale = C.mkConst(W, uint64_t{1} << D);
    auto Mask = C.mkConst(W, (uint64_t{1} << D) - 1), High = C.mkNot(Mask);
    auto Low = [&](SymRef V) { return C.mkZExt(C.mkExtract(V, 0, D), W); };
    auto Part = [&](SymRef A, SymRef B) {
      return C.mkMul(C.mkExtract(A, D, Live), C.mkExtract(B, 0, Live));
    };
    auto Sum = C.mkAdd(Part(X, Y), Part(Y, X));
    auto Grouped =
        C.mkAdd(C.mkMul(Low(X), Low(Y)), C.mkMul(Scale, C.mkZExt(Sum, W)));
    auto L = C.mkMul(Scale, C.mkMul(C.mkLShr(X, Count), Y));
    auto R = C.mkMul(Scale, C.mkMul(X, C.mkAShr(Y, Count)));
    auto Rows = C.mkAdd({C.mkMul(C.mkAnd(X, Mask), C.mkAnd(Y, Mask)), L, R});
    auto Masked = C.mkAdd({C.mkMul(Low(X), C.mkAnd(Y, Mask)), C.mkAnd(L, High),
                           C.mkAnd(R, High)});
    auto Goal = C.mkMul(X, Y);
    MBAOptions O;
    O.VerifySamples = 0;
    for (unsigned Limit : {48u, 64u}) {
      SCOPED_TRACE(Limit);
      O.MaxWork = Limit;
      for (auto E : {Grouped, Rows, Masked}) {
        auto Result = simplifyMBADeep(C, E, O);
        EXPECT_EQ(Result.Expr, Goal) << C.toString(E);
        EXPECT_LT(Result.Work, Limit);
      }
    }
  }
}

TEST(SymMBAProductField, PreservesDisplacedAndThinCrossProducts) {
  SymContext C;
  auto X = C.mkVar("x", 7), Y = C.mkVar("y", 7);
  auto Split = [&](unsigned D, unsigned Offset) {
    auto Mask = C.mkConst(7, (1u << D) - 1), Count = C.mkConst(7, Offset);
    auto Scale = C.mkConst(7, 1u << D);
    auto Low = C.mkMul(C.mkAnd(X, Mask), C.mkAnd(Y, Mask));
    return C.mkAdd({Low, C.mkMul(Scale, C.mkMul(C.mkLShr(X, Count), Y)),
                    C.mkMul(Scale, C.mkMul(X, C.mkAShr(Y, Count)))});
  };
  MBAOptions O;
  O.VerifySamples = 0;
  for (unsigned Limit : {48u, 64u}) {
    SCOPED_TRACE(Limit);
    O.MaxWork = Limit;
    auto Moved = simplifyMBADeep(C, Split(4, 3), O);
    auto Thin = simplifyMBADeep(C, Split(3, 3), O);
    SymEvalPlan A(C, Moved.Expr), B(C, Thin.Expr);
    // Both displaced digits contribute: 9*11 + 16*(11+9) modulo 128.
    EXPECT_EQ(A.evalU64({9, 11}), 35u);
    // The omitted high-high term is the only set bit of 8*8.
    EXPECT_EQ(B.evalU64({8, 8}), 0u);
  }
}

TEST(SymMBAProductField, KeepsTheCheapProjectionWhenAlignmentCannotFit) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto K = [&](unsigned N) { return C.mkConst(4, N); };
  auto Low = C.mkMul(C.mkZExt(C.mkExtract(X, 0, 2), 4), C.mkAnd(Y, K(3)));
  MBAOptions O;
  O.VerifySamples = 0;
  for (unsigned N : {1u, 2u}) {
    auto Cross =
        C.mkAdd(C.mkMul(C.mkLShr(X, K(N)), Y), C.mkMul(X, C.mkAShr(Y, K(2))));
    auto E = C.mkAdd(Low, C.mkShl(C.mkAnd(Cross, K(3)), K(2)));
    for (unsigned Limit : {48u, 72u}) {
      O.MaxWork = Limit;
      auto R = simplifyMBADeep(C, E, O);
      if (N == 2) {
        EXPECT_LT(R.Work, Limit);
        EXPECT_LT(R.SizeAfter, R.SizeBefore);
        if (Limit == 72)
          EXPECT_EQ(R.Expr, C.mkMul(X, Y));
      }
      SymEvalPlan Check(C, R.Expr);
      for (unsigned A = 0; A < 16; ++A)
        for (unsigned B = 0; B < 16; ++B) {
          unsigned High = (A >> N) * B + A * (B >> 2);
          ASSERT_EQ(Check.evalU64({A, B}), ((A & 3) * (B & 3) + 4 * High) & 15);
        }
    }
  }
}

TEST(SymMBAProductField, MatchesTheLowXorAgainstBothHighProducts) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), T = C.mkVar("t", 8);
  auto A = C.mkXor(X, T), D = C.mkConst(8, 4), Mask = C.mkConst(8, 15);
  auto Low = C.mkMul(C.mkZExt(C.mkExtract(A, 0, 4), 8), C.mkAnd(Y, Mask));
  auto High = [&](SymRef V) { return C.mkShl(C.mkAnd(V, Mask), D); };
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 128;
  for (auto V : {A, X}) {
    auto E = C.mkAdd({Low, High(C.mkMul(C.mkLShr(V, D), Y)),
                      High(C.mkMul(A, C.mkAShr(Y, D)))});
    auto R = simplifyMBADeep(C, E, O);
    if (V == A) {
      EXPECT_EQ(R.Expr, C.mkMul(A, Y));
      EXPECT_LT(R.Work, O.MaxWork);
    }
    SymEvalPlan Check(C, R.Expr);
    EXPECT_EQ(Check.evalU64({0, 1, 16}), V == A ? 16u : 0u);
  }
}

TEST(SymMBAProductField, SharesTheUnchangedDigitAfterAnUnevenSplit) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto K = [&](unsigned N) { return C.mkConst(8, N); };
  auto Low = C.mkMul(C.mkAnd(X, K(15)), C.mkZExt(C.mkExtract(Y, 0, 4), 8));
  auto Cross =
      C.mkAdd(C.mkMul(C.mkLShr(X, K(3)), Y), C.mkMul(X, C.mkAShr(Y, K(4))));
  auto E = C.mkAdd(Low, C.mkShl(C.mkAnd(Cross, K(15)), K(4)));
  auto Adjusted = C.mkSub(C.mkAdd(X, C.mkMul(K(2), C.mkAnd(X, K(248)))),
                          C.mkAnd(X, K(240)));
  MBAOptions O;
  O.MaxWork = 256;
  auto R = simplifyMBADeep(C, E, O);
  EXPECT_LT(R.Work, O.MaxWork);
  EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkMul(Adjusted, Y)));
  SymEvalPlan Plan(C, R.Expr);
  for (unsigned A = 0; A < 256; ++A)
    for (unsigned B : {1u, 13u, 127u, 255u})
      ASSERT_EQ(Plan.evalU64({A, B}), (((A & 15) + ((A >> 3) << 4)) * B) & 255);
}

TEST(SymMBAProductField, DiscardsOnlyUnobservableBitsOfPaddedRows) {
  SymContext C;
  auto X = C.mkVar("x", 7), Y = C.mkVar("y", 7);
  auto K = [&](unsigned N) { return C.mkConst(7, N); };
  auto Base = C.mkMul(C.mkAnd(X, K(15)), C.mkZExt(C.mkExtract(Y, 0, 4), 7));
  auto Cross =
      C.mkAdd(C.mkMul(C.mkLShr(X, K(4)), Y), C.mkMul(C.mkAShr(Y, K(4)), X));
  auto Row = [&](SymRef V) { return C.mkMul(K(16), V); };
  // Three live bits: extension past bit 2 and padding under
  // the outer scale are invisible. Dropping bit 2 is not.
  auto Wide = Row(C.mkSExt(C.mkExtract(Cross, 0, 4), 7));
  auto Nested = C.mkAnd(K(0x75), Row(C.mkAnd(K(0x47), Cross)));
  auto Cut = Row(C.mkAnd(K(0x43), Cross));
  MBAOptions O;
  O.VerifySamples = 0;
  for (unsigned Cap : {48u, 65536u}) {
    O.MaxWork = Cap;
    for (auto High : {Wide, Nested}) {
      auto R = simplifyMBADeep(C, C.mkAdd(Base, High), O);
      EXPECT_EQ(R.Expr, C.mkMul(X, Y));
      EXPECT_LT(R.Work, 48u);
    }
    auto R = simplifyMBADeep(C, C.mkAdd(Base, Cut), O);
    SymEvalPlan Check(C, R.Expr);
    EXPECT_EQ(Check.evalU64({64, 1}), 0u);
  }
}

TEST(SymMBAProductField, RejoinsSquaresAtTheLastLiveHighBit) {
  for (unsigned W : {4u, 5u, 8u, 33u, 64u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto A = C.mkXor(X, Y);
    const unsigned D = W / 2, N = W - D - 1;
    const auto K = uint64_t{1} << D;
    auto Scale = C.mkConst(W, 2 * K), Count = C.mkConst(W, D);
    auto L = C.mkAnd(A, C.mkConst(W, K - 1));
    auto Base = C.mkMul(L, C.mkZExt(C.mkExtract(A, 0, D), W));
    auto H = C.mkAShr(A, Count);
    auto Pair = C.mkMul(Scale, C.mkMul(A, H));
    auto Upper = C.mkConst(W, (uint64_t{0} - 2 * K) | 1);
    auto Narrow = C.mkMul(C.mkExtract(A, 0, N), C.mkExtract(A, D, N));
    auto Goal = C.mkMul(A, A);
    if (W % 2) {
      auto Bit = C.mkConst(W, K);
      Goal = C.mkAdd(Goal, C.mkMul(Bit, C.mkAnd(A, Bit)));
    }
    MBAOptions O;
    O.MaxWork = 48;
    O.VerifySamples = 0;
    for (auto Row :
         {Pair, C.mkAnd(Upper, Pair), C.mkMul(Scale, C.mkSExt(Narrow, W))}) {
      auto R = simplifyMBADeep(C, C.mkAdd(Base, Row), O);
      EXPECT_LT(R.Work, O.MaxWork);
      EXPECT_EQ(R.Expr, Goal) << C.toString(R.Expr);
    }
    auto Extra = C.mkMul({C.mkConst(W, 2 * K + 1), A, H});
    auto R = simplifyMBADeep(C, C.mkAdd(Base, Extra), O);
    EXPECT_LT(R.Work, O.MaxWork);
    SymEvalPlan Check(C, R.Expr);
    // The odd part of the coefficient still sees sign fill.
    auto Sign = uint64_t{1} << (W - 1);
    EXPECT_EQ(Check.evalU64({Sign + 1, 1}), 0u);
    if (W == 4)
      EXPECT_EQ(Check.evalU64({13, 0}), 12u);
    auto V = Sign + 1, S = (V >> D) | (~uint64_t{0} << (W - D));
    EXPECT_EQ(Check.evalU64({V, 0}),
              (1 + (2 * K + 1) * V * S) & ((Sign - 1) | Sign));
  }
}

TEST(SymMBAProductField, TakesOneSignedWindowOfADisplacedSum) {
  for (unsigned W : {4u, 7u, 32u, 63u, 64u}) {
    SCOPED_TRACE(W);
    SymContext C;
    const unsigned D = (W + 1) / 2, Live = W - D - 1;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto Scale = C.mkConst(W, uint64_t{1} << D);
    auto Mask = C.mkConst(W, (uint64_t{1} << D) - 1);
    for (bool Gates : {false, true}) {
      auto B = Gates ? C.mkXor(Y, Z) : Y;
      auto Low = [&](SymRef A) {
        return Gates ? C.mkAnd(A, Mask) : C.mkZExt(C.mkExtract(A, 0, D), W);
      };
      auto Row = [&](SymRef A, SymRef R, unsigned Shift) {
        return C.mkMul(C.mkExtract(A, Shift, Live), C.mkExtract(R, 0, Live));
      };
      auto Sum = C.mkAdd(Row(X, B, D - 1), Row(B, X, D));
      auto E =
          C.mkAdd(C.mkMul(Low(X), Low(B)), C.mkMul(Scale, C.mkSExt(Sum, W)));
      MBAOptions O;
      O.MaxWork = 48;
      auto R = simplifyMBADeep(C, E, O);
      EXPECT_LT(R.Work, O.MaxWork);
      EXPECT_LE(R.SizeAfter, R.SizeBefore);
      EXPECT_LT(C.readability(R.Expr).Operations, C.readability(E).Operations);
    }
  }
}

TEST(SymMBAProductField, RetainsTheMissingColumnOfUnequalRows) {
  SymContext C;
  auto X = C.mkVar("x", 6), Y = C.mkVar("y", 6);
  auto K = [&](unsigned N) { return C.mkConst(6, N); };
  auto L = C.mkAnd(X, K(7)), Base = C.mkMul(L, C.mkAnd(Y, K(7)));
  auto H = C.mkLShr(X, K(3)), U = C.mkMul(H, Y),
       V = C.mkMul(C.mkAShr(Y, K(3)), X);
  auto Scale = [&](SymRef T) { return C.mkMul(K(8), T); };
  auto Cut = [&](SymRef T) { return C.mkExtract(T, 0, 2); };
  auto S = Scale(C.mkSExt(Cut(C.mkAdd(U, V)), 6));
  auto WrongLow = C.mkMul(L, C.mkZExt(C.mkExtract(Y, 1, 3), 6));
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 48;
  for (auto E :
       {C.mkAdd(Base, S),
        C.mkAdd({Base, Scale(C.mkZExt(Cut(U), 6)), Scale(C.mkSExt(Cut(V), 6))}),
        C.mkAdd({Base, Scale(C.mkAnd(U, K(6))), Scale(V)}),
        C.mkAdd({Base, C.mkMul(K(9), U), Scale(V)}),
        C.mkAdd({WrongLow, Scale(U), Scale(V)}),
        C.mkAdd({Base, Scale(C.mkMul(Y, C.mkAShr(X, K(4)))), Scale(V)})}) {
    SCOPED_TRACE(C.toString(E));
    auto R = simplifyMBADeep(C, E, O);
    EXPECT_LT(R.Work, O.MaxWork);
    EXPECT_LT(R.SizeAfter, R.SizeBefore);
    SymEvalPlan Before(C, E), After(C, R.Expr);
    for (unsigned A = 0; A < 64; ++A)
      for (unsigned B = 0; B < 64; ++B)
        ASSERT_EQ(Before.evalU64({A, B}), After.evalU64({A, B}))
            << A << " " << B;
  }
}

TEST(SymMBAProductField, ClipsTheCrossSumOnlyAfterItsInternalCarry) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto K = [&](unsigned N) { return C.mkConst(8, N); };
  auto Low = C.mkMul(C.mkZExt(C.mkExtract(X, 0, 4), 8), C.mkAnd(Y, K(15)));
  auto Cross =
      C.mkAdd(C.mkMul(C.mkLShr(X, K(4)), Y), C.mkMul(X, C.mkAShr(Y, K(4))));
  auto High = [&](unsigned M) { return C.mkShl(C.mkAnd(Cross, K(M)), K(4)); };
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 128;
  for (unsigned M : {7u, 3u}) {
    auto R = simplifyMBADeep(C, C.mkAdd(Low, High(M)), O);
    if (M == 7) {
      auto Corrected = C.mkAdd(C.mkMul(X, Y), High(8));
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Corrected));
      EXPECT_LT(R.Work, O.MaxWork);
    }
    // Each cross product is 20. Only their sum sets the missing bit.
    SymEvalPlan Check(C, R.Expr);
    EXPECT_EQ(Check.evalU64({0x14, 0x14}), 16u);
    EXPECT_EQ(Check.evalU64({0x40, 1}), M == 7 ? 64u : 0u);
  }
}

TEST(SymMBAProductField, RecoversShiftedWindowsAtFullDegreeWithoutDividing) {
  for (unsigned W : {17u, 66u, 67u, 130u, 131u}) {
    SymContext C;
    auto X = C.mkVar("x", 2), Y = C.mkVar("y", 2), M = C.mkVar("m", 2),
         N = C.mkVar("n", 2);
    auto U = C.mkZExt(Y, W), Odd = C.mkOr(U, C.mkOne(W));
    auto A = C.mkShl(U, N);
    const unsigned Low = W - 3;
    auto Exact = llvm::APInt::getOneBitSet(W, Low);
    auto Higher = Exact | llvm::APInt::getOneBitSet(W, Low + 1);
    for (bool Fill : {false, true}) {
      auto P =
          Fill ? C.mkMul({U, Odd, U, Odd, Odd, U, Odd}) : C.mkMul({U, Odd, U});
      auto Wrapped = Fill ? C.mkZExt(X, W) : C.mkSExt(X, W);
      auto Sign = C.mkSExt(C.mkExtract(M, 1, 1), 3);
      auto Small = Fill ? C.mkXor(C.mkZExt(X, 3), Sign) : C.mkSExt(X, 3);
      auto Goal = C.mkMul({C.mkConst(W, 3), P, C.mkAdd(A, C.mkSExt(Small, W))});
      for (auto K : {Exact, Higher}) {
        auto Packed = C.mkMul(C.mkConst(K), Wrapped);
        if (Fill)
          Packed = C.mkXor(C.mkSExt(M, W), Packed);
        auto B = C.mkSExt(C.mkExtract(Packed, Low, 3), W);
        auto E = C.mkAdd(C.mkMul({C.mkConst(W, 3), P, C.mkXor(A, B)}),
                         C.mkMul({C.mkConst(W, 6), P, C.mkAnd(B, A)}));
        MBAOptions O;
        O.VerifySamples = 0;
        O.MaxWork = 65536;
        auto R = simplifyMBADeep(C, E, O);
        ASSERT_LT(R.Work, O.MaxWork);
        ASSERT_LT(R.SizeAfter, R.SizeBefore);
        if (K == Exact)
          EXPECT_LE(R.SizeAfter, C.readabilityCost(Goal));
        bool Diff = false;
        for (unsigned I = 0; I < 256; ++I) {
          const llvm::APInt Values[] = {
              llvm::APInt(2, I & 3), llvm::APInt(2, (I >> 2) & 3),
              llvm::APInt(2, (I >> 4) & 3), llvm::APInt(2, I >> 6)};
          auto Val = C.eval(E, Values);
          ASSERT_EQ(C.eval(R.Expr, Values), Val);
          Diff |= Val != C.eval(Goal, Values);
        }
        EXPECT_EQ(Diff, K != Exact);
      }
    }
  }
}

TEST(SymMBAProductField, DoesNotSpendTheRemainingBudgetOnACancelledShiftTail) {
  for (unsigned W : {17u, 65u, 129u}) {
    SymContext C;
    auto Part = [&](const char *Name) {
      return C.mkExtract(C.mkVar(Name, W), 1, 2);
    };
    auto X = C.mkZExt(Part("x"), W), Y = C.mkSExt(Part("y"), W);
    auto Z = C.mkSExt(Part("z"), W), M = C.mkZExt(Part("m"), W);
    auto Count = C.mkAnd(C.mkAdd(C.mkMul(X, Y), M), C.mkConst(W, 63));
    auto Low = C.mkExtract(C.mkAdd(C.mkMul(X, M), Y), 0, W - 2);
    auto Tail = C.mkXor(C.mkZExt(Low, W), C.mkLShr(Z, Count));
    auto P = C.mkMul({M, Y, Z, M});
    auto A = C.mkNot(C.mkAnd(X, Y)), B = C.mkOr(C.mkNot(X), C.mkNot(Y));
    auto E = C.mkAdd({Tail, C.mkMul(P, A), C.mkNeg(C.mkMul(B, P))});
    MBAOptions O;
    O.VerifySamples = 0;
    O.MaxWork = 512;
    auto R = simplifyMBADeep(C, E, O);
    EXPECT_EQ(R.Expr, Tail);
    EXPECT_LT(R.Work, O.MaxWork);
  }
}

TEST(SymMBAProductField, DoesNotFlattenAnExposedProductInTheGateBuilder) {
  SymContext C;
  constexpr unsigned W = 65;
  llvm::SmallVector<SymRef, 16> Vars;
  for (unsigned I = 0; I < 512; ++I)
    Vars.push_back(C.mkVar("q" + std::to_string(I), W));
  auto S = C.mkMul(Vars);
  auto A = C.mkVar("a", W), B = C.mkVar("b", W);
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto P = C.mkMul({A, B, A});
  auto L = C.mkXor(X, Y), R = C.mkXor(C.mkNot(X), C.mkNot(Y));
  auto T = C.mkXor(C.mkAnd(A, B), C.mkOr(A, B));
  auto Join =
      C.mkAdd({C.mkMul({P, L, C.mkAdd(S, B)}), C.mkNeg(C.mkMul({P, R, B})), T});
  auto Borrow = C.mkAdd(
      C.mkMul(P, C.mkXor(S, X)),
      C.mkMul({P, C.mkConst(-llvm::APInt(W, 2)), C.mkAnd(S, C.mkNot(X))}));
  MBAOptions Opts;
  Opts.MaxTableBytes = 1024;
  for (auto E : {Join, Borrow}) {
    auto Start = C.numNodes();
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, E, Opts, Budget, Status);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E));
    EXPECT_LT(Budget.used(), 128u);
    // Even a discarded alternative must not copy the original
    // 512 occurrences into another product in the context.
    for (size_t I = Start; I < C.numNodes(); ++I)
      EXPECT_LT(C.numOperands(SymRef(static_cast<uint32_t>(I))), Vars.size());
  }
}

TEST(SymMBAProductField, SharesEquivalentGatesButNotTheirDifferentMultipliers) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3);
  auto A = C.mkVar("a", 3), B = C.mkVar("b", 3);
  auto U = C.mkOr(A, C.mkOne(3));
  auto L = C.mkXor(X, Y), R = C.mkXor(C.mkNot(X), C.mkNot(Y));
  auto Tail = C.mkXor(C.mkAnd(X, Y), C.mkOr(X, Y));
  auto P = C.mkMul({U, B, U, L});
  auto Q = C.mkMul({U, B, B, R});
  auto E = C.mkAdd({Tail, P, C.mkNeg(Q)});
  auto Goal = C.mkAdd(L, C.mkMul({U, B, L, C.mkSub(U, B)}));
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto Result = simplifyMBADeep(C, E, Opts);
  EXPECT_LT(Result.Work, Opts.MaxWork);
  EXPECT_LE(Result.SizeAfter, C.readabilityCost(Goal));
  SymEvalPlan Plan(C, Result.Expr);
  for (unsigned N = 0; N < 4096; ++N) {
    unsigned x = N & 7, y = (N >> 3) & 7, a = (N >> 6) & 7, b = N >> 9,
             u = a | 1;
    ASSERT_EQ(Plan.evalU64({x, y, a, b}),
              ((x ^ y) * (1 + u * b * (u - b))) & 7);
  }
}

TEST(SymMBAProductField, DistinguishesBorrowAndDisjointCoverCorrections) {
  for (unsigned W : {7u, 65u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto U = C.mkVar("u", W), V = C.mkVar("v", W);
    auto P = C.mkMul({U, U, V});
    auto L = C.mkXor(X, Y), R = C.mkAnd(X, C.mkNot(Y));
    auto K = C.mkConst(W, 5);
    auto Five = C.mkMul({K, P, L});
    auto Scaled = [&](SymRef T, int Scale) {
      return C.mkMul({P, T, C.mkConst(llvm::APInt(W, Scale, true))});
    };
    auto Check = [&](SymRef In, SymRef Goal) {
      detail::WorkBudget Budget(128);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
      EXPECT_EQ(Out, Goal);
      EXPECT_LT(Budget.used(), 128u);
      for (unsigned A = 0; A < 8; ++A)
        for (unsigned B = 0; B < 8; ++B) {
          const llvm::APInt Args[] = {llvm::APInt(W, A), llvm::APInt(W, B),
                                      llvm::APInt(W, 3), llvm::APInt(W, 7)};
          ASSERT_EQ(C.eval(In, Args), C.eval(Out, Args));
        }
    };
    auto Borrow = C.mkAdd(Five, Scaled(R, -10));
    auto Goal = C.mkMul({P, K, C.mkSub(Y, X)});
    Check(Borrow, Goal);
    auto Union = C.mkOr(X, Y), Both = C.mkAnd(X, Y);
    auto Clear = C.mkAnd(C.mkNot(X), Y);
    Check(C.mkAdd(Five, Scaled(Both, 6)),
          C.mkMul(P, C.mkAdd(C.mkMul(K, Union), Both)));
    Check(C.mkAdd(Five, Scaled(R, -6)),
          C.mkMul(P, C.mkSub(C.mkMul(K, Clear), R)));
    auto Near = -llvm::APInt(W, 10) ^ llvm::APInt::getSignMask(W);
    auto Wrong = C.mkAdd(Five, C.mkMul({P, C.mkConst(Near), R}));
    EXPECT_FALSE(detail::proveGateProductIdentity(C, Wrong, Goal, {}));
    const llvm::APInt Args[] = {llvm::APInt(W, 1), llvm::APInt(W, 0),
                                llvm::APInt(W, 3), llvm::APInt(W, 7)};
    EXPECT_NE(C.eval(Wrong, Args), C.eval(Goal, Args));
  }
}

TEST(SymMBAProductField, DoesNotExpandAnUnpricedTailAfterXorCancellation) {
  SymContext C;
  constexpr unsigned W = 65;
  llvm::SmallVector<SymRef, 16> Vars;
  for (unsigned I = 0; I < 512; ++I)
    Vars.push_back(C.mkVar("v" + std::to_string(I), W));
  auto S = C.mkAdd(Vars), Y = C.mkVar("y", W);
  auto X = C.mkXor(S, Y);
  auto T = C.mkXor(C.mkAnd(X, Y), C.mkOr(X, Y));
  auto P = C.mkMul({Vars[0], Vars[1], Vars[2], Vars[3]});
  auto E = C.mkAdd(P, T);
  MBAOptions O;
  O.MaxTableBytes = 128;
  detail::WorkBudget Budget(128);
  auto Status = detail::ProductFold::Partial;
  auto R = detail::foldProductSlices(C, E, O, Budget, Status);
  EXPECT_EQ(R, E);
  EXPECT_LT(Budget.used(), 128u);
}

TEST(SymMBAProductField, RetainsAncestorWorkAfterRefusingALowLimbMatch) {
  constexpr unsigned W = 65537;
  SymContext C;
  auto U = C.mkVar("u", W);
  auto V = C.mkVar("v", W);
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto L = C.mkXor(X, Y);
  auto R = C.mkXor(C.mkNot(X), C.mkNot(Y));
  auto A = C.mkVar("a", W), B = C.mkVar("b", W);
  auto K = C.mkConst(llvm::APInt::getOneBitSet(W, 64) | llvm::APInt(W, 1));
  auto T = C.mkAnd(K, C.mkMul(C.mkNot(A), B));
  auto P = C.mkMul({U, V, T});
  auto E = C.mkAdd(C.mkMul({P, C.mkConst(W, 5), L}),
                   C.mkMul({P, C.mkConst(-llvm::APInt(W, 4)), R}));
  auto Expected = C.mkMul(P, L);
  // The first limb of K looks like a projection. Scanning the
  // remaining limbs can leave just the reserved ancestor rebuild.
  for (size_t Cap = 120; Cap <= 144; ++Cap) {
    SCOPED_TRACE(Cap);
    detail::WorkBudget Budget(Cap);
    auto Status = detail::ProductFold::Partial;
    EXPECT_EQ(detail::foldProductSlices(C, E, {}, Budget, Status), Expected);
    EXPECT_LE(Budget.used(), Cap);
    EXPECT_FALSE(Budget.exhausted());
  }
}

TEST(SymMBAProductField, MatchesProportionalCarryAndUnionScalesAcrossLimbs) {
  for (unsigned W : {65u, 129u, 513u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto U = C.mkVar("u", W), V = C.mkVar("v", W);
    auto Odd = C.mkOr(V, C.mkOne(W));
    auto P = C.mkMul({U, Odd, Odd});
    const auto Top = llvm::APInt::getSignMask(W);
    const auto K = Top | llvm::APInt(W, 5);
    auto Parity = C.mkXor(X, Y);
    auto Both = C.mkAnd(X, Y);
    auto Sum = C.mkAdd(X, Y);
    auto Fold = [&](SymRef E) {
      detail::WorkBudget Budget(128);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, E, {}, Budget, Status);
      EXPECT_LT(Budget.used(), 128u);
      return Out;
    };
    auto R = C.mkXor(C.mkNot(X), C.mkNot(Y));
    auto Same = C.mkAdd(C.mkMul({P, C.mkConst(K), Parity}),
                        C.mkMul({P, C.mkConst(-llvm::APInt(W, 5)), R}));
    auto Remaining = C.mkMul({C.mkConst(Top), U, Parity});
    EXPECT_EQ(Fold(Same), Remaining);
    EXPECT_TRUE(detail::proveGateProductIdentity(C, Same, Remaining, {}));
    EXPECT_FALSE(detail::proveGateProductIdentity(
        C, Same, C.mkMul(C.mkConst(Top), Parity), {}));
    for (unsigned I = 0; I < 3; ++I) {
      auto Left = I == 0 ? Parity : C.mkOr(X, Y);
      auto H = I == 0 ? K + K : I == 1 ? K : -K;
      auto Input = [&](const llvm::APInt &Scale) {
        return C.mkAdd(C.mkMul({P, C.mkConst(K), Left}),
                       C.mkMul({P, C.mkConst(Scale), Both}));
      };
      auto Target = C.mkMul({P, C.mkConst(K), I == 2 ? Parity : Sum});
      auto E = Input(H), Other = Input(H ^ Top);
      EXPECT_EQ(Fold(E), Target);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, E, Target, {}));
      EXPECT_FALSE(detail::proveGateProductIdentity(C, Other, Target, {}));
      const llvm::APInt Args[] = {llvm::APInt(W, 3), llvm::APInt(W, 1),
                                  llvm::APInt(W, 3), llvm::APInt(W, 2)};
      EXPECT_NE(C.eval(Target, Args), C.eval(Other, Args));
      EXPECT_EQ(C.eval(Fold(Other), Args), C.eval(Other, Args));
    }
  }
}

TEST(SymMBAProductField, FactorsOnlySharedOccurrencesWhenTheOtherGateDiffers) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3);
  auto A = C.mkVar("a", 3), B = C.mkVar("b", 3);
  auto U = C.mkOr(C.mkAdd(X, A), C.mkOne(3));
  auto Count = C.mkAnd(C.mkAdd(A, C.mkMul(B, X)), C.mkOne(3));
  auto F = C.mkShl(X, Count);
  auto G = C.mkXor(C.mkAShr(Y, Count), C.mkAdd(A, C.mkMul(B, Y)));
  auto L = C.mkXor(F, G);
  auto H = C.mkConst(3, 6);
  auto R = C.mkAnd(F, C.mkNot(G));
  auto T = C.mkXor(C.mkAnd(X, Y), C.mkOr(X, Y));
  auto P = C.mkMul({U, U, B, L});
  auto Q = C.mkMul({H, U, B, B, R});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  for (bool Single : {false, true}) {
    auto E = Single ? C.mkAdd(P, T) : C.mkAdd({P, Q, T});
    auto Product =
        Single ? P
               : C.mkMul({U, B, C.mkAdd(C.mkMul(U, L), C.mkMul({H, B, R}))});
    auto Goal = C.mkAdd(C.mkXor(X, Y), Product);
    for (size_t Limit : {128u, 512u}) {
      Opts.MaxWork = Limit;
      auto Result = simplifyMBADeep(C, E, Opts);
      EXPECT_LT(Result.Work, Limit);
      EXPECT_LE(Result.SizeAfter, C.readabilityCost(Goal));
      SymEvalPlan Plan(C, Result.Expr);
      for (unsigned N = 0; N < 4096; ++N) {
        unsigned x = N & 7, y = (N >> 3) & 7, a = (N >> 6) & 7, b = N >> 9;
        unsigned shift = (a + b * x) & 1, u = (x + a) | 1;
        unsigned f = x << shift;
        unsigned g = ((y | ((y & 4) ? ~7u : 0u)) >> shift) ^ (a + b * y);
        unsigned value = (x ^ y) + u * u * b * (f ^ g);
        if (!Single)
          value += 6 * u * b * b * (f & ~g);
        ASSERT_EQ(Plan.evalU64({x, y, a, b}), value & 7);
      }
    }
  }
}

TEST(SymMBAProductField, ReopensAnIndependentTailAfterCompleteRowCancellation) {
  for (unsigned W : {7u, 129u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), A = C.mkVar("a", W),
         B = C.mkVar("b", W);
    auto L = C.mkXor(X, Y), R = C.mkXor(C.mkNot(X), C.mkNot(Y));
    auto P = C.mkMul({A, A, B});
    auto U = C.mkAnd(X, Y), V = C.mkOr(X, Y);
    auto T = C.mkXor(U, V);
    auto Offset = C.mkMul(A, C.mkAdd(U, V));
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = 65536;
    for (auto Tail : {T, Offset}) {
      auto E = C.mkAdd({Tail, C.mkMul(P, L), C.mkNeg(C.mkMul(P, R))});
      auto Result = simplifyMBADeep(C, E, Opts);
      EXPECT_EQ(Result.Expr, Tail == T ? L : C.mkMul(A, C.mkAdd(X, Y)));
      EXPECT_LT(Result.Work, Opts.MaxWork);
    }
  }
}

TEST(SymMBAProductField, ProjectsNestedLowMasksAtTheOuterBoundary) {
  constexpr unsigned W = 65;
  SymContext C;
  auto T = C.mkVar("v0", W);
  for (unsigned I = 1; I <= 5; ++I) {
    auto V = C.mkVar("v" + std::to_string(I), W);
    T = C.mkAnd(C.mkMul(T, V), C.mkOne(W));
  }
  auto B = C.mkVar("b", W), X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto L = C.mkXor(X, Y), R = C.mkXor(C.mkNot(X), C.mkNot(Y));
  auto N = C.mkNot(C.mkVar("a", W));
  auto P = C.mkMul({T, B, N});
  auto E = C.mkAdd(C.mkMul({P, C.mkConst(W, 5), L}),
                   C.mkMul({P, C.mkConst(-llvm::APInt(W, 4)), R}));
  detail::WorkBudget Budget(128);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldProductSlices(C, E, {}, Budget, Status);
  EXPECT_LT(Budget.used(), 128u);
  EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(C.mkMul(P, L)));
  const auto Projected = C.mkZExt(C.mkExtract(T, 0, 1), W);
  EXPECT_EQ(Out, C.mkMul({Projected, B, N, L}));
}

TEST(SymMBAProductField, RefinesSharedCountsWithoutDroppingAHighMaskBit) {
  constexpr unsigned W = 65;
  SymContext C;
  auto X = C.mkZExt(C.mkVar("x", 2), W), Y = C.mkSExt(C.mkVar("y", 2), W);
  auto M = C.mkZExt(C.mkVar("m", 2), W);
  auto Raw = C.mkAdd(M, C.mkMul(X, Y));
  auto Single = C.mkZExt(C.mkExtract(Raw, 0, 1), W);
  auto Unit = C.mkOne(W);
  auto Both = C.mkConst(llvm::APInt::getSignMask(W) | llvm::APInt(W, 1));
  auto Original = C.mkOr(Unit, C.mkAdd(X, C.mkMul(X, Y)));
  auto Short = C.mkOr(Unit, C.mkMul(X, C.mkAdd(Y, Unit)));
  auto Expression = [&](SymRef Count, SymRef Q, bool Expanded) {
    auto P = C.mkOr(Unit, C.mkLShr(Y, Count));
    auto A = C.mkAShr(C.mkAdd(X, Y), Count);
    auto B = C.mkShl(M, Count);
    auto Factors = C.mkMul({P, Q, P});
    if (!Expanded)
      return C.mkMul(Factors, C.mkAdd(A, B));
    return C.mkAdd(C.mkMul(Factors, C.mkXor(A, B)),
                   C.mkMul({Factors, C.mkConst(W, 2), C.mkAnd(A, B)}));
  };
  auto Expected = Expression(Single, Short, false);
  for (auto Mask : {Unit, Both}) {
    const bool High = Mask == Both;
    SCOPED_TRACE(High);
    auto Count = C.mkAnd(Mask, Raw);
    auto E = Expression(Count, Original, true);
    auto Bound = High ? Expression(Count, Short, false) : Expected;
    MBARewriteCache Cache(C);
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = 128;
    auto Fast = simplifyMBADeep(C, E, Opts, Cache);
    ASSERT_LT(Fast.SizeAfter, Fast.SizeBefore);
    EXPECT_LT(Fast.Work, Opts.MaxWork);
    Opts.MaxWork = 65536;
    auto Result = simplifyMBADeep(C, E, Opts, Cache);
    EXPECT_LT(Result.Work, Opts.MaxWork);
    EXPECT_LE(Result.SizeAfter, C.readabilityCost(Bound));
    EXPECT_EQ(Result.Expr, simplifyMBADeep(C, E, Opts).Expr);
    bool Witness = false;
    for (unsigned A = 0; A < 4; ++A)
      for (unsigned B = 0; B < 4; ++B)
        for (unsigned D = 0; D < 4; ++D) {
          const llvm::APInt Args[] = {llvm::APInt(2, A), llvm::APInt(2, B),
                                      llvm::APInt(2, D)};
          auto V = C.eval(E, Args);
          ASSERT_EQ(C.eval(Fast.Expr, Args), V);
          ASSERT_EQ(C.eval(Result.Expr, Args), V);
          ASSERT_EQ(C.eval(Bound, Args), V);
          Witness |= C.eval(Expected, Args) != V;
        }
    EXPECT_EQ(High, Witness);
  }
}

TEST(SymMBAProductField, DropsOnlyOddFactorsUnderAnExactSignWeight) {
  SymContext C;
  constexpr unsigned W = 129;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), N = C.mkVar("n", 5);
  auto L = C.mkXor(X, Y), R = C.mkXor(C.mkNot(X), C.mkNot(Y));
  auto A = C.mkZExt(C.mkOr(N, C.mkOne(5)), W);
  auto Odd = C.mkSExt(C.mkOr(N, C.mkConst(5, 3)), W);
  auto Open = C.mkSExt(C.mkOr(N, C.mkConst(5, 2)), W);
  const auto Top = llvm::APInt::getSignMask(W);
  const auto Near = Top | llvm::APInt::getOneBitSet(W, 64);
  for (auto B : {Odd, Open})
    for (const auto &D : {Top, Near}) {
      auto P = C.mkMul({A, B, A});
      auto In = C.mkAdd(C.mkMul({C.mkConst(W, 5), P, L}),
                        C.mkMul({C.mkConst(D - 5), P, R}));
      auto Dropped = C.mkMul(C.mkConst(D), L);
      const bool MayDrop = B == Odd && D == Top;
      ASSERT_EQ(detail::proveGateProductIdentity(C, In, Dropped, {}), MayDrop);
      detail::WorkBudget Budget(128);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
      ASSERT_TRUE(detail::proveGateProductIdentity(C, In, Out, {}));
      if (MayDrop)
        EXPECT_EQ(Out, Dropped);
      EXPECT_LT(Budget.used(), 128u);
      for (unsigned I = 0; I < 32; ++I) {
        const llvm::APInt Values[] = {llvm::APInt(W, 1), llvm::APInt(W, 0),
                                      llvm::APInt(5, I)};
        EXPECT_EQ(C.eval(Out, Values), C.eval(In, Values));
        if (!MayDrop && I == 16)
          EXPECT_NE(C.eval(In, Values), C.eval(Dropped, Values));
      }
    }
}

TEST(SymMBAProductField, ChecksTheWholeUnitOffsetAndTailOperator) {
  SymContext C;
  constexpr unsigned W = 129;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto P = C.mkMul({X, X, Y});
  auto L = C.mkMul(P, C.mkXor(X, Y));
  auto R = C.mkMul({C.mkOnes(W), P, C.mkXor(C.mkNot(X), C.mkNot(Y))});
  auto Unit = C.mkAdd({X, Y, C.mkOne(W)});
  auto Goal = C.mkMul(Z, C.mkSub(X, C.mkNot(Y)));
  auto Middle = llvm::APInt::getOneBitSet(W, 64);
  auto Changed = C.mkAdd({X, Y, C.mkConst(Middle | llvm::APInt(W, 1))});
  auto Original = C.mkMul(Z, Unit);
  const llvm::APInt Values[] = {llvm::APInt(W, 3), llvm::APInt(W, 5),
                                llvm::APInt(W, 15)};
  for (auto Tail : {Original, C.mkMul(Z, Changed), C.mkXor(Z, Unit)}) {
    auto In = C.mkAdd({L, R, Tail});
    EXPECT_EQ(detail::proveGateProductIdentity(C, In, Goal, {}),
              Tail == Original);
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
    EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Out, {}));
    EXPECT_EQ(C.eval(In, Values), C.eval(Out, Values));
    if (Tail != Original)
      EXPECT_NE(C.eval(Goal, Values), C.eval(Out, Values));
  }
  auto Wrong = C.mkAdd(X, C.mkMul(C.mkConst(~Middle), C.mkNot(Y)));
  auto Bad = C.mkMul(Z, Wrong);
  EXPECT_NE(C.eval(Original, Values), C.eval(Bad, Values));
  EXPECT_FALSE(
      detail::proveGateProductIdentity(C, C.mkAdd({L, R, Original}), Bad, {}));
}

TEST(SymMBAProductField, CertifiesDisjointTailsWithAndWithoutASurvivingRow) {
  SymContext C;
  constexpr unsigned W = 65;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto P = C.mkMul({X, X, Y}), L = C.mkMul(P, C.mkXor(X, Y));
  auto R = C.mkMul(P, C.mkXor(C.mkNot(X), C.mkNot(Y)));
  auto Goal = C.mkMul(Z, C.mkOr(X, Y));
  for (auto A : {X, Y})
    for (unsigned D : {0u, 1u}) {
      auto B = A == X ? Y : X;
      auto Input = [&](SymRef V) {
        auto Sum = C.mkAdd(A, C.mkAnd(C.mkNot(V), B));
        return C.mkAdd({C.mkMul(Z, Sum), C.mkMul(C.mkConst(W, 5), L),
                        C.mkMul(C.mkConst(llvm::APInt(W, D) - 5), R)});
      };
      auto Result = [&](SymRef Tail) { return D ? C.mkAdd(Tail, L) : Tail; };
      auto In = Input(A), Expected = Result(Goal);
      detail::WorkBudget Budget(128);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
      EXPECT_EQ(Out, Expected);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Expected, {}));
      EXPECT_FALSE(detail::proveGateProductIdentity(C, Input(Z), Expected, {}));
      for (auto Bad : {C.mkMul(X, C.mkOr(X, Y)), C.mkMul(Z, C.mkOr(A, Z)),
                       C.mkMul(Z, C.mkXor(X, Y))})
        EXPECT_FALSE(detail::proveGateProductIdentity(C, In, Result(Bad), {}));
    }
}

TEST(SymMBAProductField, PreservesTwoUnrelatedHighDegreeTails) {
  SymContext C;
  constexpr unsigned W = 65;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), P = C.mkVar("p", W);
  auto U = C.mkMul({X, X, X, Y}), V = C.mkMul({X, Y, Y, Y});
  auto L = C.mkMul(P, C.mkXor(X, Y));
  auto R = C.mkMul({C.mkOnes(W), P, C.mkXor(C.mkNot(X), C.mkNot(Y))});
  auto In = C.mkAdd({U, V, L, R});
  EXPECT_TRUE(detail::proveGateProductIdentity(C, In, C.mkAdd(U, V), {}));
  EXPECT_FALSE(detail::proveGateProductIdentity(C, In, C.mkAdd(U, Y), {}));
}

TEST(SymMBAProductField, JoinsRepeatedFactorsWithFullWidthGateScales) {
  for (unsigned W : {7u, 65u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto A = C.mkOr(C.mkAdd(X, Y), C.mkOne(W)), B = C.mkXor(Y, Z);
    auto P = C.mkMul({A, B, A}), Tail = C.mkMul(X, Z);
    auto Gate = C.mkXor({X, Y, Z});
    auto L = C.mkNot(Gate), Equal = C.mkXor({X, C.mkNot(Y), Z});
    const auto Top = llvm::APInt::getSignMask(W);
    const auto K = Top | llvm::APInt(W, 5);
    for (auto R : {Equal, Gate})
      for (const auto &D : {llvm::APInt(W, 0), llvm::APInt(W, 1), Top}) {
        const auto H = R == Equal ? D - K : K - D;
        auto In = C.mkAdd({Tail, C.mkMul({C.mkConst(K), P, L}),
                           C.mkMul({C.mkConst(H), P, R})});
        auto Fold = [&](size_t Work, size_t Bytes) {
          MBAOptions O;
          O.MaxTableBytes = Bytes;
          detail::WorkBudget Budget(Work);
          auto Status = detail::ProductFold::Partial;
          auto Result = detail::foldProductSlices(C, In, O, Budget, Status);
          EXPECT_LE(Budget.used(), Work);
          return Result;
        };
        EXPECT_EQ(Fold(1, MBAOptions{}.MaxTableBytes), In);
        EXPECT_EQ(Fold(128, 1), In);
        auto Out = Fold(128, MBAOptions{}.MaxTableBytes);
        EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(In));
        if (R == Equal && D.isZero())
          EXPECT_EQ(Out, Tail);
        const llvm::APInt Values[] = {llvm::APInt(W, 0), llvm::APInt(W, 1),
                                      llvm::APInt(W, 3), Top};
        for (auto U : Values)
          for (auto V : Values)
            for (auto T : Values) {
              auto Q = (U + V) | llvm::APInt(W, 1);
              auto Inner = D * ~(U ^ V ^ T);
              if (R == Gate)
                Inner -= H;
              auto Expected = U * T + Q * Q * (V ^ T) * Inner;
              ASSERT_EQ(C.eval(Out, {U, V, T}), Expected);
            }
      }
  }
}

TEST(SymMBAProductField, ReconstructsWeightedCarryAndUnionRows) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4), Z = C.mkVar("z", 4);
  auto A = C.mkNot(X), B = C.mkXor(Y, Z);
  auto P = C.mkOr(C.mkAdd(X, Y), C.mkOne(4));
  auto Q = C.mkOr(C.mkAdd(Z, Y), C.mkOne(4));
  auto Common = C.mkMul({P, Q, P, Q, P, Q});
  for (unsigned H : {2u, 1u, 15u})
    for (unsigned K : {1u, 9u}) {
      SCOPED_TRACE(H);
      SCOPED_TRACE(K);
      auto L = H == 2 ? C.mkXor(A, B) : C.mkOr(A, B);
      auto In = C.mkAdd(C.mkMul({C.mkConst(4, K), Common, L}),
                        C.mkMul({C.mkConst(4, H), Common, C.mkAnd(A, B)}));
      detail::WorkBudget Budget(128);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
      ASSERT_LT(C.readabilityCost(Out), C.readabilityCost(In));
      EXPECT_LT(Budget.used(), 128u);
      SymEvalPlan Plan(C, Out);
      for (uint64_t U = 0; U < 16; ++U)
        for (uint64_t V = 0; V < 16; ++V)
          for (uint64_t T = 0; T < 16; ++T) {
            auto F = U ^ 15, G = V ^ T;
            auto Factor = ((U + V) | 1) * ((T + V) | 1);
            auto Residual = (K - 1) * (H == 2 ? F ^ G : F | G);
            auto Word = (H == 15 ? F ^ G : F + G) + Residual;
            ASSERT_EQ(Plan.evalU64({U, V, T}),
                      (Factor * Factor * Factor * Word) & 15);
          }
    }
}

TEST(SymMBAProductField, DistinguishesCarryLimbsAndFactorMultiplicity) {
  SymContext C;
  constexpr unsigned W = 65;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto P = C.mkMul({X, X, Y}), Q = C.mkMul({X, Y, Y});
  auto L = C.mkMul(P, C.mkXor(X, Y)), R = C.mkAnd(X, Y);
  const auto High = llvm::APInt::getSignMask(W);
  auto AlmostTwo = C.mkConst(High | llvm::APInt(W, 2));
  auto Wrong = C.mkMul(P, C.mkAdd(X, Y));
  const llvm::APInt Values[] = {llvm::APInt(W, 3), llvm::APInt(W, 1)};
  for (auto Term :
       {C.mkMul({AlmostTwo, P, R}), C.mkMul({C.mkConst(W, 2), Q, R})}) {
    auto In = C.mkAdd(L, Term);
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
    ASSERT_NE(C.eval(In, Values), C.eval(Wrong, Values));
    EXPECT_EQ(C.eval(In, Values), C.eval(Out, Values));
  }
}

TEST(SymMBAProductField, TopBitProjectionAccountsForTheOuterGateStorage) {
  SymContext C;
  auto P = C.mkVar("p", 8), X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto Odd = C.mkOr(P, C.mkOne(8));
  auto A = C.mkMul(C.mkConst(8, 2), X);
  auto B = C.mkMul(C.mkConst(8, 2), Y);
  auto L = C.mkMul(Odd, C.mkXor(A, B));
  auto R = C.mkMul(Odd, C.mkXor(C.mkNot(A), C.mkNot(B)));
  auto In = C.mkAdd(L, C.mkMul(C.mkConst(8, 127), R));
  auto Fold = [&](size_t Slots) {
    MBAOptions O;
    O.MaxWork = 128;
    O.MaxTableBytes = Slots * sizeof(SymRef);
    detail::WorkBudget Budget(O.MaxWork);
    auto Status = detail::ProductFold::Partial;
    auto V = detail::foldProductSlices(C, In, O, Budget, Status);
    return std::make_pair(V, Budget.used());
  };
  // The outer column uses 36 slots and a second gate needs 12 more.
  auto Almost = Fold(47);
  for (size_t K = 36; K < 47; ++K)
    EXPECT_EQ(Fold(K), Almost) << K;
  auto Funded = Fold(48);
  EXPECT_TRUE(C.isConstZero(Funded.first));
  EXPECT_FALSE(C.isConstZero(Almost.first));
  EXPECT_EQ(Funded.second, Almost.second + 12);
}

TEST(SymMBAProductField, TopDigitObservesParityRatherThanFullScales) {
  SymContext C;
  auto P = C.mkVar("p", 8), X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto Odd = C.mkOr(P, C.mkOne(8));
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 128;
  for (auto Y1 : {X, Y})
    for (unsigned K : {1u, 2u, 3u}) {
      auto A = C.mkMul(C.mkConst(8, K), X);
      auto B = C.mkMul(C.mkConst(8, K == 1 ? 3 : K), Y1);
      auto L = C.mkMul(Odd, C.mkXor(A, B));
      auto R = C.mkMul(Odd, C.mkXor(C.mkNot(A), C.mkNot(B)));
      auto In = C.mkAdd(L, C.mkMul(C.mkConst(8, 127), R));
      auto Result = simplifyMBADeep(C, In, O);
      SCOPED_TRACE(C.toString(In));
      if (K == 2 || X == Y1)
        EXPECT_TRUE(C.isConstZero(Result.Expr));
      SymEvalPlan Plan(C, Result.Expr);
      for (unsigned I = 0; I < 256; ++I)
        for (unsigned J = 0; J < 4; ++J) {
          auto H = Y1 == X ? I : J;
          ASSERT_EQ(Plan.evalU64({I ^ J, I, J}), (128u * K * (I ^ H)) & 255);
        }
    }
}

TEST(SymMBAProductField, ParityLeavesAnIndependentDisjointTail) {
  SymContext C;
  auto P = C.mkVar("p", 8), A = C.mkVar("a", 8), B = C.mkVar("b", 8);
  auto T = C.mkVar("t", 8), X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto F =
      C.mkXor(C.mkAdd(A, C.mkMul(T, X)), C.mkAdd(B, C.mkMul(T, C.mkNot(X))));
  auto Left = C.mkMul({C.mkConst(8, 131), P, F});
  auto Right = C.mkMul({C.mkConst(8, 3), P, C.mkNot(F)});
  auto Short = C.mkMul(
      P, C.mkAdd(C.mkConst(8, 253),
                 C.mkMul(C.mkConst(8, 128), C.mkAdd(T, C.mkXor(A, B)))));
  for (auto U : {X, C.mkZExt(C.mkExtract(X, 2, 3), 8)}) {
    auto H = C.mkXor(X, Y);
    auto Tail = C.mkMul(H, C.mkAdd(U, C.mkAnd(C.mkNot(U), Y)));
    auto Goal = C.mkAdd(Short, C.mkMul(H, C.mkOr(U, Y)));
    auto In = C.mkAdd({Left, Right, Tail});
    MBAOptions O;
    O.MaxWork = 128;
    O.VerifySamples = 0;
    auto Result = simplifyMBADeep(C, In, O);
    EXPECT_LE(Result.SizeAfter, C.readabilityCost(Goal));
    EXPECT_LE(Result.Work, O.MaxWork);
    SymEvalPlan Plan(C, Result.Expr), Expected(C, Goal), Before(C, In);
    for (unsigned I = 0; I < 256; ++I)
      for (unsigned J : {0u, 1u, 3u, 128u, 255u}) {
        const uint64_t Values[] = {I, I ^ J, J, I + J, I, J};
        EXPECT_EQ(Before.evalU64(Values), Expected.evalU64(Values));
        ASSERT_EQ(Plan.evalU64(Values), Expected.evalU64(Values));
      }
  }
}

TEST(SymMBAProductField, AbsorbsAUnitShiftWeightButPreservesOverwideCounts) {
  auto Check = [](unsigned W, unsigned DataMask, unsigned CountMask,
                  bool Inverse, bool Change) {
    SCOPED_TRACE(W);
    SCOPED_TRACE(DataMask);
    SCOPED_TRACE(CountMask);
    const auto M = (1u << W) - 1;
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto V = C.mkAnd(X, C.mkConst(W, DataMask));
    auto K = C.mkAnd(Y, C.mkConst(W, CountMask));
    auto F = Inverse ? C.mkNot(C.mkAnd(C.mkNot(V), K)) : C.mkOr(V, C.mkNot(K));
    auto E = C.mkAdd(Z, C.mkMul(F, C.mkLShr(V, K)));
    auto Try = [&](size_t Work, size_t Bytes) {
      MBAOptions O;
      O.MaxTableBytes = Bytes;
      detail::WorkBudget Budget(Work);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, E, O, Budget, Status);
      EXPECT_LE(Budget.used(), Work);
      if (Out != E)
        EXPECT_GT(Budget.used(), 0u);
      return Out;
    };
    EXPECT_EQ(Try(1, 4096), E);
    EXPECT_EQ(Try(128, 1), E);
    auto Out = Try(128, 4096);
    if (Change)
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E));
    SymEvalPlan Plan(C, Out);
    for (unsigned A = 0; A <= M; ++A)
      for (unsigned B = 0; B <= M; ++B) {
        const unsigned V = A & DataMask, N = B & CountMask;
        const unsigned Tail = (A ^ B) & M;
        const unsigned Logical = N >= W ? 0 : V >> N;
        const unsigned Expected = (Tail + Logical * (V | ~N)) & M;
        ASSERT_EQ(Plan.evalU64({A, B, Tail}), Expected);
      }
  };
  Check(2, 3, 3, false, true);
  Check(2, 3, 3, true, true);
  Check(3, 7, 1, false, true);
  Check(5, 31, 9, false, true);
  Check(5, 3, 31, false, true);
  Check(6, 63, 8, false, true);
  // For X=4,Y=2 the product is -3, not -1. A nonzero bit of
  // the high part of the count is still an in-range shift.
  Check(3, 7, 3, false, false);
  Check(5, 31, 5, false, false);
}

TEST(SymMBAProductField, KeepsTheUpperLimbOfAUnitShiftWeight) {
  SymContext C;
  constexpr unsigned W = 65;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  const auto High = llvm::APInt::getSignMask(W);
  const auto One = llvm::APInt(W, 1);
  auto K = C.mkAnd(Y, C.mkConst(High | One));
  auto E = C.mkAdd(Y, C.mkMul(C.mkOr(X, C.mkNot(K)), C.mkLShr(X, K)));
  detail::WorkBudget Budget(128);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldProductSlices(C, E, {}, Budget, Status);
  EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(E));
  for (auto A : {High, High | One})
    for (auto B : {llvm::APInt(W, 0), One, High, High | One}) {
      auto Expected = B;
      if (!B.isNegative())
        Expected += A.lshr(B.isZero() ? 0 : 1) * (A | ~B);
      EXPECT_EQ(C.eval(Out, {A, B}), Expected);
    }
}

TEST(SymMBAProductField, PreservesTheIndependentSignOfTheOtherProduct) {
  for (bool Signed : {false, true}) {
    SymContext C;
    auto X = C.mkVar("x", 2), Y = C.mkVar("y", 2);
    auto S = Signed ? C.mkAShr(C.mkNot(X), Y) : C.mkLShr(C.mkNot(X), Y);
    auto E = C.mkAdd(C.mkMul(S, C.mkOr(C.mkAdd(X, Y), C.mkOne(2))),
                     C.mkMul(C.mkLShr(X, Y), C.mkOr(X, C.mkNot(Y))));
    MBAOptions O;
    O.MaxWork = 128;
    O.VerifySamples = 0;
    auto R = simplifyMBADeep(C, E, O);
    EXPECT_LT(R.Work, O.MaxWork);
    EXPECT_LT(R.SizeAfter, R.SizeBefore);
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned A = 0; A < 4; ++A)
      for (unsigned B = 0; B < 4; ++B) {
        unsigned Inverted = A ^ 3;
        unsigned Left = Signed && (Inverted & 2) ? 3 - (A >> B) : Inverted >> B;
        unsigned Expected = Left * ((A + B) | 1) + (A >> B) * (A | ~B);
        ASSERT_EQ(Plan.evalU64({A, B}), Expected & 3u);
      }
  }
}

TEST(SymMBAProductField, ReopensMixedScalarSumsAfterCollapsingEqualColumns) {
  SymContext C;
  auto P = C.mkVar("p", 8), A = C.mkVar("a", 8), B = C.mkVar("b", 8);
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto H = C.mkXor(X, Y);
  auto Tail = C.mkMul(C.mkAdd(X, C.mkAnd(C.mkNot(X), Y)), H);
  auto Short = C.mkMul(C.mkOr(X, Y), H);
  auto L = C.mkNot(C.mkOr(A, B));
  auto R = C.mkAnd(C.mkNot(A), C.mkNot(B));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  for (size_t Cap : {128u, 512u, 65536u}) {
    Opts.MaxWork = Cap;
    auto In = C.mkAdd({C.mkMul(P, L), C.mkNeg(C.mkMul(P, R)), Tail});
    auto Result = simplifyMBADeep(C, In, Opts);
    SCOPED_TRACE(Cap);
    EXPECT_LE(Result.Work, Cap);
    EXPECT_EQ(Result.Expr, Short);
  }
  auto Odd = C.mkOr(P, C.mkOne(8));
  auto In =
      C.mkAdd({C.mkMul(Odd, L), C.mkMul({C.mkConst(8, 127), Odd, R}), Tail});
  auto Bound = C.mkAdd(Short, C.mkMul(C.mkConst(8, 128), L));
  EXPECT_LE(simplifyMBADeep(C, In, Opts).SizeAfter, C.readabilityCost(Bound));
}

TEST(SymMBAProductField, UnitGateCoefficientsPreserveAllFactorsOfTheSurvivor) {
  SymContext C;
  auto P = C.mkVar("p", 4), X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto A = C.mkVar("a", 4), B = C.mkVar("b", 4);
  auto Offset = C.mkAdd({C.mkOne(4), A, B});
  auto Z = C.mkVar("z", 4);
  auto Tail = C.mkMul({C.mkConst(4, 3), Offset, Z});
  auto In = C.mkAdd({C.mkMul(P, C.mkNot(C.mkOr(X, Y))),
                     C.mkMul(P, C.mkAnd(C.mkNot(X), C.mkNot(Y))), Tail});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  detail::WorkBudget Budget(128);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldProductSlices(C, In, Opts, Budget, Status);
  ASSERT_LT(C.readabilityCost(Out), C.readabilityCost(In));
  SymEvalPlan Plan(C, Out);
  for (unsigned V = 0; V < 16; ++V)
    for (unsigned I = 0; I < 16; ++I)
      for (unsigned J = 0; J < 16; ++J) {
        unsigned Expected = 2 * ~(I | J) + 3 * (1 + I + J) * V;
        ASSERT_EQ(Plan.evalU64({1, I, J, I, J, V}), Expected & 15u);
      }
}

TEST(SymMBAProductField, InteriorFieldsCannotUnpackAnUnpricedCoefficient) {
  SymContext C;
  auto W = C.mkVar("w", 8);
  auto S = C.mkLShr(W, C.mkOne(8));
  auto V = C.mkZExt(C.mkExtract(W, 1, 3), 8);
  auto M = C.mkAnd(S, C.mkConst(8, 7));
  llvm::SmallVector<SymRef> Vars;
  for (unsigned I = 0; I < 256; ++I)
    Vars.push_back(C.mkVar("u" + std::to_string(I), 8));
  auto Check = [&](SymRef X, SymRef Y) {
    auto In = C.mkAdd(C.mkMul(X, V), C.mkMul(Y, M));
    MBAOptions Opts;
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto First = C.numNodes();
    auto Out = detail::foldProductSlices(C, In, Opts, Budget, Status);
    // Other projections can still improve the two products. None
    // may copy the whole coefficient into a fresh AND or product.
    for (size_t I = First; I < C.numNodes(); ++I)
      EXPECT_LT(C.numOperands(SymRef(I)), Vars.size());
    EXPECT_LE(Budget.used(), 128u);
    llvm::SmallVector<uint64_t> Values(C.numVars(), 3);
    for (unsigned I : {0u, 2u, 7u, 14u, 255u}) {
      Values.front() = I;
      EXPECT_EQ(C.evalU64(In, Values), C.evalU64(Out, Values));
    }
    return Out;
  };
  for (auto Whole : {C.mkAdd(Vars), C.mkMul(Vars)}) {
    auto Out = Check(C.mkAnd(Whole, C.mkConst(8, 0x55)),
                     C.mkAnd(Whole, C.mkConst(8, 0xaa)));
    // Re-interning an old sum would hide its traversal from numNodes.
    EXPECT_NE(Out, C.mkMul(Whole, V));
  }
  auto Repeated = C.mkLShr(C.mkAnd(Vars), C.mkOne(8));
  Check(Repeated, Repeated);
}

TEST(SymMBAProductField, RecoversTheLiveColumnWhenAUnitScaleDisappears) {
  for (unsigned W : {2u, 3u, 5u, 7u, 64u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    const uint64_t Top = uint64_t{1} << (W - 1);
    const uint64_t Mask = Top | (Top - 1);
    auto T = C.mkAdd(X, Y);
    auto O = C.mkOr(C.mkConst(W, 1), T);
    auto A = C.mkNot(C.mkOr(X, Y));
    auto B = C.mkAnd(C.mkNot(X), C.mkNot(Y));
    auto Tail = C.mkMul(T, C.mkXor(X, Y));
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    for (auto P : {O, T}) {
      for (auto K : {Top - 1, Top + 1, Mask}) {
        auto In =
            C.mkAdd({Tail, C.mkMul(P, A), C.mkMul({C.mkConst(W, K), P, B})});
        auto R = simplifyMBADeep(C, In, Opts);
        SCOPED_TRACE(C.toString(In));
        EXPECT_LE(R.Work, Opts.MaxWork);
        if (K == Top - 1) {
          EXPECT_LT(R.Work, Opts.MaxWork);
          EXPECT_LT(R.SizeAfter, R.SizeBefore);
          if (P == O)
            EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkAdd(
                                       Tail, C.mkMul(C.mkConst(W, Top), A))));
        }
        SymEvalPlan Plan(C, R.Expr);
        const auto Last = std::min<uint64_t>(Mask, 127);
        for (uint64_t I = 0; I <= Last; ++I)
          for (uint64_t J = 0; J <= Last; ++J) {
            const auto U = I | ((W == 64 && (I & 1)) ? Top : 0);
            const auto V = J;
            const auto Word = (U + V) | uint64_t(P == O);
            const auto Expected = (U + V) * (U ^ V) + (K + 1) * Word * ~(U | V);
            ASSERT_EQ(Plan.evalU64({U, V}), Expected & Mask);
          }
      }
    }
  }
}

TEST(SymMBAProductField, RetainsEveryOverlappingBitOfAProductCover) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3);
  auto A = C.mkAnd(X, Y);
  auto P = C.mkOr(C.mkAdd(X, Y), C.mkOne(3));
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 128;
  for (unsigned M = 0; M < 7; ++M) {
    SCOPED_TRACE(M);
    auto Mask = C.mkConst(3, M);
    auto B = C.mkAnd(X, C.mkOr(C.mkNot(Y), Mask));
    auto E = C.mkAdd(C.mkMul(A, P), C.mkMul(P, B));
    auto R = simplifyMBADeep(C, E, O);
    EXPECT_LT(R.Work, O.MaxWork);
    EXPECT_LT(R.SizeAfter, R.SizeBefore);
    EXPECT_EQ(R.Expr, C.mkMul(P, C.mkAdd(X, C.mkAnd(A, Mask))));
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned U = 0; U < 8; ++U)
      for (unsigned V = 0; V < 8; ++V)
        ASSERT_EQ(Plan.evalU64({U, V}),
                  (((U + V) | 1u) * ((U & V) + (U & (~V | M)))) & 7u);
  }
}

TEST(SymMBAProductField, ProjectsOnlyBooleanFactorsOfATwoBitProduct) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3);
  auto K = [&](unsigned A) { return C.mkConst(3, A); };
  auto Z = C.mkXor(X, Y);
  auto Tail = C.mkMul({C.mkAnd(X, K(2)), C.mkLShr(Y, K(1)), C.mkAShr(Z, K(1))});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  auto Check = [&](unsigned Scale, unsigned M, unsigned N, bool Add,
                   unsigned Weight, bool Reduce) {
    auto Link = Add ? C.mkAdd(X, Y) : Z;
    auto P = C.mkMul({K(Scale), C.mkAnd(X, K(M)), Y, C.mkAnd(Link, K(N))});
    auto Input = C.mkAdd(P, C.mkMul(K(Weight), Tail));
    SCOPED_TRACE(C.toString(Input));
    for (unsigned Work : {128u, 10000u}) {
      Opts.MaxWork = Work;
      auto R = simplifyMBADeep(C, Input, Opts);
      EXPECT_LE(R.Work, Work);
      if (Reduce) {
        EXPECT_LT(R.SizeAfter, R.SizeBefore);
        EXPECT_LT(R.Work, Work);
      }
      SymEvalPlan Plan(C, R.Expr);
      for (unsigned A = 0; A < 8; ++A)
        for (unsigned B = 0; B < 8; ++B) {
          const unsigned V = A ^ B;
          const unsigned H = (V >> 1) | (V & 4);
          const unsigned L = (Add ? A + B : V) & N;
          const unsigned Expected =
              Scale * (A & M) * B * L + Weight * (A & 2) * (B >> 1) * H;
          ASSERT_EQ(Plan.evalU64({A, B}), Expected & 7);
        }
    }
  };
  // With one gate, the two links select opposite signed products.
  Check(6, 5, 7, false, 1, true);
  Check(6, 5, 7, true, 1, true);
  Check(2, 5, 5, true, 1, true);
  // Bit one is no longer masked, or a third product bit is visible.
  // Keep a narrow companion so the pair projection still runs.
  Check(6, 3, 7, false, 1, false);
  Check(3, 5, 5, true, 2, false);
  Check(3, 5, 7, false, 2, false);
}

// A wide operand list distinguishes inspecting its parent from
// opening the list in a builder, even on an abandoned candidate.
static llvm::SmallVector<SymRef, 32> manyInputs(SymContext &C) {
  llvm::SmallVector<SymRef, 32> Inputs;
  for (unsigned I = 0; I < 32; ++I)
    Inputs.push_back(C.mkVar("p" + std::to_string(I), 8));
  return Inputs;
}

static void checkRepeatedProjection(SymContext &C, SymRef Input,
                                    size_t LowWork) {
  auto Run = [&](size_t Work, size_t Bytes) {
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxTableBytes = Bytes;
    detail::WorkBudget Budget(Work);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
    EXPECT_LE(Budget.used(), Work);
    return Out;
  };
  const auto First = C.numNodes();
  auto Low = Run(LowWork, 320), Tight = Run(128, 64);
  // Neither rejected projection may open all inputs, even speculatively.
  for (size_t I = First; I < C.numNodes(); ++I)
    EXPECT_LT(C.numOperands(SymRef(I)), C.numVars());
  auto Full = Run(128, 320);
  EXPECT_LT(C.readabilityCost(Full), C.readabilityCost(Input));
  SymEvalPlan Before(C, Input);
  llvm::SmallVector<uint64_t, 32> Values(C.numVars(), 255);
  for (auto R : {Low, Tight, Full}) {
    SymEvalPlan After(C, R);
    for (unsigned X = 0; X < 256; ++X) {
      Values.back() = X;
      ASSERT_EQ(After.evalU64(Values), Before.evalU64(Values));
    }
  }
}

TEST(SymMBAProductField, RepeatedVariableSliceKeepsItsBitOffset) {
  SymContext C;
  auto X = C.mkVar("x", 7);
  auto K = [&](unsigned N) { return C.mkConst(5, N); };
  auto L = C.mkExtract(X, 0, 5);
  auto Other = C.mkMul(L, C.mkAnd(L, K(3)));
  auto Input = [&](SymRef Word) {
    auto D = C.mkExtract(Word, 2, 5);
    return C.mkAdd({K(1), Other, C.mkMul({K(8), D, D})});
  };
  auto Direct = Input(X);
  auto Sum = Input(C.mkAdd(X, C.mkConst(7, 1)));
  auto Fold = [&](SymRef E, size_t Work) {
    detail::WorkBudget Budget(Work);
    auto Status = detail::ProductFold::Partial;
    auto R = detail::foldProductSlices(C, E, {}, Budget, Status);
    EXPECT_LE(Budget.used(), Work);
    return R;
  };

  // Two units cover the pair of factors, not a projection through
  // the addition. Carries into bit two are observable in the latter.
  const auto First = C.numNodes();
  EXPECT_EQ(Fold(Direct, 1), Direct);
  EXPECT_EQ(Fold(Sum, 2), Sum);
  EXPECT_EQ(C.numNodes(), First);
  auto A = Fold(Direct, 2), B = Fold(Sum, 6);
  EXPECT_LT(C.readabilityCost(A), C.readabilityCost(Direct));
  EXPECT_LT(C.readabilityCost(B), C.readabilityCost(Sum));

  // Modulo 32, 8*D*D sees only the parity of D, not that of X.
  SymEvalPlan Variable(C, A), Addition(C, B);
  for (unsigned I = 0; I < 128; ++I) {
    const unsigned Base = 1 + I * (I & 3);
    ASSERT_EQ(Variable.evalU64({I}), (Base + 8 * ((I >> 2) & 1)) & 31);
    ASSERT_EQ(Addition.evalU64({I}), (Base + 8 * (((I + 1) >> 2) & 1)) & 31);
  }
}

TEST(SymMBAProductField, JoinsWeightedGatesOnlyOnMatchingWordColumns) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3), Z = C.mkVar("z", 3);
  auto U = C.mkAdd(X, Z), F = C.mkAdd(Y, Z);
  auto Parity = C.mkXor(U, Y);
  auto Check = [&](SymRef Input, SymRef Expected, auto Value,
                   bool Local = false) {
    SCOPED_TRACE(C.toString(Input));
    auto Run = [&](size_t Work, size_t Bytes) {
      MBAOptions Opts;
      Opts.VerifySamples = 0;
      Opts.MaxTableBytes = Bytes;
      detail::WorkBudget Budget(Work);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
      EXPECT_LE(Budget.used(), Work);
      EXPECT_EQ(Status, Local && Out != Input ? detail::ProductFold::Local
                                              : detail::ProductFold::Partial);
      if (Out != Input)
        EXPECT_GT(Budget.used(), 0u);
      return Out;
    };
    EXPECT_EQ(Run(1, 4096), Input);
    EXPECT_EQ(Run(128, 1), Input);
    auto Out = Run(128, 4096);
    EXPECT_EQ(Out, Expected ? Expected : Input);
    if (Expected)
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Input));
    SymEvalPlan Plan(C, Out);
    for (unsigned A = 0; A < 8; ++A)
      for (unsigned B = 0; B < 8; ++B)
        for (unsigned D = 0; D < 8; ++D)
          ASSERT_EQ(Plan.evalU64({A, B, D}), Value(A, B, D) & 7u);
  };
  // The carry must come from exactly the same two words as the parity.
  auto Sum = [&](SymRef Bit) {
    auto Carry = C.mkMul({C.mkConst(3, 2), F, C.mkAnd(U, Bit)});
    return C.mkAdd(C.mkMul(F, Parity), Carry);
  };
  Check(
      Sum(Y), C.mkMul(F, C.mkAdd(U, Y)),
      [](unsigned A, unsigned B, unsigned D) { return (B + D) * (A + D + B); });
  Check(Sum(Z), {}, [](unsigned A, unsigned B, unsigned D) {
    return (B + D) * (((A + D) ^ B) + 2 * ((A + D) & D));
  });
  // Moving a complement across XOR preserves every column. Dropping
  // it does not. In either case the unrelated product must survive.
  auto Tail = C.mkMul(X, Z);
  auto Diff = [&](SymRef Gate) {
    auto Left = C.mkMul(F, C.mkXor(U, C.mkNot(Y)));
    return C.mkAdd({Tail, Left, C.mkNeg(C.mkMul(F, Gate))});
  };
  Check(Diff(C.mkNot(Parity)), Tail,
        [](unsigned A, unsigned, unsigned D) { return A * D; });
  auto Live = C.mkMul(F, C.mkNot(C.mkMul(C.mkConst(3, 2), Parity)));
  Check(
      Diff(Parity), C.mkAdd(Tail, Live),
      [](unsigned A, unsigned B, unsigned D) {
        return A * D + (B + D) * (((A + D) ^ ~B) - ((A + D) ^ B));
      },
      true);
}

TEST(SymMBAProductField, GateJoinDoesNotOpenAnUnrelatedProduct) {
  SymContext C;
  auto Values = manyInputs(C);
  auto X = Values[0], Y = Values[1], F = Values[2];
  auto Scaled = C.mkMul(C.mkConst(8, 3), C.mkMul(Values));
  auto U = C.mkAdd(X, Scaled);
  auto Sum = C.mkAdd(C.mkMul(F, C.mkXor(U, Y)),
                     C.mkMul({C.mkConst(8, 2), F, C.mkAnd(U, Y)}));
  auto Diff =
      C.mkAdd({Scaled, C.mkMul(X, Y), C.mkMul(F, C.mkXor(X, C.mkNot(Y))),
               C.mkNeg(C.mkMul(F, C.mkNot(C.mkXor(X, Y))))});
  for (auto Root : {Sum, Diff}) {
    auto Status = detail::ProductFold::Partial;
    detail::WorkBudget Budget(64);
    auto Start = C.numNodes();
    EXPECT_EQ(detail::foldProductSlices(C, Root, {}, Budget, Status), Root);
    EXPECT_EQ(C.numNodes(), Start);
  }
}

TEST(SymMBAProductField, RepeatedSquareReservesTheLowBitProjection) {
  SymContext C;
  auto K = [&](unsigned N) { return C.mkConst(8, N); };
  auto P = manyInputs(C);
  auto X = C.mkAnd(P);
  // Two unrelated digits admit the local factor pass. The list of
  // factors of 64*X*X is small, but extracting bit zero opens X.
  auto A = C.mkMul(C.mkAnd(P[0], K(3)), P[1]);
  auto B = C.mkMul(C.mkAnd(P[2], K(7)), P[3]);
  checkRepeatedProjection(C, C.mkAdd({K(1), A, B, C.mkMul({K(64), X, X})}), 2);
}

TEST(SymMBAProductField, RepeatedShiftReservesTheRestoredMask) {
  SymContext C;
  auto K = [&](unsigned N) { return C.mkConst(8, N); };
  auto P = manyInputs(C);
  auto S = C.mkLShr(C.mkAnd(P), K(7));
  auto A = C.mkMul(C.mkAnd(P[0], K(3)), P[1]);
  // Deduplicating S exposes 128*S, which masks the full conjunction.
  checkRepeatedProjection(C, C.mkAdd(A, C.mkMul({K(128), S, S})), 10);
}

TEST(SymMBAProductField, SharesOnlyComplementaryViewsOfTheSameWord) {
  for (unsigned W : {8u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto S = C.mkVar("s", W), T = C.mkVar("t", W);
    auto U = C.mkVar("u", W), V = C.mkVar("v", W);
    auto G =
        C.mkXor(C.mkLShr(U, C.mkOne(W)), C.mkSExt(C.mkExtract(V, 1, W - 2), W));
    auto A = C.mkAnd(G, S), B = C.mkAnd(G, C.mkNot(S));
    auto L = C.mkOr(G, T), H = C.mkOr(G, C.mkNot(T));
    auto Sum = [&](SymRef P, SymRef Q) {
      return C.mkAdd(C.mkMul(X, P), C.mkMul(Y, Q));
    };
    auto Fold = [&](SymRef E, size_t Work = 128, size_t Bytes = 4096) {
      MBAOptions Opts;
      Opts.VerifySamples = 0;
      Opts.MaxTableBytes = Bytes;
      detail::WorkBudget Budget(Work);
      auto Status = detail::ProductFold::Partial;
      auto R = detail::foldProductSlices(C, E, Opts, Budget, Status);
      EXPECT_LE(Budget.used(), Work);
      return R;
    };
    auto Want = C.mkMul(G, C.mkAdd(X, Y));
    for (auto E : {Sum(C.mkOr(A, B), G), Sum(C.mkXor(A, B), C.mkAnd(L, H))}) {
      ASSERT_NE(E, Want);
      EXPECT_EQ(Fold(E, 1), E);
      EXPECT_EQ(Fold(E, 128, 1), E);
      EXPECT_EQ(Fold(E), Want);
      EXPECT_EQ(Fold(E, 512), Want);
    }

    // X=1, Y=S=0 exposes the second arm. Set G's sign via the narrow
    // slice so that a missing top bit is observable even above limb zero.
    llvm::APInt Zero(W, 0), One(W, 1), Top = llvm::APInt::getSignMask(W);
    auto Read = [&](SymRef E) {
      return C.eval(E, {One, Zero, Zero, One, Zero, Top.lshr(1)});
    };
    auto Near = C.mkAnd(G, C.mkXor(C.mkNot(S), C.mkConst(Top)));
    auto Other = C.mkAnd(U, C.mkNot(S));
    // OR arms overlap on G: their XOR reads ~G, not G.
    for (auto P : {C.mkOr(A, Near), C.mkOr(A, Other), C.mkXor(L, H)}) {
      auto E = Sum(P, G);
      ASSERT_NE(Read(E), Read(Want));
      EXPECT_EQ(Read(Fold(E)), Read(E));
    }
  }
}

TEST(SymMBAProductField, SharedWordLeavesReducibleCoordinatesOpen) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto S = C.mkVar("s", 8), G = C.mkVar("g", 8);
  auto Split = [&](SymRef W) {
    return C.mkOr(C.mkAnd(S, W), C.mkAnd(C.mkNot(S), W));
  };
  auto Check = [&](SymRef W, SymRef A, SymRef B, SymRef Want) {
    const auto E = C.mkAdd(C.mkMul(Split(W), A), C.mkMul(W, B));
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto Joined = detail::foldProductSlices(C, E, Opts, Budget, Status);
    ASSERT_NE(Joined, E);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
    auto Reduced = simplifyMBADeep(C, E, Opts);
    EXPECT_LE(C.readabilityCost(Reduced.Expr), C.readabilityCost(Want))
        << C.toString(Reduced.Expr);
    SymEvalPlan Output(C, Reduced.Expr), Target(C, Want);
    for (unsigned I = 0; I < 256; ++I) {
      llvm::SmallVector<uint64_t> Values{I, 255 - I, I ^ 85, 3 * I % 256};
      ASSERT_EQ(Output.evalU64(Values), Target.evalU64(Values));
    }
  };
  Check(C.mkLShr(G, G), X, Y, C.mkZero(8));
  Check(G, C.mkAnd(X, Y), C.mkOr(X, Y), C.mkMul(G, C.mkAdd(X, Y)));
  Check(G, C.mkXor(X, C.mkOne(8)), C.mkXor(X, C.mkConst(8, 254)),
        C.mkMul(G, C.mkConst(8, 255)));
}

TEST(SymMBAProductField, RetainsTheDisagreementOfToggledSelectors) {
  for (unsigned W : {8u, 129u, 65536u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), G = C.mkXor(X, Y);
    auto S = C.mkVar("s", W), T = C.mkVar("t", W);
    auto U = C.mkVar("u", W), V = C.mkVar("v", W);
    auto Sum = [&](SymRef A, SymRef B) {
      return C.mkAdd(C.mkMul(A, U), C.mkMul(B, V));
    };
    auto Fold = [&](SymRef In, bool Full = true) {
      MBAOptions Opts;
      Opts.VerifySamples = 0;
      detail::WorkBudget Work(Full ? 128 : 4);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, Opts, Work, Status);
      EXPECT_LE(Work.used(), Full ? 128u : 4u);
      return Out;
    };
    auto P = C.mkMul(C.mkConst(llvm::APInt::getSignMask(W)), S);
    for (auto A : {P, S}) {
      for (bool Inverse : {false, true}) {
        auto D = Inverse ? C.mkNot(T) : T;
        auto Q = C.mkXor(A, T);
        if (Inverse)
          Q = C.mkNot(Q);
        auto L = C.mkAnd(G, A), R = C.mkAnd(G, Q);
        auto Verify = [&](SymRef Split, SymRef Reduced) {
          for (bool Swap : {false, true}) {
            auto Input = Swap ? Sum(G, Split) : Sum(Split, G);
            auto Want = Swap ? Sum(G, Reduced) : Sum(Reduced, G);
            ASSERT_NE(Want, Input);
            EXPECT_EQ(Fold(Input, false), Input);
            EXPECT_EQ(Fold(Input), Want);
            // The most significant column must survive across the
            // width boundary, including when only one copy is live.
            auto Top = llvm::APInt::getSignMask(W);
            llvm::APInt Zero(W, 0), One(W, 1);
            for (unsigned I = 0; I < 8; ++I) {
              std::array<llvm::APInt, 6> Values{I & 1 ? Top : Zero,
                                                Zero,
                                                I & 2 ? (A == S ? Top : One)
                                                      : Zero,
                                                I & 4 ? Top : Zero,
                                                Swap ? Zero : One,
                                                Swap ? One : Zero};
              EXPECT_EQ(C.eval(Want, Values), C.eval(Input, Values));
            }
          }
        };
        Verify(C.mkOr(L, R), C.mkAnd(G, C.mkOr(A, D)));
        Verify(C.mkXor(L, R), C.mkAnd(G, D));
        Verify(C.mkAnd(C.mkOr(G, A), C.mkOr(G, Q)),
               C.mkOr(G, C.mkAnd(A, C.mkNot(D))));
      }
    }
    // Splitting the whole disturbed word is still an exact match.
    auto H = C.mkOr(C.mkAnd(X, S), C.mkAnd(X, C.mkXor(S, T)));
    auto Split = C.mkOr(C.mkAnd(H, Y), C.mkAnd(H, C.mkNot(Y)));
    EXPECT_EQ(Fold(Sum(H, Split)), C.mkMul(H, C.mkAdd(U, V)));

    // A disagreement that is itself an XOR input can be absorbed.
    // Keep that inner reduction open to the rest of the optimizer.
    auto R = C.mkXor(C.mkAnd(G, S), C.mkAnd(G, C.mkNot(C.mkXor(S, X))));
    auto E = Sum(G, R);
    detail::WorkBudget Work(128);
    auto Status = detail::ProductFold::Partial;
    EXPECT_NE(detail::foldProductSlices(C, E, {}, Work, Status), E);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
  }
}

TEST(SymMBAProductField, IneligibleSelectorDoesNotHideTheOtherAxis) {
  SymContext C;
  constexpr unsigned W = 65;
  auto Toggle = [&](SymRef Word, SymRef S, SymRef T) {
    return C.mkOr(C.mkAnd(Word, S), C.mkAnd(Word, C.mkXor(S, T)));
  };
  auto G = C.mkVar("g", W), S = C.mkVar("s", W), T = C.mkVar("t", W);
  auto First = Toggle(G, S, T);
  auto H = C.mkXor(C.mkVar("x", W), C.mkVar("y", W));
  auto U = C.mkVar("u", W), V = C.mkVar("v", W);
  auto Sum = [&](SymRef B) {
    return C.mkAdd(C.mkMul(First, H), C.mkMul(G, B));
  };
  auto Input = Sum(Toggle(H, U, V));
  auto Want = Sum(C.mkAnd(H, C.mkOr(U, V)));
  auto Status = detail::ProductFold::Partial;
  detail::WorkBudget Work(128);
  ASSERT_NE(Input, Want);
  EXPECT_EQ(detail::foldProductSlices(C, Input, {}, Work, Status), Want);
}

TEST(SymMBAProductField, MergingNarrowGatesReservesTheExposedShift) {
  SymContext C;
  auto K = [&](unsigned N) { return C.mkConst(8, N); };
  auto Inputs = manyInputs(C);
  auto Word = C.mkAnd(Inputs);
  auto Gate = [&](const char *Name, unsigned M) {
    return C.mkAnd(K(M), C.mkOr(C.mkVar(Name, 8), K(1)));
  };
  auto U = Gate("u", 5), V = Gate("v", 9);
  auto Shift = C.mkLShr(Word, K(6));
  auto Row = C.mkMul({K(64), U, V, Shift});
  auto Other = C.mkMul(C.mkAnd(C.mkVar("b", 8), K(3)), C.mkVar("c", 8));
  auto Input = C.mkAdd(Row, Other);
  const auto First = C.numNodes();
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxTableBytes = 64;
  detail::WorkBudget Budget(25);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
  // The two odd gates AND to one. This exposes 64*(Word>>6), whose
  // replacement mask would copy the entire operand list.
  for (size_t I = First; I < C.numNodes(); ++I)
    EXPECT_LT(C.numOperands(SymRef(I)), Inputs.size());
  EXPECT_LE(Budget.used(), 25u);
  Opts.MaxTableBytes = 288;
  detail::WorkBudget Enough(128);
  auto FullStatus = detail::ProductFold::Partial;
  auto Folded = detail::foldProductSlices(C, Input, Opts, Enough, FullStatus);
  EXPECT_EQ(Folded, C.mkAdd(C.mkAnd(Word, K(192)), Other));
  EXPECT_LT(Enough.used(), 128u);
  SymEvalPlan A(C, Input), B(C, Out);
  llvm::SmallVector<uint64_t, 40> Values(C.numVars(), 255);
  for (unsigned I = 0; I < 256; ++I) {
    Values[0] = I;
    ASSERT_EQ(A.evalU64(Values), B.evalU64(Values));
  }
}

TEST(SymMBAProductField, CombinesForcedBitsAndScalesAtTheSurvivingPrecision) {
  SymContext C;
  constexpr unsigned W = 5;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto U = C.mkMul(K(8), X), V = C.mkMul(K(29), Y);
  // Bit four of the second mask and of the multiple cannot
  // survive the even outer scale.
  auto B = C.mkAnd(C.mkMul(Y, K(13)), K(8));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // B supplies three zeros: after the scale just bit zero of A is
  // needed. With a live sign copy it would be incorrect to use X.
  for (unsigned Mask : {24u, 17u, 15u, 3u}) {
    auto A = C.mkAnd(C.mkAShr(U, K(3)), K(29));
    auto Input = C.mkMul({K(22), A, C.mkAnd(V, K(Mask))});
    auto R = simplifyMBADeep(C, Input, Opts);
    SCOPED_TRACE(C.toString(Input));
    EXPECT_LE(R.Work, Opts.MaxWork);
    if (Mask == 24) {
      EXPECT_EQ(R.Expr, C.mkMul({K(22), X, B}));
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Opts.MaxWork);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned I = 0; I < 32; ++I)
      for (unsigned J = 0; J < 32; ++J) {
        const unsigned Signed = (I & 1) - (I & 2);
        ASSERT_EQ(Plan.evalU64({I, J}),
                  (22 * (Signed & 29) * (29 * J & Mask)) & 31);
      }
  }
}

TEST(SymMBAProductField, CarriesIntoShiftedFieldsAndLiteralGatesStayLive) {
  constexpr unsigned W = 6;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Product = C.mkMul(K(49), Y);
  auto Forced = C.mkAnd(C.mkXor(K(25), Product), K(4));
  auto Input = C.mkMul({K(58), X, Forced});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, Input, Opts);
  EXPECT_EQ(R.Expr, C.mkMul({K(58), X, C.mkAnd(K(4), Y)}));
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  EXPECT_LT(R.Work, Opts.MaxWork);

  // A low offset below the cut can still carry into the kept bit.
  for (unsigned D : {0u, 1u, 7u, 8u, 63u}) {
    auto Sum = C.mkAdd(K(D), Product);
    auto Shift = C.mkLShr(Sum, K(2));
    for (unsigned N : {1u, 4u, 31u}) {
      auto Gate = C.mkOr(C.mkXor(K(21), Shift), K(N));
      auto P = C.mkMul({K(6), X, C.mkAnd(Gate, K(27))});
      auto S = simplifyMBADeep(C, P, Opts);
      EXPECT_LE(S.Work, Opts.MaxWork);
      SymEvalPlan Plan(C, S.Expr);
      for (unsigned I = 0; I < 64; ++I)
        for (unsigned J = 0; J < 64; ++J) {
          const unsigned Digit = ((49 * J + D) & 63) >> 2;
          const unsigned Field = ((Digit ^ 21) | N) & 27;
          ASSERT_EQ(Plan.evalU64({I, J}), (6 * I * Field) & 63);
        }
    }
  }

  for (bool ShortWork : {false, true}) {
    Opts.MaxTableBytes = ShortWork ? 4096 : 3 * sizeof(SymRef);
    detail::WorkBudget Budget(ShortWork ? 1 : 128);
    auto Status = detail::ProductFold::Partial;
    EXPECT_EQ(detail::foldProductSlices(C, Input, Opts, Budget, Status), Input);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
  }
}

TEST(SymMBAProductField, ReassemblesOneSourceBitInsideTheNarrowProduct) {
  constexpr unsigned W = 3;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto Narrow = C.mkExtract(C.mkMul(K(6), Y), 0, 2);
  auto Fill = C.mkSExt(C.mkAShr(Narrow, C.mkConst(2, 1)), W);
  auto Root = C.mkMul({K(6), C.mkAnd(K(6), Fill), C.mkOr(X, K(1))});
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_EQ(R.Expr, C.mkMul(K(4), Y));
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  EXPECT_LT(R.Work, Opts.MaxWork);

  // The observable coefficient of Y is -1 through bit one. A unit
  // coefficient is still positive when only one product bit remains.
  auto Odd = C.mkAShr(C.mkNeg(Y), K(1));
  auto P = C.mkMul({K(6), C.mkAnd(K(1), Odd), C.mkXor(X, Y)});
  auto Q = C.mkMul({K(2), C.mkAnd(K(2), C.mkAShr(C.mkMul(K(3), X), K(1))), Y});
  auto A = simplifyMBADeep(C, P, Opts);
  auto B = simplifyMBADeep(C, Q, Opts);
  EXPECT_LT(A.SizeAfter, 10u);
  EXPECT_EQ(B.Expr, C.mkMul(Y, C.mkAnd(K(4), C.mkMul(K(3), X))));
  EXPECT_LT(A.Work, Opts.MaxWork);
  EXPECT_LT(B.Work, Opts.MaxWork);
  SymEvalPlan Sign(C, R.Expr), Low(C, A.Expr), High(C, B.Expr);
  for (unsigned I = 0; I < 8; ++I)
    for (unsigned J = 0; J < 8; ++J) {
      ASSERT_EQ(Sign.evalU64({I, J}), 4 * (J & 1));
      ASSERT_EQ(Low.evalU64({I, J}), (6 * ((-J >> 1) & 1) * (I ^ J)) & 7);
      ASSERT_EQ(High.evalU64({I, J}), (3 * I & 4) * (J & 1));
    }
}

TEST(SymMBAProductField, ClippedSignCopiesDoNotEraseCarriesOrForcedBits) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // At X=1 the low add carries into bit two. Saturation must use
  // bit two of this sum, even across a second, much wider shift.
  auto U = C.mkAdd(C.mkMul(K(3), X), K(1));
  for (unsigned Start : {0u, 1u}) {
    auto Short = C.mkExtract(U, Start, 3);
    for (unsigned P : {0u, 1u, 2u}) {
      auto Inner = C.mkAShr(Short, C.mkConst(3, P));
      for (unsigned T : {0u, 1u, 4u, 31u}) {
        auto A = C.mkAShr(C.mkSExt(Inner, W), K(T));
        for (unsigned F : {0u, 1u, 5u, 9u}) {
          auto Root = C.mkMul({K(2), Y, C.mkXor(K(F), C.mkAnd(A, K(5)))});
          auto R = simplifyMBADeep(C, Root, Opts);
          EXPECT_LE(R.Work, Opts.MaxWork);
          if (!Start && P + T >= 2 && !F)
            EXPECT_LT(R.SizeAfter, R.SizeBefore);
          SymEvalPlan Plan(C, R.Expr);
          for (unsigned I = 0; I < 32; ++I)
            for (unsigned J = 0; J < 32; ++J) {
              unsigned V = ((3 * I + 1) >> Start) & 7;
              unsigned Shift = std::min(2u, T + P);
              const unsigned Signed = (V & 3) - (V & 4);
              const unsigned Field = ((Signed >> Shift) & 5) ^ F;
              ASSERT_EQ(Plan.evalU64({I, J}), (2 * J * Field) & 31);
            }
        }
      }
    }
  }
}

TEST(SymMBAProductField, AllCopiesContributeAtTheNativeWordBoundary) {
  SymContext C;
  auto X = C.mkVar("x", 64), Y = C.mkVar("y", 64);
  auto K = [&](uint64_t N) { return C.mkConst(64, N); };
  const auto Mask = (uint64_t(1) << 62) | 1;
  auto High = C.mkAShr(C.mkExtract(X, 0, 63), C.mkConst(63, 62));
  auto Fill = C.mkAShr(C.mkSExt(High, 64), K(64));
  auto Root = C.mkMul({K(2), Y, C.mkAnd(Fill, K(Mask))});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.SizeAfter, R.SizeBefore);
  EXPECT_LT(R.Work, Opts.MaxWork);
  SymEvalPlan Plan(C, R.Expr);
  for (unsigned I = 0; I < 64; ++I)
    for (uint64_t J : {uint64_t(1), uint64_t(2), ~uint64_t(0)}) {
      uint64_t V = uint64_t(1) << I;
      ASSERT_EQ(Plan.evalU64({V, J}), I == 62 ? 2 * Mask * J : 0);
    }
}

TEST(SymMBAProductField, ReassemblesPackedFieldsAtTheirOwnOffsets) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto Check = [&](unsigned P, unsigned Q, unsigned K, bool Signed,
                   bool Shorter) {
    auto D = C.mkXor(C.mkExtract(X, P, 2), C.mkExtract(Y, Q, 2));
    auto V = Signed ? C.mkSExt(D, 4) : C.mkZExt(D, 4);
    auto Input = C.mkMul({C.mkConst(4, K), V, X});
    SCOPED_TRACE(C.toString(Input));
    detail::WorkBudget Budget(Opts.MaxWork);
    auto Status = detail::ProductFold::Partial;
    auto R = detail::foldProductSlices(C, Input, Opts, Budget, Status);
    EXPECT_LT(Budget.used(), Opts.MaxWork);
    if (Shorter)
      EXPECT_LT(C.readabilityCost(R), C.readabilityCost(Input));
    SymEvalPlan Plan(C, R);
    for (unsigned A = 0; A != 16; ++A)
      for (unsigned B = 0; B != 16; ++B) {
        unsigned Field = ((A >> P) ^ (B >> Q)) & 3;
        if (Signed && (Field & 2))
          Field |= 12;
        ASSERT_EQ(Plan.evalU64({A, B}), (K * A * Field) & 15);
      }
  };
  Check(1, 1, 2, false, true); // Restore the interior field, not its suffix.
  Check(1, 1, 2, true, true);  // The sign is bit two, not the whole-word sign.
  Check(2, 2, 2, true, true);  // Here an arithmetic shift suffices.
  Check(1, 0, 2, false, true);
  Check(2, 1, 2, false, true);
  Check(1, 2, 2, true, false);  // An unsigned mask would lose sign fill.
  Check(2, 1, 6, false, false); // A relative shift cannot erase the odd unit.
}

TEST(SymMBAProductField, SharesDisplacedWeightWithoutSharingThePeerMask) {
  constexpr unsigned W = 6;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Low = C.mkMul({K(27), C.mkAnd(X, K(3)), C.mkAnd(Y, K(17))});
  auto Peer = C.mkAnd(Y, K(5));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // 27 << 2 is 44 mod 64; 20 is its negative. The two masks
  // disagree at live bit 2, so no common peer can replace both of them.
  for (bool Arithmetic : {false, true}) {
    auto H = Arithmetic ? C.mkAShr(X, K(2)) : C.mkLShr(X, K(2));
    for (unsigned Q : {44u, 20u, 60u, 45u, 12u}) {
      SCOPED_TRACE(Arithmetic);
      SCOPED_TRACE(Q);
      auto Root = C.mkAdd(Low, C.mkMul({K(Q), H, Peer}));
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_LE(R.Work, Opts.MaxWork);
      if (Q == 44 || Q == 20 || Q == 60) {
        EXPECT_LT(R.SizeAfter, R.SizeBefore);
        EXPECT_LT(R.Work, Opts.MaxWork);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      }
      SymEvalPlan Plan(C, R.Expr);
      for (unsigned A = 0; A < 64; ++A)
        for (unsigned B = 0; B < 64; ++B) {
          const unsigned D = A >> 2;
          const unsigned Digit = Arithmetic ? (D & 7) - (D & 8) : D;
          const unsigned Want = 27 * (A & 3) * (B & 17) + Q * Digit * (B & 5);
          ASSERT_EQ(Plan.evalU64({A, B}), Want & 63);
        }
    }
  }

  // No scratch beyond the two input and two output term slots.
  auto Root = C.mkAdd(Low, C.mkMul({K(44), C.mkLShr(X, K(2)), Peer}));
  Opts.MaxTableBytes = 4 * sizeof(SymRef);
  detail::WorkBudget Budget(Opts.MaxWork);
  auto Status = detail::ProductFold::Partial;
  EXPECT_EQ(detail::foldProductSlices(C, Root, Opts, Budget, Status), Root);
  EXPECT_EQ(Status, detail::ProductFold::Partial);
  EXPECT_LE(Budget.used(), Opts.MaxWork);
}

TEST(SymMBAProductField, DisplacedWeightCountsOnlyGuaranteedPeerZeros) {
  constexpr unsigned W = 6;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Low = C.mkMul({K(27), C.mkAnd(X, K(3)), C.mkAnd(Y, K(17))});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // With an even peer, 12 and 44 agree here and the three-bit sign
  // fill is dead. Restoring one low peer bit or removing one payload
  // bit makes the fill observable. A single signed bit reverses polarity.
  for (unsigned N : {3u, 2u, 1u}) {
    auto Digit = C.mkSExt(C.mkExtract(X, 2, N), W);
    const unsigned Q = N == 1 ? 20 : 12;
    for (unsigned M : {10u, 11u}) {
      SCOPED_TRACE(N);
      SCOPED_TRACE(M);
      auto Root = C.mkAdd(Low, C.mkMul({K(Q), Digit, C.mkAnd(Y, K(M))}));
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_LE(R.Work, Opts.MaxWork);
      if ((N == 3 && M == 10) || (N == 1 && M == 11)) {
        EXPECT_LT(R.SizeAfter, R.SizeBefore);
        EXPECT_LT(R.Work, Opts.MaxWork);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      }
      SymEvalPlan Plan(C, R.Expr);
      const unsigned Sign = 1u << (N - 1);
      for (unsigned A = 0; A < 64; ++A)
        for (unsigned B = 0; B < 64; ++B) {
          const unsigned D = A >> 2;
          const unsigned S = (D & (Sign - 1)) - (D & Sign);
          const unsigned Want = 27 * (A & 3) * (B & 17) + Q * S * (B & M);
          ASSERT_EQ(Plan.evalU64({A, B}), Want & 63);
        }
    }
  }
}

TEST(SymMBAProductField, ClipsSignedDigitsWithoutDroppingObservedSignCopies) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  auto L = C.mkMul({K(5), C.mkAnd(X, K(1)), C.mkAnd(Y, K(19))});
  for (unsigned N : {1u, 2u}) {
    auto D = C.mkSExt(C.mkExtract(X, 1, N), W);
    for (unsigned Mask : {7u, 19u}) {
      auto H = C.mkMul({K(3), C.mkAnd(D, K(Mask)), C.mkAnd(Y, K(17))});
      auto Input = C.mkAdd(L, H);
      SymEvalPlan Before(C, Input);
      // Two bits 10 represent -2; keeping three bits must give 110.
      if (N == 2 && Mask == 7)
        ASSERT_EQ(Before.evalU64({4, 1}), 18u);
      for (size_t Work : {1u, 128u, 10000u}) {
        MBAOptions Opts;
        Opts.VerifySamples = 0;
        Opts.MaxWork = Work;
        detail::WorkBudget Budget(Work);
        auto Status = detail::ProductFold::Partial;
        auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
        EXPECT_LE(Budget.used(), Work);
        if (Out == Input)
          EXPECT_EQ(Status, detail::ProductFold::Partial);
        // Arbitrary masks of a single signed bit may be absorbed in Q.
        // A sparse mask on two payload bits must retain its selected fill.
        if (Work >= 128 && (N == 1 || Mask == 7))
          EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Input));
        SymEvalPlan After(C, Out);
        for (unsigned I = 0; I < 32; ++I)
          for (unsigned J = 0; J < 32; ++J)
            ASSERT_EQ(After.evalU64({I, J}), Before.evalU64({I, J}))
                << C.toString(Input) << " -> " << C.toString(Out);
      }
    }
  }
}

TEST(SymMBAProductField, SharedPeerKeepsItsSignBeyondTheVisiblePrefix) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  auto Peer = C.mkSExt(C.mkExtract(Y, 0, 2), W);
  auto L = C.mkMul({K(5), C.mkAnd(X, K(3)), Peer});
  for (unsigned P : {2u, 3u}) {
    // At P=3, the second product observes only the low two bits of Y.
    // At P=2, replacing Y by Peer changes the result for X=4, Y=2.
    auto H = C.mkMul(C.mkAnd(X, K(1u << P)), C.mkAnd(Y, K(7)));
    auto Input = C.mkAdd(L, H);
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = 128;
    detail::WorkBudget Budget(Opts.MaxWork);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
    EXPECT_LE(Budget.used(), Opts.MaxWork);
    if (Out == Input)
      EXPECT_EQ(Status, detail::ProductFold::Partial);
    SymEvalPlan Before(C, Input), After(C, Out);
    if (P == 2) {
      ASSERT_EQ(After.evalU64({4, 2}), 8u);
    } else {
      // The second term sees only the two low bits of Peer and
      // the two weights agree on bit three: (5 - 1) * 8 = 0 mod 32.
      auto Expected = C.mkMul({K(5), Peer, C.mkAnd(X, K(11))});
      EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
    }
    for (unsigned I = 0; I < 32; ++I)
      for (unsigned J = 0; J < 32; ++J)
        ASSERT_EQ(After.evalU64({I, J}), Before.evalU64({I, J}));
  }
}

TEST(SymMBAProductField, JoiningProductDigitsBoundsTheExposedShift) {
  SymContext C;
  auto K = [&](unsigned N) { return C.mkConst(8, N); };
  auto Inputs = manyInputs(C);
  auto Shift = C.mkLShr(C.mkAnd(Inputs), K(6));
  auto X = C.mkOr(K(3), C.mkVar("u", 8));
  auto Sum = C.mkAdd(X, C.mkMul(K(3), C.mkAnd(X, K(254))));
  auto Input = C.mkMul({K(64), Sum, C.mkAnd(Shift, K(3))});
  const auto First = C.numNodes();
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxTableBytes = 96;
  detail::WorkBudget Budget(14);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
  // Removing the redundant mask exposes a digit sum whose scaled value
  // is 64. Rebuilding 64 * Shift would copy the entire source AND.
  EXPECT_NE(Out, Input);
  for (size_t I = First; I < C.numNodes(); ++I)
    EXPECT_LT(C.numOperands(SymRef(I)), Inputs.size());
  EXPECT_LE(Budget.used(), 14u);
  SymEvalPlan A(C, Input), B(C, Out);
  llvm::SmallVector<uint64_t, 40> Values(C.numVars(), 255);
  for (unsigned I = 0; I < 256; ++I) {
    Values[0] = I;
    Values.back() = 255 - I;
    ASSERT_EQ(A.evalU64(Values), B.evalU64(Values));
  }
}

TEST(SymMBAProductField, KeepAllWeightsAndSignsWhenRestoringShiftedDigits) {
  // At W=2, AShr and LShr of the same sign position have
  // opposite weights. At W=3 the residual coefficient wraps.
  for (unsigned W : {2u, 3u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto K = [&](unsigned V) { return C.mkConst(W, V); };
    auto Q = C.mkLShr(X, K(1));
    auto T = W == 2 ? C.mkMul(Y, C.mkAdd(C.mkAShr(X, K(1)), Q))
                    : C.mkMul({K(6), Y,
                               C.mkAdd(C.mkMul(K(3), C.mkAnd(X, K(1))),
                                       C.mkMul(K(3), Q))});
    detail::WorkBudget Budget(128);
    auto Out = detail::product::finishProduct(C, T, Budget, 4096);
    EXPECT_LT(Budget.used(), 128u);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(T));
    SymEvalPlan Plan(C, Out);
    for (unsigned I = 0; I < (1u << W); ++I)
      for (unsigned J = 0; J < (1u << W); ++J) {
        unsigned Expected = W == 2 ? 0 : 2 * J * ((I & 1) + (I >> 1));
        ASSERT_EQ(Plan.evalU64({I, J}), Expected & 7);
      }
  }
}

TEST(SymMBAProductField, ResidualMaskPreservesTheSignedDigitAndItsPadding) {
  constexpr unsigned W = 4;
  struct Row {
    bool Aligned;
    unsigned P, N, K, M, Q, R, MaxNodes;
  };
  constexpr Row Rows[] = {
      // Signed low bit, with the upper digit already in its word position.
      {true, 1, 3, 7, 7, 1, 3, 15},
      // Signed upper bit vs a signed upper field starting at bit one.
      {false, 3, 1, 7, 7, 4, 9, 17},
      {false, 1, 3, 3, 15, 7, 7, 13},
      // One missing bit in each case. Completing X would add 8 at (8,1).
      {false, 2, 1, 7, 7, 4, 9, 0},
      {false, 1, 2, 3, 15, 7, 7, 0},
  };
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (auto [Aligned, P, N, K, M, Q, R, MaxNodes] : Rows) {
    SCOPED_TRACE(Aligned);
    SCOPED_TRACE(P);
    SCOPED_TRACE(N);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Lit = [&](unsigned V) { return C.mkConst(W, V); };
    const unsigned Prefix = (1u << P) - 1;
    auto Lo =
        Aligned ? C.mkSExt(C.mkExtract(X, 0, 1), W) : C.mkAnd(X, Lit(Prefix));
    auto Hi = Aligned ? C.mkAnd(X, Lit(15 ^ Prefix))
                      : C.mkSExt(C.mkExtract(X, P, N), W);
    auto Low = C.mkMul({Lit(K), Lo, C.mkAnd(Y, Lit(M))});
    auto High = C.mkMul({Lit(Q), Hi, C.mkAnd(Y, Lit(R))});
    auto Out = simplifyMBADeep(C, C.mkAdd(Low, High), Opts);
    EXPECT_LE(Out.Work, Opts.MaxWork);
    if (MaxNodes) {
      EXPECT_LT(Out.Work, Opts.MaxWork);
      EXPECT_LT(Out.SizeAfter, Out.SizeBefore);
      EXPECT_LE(Out.SizeAfter, MaxNodes);
      EXPECT_EQ(Out.Evidence, MBAEvidence::Derivation);
    }
    SymEvalPlan Plan(C, Out.Expr);
    const unsigned Sign = 1u << (N - 1);
    for (unsigned A = 0; A < 16; ++A)
      for (unsigned B = 0; B < 16; ++B) {
        const unsigned L = Aligned ? 0u - (A & 1) : A & Prefix;
        const unsigned D = A >> P;
        const unsigned H = Aligned ? D << P : (D & (Sign - 1)) - (D & Sign);
        const unsigned Want = K * L * (B & M) + Q * H * (B & R);
        ASSERT_EQ(Plan.evalU64({A, B}), Want & 15);
      }
  }
}

TEST(SymMBAProductField, AddsTheVisibleBiasAfterClippingSignCopies) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto High = C.mkMul(K(16), X);
  auto Odd = C.mkOr(Y, K(1));
  for (bool Fill : {false, true}) {
    auto Word = Fill ? C.mkAShr(High, K(4)) : High;
    for (unsigned Bias : {14u, 15u}) {
      // Only two bits reach the product. With a sign fill and bias 15,
      // adding the two low ones carries into the last visible column.
      auto A = C.mkAdd(C.mkAnd(Word, K(27)), K(Bias));
      auto R = simplifyMBADeep(C, C.mkMul({K(24), A, Odd}), Opts);
      EXPECT_LE(R.Work, Opts.MaxWork);
      if (!Fill && Bias == 14) {
        EXPECT_EQ(R.Expr, K(16));
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
        EXPECT_LT(R.Work, Opts.MaxWork);
      }
      SymEvalPlan Plan(C, R.Expr);
      for (unsigned I = 0; I < 32; ++I)
        for (unsigned J = 0; J < 32; ++J) {
          unsigned V = Fill ? 0u - (I & 1) : 16 * I;
          ASSERT_EQ(Plan.evalU64({I, J}),
                    (24 * ((V & 27) + Bias) * (J | 1)) & 31);
        }
    }
  }
}

TEST(SymMBAProductField, ContractsOnlyVanishingMixedCoefficients) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto A = C.mkAnd(C.mkXor(K(7), C.mkMul(K(24), X)), K(11));
  for (unsigned Slope : {8u, 9u}) {
    // At slope 8 the live factors are 3+8*x and 9+8*y modulo 16.
    // With 9 the second factor changes parity and the mixed bit survives.
    auto B = C.mkAnd(C.mkAdd(K(29), C.mkMul(K(Slope), Y)), K(27));
    auto R = simplifyMBADeep(C, C.mkMul({K(14), A, B}), Opts);
    EXPECT_LE(R.Work, Opts.MaxWork);
    if (Slope == 8) {
      auto Linear = C.mkAdd(K(26), C.mkMul(K(16), C.mkAdd(X, Y)));
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Linear));
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned I = 0; I < 32; ++I)
      for (unsigned J = 0; J < 32; ++J) {
        unsigned L = (7 ^ (24 * I)) & 11, H = (29 + Slope * J) & 27;
        ASSERT_EQ(Plan.evalU64({I, J}), (14 * L * H) & 31);
      }
  }
}

TEST(SymMBAProductField, ShareAProductDigitAfterProjectingBothRows) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto K = [&](unsigned V) { return C.mkConst(4, V); };
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto Check = [&](SymRef Root, unsigned MaxNodes, auto Reference) {
    SCOPED_TRACE(MaxNodes);
    auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_LT(R.Work, Opts.MaxWork);
    EXPECT_LE(R.SizeAfter, MaxNodes);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned A = 0; A < 16; ++A)
      for (unsigned B = 0; B < 16; ++B)
        ASSERT_EQ(Plan.evalU64({A, B}), Reference(A, B) & 15);
  };
  // The common factor is X, not either of the unpaid shifts.
  auto Both = C.mkOr(X, Y);
  auto First = C.mkMul({K(12), X, Y, Both});
  auto Second = C.mkMul({K(6), X, C.mkLShr(Y, K(3)), C.mkAShr(Both, K(3))});
  Check(C.mkAdd(First, Second), 21, [](unsigned A, unsigned B) {
    const unsigned Sign = 0u - ((A | B) >> 3);
    return 12 * A * B * (A | B) + 6 * A * (B >> 3) * Sign;
  });

  // The scale hides X's top bit in one row; the suffix hides all but
  // the low bit of the second X in the other row.
  auto Low = C.mkMul({K(6), C.mkAnd(X, K(7)), X});
  auto High = C.mkMul(C.mkMul(K(8), C.mkLShr(X, K(3))), C.mkAnd(X, K(1)));
  Check(C.mkAdd(Low, High), 9, [](unsigned A, unsigned) {
    return 6 * (A & 7) * A + 8 * (A >> 3) * (A & 1);
  });
}

TEST(SymMBAProductField, PaidShiftCannotHideItsOwnLowMaskBit) {
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // 24 pays the two-bit arithmetic shift. The restored suffix agrees
  // with 12 below bit four, but clearing bit two changes the value at X=5.
  for (unsigned Mask : {12u, 8u}) {
    SCOPED_TRACE(Mask);
    SymContext C;
    auto X = C.mkVar("x", 5);
    auto K = [&](unsigned V) { return C.mkConst(5, V); };
    auto Low = C.mkMul({K(6), C.mkAnd(X, K(3)), C.mkAnd(X, K(Mask))});
    auto High = C.mkMul({K(24), C.mkAShr(X, K(2)), C.mkAnd(X, K(29))});
    auto R = simplifyMBADeep(C, C.mkAdd(Low, High), Opts);
    EXPECT_LE(R.Work, Opts.MaxWork);
    if (Mask == 12) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, 13u);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned A = 0; A < 32; ++A) {
      const unsigned D = ((A >> 2) & 3) - ((A >> 2) & 4);
      const unsigned Want = 6 * (A & 3) * (A & Mask) + 24 * D * (A & 29);
      ASSERT_EQ(Plan.evalU64({A}), Want & 31);
    }
  }
}

TEST(SymMBAProductField, RestoredProductsRespectTheLastBitOfASquare) {
  SymContext C;
  auto X = C.mkVar("x", 4);
  auto K = [&](unsigned N) { return C.mkConst(4, N); };
  MBAOptions O;
  O.MaxWork = 128;
  O.VerifySamples = 0;
  auto D = C.mkSExt(C.mkExtract(X, 2, 2), 4);
  for (unsigned Mask : {3u, 1u}) {
    auto L = C.mkAnd(X, K(Mask));
    auto Input =
        C.mkAdd(C.mkMul({K(10), L, L}), C.mkMul({K(12), D, C.mkAnd(X, K(9))}));
    auto R = simplifyMBADeep(C, Input, O);
    if (Mask == 3) {
      EXPECT_LE(R.SizeAfter, 14u);
      EXPECT_LT(R.Work, O.MaxWork);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned A = 0; A < 16; ++A) {
      auto Signed = ((A >> 2) & 1) - ((A >> 2) & 2);
      ASSERT_EQ(Plan.evalU64({A}),
                (10 * (A & Mask) * (A & Mask) + 12 * Signed * (A & 9)) & 15);
    }
  }
}

TEST(SymMBAProductField, ConsecutiveFactorsShareOnlyTheirSecondBit) {
  SymContext C;
  auto X = C.mkVar("x", 3);
  auto K = [&](unsigned N) { return C.mkConst(3, N); };
  MBAOptions O;
  O.MaxWork = 128;
  O.VerifySamples = 0;
  for (unsigned Weight : {6u, 7u}) {
    auto D = C.mkSExt(C.mkExtract(X, 1, 2), 3);
    auto Input = C.mkAdd(C.mkMul(C.mkAnd(X, K(1)), C.mkAnd(X, K(6))),
                         C.mkMul({K(Weight), D, X}));
    auto R = simplifyMBADeep(C, Input, O);
    if (Weight == 6) {
      EXPECT_EQ(R.Expr, C.mkMul(K(2), C.mkAnd(X, K(2))));
      EXPECT_LT(R.Work, O.MaxWork);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned I = 0; I < 8; ++I) {
      auto Hi = ((I >> 1) & 1) - ((I >> 1) & 2);
      ASSERT_EQ(Plan.evalU64({I}), ((I & 1) * (I & 6) + Weight * I * Hi) & 7);
    }
  }
}

TEST(SymMBAProductField, FinishingOneRowReservesItsUnchangedNeighbour) {
  SymContext C;
  auto X = C.mkVar("x", 8);
  auto A = C.mkMul({C.mkConst(8, 128), X, X});
  llvm::SmallVector<SymRef, 10> Factors{C.mkConst(8, 3)};
  for (unsigned I = 0; I != 8; ++I)
    Factors.push_back(C.mkVar("v" + std::to_string(I), 8));
  auto Root = C.mkAdd(A, C.mkMul(Factors));
  auto Finish = [&](size_t Work, size_t Bytes) {
    detail::WorkBudget Budget(Work);
    auto T = detail::product::finishProduct(C, Root, Budget, Bytes);
    EXPECT_LE(Budget.used(), Work);
    return T;
  };
  // Projecting the square onto parity alone fits. Rebuilding the
  // sum also needs the other term's unscaled eight-factor base.
  EXPECT_EQ(Finish(3, 4096), Root);
  EXPECT_EQ(Finish(128, 12), Root);
  auto Y = Finish(128, 4096);
  EXPECT_LT(C.readabilityCost(Y), C.readabilityCost(Root));
  SymEvalPlan Before(C, Root), After(C, Y);
  llvm::SmallVector<uint64_t, 10> V(C.numVars(), 3);
  for (unsigned I = 0; I < 256; ++I) {
    V[0] = I;
    ASSERT_EQ(Before.evalU64(V), After.evalU64(V));
  }
}

TEST(SymMBAProductField, RestoringShiftedDigitsBoundsTheInnerMask) {
  for (unsigned Weight : {8u, 12u})
    for (unsigned U : {1u, 129u}) {
      SymContext C;
      auto K = [&](unsigned N) { return C.mkConst(8, N); };
      auto Inputs = manyInputs(C);
      auto X = C.mkMul(K(U), C.mkLShr(C.mkAnd(Inputs), K(1)));
      auto Y = C.mkVar("y", 8);
      auto L = C.mkMul({K(2), C.mkAnd(X, K(3)), Y});
      auto H = C.mkMul({K(Weight), C.mkLShr(X, K(2)), Y});
      auto Input = C.mkAdd(L, H);
      const auto First = C.numNodes();
      MBAOptions Opts;
      Opts.VerifySamples = 0;
      Opts.MaxTableBytes = 7 * sizeof(SymRef);
      detail::WorkBudget Budget(6);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
      // Completing X can expose 2 * X, even with a nonzero upper
      // correction. Do not materialize the unbounded inner conjunction.
      for (size_t I = First; I < C.numNodes(); ++I)
        EXPECT_LT(C.numOperands(SymRef(I)), Inputs.size())
            << Weight << " " << U;
      if (Weight == 8)
        EXPECT_EQ(Out, C.mkMul({K(2), X, Y}));
      EXPECT_LE(Budget.used(), 6u);
      SymEvalPlan Plan(C, Out);
      llvm::SmallVector<uint64_t, 40> Values(C.numVars(), 255);
      for (unsigned I = 0; I < 256; ++I) {
        Values[0] = I;
        Values.back() = 255 - I;
        unsigned XVal = (U * (I >> 1)) & 255;
        EXPECT_EQ(Plan.evalU64(Values),
                  ((2 * (XVal & 3) + Weight * (XVal >> 2)) * (255 - I)) & 255);
      }
    }
}

TEST(SymMBAProductField, RestoringOffsetsBoundsMaskedOrArms) {
  for (bool Signed : {false, true}) {
    SymContext C;
    auto K = [&](unsigned N) { return C.mkConst(8, N); };
    auto Inputs = manyInputs(C);
    auto Y = C.mkVar("y", 8);
    auto Arm = Signed ? K(1) : C.mkLShr(Y, K(7));
    auto X = C.mkOr(C.mkAnd(Inputs), Arm);
    auto L = C.mkMul(C.mkAnd(X, K(3)), Y);
    auto D = Signed ? C.mkAShr(X, K(2)) : C.mkLShr(X, K(2));
    ASSERT_EQ(C.operand(D, 0), X);
    auto H = C.mkMul({K(8), D, Y});
    auto Input = C.mkAdd(L, H);
    const auto First = C.numNodes();
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxTableBytes = 7 * sizeof(SymRef);
    // The signed case tries a paid mask. With only six units,
    // the unsigned case reaches the ordinary product builder.
    const unsigned Work = Signed ? 8 : 6;
    detail::WorkBudget Budget(Work);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
    // Restoring the displaced digit clears bit zero. This can mask
    // an arm of a small OR whose own fan-in is not bounded.
    for (size_t I = First; I < C.numNodes(); ++I)
      EXPECT_LT(C.numOperands(SymRef(I)), Inputs.size()) << Signed;
    EXPECT_LE(Budget.used(), Work);
    SymEvalPlan Plan(C, Out);
    llvm::SmallVector<uint64_t, 40> Values(C.numVars(), 255);
    for (unsigned I = 0; I < 256; ++I) {
      Values[0] = I;
      Values.back() = 255 - I;
      unsigned Bit = Signed ? 1 : (255 - I) >> 7;
      EXPECT_EQ(Plan.evalU64(Values),
                ((((I | Bit) & 3) + 8 * (I >> 2)) * (255 - I)) & 255);
    }
  }
}

TEST(SymMBAProductField, RestoringDigitsCanExposeThePeerShift) {
  SymContext C;
  auto K = [&](unsigned N) { return C.mkConst(8, N); };
  auto Cond = C.mkVar("cond", 1);
  auto X = C.mkLShr(C.mkIte(Cond, K(128), K(129)), K(1));
  auto D = C.mkLShr(X, K(2));
  auto Inputs = manyInputs(C);
  auto Y = C.mkLShr(C.mkAnd(Inputs), K(7));
  auto Input =
      C.mkAdd(C.mkMul({K(2), C.mkAnd(X, K(3)), Y}), C.mkMul({K(8), D, Y}));
  const auto First = C.numNodes();
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxTableBytes = 16 * sizeof(SymRef);
  detail::WorkBudget Budget(16);
  auto Status = detail::ProductFold::Partial;
  auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
  // Here 2 * X can fold to 128, exposing 128 * Y in the last
  // product even though no input row scales Y in isolation.
  for (size_t I = First; I < C.numNodes(); ++I)
    EXPECT_LT(C.numOperands(SymRef(I)), Inputs.size());
  EXPECT_LE(Budget.used(), 16u);
  SymEvalPlan Plan(C, Out);
  llvm::SmallVector<uint64_t, 40> Values(C.numVars(), 255);
  for (unsigned I = 0; I < 256; ++I) {
    Values.front() = I & 1;
    Values.back() = I;
    EXPECT_EQ(Plan.evalU64(Values), I & 128u);
  }
}

TEST(SymMBAProductField, RestoringDigitsReservesTheOriginalSum) {
  for (bool Scaled : {false, true}) {
    SymContext C;
    auto K = [&](unsigned N) { return C.mkConst(8, N); };
    auto Inputs = manyInputs(C);
    Inputs.push_back(K(3));
    auto X = C.mkAdd(C.mkVar("x", 8), C.mkMul(Inputs));
    if (Scaled)
      X = C.mkMul(K(3), X);
    auto Y = C.mkVar("y", 8);
    auto D = C.mkAShr(X, K(2));
    // 171 * 3 == 1 modulo 256, also exposing the unscaled sum.
    auto L = C.mkMul({K(Scaled ? 171 : 1), C.mkAnd(X, K(3)), Y});
    auto H = C.mkMul({K(Scaled ? 173 : 5), D, Y});
    auto Input = C.mkAdd(L, H);
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxTableBytes = 7 * sizeof(SymRef);
    detail::WorkBudget Budget(6);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, Input, Opts, Budget, Status);
    // Restoring the sum and adding D would open the original sum and collect
    // the scaled suffix again. Even an intern hit copies its operands.
    EXPECT_EQ(Out, Input);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
    EXPECT_LE(Budget.used(), 6u);
  }
}

TEST(SymMBAProductField, SharesParityOnlyWithClippedBooleanPeers) {
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto Check = [&](unsigned P, unsigned Bits, unsigned Scale, unsigned PeerBits,
                   bool Repeated) {
    SymContext C;
    auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5), Z = C.mkVar("z", 5);
    auto K = [&](unsigned V) { return C.mkConst(5, V); };
    auto One = K(1);
    auto U = C.mkExtract(Repeated ? X : Z, 0, 1);
    auto Bit = C.mkAnd(C.mkSExt(U, 5), One);
    auto Low = C.mkMul(
        {K(16), Bit, C.mkAnd(X, K(7)), C.mkAnd(Y, One), C.mkAnd(Z, One)});
    const unsigned Mask = (1u << Bits) - 1, Peer = (1u << PeerBits) - 1;
    auto D = C.mkAnd(C.mkLShr(X, K(P)), K(Mask));
    auto V = C.mkAnd(C.mkZExt(C.mkExtract(Y, 0, PeerBits), 5), K(Peer));
    auto High = C.mkMul({K(Scale), D, C.mkAnd(Z, One), V, Bit});
    auto Input = C.mkAdd(Low, High);
    SCOPED_TRACE(C.toString(Input));
    auto R = simplifyMBADeep(C, Input, Opts);
    EXPECT_LE(R.Work, Opts.MaxWork);
    if (Repeated && PeerBits == 1) {
      // For the first case: (1 & x & y & z) * (16 + 4 * (x & 2)).
      EXPECT_LE(R.SizeAfter, 15u);
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned A = 0; A < 32; ++A)
      for (unsigned B = 0; B < 32; ++B)
        for (unsigned J = 0; J < 32; ++J) {
          unsigned Gate = (Repeated ? A : J) & J & 1;
          unsigned Origin = 16 * (A & 7) * (B & 1);
          unsigned Digit = Scale * ((A >> P) & Mask) * (B & Peer);
          ASSERT_EQ(Plan.evalU64({A, B, J}), (Gate * (Origin + Digit)) & 31);
        }
  };
  Check(1, 1, 8, 1, true);
  Check(2, 2, 2, 1, true);  // Only one of the two shifts is paid.
  Check(1, 1, 8, 2, true);  // Bit one of the peer is still observable.
  Check(1, 1, 8, 1, false); // The gate no longer implies an odd X.
}

TEST(SymMBAProductField, RegroupsOneCompleteGateInsideAFourTermSum) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3), Z = C.mkVar("z", 3);
  auto F = C.mkAdd(X, Y);
  auto G = C.mkOr(X, Z);
  auto Shared = C.mkXor(Y, Z);
  auto Flat = C.mkNot(C.mkOr(G, Y));
  auto Rem = C.mkMul(Shared, Y);
  auto Alt = C.mkMul({C.mkConst(3, 3), Shared, X});
  auto Expected = C.mkMul(Shared, C.mkAdd(Y, C.mkMul(C.mkConst(3, 3), X)));
  auto Run = [&](SymRef Gate, bool Swap, bool Valid) {
    auto A = C.mkMul(F, Flat), B = C.mkMul(F, Gate);
    auto Before = C.mkAdd({Rem, Alt, Swap ? B : A, C.mkNeg(Swap ? A : B)});
    auto Status = detail::ProductFold::Partial;
    detail::WorkBudget Budget(128);
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    auto Out = detail::foldProductSlices(C, Before, Opts, Budget, Status);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
    EXPECT_EQ(Out, Valid ? Expected : Before);
    EXPECT_LE(Budget.used(), 128u);
    SymEvalPlan Old(C, Before), New(C, Out), Target(C, Expected);
    bool Different = false;
    for (unsigned I = 0; I < 8; ++I)
      for (unsigned J = 0; J < 8; ++J)
        for (unsigned K = 0; K < 8; ++K) {
          auto V = Old.evalU64({I, J, K});
          ASSERT_EQ(New.evalU64({I, J, K}), V);
          Different |= V != Target.evalU64({I, J, K});
        }
    EXPECT_NE(Different, Valid);
  };
  for (bool Reverse : {false, true}) {
    Run(C.mkAnd(C.mkNot(G), C.mkNot(Y)), Reverse, true);
    // The same last input cannot replace a missing member of G.
    Run(C.mkAnd(C.mkNot(C.mkOr(X, Y)), C.mkNot(Y)), Reverse, false);
  }
}

TEST(SymMBAProductField, LeavesTheScaledShiftInsideItsOriginalProduct) {
  SymContext C;
  auto Values = manyInputs(C);
  auto X = Values[0], Y = Values[1], F = Values[2], W = Values[3];
  auto Shift = C.mkLShr(C.mkAnd(Values), C.mkConst(8, 2));
  auto Scaled = C.mkMul({C.mkConst(8, 4), W, Shift});
  auto Other = C.mkMul(W, Values[4]);
  auto In = C.mkAdd({Scaled, Other, C.mkMul(F, C.mkXor(X, C.mkNot(Y))),
                     C.mkNeg(C.mkMul(F, C.mkNot(C.mkXor(X, Y))))});
  auto Expected = C.mkAdd(Scaled, Other);
  detail::WorkBudget Budget(128);
  auto Status = detail::ProductFold::Partial;
  auto Start = C.numNodes();
  auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
  EXPECT_EQ(Out, Expected);
  EXPECT_EQ(Status, detail::ProductFold::Partial);
  // Rebuilding 4*(H>>2) in isolation would materialize the full mask.
  for (size_t I = Start; I < C.numNodes(); ++I)
    EXPECT_LT(C.numOperands(SymRef(I)), Values.size());
}

TEST(SymMBAProductField, ReopensTheSoleSurvivorOfACancelledField) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8);
  auto Field = C.mkAnd(X, C.mkConst(8, 15));
  auto Tail = C.mkLShr(X, X);
  auto In = C.mkAdd({Tail, C.mkMul(Field, C.mkXor(Y, C.mkNot(Z))),
                     C.mkNeg(C.mkMul(Field, C.mkNot(C.mkXor(Y, Z))))});
  detail::WorkBudget Budget(128);
  auto Status = detail::ProductFold::Partial;
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto Out = detail::foldProductSlices(C, In, Opts, Budget, Status);
  EXPECT_EQ(Out, Tail);
  EXPECT_EQ(Status, detail::ProductFold::Partial);
  auto Full = simplifyMBADeep(C, In, Opts);
  EXPECT_TRUE(C.isConstZero(Full.Expr));
  EXPECT_LE(Full.Work, Opts.MaxWork);
}

TEST(SymMBAProductField, LocalGateProofDoesNotHideWorkFromALargerRequest) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8);
  auto Scale = C.mkAdd(X, C.mkLShr(X, X));
  auto In = C.mkAdd(C.mkMul(Scale, C.mkXor(Y, Z)),
                    C.mkMul({C.mkConst(8, 2), Scale, C.mkAnd(Y, Z)}));
  auto Sum = C.mkAdd(Y, Z);
  MBARewriteCache Cache(C);
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 48;
  auto First = simplifyMBADeep(C, In, Opts, Cache);
  EXPECT_EQ(First.Expr, C.mkMul(Scale, Sum));
  EXPECT_LT(First.Work, Opts.MaxWork);
  auto Same = simplifyMBADeep(C, In, Opts, Cache);
  EXPECT_EQ(Same.Expr, First.Expr);
  EXPECT_EQ(Cache.reusedCompletions(), 1u);
  Opts.MaxWork = 65536;
  auto Cold = simplifyMBADeep(C, In, Opts);
  auto Hot = simplifyMBADeep(C, In, Opts, Cache);
  EXPECT_EQ(Cold.Expr, C.mkMul(X, Sum));
  EXPECT_EQ(Hot.Expr, Cold.Expr);
  EXPECT_EQ(Cache.reusedRoots(), 0u);
}

TEST(SymMBAProductField, ALocalGateIsStillARewriteWhenReusedBelowADivide) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8);
  auto D = C.mkVar("d", 8);
  auto Scale = C.mkAdd(X, C.mkLShr(X, X));
  auto In = C.mkAdd(C.mkMul(Scale, C.mkXor(Y, Z)),
                    C.mkMul({C.mkConst(8, 2), Scale, C.mkAnd(Y, Z)}));
  auto Parent = C.mkUDiv(In, D);
  MBARewriteCache Cache(C);
  MBAOptions Opts;
  Opts.MaxWork = 48;
  Opts.VerifySamples = 0;
  auto Local = simplifyMBADeep(C, In, Opts, Cache);
  ASSERT_EQ(Local.Expr, C.mkMul(Scale, C.mkAdd(Y, Z)));
  auto Reused = simplifyMBADeep(C, Parent, Opts, Cache);
  EXPECT_EQ(Reused.Expr, C.mkUDiv(Local.Expr, D));
  EXPECT_TRUE(Reused.Changed);
  EXPECT_EQ(Reused.Outcome, MBAOutcome::Rewritten);
  EXPECT_EQ(Reused.Evidence, MBAEvidence::Derivation);
  EXPECT_EQ(Cache.reusedCompletions(), 1u);
  EXPECT_LE(Reused.Work, Opts.MaxWork);
  Opts.MaxWork = 65536;
  auto Cold = simplifyMBADeep(C, Parent, Opts);
  auto Hot = simplifyMBADeep(C, Parent, Opts, Cache);
  EXPECT_EQ(Hot.Expr, Cold.Expr);
  EXPECT_EQ(Cache.reusedRoots(), 0u);
}

TEST(SymMBAProductField, AParentCannotPublishALocalGateAcrossBudgets) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8),
       M = C.mkVar("m", 8);
  auto Scale = C.mkAdd(X, C.mkLShr(X, X));
  auto In = C.mkAdd(C.mkMul(Scale, C.mkXor(Y, Z)),
                    C.mkMul({C.mkConst(8, 2), Scale, C.mkAnd(Y, Z)}));
  auto Parent = C.mkAdd(C.mkAnd(In, M), C.mkAnd(In, C.mkNot(M)));
  ASSERT_NE(Parent, In);
  MBARewriteCache Cache(C);
  MBAOptions Opts;
  Opts.MaxWork = 4 * C.dagSize(Parent) + 48;
  Opts.VerifySamples = 0;
  auto First = simplifyMBADeep(C, Parent, Opts, Cache);
  EXPECT_EQ(First.Expr, C.mkMul(Scale, C.mkAdd(Y, Z)));
  EXPECT_LT(First.Work, Opts.MaxWork);
  Opts.MaxWork = 65536;
  auto Cold = simplifyMBADeep(C, Parent, Opts);
  EXPECT_EQ(Cold.Expr, C.mkMul(X, C.mkAdd(Y, Z)));
  auto Hot = simplifyMBADeep(C, Parent, Opts, Cache);
  EXPECT_EQ(Hot.Expr, Cold.Expr);
  EXPECT_EQ(Cache.reusedRoots(), 0u);
}

TEST(SymMBAProductField, WeightedGateChecksEveryLimbOfTheScale) {
  for (unsigned W : {65u, 127u, 128u, 129u, 257u, 1025u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto D = C.mkXor(Y, C.mkLShr(Z, X));
    auto U = C.mkAShr(X, D), V = C.mkOr(Y, Z);
    auto Base = C.mkMul(D, C.mkXor(U, V));
    auto Input = [&](SymRef K) {
      return C.mkAdd(Base, C.mkMul({K, D, C.mkAnd(U, V)}));
    };
    auto Fold = [&](SymRef In) {
      MBAOptions Opts;
      Opts.VerifySamples = 0;
      Opts.MaxWork = 128;
      detail::WorkBudget Budget(Opts.MaxWork);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, Opts, Budget, Status);
      EXPECT_LE(Budget.used(), Opts.MaxWork);
      return Out;
    };
    auto K = llvm::APInt(W, 2);
    EXPECT_EQ(Fold(Input(C.mkConst(K))), C.mkMul(D, C.mkAdd(U, V)));
    K.setBit(W - 1);
    auto Different = Input(C.mkConst(K));
    auto Carry = [&](llvm::APInt Weight) {
      Weight -= 2;
      auto Extra = C.mkMul(C.mkConst(Weight), C.mkAnd(U, V));
      return C.mkMul(D, C.mkAdd({U, V, Extra}));
    };
    EXPECT_EQ(Fold(Different), Carry(K));
    EXPECT_NE(Fold(Different), C.mkMul(D, C.mkAdd(U, V)));
    auto Tail = C.mkMul(D, C.mkXor(U, C.mkNot(V)));
    auto Cancel = [&](SymRef Weight) {
      return C.mkAdd({X, Tail, C.mkMul({Weight, D, C.mkNot(C.mkXor(U, V))})});
    };
    EXPECT_EQ(Fold(Cancel(C.mkConst(llvm::APInt::getAllOnes(W)))), X);
    auto Partial = Cancel(C.mkConst(llvm::APInt::getLowBitsSet(W, 64)));
    auto Difference = [&](llvm::APInt Weight) {
      ++Weight;
      return C.mkAdd(X, C.mkMul(C.mkConst(Weight), Tail));
    };
    EXPECT_EQ(Fold(Partial), Difference(llvm::APInt::getLowBitsSet(W, 64)));
    EXPECT_NE(Fold(Partial), X);
    if (W > 128) {
      K.clearBit(W - 1);
      K.setBit(64);
      auto Middle = Input(C.mkConst(K));
      EXPECT_EQ(Fold(Middle), Carry(K));
      auto Mask = llvm::APInt::getAllOnes(W);
      Mask.clearBit(64);
      auto Gap = Cancel(C.mkConst(Mask));
      EXPECT_EQ(Fold(Gap), Difference(Mask));
    }
    MBAOptions Tight;
    Tight.MaxTableBytes = 16;
    detail::WorkBudget Room(128);
    auto Status = detail::ProductFold::Partial;
    auto Sum = Input(C.mkConst(W, 2));
    EXPECT_EQ(detail::foldProductSlices(C, Sum, Tight, Room, Status), Sum);
    EXPECT_EQ(Status, detail::ProductFold::Partial);
  }
}

TEST(SymMBAProductField, AFlatGateJoinOnlyNeedsToReadTheWideScale) {
  SymContext C;
  constexpr unsigned W = 4097;
  auto A = C.mkVar("a", W), B = C.mkVar("b", W), X = C.mkVar("x", W);
  auto M = C.mkAdd(A, X);
  auto Terms = C.mkAdd(C.mkMul(M, C.mkXor(A, B)),
                       C.mkMul({C.mkConst(W, 2), M, C.mkAnd(A, B)}));
  auto Expected = C.mkMul(M, C.mkAdd(A, B));
  auto Input =
      C.mkAdd({X, C.mkMul(M, C.mkNot(C.mkOr(A, B))),
               C.mkMul({C.mkOnes(W), M, C.mkAnd(C.mkNot(A), C.mkNot(B))})});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  auto Fold = [&](SymRef V, size_t Limit) {
    detail::WorkBudget Budget(Limit);
    auto Status = detail::ProductFold::Partial;
    auto Result = detail::foldProductSlices(C, V, Opts, Budget, Status);
    EXPECT_LE(Budget.used(), Limit);
    return Result;
  };
  EXPECT_EQ(Fold(Terms, 128), Expected);
  EXPECT_EQ(Fold(Input, 128), X);
  EXPECT_EQ(Fold(Terms, 63), Terms);
  auto Weight = llvm::APInt::getAllOnes(W);
  Weight.clearBit(72);
  auto Other = C.mkAdd(
      {X, C.mkMul(M, C.mkNot(C.mkOr(A, B))),
       C.mkMul({C.mkConst(Weight), M, C.mkAnd(C.mkNot(A), C.mkNot(B))})});
  // With only room for the structural join the old literal is reused.
  auto Stored = C.mkMul(C.mkConst(Weight), C.mkAnd(C.mkNot(A), C.mkNot(B)));
  auto Kept = C.mkAdd(X, C.mkMul(M, C.mkAdd(C.mkNot(C.mkOr(A, B)), Stored)));
  auto Bytes = Opts.MaxTableBytes;
  Opts.MaxTableBytes = 512;
  EXPECT_EQ(Fold(Other, 128), Kept);
  Opts.MaxTableBytes = Bytes;
  EXPECT_TRUE(detail::proveGateProductIdentity(C, Other, Kept, {}));
  ++Weight;
  auto Difference = C.mkMul({C.mkConst(Weight), M, C.mkNot(C.mkOr(A, B))});
  EXPECT_EQ(Fold(Other, 128), C.mkAdd(X, Difference));
  EXPECT_EQ(Fold(Other, 512), C.mkAdd(X, Difference));
}

TEST(SymMBAProductField, LocalSelfShiftReservesTheWideZero) {
  auto Check = [](unsigned W, size_t Limit, size_t Bytes, bool Enough) {
    SCOPED_TRACE(W);
    SCOPED_TRACE(Limit);
    SCOPED_TRACE(Bytes);
    SymContext C;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W), X = C.mkVar("x", W);
    auto M = C.mkLShr(X, X);
    auto Input = C.mkAdd(C.mkMul(M, C.mkXor(A, B)),
                         C.mkMul({C.mkConst(W, 2), M, C.mkAnd(A, B)}));
    const auto Joined = C.mkMul(M, C.mkAdd(A, B));
    MBAOptions O;
    O.MaxTableBytes = Bytes;
    detail::WorkBudget Budget(Limit);
    auto Status = detail::ProductFold::Partial;
    const auto First = C.numNodes();
    const auto Out = detail::foldProductSlices(C, Input, O, Budget, Status);
    EXPECT_LE(Budget.used(), Limit);
    if (Enough) {
      EXPECT_TRUE(C.isConstZero(Out));
      EXPECT_EQ(Budget.used(), Limit);
    } else {
      EXPECT_EQ(Out, Joined);
      EXPECT_EQ(Status, detail::ProductFold::Local);
      for (size_t I = First; I < C.numNodes(); ++I)
        EXPECT_FALSE(C.isConstZero(SymRef(I)));
    }
  };
  // 38 structural units, reduced interior comparisons and one
  // final word. Materializing zero is still charged at full width.
  constexpr size_t Gates = 38 * sizeof(SymRef);
  Check(4097, 102, Gates, false);
  Check(129, 42, Gates + 24, false);
  Check(129, 43, Gates + 23, false);
  Check(129, 43, Gates + 24, true);
}

TEST(SymMBAProductField, CertifiesDistributiveGatesFromBothWholeExpressions) {
  for (unsigned W : {8u, 129u, 1025u, 65536u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto M = C.mkVar("m", W), T = C.mkVar("t", W), U = C.mkVar("u", W);
    auto A = C.mkSExt(C.mkExtract(Y, 1, W - 2), W);
    auto B = C.mkAShr(X, C.mkZExt(C.mkExtract(T, 2, 3), W));
    auto G = C.mkXor(A, B);
    auto S = C.mkShl(Z, C.mkConst(W, W / 2));
    auto F = C.mkAdd(C.mkAnd(M, B), T);
    auto H = C.mkAdd(C.mkMul(C.mkOr(A, T), C.mkXor(B, U)), B);
    auto Right = C.mkAnd(C.mkOr(G, U), C.mkOr(C.mkNot(U), G));
    auto P = C.mkMul(Right, H);
    auto Sum = C.mkAdd(H, F);
    auto Want = C.mkMul(G, Sum);
    auto Wrong = C.mkMul(G, C.mkAdd({H, C.mkAnd(M, B), U}));
    MBAOptions Options;
    Options.MaxWork = 128;
    auto Check = [&](SymRef Before, SymRef After) {
      const auto Count = C.numNodes();
      auto Proved = detail::proveGateProductIdentity(C, Before, After, Options);
      EXPECT_EQ(C.numNodes(), Count);
      return Proved;
    };
    for (unsigned K = 0; K < 3; ++K) {
      SCOPED_TRACE(K);
      auto Mask = [&](SymRef Q) {
        auto L = C.mkAnd(G, S), R = C.mkAnd(G, Q);
        if (K == 0)
          return C.mkXor(L, R);
        if (K == 1)
          return C.mkOr(L, R);
        return C.mkAnd(C.mkOr(S, G), C.mkOr(Q, G));
      };
      auto Src = [&](SymRef Q) { return C.mkAdd(P, C.mkMul(F, Mask(Q))); };
      auto Before = Src(C.mkNot(S));
      auto Disturbed = Src(C.mkNot(C.mkXor(S, T)));
      auto Short =
          K == 2 ? C.mkOr(G, C.mkAnd(S, T))
                 : C.mkAnd(G, K == 0 ? C.mkNot(T) : C.mkOr(S, C.mkNot(T)));
      auto Kept = C.mkAdd(C.mkMul(H, G), C.mkMul(F, Short));
      EXPECT_TRUE(Check(Before, Want));
      EXPECT_TRUE(Check(Disturbed, Kept));
      EXPECT_FALSE(Check(Before, Wrong));
      // Both summands now use F: the flattened answer cannot keep H.
      EXPECT_FALSE(Check(
          C.mkAdd(C.mkMul(F, Right), C.mkMul(F, Mask(C.mkNot(S)))), Want));
      EXPECT_FALSE(Check(Disturbed, Want));
      EXPECT_FALSE(Check(Before, Kept));
      EXPECT_FALSE(Check(Disturbed, C.mkAdd(C.mkMul(F, G), C.mkMul(H, Short))));
      Options.MaxSynthesisAtoms = 1;
      EXPECT_FALSE(Check(Before, Want));
      Options.MaxSynthesisAtoms = MBAOptions{}.MaxSynthesisAtoms;
      Options.VerifySamples = 1;
      EXPECT_FALSE(Check(Before, Want));
      Options.VerifySamples = 64;
      Options.MaxTableBytes = 0;
      EXPECT_FALSE(Check(Before, Want));
      // An unscaled proof only needs the column memo and a small
      // multiset, independent of the number of bits in a word.
      Options.MaxTableBytes = 4096;
      EXPECT_TRUE(Check(Before, Want));
      Options.MaxTableBytes = MBAOptions{}.MaxTableBytes;
      MBARewriteCache Cache(C);
      for (unsigned Pass = 0; Pass < 2; ++Pass) {
        auto R = simplifyMBADeep(C, Before, Options, Cache);
        EXPECT_EQ(R.Expr, Want);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
        EXPECT_LE(R.Work, Options.MaxWork);
        if (Pass)
          EXPECT_EQ(R.Work, 1u);
      }
      EXPECT_EQ(Cache.reusedRoots(), 1u);
    }
  }
}

TEST(SymMBAProductField, RechecksFullWeightsAndEveryLiveCofactor) {
  for (unsigned W : {4u, 64u, 129u, 257u, 8193u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto Leaf = C.mkVar("p", W);
    auto P = C.mkXor(C.mkMul(X, Z), Y);
    auto F = C.mkAdd(C.mkAnd(X, Y), C.mkXor(Leaf, C.mkAShr(Y, X)));
    auto G = C.mkOr(C.mkShl(X, Y), C.mkXor(Z, Leaf));
    auto H = C.mkAnd(F, G);
    auto A = C.mkXor(F, G);
    auto Tail = C.mkMul(Z, X);
    auto Sum = C.mkAdd(F, G);
    auto Product = C.mkMul(P, Sum);
    auto Weight = llvm::APInt::getOneBitSet(W, W > 128 ? 65 : W - 1);
    auto Scale = C.mkConst(Weight);
    auto Bit = C.mkConst(W, 2);
    auto Left = C.mkMul(P, A);
    auto B = [&](SymRef K) { return C.mkAdd(Left, C.mkMul({P, H, K})); };
    auto Check = [&](SymRef Source, SymRef Target) {
      const auto Count = C.numNodes();
      auto Proved = detail::proveGateProductIdentity(C, Source, Target, {});
      EXPECT_EQ(C.numNodes(), Count);
      return Proved;
    };
    auto Input = B(Bit), Extra = B(C.mkConst(Weight + 2));
    auto Kept = C.mkMul(P, C.mkAdd(C.mkMul(Scale, H), Sum));
    EXPECT_TRUE(Check(Input, Product));
    EXPECT_TRUE(Check(Extra, Kept));
    auto Three = B(C.mkConst(W, 3));
    auto Unit = C.mkMul(P, C.mkAdd(Sum, H));
    EXPECT_TRUE(Check(Three, Unit));
    EXPECT_FALSE(Check(B(C.mkConst(Weight + 3)), Unit));
    auto Factored = C.mkMul(P, C.mkAdd(A, C.mkMul(C.mkConst(Weight + 2), H)));
    EXPECT_TRUE(Check(Extra, Factored));
    EXPECT_FALSE(Check(Input, Factored));
    EXPECT_FALSE(Check(
        Extra, C.mkMul(P, C.mkAdd(A, C.mkMul(C.mkConst(Weight + 2), G)))));
    if (W == 8193) {
      MBAOptions Small;
      Small.MaxTableBytes = 4096;
      EXPECT_FALSE(detail::proveGateProductIdentity(C, Extra, Kept, Small));
      EXPECT_TRUE(detail::proveGateProductIdentity(C, Extra, Factored, Small));
    }
    EXPECT_FALSE(Check(Extra, Product));
    EXPECT_FALSE(Check(Input, Kept));
    EXPECT_FALSE(Check(Extra, C.mkMul(P, C.mkAdd(Sum, C.mkMul(Scale, A)))));
    EXPECT_FALSE(Check(Input, C.mkMul(Leaf, Sum)));
    EXPECT_FALSE(Check(C.mkAdd(Left, C.mkMul({Leaf, H, Bit})), Product));
    EXPECT_FALSE(Check(C.mkAdd(Input, Tail), Product));
    EXPECT_FALSE(Check(C.mkAdd(Left, C.mkMul({P, Bit, C.mkAnd(C.mkNot(F), G)})),
                       Product));
    auto L = C.mkNot(C.mkOr(G, F)), R = C.mkAnd(C.mkNot(F), C.mkNot(G));
    auto Cancel = [&](SymRef K) {
      return C.mkAdd({Tail, C.mkMul(P, L), C.mkMul({K, P, R})});
    };
    auto Equal = Cancel(C.mkConst(llvm::APInt::getAllOnes(W)));
    auto Changed = Cancel(C.mkConst(Weight - 1));
    auto Adjusted = C.mkAdd(Tail, C.mkMul({Scale, P, L}));
    EXPECT_TRUE(Check(Equal, Tail));
    EXPECT_TRUE(Check(Changed, Adjusted));
    auto Live = C.mkMul(P, C.mkAdd(L, C.mkMul(C.mkConst(Weight - 1), R)));
    EXPECT_TRUE(Check(Changed, C.mkAdd(Tail, Live)));
    EXPECT_FALSE(Check(Equal, C.mkAdd(Tail, Live)));
    EXPECT_FALSE(Check(Changed, C.mkAdd(Leaf, Live)));
    EXPECT_FALSE(Check(Changed, Tail));
    EXPECT_FALSE(Check(Equal, Adjusted));
    EXPECT_FALSE(Check(Changed, C.mkAdd(Tail, C.mkMul({Scale, Leaf, L}))));
    EXPECT_FALSE(Check(Equal, C.mkAdd(Tail, X)));
    EXPECT_TRUE(Check(C.mkAdd(Equal, Leaf), C.mkAdd(Tail, Leaf)));
    EXPECT_FALSE(Check(C.mkAdd(Equal, Leaf), C.mkAdd(Tail, Y)));
  }
}

TEST(SymMBAProductField, DistinguishesDisjointColumnsFromEqualColumns) {
  for (unsigned W : {2u, 3u, 4u, 5u}) {
    SCOPED_TRACE(W);
    SymContext C;
    const unsigned M = (1u << W) - 1;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), T = C.mkVar("t", W);
    auto D = C.mkXor(T, X), Q = C.mkXor(X, Y);
    auto Tail = C.mkMul(T, Y), L = C.mkMul(D, Q);
    auto R = C.mkAnd(X, C.mkNot(Y));
    auto One = C.mkOne(W), Two = C.mkConst(W, 2);
    auto Check = [&](SymRef In, SymRef Expected, auto Value) {
      auto Fold = [&](size_t Work, size_t Scratch) {
        MBAOptions O;
        O.MaxTableBytes = Scratch;
        detail::WorkBudget Budget(Work);
        auto Status = detail::ProductFold::Partial;
        auto Out = detail::foldProductSlices(C, In, O, Budget, Status);
        EXPECT_LE(Budget.used(), Work);
        return Out;
      };
      EXPECT_EQ(Fold(1, 4096), In);
      EXPECT_EQ(Fold(128, 1), In);
      auto Out = Fold(128, 4096);
      EXPECT_EQ(Out, Expected);
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(In));
      SymEvalPlan P(C, Out);
      for (unsigned A = 0; A <= M; ++A)
        for (unsigned B = 0; B <= M; ++B)
          for (unsigned Z = 0; Z <= M; ++Z)
            ASSERT_EQ(P.evalU64({A, B, Z}), Value(A, B, Z) & M);
    };
    Check(C.mkAdd({L, Tail, C.mkNeg(C.mkMul(D, C.mkNot(Q)))}),
          C.mkAdd(Tail, C.mkMul(D, C.mkAdd(One, C.mkMul(Two, Q)))),
          [](unsigned A, unsigned B, unsigned Z) {
            return B * Z + (A ^ Z) * ((A ^ B) - ~(A ^ B));
          });
    auto Left = C.mkMul(D, C.mkNot(C.mkOr(X, Y)));
    Check(C.mkAdd({Left, Tail, C.mkNeg(C.mkMul(D, R))}),
          C.mkAdd(Tail, C.mkMul(D, C.mkAdd(C.mkNot(Y),
                                           C.mkMul(C.mkConst(W, M - 1), R)))),
          [](unsigned A, unsigned B, unsigned Z) {
            return B * Z + (A ^ Z) * (~(A | B) - (A & ~B));
          });
    Check(C.mkAdd(L, C.mkMul({Two, D, R})),
          C.mkMul(D, C.mkAdd(Q, C.mkMul(Two, R))),
          [](unsigned A, unsigned B, unsigned Z) {
            return (A ^ Z) * ((A ^ B) + 2 * (A & ~B));
          });
  }
}

TEST(SymMBAProductField, RetainsLiveWeightsWithoutBuildingWideCorrections) {
  constexpr unsigned W = 8193;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), P = C.mkVar("p", W),
       T = C.mkVar("t", W);
  auto A = C.mkXor(X, Y), B = C.mkAnd(X, Y);
  auto L = C.mkNot(C.mkOr(X, Y)), R = C.mkAnd(C.mkNot(X), C.mkNot(Y));
  auto Main = C.mkMul(P, C.mkAdd(X, Y));
  auto Probe = [&](const llvm::APInt &K, bool Subtract, bool Different) {
    auto Scale = C.mkConst(K), Low = Subtract ? L : A, High = Subtract ? R : B;
    auto In = C.mkAdd(C.mkMul(P, Low), C.mkMul({Scale, P, High}));
    if (Subtract)
      In = C.mkAdd(In, T);
    auto Expected = Subtract ? T : Main;
    if (Different) {
      auto Live = C.mkMul(P, C.mkAdd(Low, C.mkMul(Scale, High)));
      Expected = Subtract ? C.mkAdd(T, Live) : Live;
    }
    MBAOptions O;
    O.MaxWork = 128;
    auto Count = C.numNodes();
    if (Different) {
      auto Limited = O;
      Limited.MaxTableBytes = 1536;
      detail::WorkBudget Budget(Limited.MaxWork);
      auto Status = detail::ProductFold::Partial;
      EXPECT_EQ(detail::foldProductSlices(C, In, Limited, Budget, Status),
                Expected);
      EXPECT_LT(Budget.used(), Limited.MaxWork);
      EXPECT_EQ(Status, detail::ProductFold::Local);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Expected, O));
      EXPECT_EQ(C.numNodes(), Count);
    }
    auto Out = simplifyMBADeep(C, In, O);
    if (Different && Subtract) {
      // A mismatch detected early can leave room for the corrected
      // coefficient. A late mismatch may only afford distribution.
      auto Corrected = C.mkAdd(T, C.mkMul({P, L, C.mkConst(K + 1)}));
      EXPECT_TRUE(Out.Expr == Expected || Out.Expr == Corrected);
    } else {
      ASSERT_EQ(Out.Expr, Expected);
      EXPECT_EQ(C.numNodes(), Count);
    }
    EXPECT_LT(Out.Work, O.MaxWork);
    EXPECT_EQ(Out.Evidence, MBAEvidence::Derivation);
    EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Out.Expr, O));
    if (Different)
      EXPECT_FALSE(
          detail::proveGateProductIdentity(C, In, Subtract ? T : Main, O));
  };
  auto Ones = llvm::APInt::getAllOnes(W), Two = llvm::APInt(W, 2);
  Probe(Ones, true, false);
  Probe(Two, false, false);
  // Both positions in a reduced pair, the unpaired final interior
  // limb, and the one live bit in the partial top word.
  for (unsigned Bit : {64u, 127u, 128u, 192u, 8190u, 8191u, 8192u}) {
    SCOPED_TRACE(Bit);
    auto Change = llvm::APInt::getOneBitSet(W, Bit);
    Probe(Ones ^ Change, true, true);
    Probe(Two | Change, false, true);
  }
}

TEST(SymMBAProductField, CarriesKeepTheirNativeOrWideResidualScale) {
  for (unsigned W : {5u, 32u, 64u, 65u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto A = C.mkVar("x", W), B = C.mkVar("y", W), P = C.mkVar("p", W);
    auto High = C.mkAnd(A, B);
    for (unsigned N : {3u, 5u, 9u}) {
      auto K = llvm::APInt(W, N);
      auto In =
          C.mkAdd(C.mkMul(P, C.mkXor(A, B)), C.mkMul({C.mkConst(K), P, High}));
      auto Residual = C.mkMul(C.mkConst(K - 2), High);
      auto Expected = C.mkMul(P, C.mkAdd({A, B, Residual}));
      detail::WorkBudget Budget(128);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
      EXPECT_EQ(Out, Expected);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Out, {}));
      EXPECT_FALSE(detail::proveGateProductIdentity(
          C, In, C.mkMul(P, C.mkAdd(A, B)), {}));
    }
  }
}

static SymRef shiftedGateProduct(SymContext &C, SymRef X, SymRef Y, SymRef D) {
  return C.mkAdd(C.mkMul(D, C.mkXor(X, Y)),
                 C.mkMul({C.mkConst(C.width(X), 2), D, C.mkAnd(X, Y)}));
}

TEST(SymMBAProductField, ReadsTheTopXorWeightSeparatelyAtEachUse) {
  for (unsigned W : {3u, 4u}) {
    const unsigned High = 1u << (W - 1), Mask = 2 * High - 1;
    for (unsigned K : {High, High / 2, High / 4}) {
      SCOPED_TRACE(W);
      SCOPED_TRACE(K);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
      auto Scale = C.mkConst(W, K);
      auto V = C.mkAdd(X, C.mkMul(Scale, C.mkXor(X, Y)));
      auto D = C.mkAShr(Y, X);
      auto Body = [&](SymRef Word, SymRef Low, SymRef Gates) {
        auto Field = C.mkZExt(C.mkExtract(Low, 1, W - 2), W);
        return C.mkXor({Word, Field, D, Gates});
      };
      auto In = shiftedGateProduct(C, X, Y,
                                   Body(V, V, C.mkAnd(C.mkNot(X), C.mkNot(Y))));
      // The same V feeds a whole word and a field ending one bit earlier.
      // XOR acts as addition at the last observed bit, not the one below.
      auto Line = C.mkAdd(C.mkMul(C.mkConst(W, K + 1), X), C.mkMul(Scale, Y));
      auto Low = K == High ? X : K == High / 2 ? Line : V;
      auto Expected = C.mkMul(C.mkAdd(X, Y), Body(K == High ? Line : V, Low,
                                                  C.mkNot(C.mkOr(X, Y))));
      MBAOptions O;
      O.VerifySamples = 0;
      for (unsigned Limit : {128u, 512u, 65536u}) {
        O.MaxWork = Limit;
        auto R = simplifyMBADeep(C, In, O);
        EXPECT_LE(R.Work, Limit);
        if (Limit == 512) {
          EXPECT_EQ(R.Expr, Expected);
          EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
          EXPECT_LT(R.Work, Limit);
        }
        SymEvalPlan Result(C, R.Expr);
        for (unsigned A = 0; A <= Mask; ++A)
          for (unsigned B = 0; B <= Mask; ++B) {
            const unsigned U = (A + K * (A ^ B)) & Mask;
            const unsigned Field = (U >> 1) & (High / 2 - 1);
            const unsigned Shift = ((B & High) ? B | ~Mask : B) >> A;
            const unsigned Value = U ^ Field ^ Shift ^ (~A & ~B);
            ASSERT_EQ(Result.evalU64({A, B}), ((A + B) * Value) & Mask);
          }
      }
    }
  }
}

TEST(SymMBAProductField, ReopensShiftedFactorsAfterALocalCompletion) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4), D = C.mkAShr(X, Y);
  auto V = C.mkAdd(X, C.mkXor(X, Y));
  auto Field = C.mkZExt(C.mkExtract(V, 1, 2), 4);
  auto Tail = C.mkAdd({X, D, C.mkNot(C.mkOr(X, D))});
  auto In = shiftedGateProduct(C, X, Y, C.mkXor(Field, Tail));
  MBARewriteCache Cache(C);
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 512;
  auto First = simplifyMBADeep(C, In, O, Cache);
  EXPECT_LT(First.Work, O.MaxWork);
  auto Same = simplifyMBADeep(C, In, O, Cache);
  EXPECT_EQ(Same.Expr, First.Expr);
  EXPECT_EQ(Same.Work, 1u);
  EXPECT_EQ(Cache.reusedCompletions(), 1u);
  O.MaxWork = 65536;
  auto Cold = simplifyMBADeep(C, In, O);
  auto Hot = simplifyMBADeep(C, In, O, Cache);
  EXPECT_LT(Cold.SizeAfter, First.SizeAfter);
  EXPECT_EQ(Hot.Expr, Cold.Expr);
  EXPECT_EQ(Cache.reusedRoots(), 0u);
}
TEST(SymMBAProductField, KeepsInnerCarryAndSharedMaskSumsVisible) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8);
  auto A = C.mkVar("a", 8), B = C.mkVar("b", 8), T = C.mkVar("t", 8);
  auto Count = C.mkZExt(C.mkExtract(T, 1, 3), 8);
  auto Shift = C.mkShl(X, Count);
  auto Both = C.mkAnd(A, B), Either = C.mkOr(A, B), Parity = C.mkXor(A, B);
  auto Sum = C.mkAdd(A, B);
  auto Check = [&](SymRef Inner, SymRef Reduced) {
    auto In = shiftedGateProduct(C, Y, Z, C.mkXor(Inner, Shift));
    auto Expected = C.mkMul(C.mkAdd(Y, Z), C.mkXor(Reduced, Shift));
    for (unsigned Limit : {128u, 512u}) {
      MBAOptions O;
      O.MaxWork = Limit;
      auto Out = simplifyMBADeep(C, In, O);
      EXPECT_EQ(Out.Expr, Expected);
      EXPECT_LE(Out.Work, Limit);
    }
  };
  Check(C.mkAdd(Parity, C.mkMul(C.mkConst(8, 2), Both)), Sum);
  Check(C.mkAdd(Either, Both), Sum);
  Check(C.mkAdd(Parity, Both), Either);
}

TEST(SymMBAProductField, CollectsInvertedShiftInputsAndFlatComplements) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Z = C.mkVar("z", 8);
  auto A = C.mkVar("a", 8), B = C.mkVar("b", 8), T = C.mkVar("t", 8);
  auto Count = C.mkZExt(C.mkExtract(T, 1, 3), 8);
  auto Shift = C.mkShl(X, Count), High = C.mkConst(8, 128);
  auto Check = [&](SymRef Inner, SymRef Short) {
    auto In = shiftedGateProduct(C, Y, Z, C.mkXor(Inner, Shift));
    auto Expected = C.mkMul(C.mkAdd(Y, Z), C.mkXor(Short, Shift));
    MBAOptions O;
    O.MaxWork = 512;
    auto R = simplifyMBADeep(C, In, O);
    EXPECT_EQ(R.Expr, Expected);
    EXPECT_LT(R.Work, O.MaxWork);
  };
  auto NA = C.mkNot(A), NB = C.mkNot(B);
  Check(C.mkSub(NA, NB), C.mkSub(B, A));
  Check(C.mkAdd({NA, A, B}), C.mkAdd(C.mkOnes(8), B));
  Check(C.mkAdd({NA, C.mkMul(High, C.mkXor(A, NB)), C.mkConst(8, 129)}),
        C.mkAdd(C.mkMul(C.mkConst(8, 127), A), C.mkMul(High, B)));
}

TEST(SymMBAProductField, CombinesBothExplicitGateWeightsAcrossLimbPairs) {
  for (unsigned W : {64u, 65u, 127u, 128u, 129u, 256u, 257u, 8193u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), P = C.mkVar("p", W),
         T = C.mkVar("t", W);
    auto Tail = C.mkMul(T, X);
    auto L = C.mkNot(C.mkAnd(X, Y)), R = C.mkOr(C.mkNot(X), C.mkNot(Y));
    auto Top = llvm::APInt::getOneBitSet(W, W - 1);
    auto Check = [&](llvm::APInt K, llvm::APInt H) {
      auto U = C.mkMul({P, L, C.mkConst(K)});
      auto V = C.mkMul({P, R, C.mkConst(H)});
      auto In = C.mkAdd({Tail, U, V});
      auto Sum = K + H;
      auto Result = [&](SymRef Gate, llvm::APInt N) {
        return C.mkAdd(Tail, C.mkMul({C.mkConst(N), P, Gate}));
      };
      auto Want = Result(L, Sum), Other = Result(R, Sum);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Want, {}));
      EXPECT_FALSE(
          detail::proveGateProductIdentity(C, In, Result(L, Sum ^ Top), {}));
      EXPECT_FALSE(
          detail::proveGateProductIdentity(C, In, C.mkAdd(Want, Y), {}));
      MBAOptions O;
      O.MaxWork = 128;
      auto Out = simplifyMBADeep(C, In, O);
      EXPECT_TRUE(Out.Expr == Want || Out.Expr == Other);
      EXPECT_LT(Out.Work, O.MaxWork);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Out.Expr, O));
    };
    auto K = Top + 13;
    Check(K, -K);
    Check(K, (-K) ^ Top);
    Check(K, 1 - K);
    if (W > 128) {
      // All high bits are complementary, but there was no carry
      // out of the low word. The result is -2^64, not zero.
      auto Bit = llvm::APInt::getOneBitSet(W, 64);
      K = Top + Bit;
      Check(K, (-K) - Bit);
      Check(K, -K);
    }
  }
}

TEST(SymMBAProductField, OppositeGatesTakeTheDifferenceOfTheirScales) {
  for (unsigned W : {8u, 65u, 128u, 193u, 1025u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), P = C.mkVar("p", W),
         T = C.mkVar("t", W);
    auto Tail = C.mkMul(T, X), L = C.mkXor(X, Y), R = C.mkNot(L);
    auto K = llvm::APInt::getOneBitSet(W, W - 1) + 5;
    auto Term = [&](llvm::APInt A, SymRef V) {
      return C.mkMul({C.mkConst(A), P, V});
    };
    auto Check = [&](SymRef Input, SymRef Expected) {
      MBAOptions O;
      O.MaxWork = 128;
      EXPECT_TRUE(detail::proveGateProductIdentity(C, Input, Expected, O));
      EXPECT_FALSE(detail::proveGateProductIdentity(C, Input, Tail, O));
      EXPECT_FALSE(
          detail::proveGateProductIdentity(C, Input, C.mkAdd(T, Expected), O));
      auto Out = simplifyMBADeep(C, Input, O);
      EXPECT_EQ(Out.Expr, Expected);
      EXPECT_LT(Out.Work, O.MaxWork);
    };
    auto Append = [&](SymRef S) { return C.mkAdd(Tail, C.mkMul(P, S)); };
    auto In = C.mkAdd({Tail, C.mkMul(P, L), Term(K, R)});
    Check(In, Append(C.mkNot(C.mkMul(C.mkConst(1 - K), R))));
    auto H = -K;
    auto Both = C.mkAdd({Tail, Term(K, L), Term(H, R)});
    Check(Both, Append(C.mkAdd(C.mkMul(C.mkConst(K - H), L), C.mkConst(-H))));
  }
}

TEST(SymMBAProductField, EqualScalesOnOppositeGatesLeaveTheNegativeBias) {
  for (unsigned W : {8u, 65u, 129u, 1025u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), T = C.mkVar("t", W);
    auto D = C.mkVar("d", W), F = C.mkAdd(X, D), Tail = C.mkMul(T, X);
    auto Gate = C.mkXor(X, Y);
    auto Check = [&](SymRef P, llvm::APInt K) {
      auto Scale = C.mkConst(K);
      auto A = C.mkMul({Scale, P, Gate});
      auto B = C.mkMul({Scale, P, C.mkNot(Gate)});
      auto In = C.mkAdd({Tail, A, B});
      auto Expected = C.mkAdd(Tail, C.mkMul(C.mkConst(-K), P));
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Expected, {}));
      EXPECT_FALSE(detail::proveGateProductIdentity(C, In, Tail, {}));
      EXPECT_FALSE(detail::proveGateProductIdentity(
          C, In, C.mkAdd(Tail, C.mkMul(C.mkConst(1 - K), P)), {}));
      EXPECT_FALSE(detail::proveGateProductIdentity(
          C, C.mkAdd({Tail, A, C.mkMul({Scale, P, C.mkOr(X, Y)})}), Expected,
          {}));
      MBAOptions O;
      O.MaxWork = 128;
      auto Out = simplifyMBADeep(C, In, O);
      EXPECT_EQ(Out.Expr, Expected);
      EXPECT_LT(Out.Work, O.MaxWork);
    };
    Check(D, llvm::APInt(W, 3));
    Check(F, llvm::APInt::getAllOnes(W));
  }
}

TEST(SymMBAProductField, ReusesTwoHighScalesRatherThanReopeningAField) {
  constexpr unsigned W = 32769;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), P = C.mkVar("p", W),
       T = C.mkVar("t", W);
  auto Tail = C.mkMul(X, T);
  auto Top = llvm::APInt::getOneBitSet(W, W - 1);
  auto K = Top + 13, H = llvm::APInt::getOneBitSet(W, 64) - K;
  auto L = C.mkNot(C.mkAnd(X, Y)), R = C.mkOr(C.mkNot(X), C.mkNot(Y));
  auto U = C.mkMul({P, L, C.mkConst(K)}), V = C.mkMul({P, R, C.mkConst(H)});
  auto In = C.mkAdd({Tail, U, V});
  auto Expected = C.mkAdd(Tail, C.mkMul({P, L, C.mkConst(K + H)}));
  MBAOptions O;
  O.MaxWork = 128;
  auto Result = simplifyMBADeep(C, In, O);
  EXPECT_EQ(Result.Expr, Expected);
  EXPECT_LT(Result.Work, O.MaxWork);
  EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Expected, O));
  EXPECT_FALSE(detail::proveGateProductIdentity(C, In, Tail, O));

  auto Right = C.mkMul({P, C.mkNot(L), C.mkConst(H)});
  auto Difference = C.mkAdd({Tail, U, Right});
  auto Other =
      C.mkMul(P, C.mkAdd(C.mkConst(-H), C.mkMul(C.mkConst(K - H), C.mkNot(L))));
  auto Want =
      C.mkMul(P, C.mkAdd(C.mkConst(-K), C.mkMul(C.mkConst(H - K), C.mkNot(L))));
  auto D = simplifyMBADeep(C, Difference, O);
  EXPECT_EQ(D.Expr, C.mkAdd(Tail, Want));
  EXPECT_LT(D.Work, O.MaxWork);
  EXPECT_TRUE(detail::proveGateProductIdentity(C, Difference, D.Expr, O));
  EXPECT_FALSE(
      detail::proveGateProductIdentity(C, Difference, C.mkAdd(Tail, Other), O));
}

TEST(SymMBAProductField, FieldSurvivorsStillExposeTheirInnerArithmetic) {
  for (unsigned W : {4u, 8u, 65u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto P = C.mkVar("p", W), Q = C.mkVar("q", W), H = C.mkVar("h", W);
    auto U = C.mkSExt(C.mkExtract(X, 1, 2), W),
         V = C.mkZExt(C.mkExtract(Y, 0, 3), W);
    auto Parity = C.mkXor(U, V), High = C.mkAnd(U, V), Cover = C.mkOr(U, V);
    auto L = C.mkMul(H, C.mkXor(P, C.mkNot(Q)));
    auto R = C.mkMul(H, C.mkNot(C.mkXor(P, Q)));
    auto Check = [&](SymRef Inner, SymRef Target) {
      auto In = C.mkAdd(C.mkSub(L, R), C.mkMul(Parity, Inner));
      MBAOptions O;
      O.MaxWork = 512;
      auto Out = simplifyMBADeep(C, In, O);
      EXPECT_LE(Out.SizeAfter, C.readabilityCost(C.mkMul(Parity, Target)));
      EXPECT_LT(Out.Work, O.MaxWork);
    };
    Check(C.mkAdd(Cover, High), C.mkAdd(U, V));
    Check(C.mkAdd(Parity, High), Cover);
    Check(C.mkAnd(C.mkNot(U), C.mkNot(V)), C.mkNot(Cover));
  }
}

TEST(SymMBAProductField,
     RechecksTopDigitProductsAndOffsetsInTheSurvivingField) {
  for (unsigned W : {8u, 129u, 8193u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W),
         P = C.mkVar("p", W);
    auto A = C.mkVar("a", W), B = C.mkVar("b", W), S = C.mkVar("s", W);
    auto Left = C.mkAdd(A, C.mkMul(X, Z)), Right = C.mkAdd(B, C.mkMul(Y, Z));
    auto L = C.mkXor(Left, Right), R = C.mkNot(L);
    auto K = C.mkConst(W, 9);
    auto Top = llvm::APInt::getSignMask(W);
    auto TailWord = C.mkAdd({C.mkOne(W), X, Y});
    auto Tail = C.mkMul(S, TailWord);
    auto Short = C.mkMul(S, C.mkSub(X, C.mkNot(Y)));
    auto Input = [&](llvm::APInt D) {
      auto H = C.mkConst(9 - D);
      return C.mkAdd({Tail, C.mkMul({K, P, L}), C.mkMul({H, P, R})});
    };
    auto Joined = C.mkAdd(C.mkXor(A, B), C.mkMul(Z, C.mkAdd(X, Y)));
    auto Want = [&](llvm::APInt D, SymRef Word, SymRef Rest) {
      auto Inner = C.mkAdd(C.mkConst(D - 9), C.mkMul(C.mkConst(D), Word));
      return C.mkAdd(Rest, C.mkMul(P, Inner));
    };
    auto In = Input(Top), Expected = Want(Top, Joined, Short);
    MBAOptions O;
    O.MaxWork = 128;
    EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Expected, O));
    EXPECT_FALSE(detail::proveGateProductIdentity(
        C, In, Want(Top, C.mkXor(A, B), Short), O));
    EXPECT_FALSE(detail::proveGateProductIdentity(
        C, In, Want(Top, Joined, C.mkMul(S, C.mkSub(X, Y))), O));
    auto Under = Top.lshr(1);
    EXPECT_FALSE(detail::proveGateProductIdentity(
        C, Input(Under), Want(Under, Joined, Short), O));
    for (unsigned Limit : {128u, 65536u}) {
      O.MaxWork = Limit;
      auto Out = simplifyMBADeep(C, In, O);
      EXPECT_EQ(Out.Expr, Expected);
      EXPECT_LT(Out.Work, Limit);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Out.Expr, O));
    }
  }
}

TEST(SymMBAProductField, TransfersOnlyTheExactMissingColumnToAResidualProduct) {
  for (unsigned W : {2u, 8u, 65u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), P = C.mkVar("p", W),
         A = C.mkVar("a", W);
    auto Or = C.mkOr(X, Y), Parity = C.mkXor(X, Y), Both = C.mkAnd(X, Y);
    auto Negative = C.mkOnes(W), Wrong = C.mkConst(llvm::APInt::getAllOnes(W) ^
                                                   llvm::APInt::getSignMask(W));
    auto Input = [&](SymRef H, SymRef Low, SymRef K, SymRef J) {
      auto Tail = C.mkMul(H, C.mkAdd(A, C.mkMul(J, P)));
      return C.mkAdd({C.mkMul(P, Or), C.mkMul({K, P, Low}), Tail});
    };
    auto Check = [&](SymRef H, SymRef L) {
      auto In = Input(H, L, Negative, Negative);
      auto Expected = C.mkMul(H, A);
      MBAOptions O;
      O.MaxWork = 128;
      auto Out = simplifyMBADeep(C, In, O);
      EXPECT_EQ(Out.Expr, Expected);
      EXPECT_LT(Out.Work, O.MaxWork);
      EXPECT_TRUE(detail::proveGateProductIdentity(C, In, Expected, O));
      EXPECT_FALSE(detail::proveGateProductIdentity(
          C, Input(L, L, Negative, Negative), Expected, O));
      EXPECT_FALSE(detail::proveGateProductIdentity(
          C, Input(H, L, Wrong, Negative), Expected, O));
      EXPECT_FALSE(detail::proveGateProductIdentity(
          C, Input(H, L, Negative, Wrong), Expected, O));
      EXPECT_FALSE(detail::proveGateProductIdentity(C, In, C.mkMul(H, P), O));
      detail::WorkBudget Tiny(1);
      auto Status = detail::ProductFold::Partial;
      EXPECT_EQ(detail::foldProductSlices(C, In, O, Tiny, Status), In);
    };
    Check(Both, Parity);
    Check(Parity, Both);
  }
}

TEST(SymMBAProductField, RecoversPartitionPowerWithALowerDegreeProduct) {
  for (unsigned W : {2u, 4u, 67u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto Word = W <= 64 ? C.mkAdd(X, Y) : X;
    auto A = C.mkAnd(Word, Z), B = C.mkAnd(Word, C.mkNot(Z));
    auto Tail = C.mkMul(C.mkNeg(C.mkConst(W, 3)), C.mkMul(A, B));
    auto Coeff = llvm::APInt(W, 6, false, true);
    auto Input = [&](const llvm::APInt &K) {
      return C.mkAdd({C.mkMul({A, A, A, A}),
                      C.mkMul({C.mkConst(W, 4), A, A, A, B}),
                      C.mkMul({C.mkConst(K), A, A, B, B}),
                      C.mkMul({C.mkConst(W, 4), A, B, B, B}),
                      C.mkMul({B, B, B, B}), Tail});
    };
    auto In = Input(Coeff);
    auto Expected = C.mkAdd(C.mkMul({Word, Word, Word, Word}), Tail);
    MBAOptions O;
    O.MaxWork = 128;
    auto R = simplifyMBADeep(C, In, O);
    EXPECT_EQ(R.Expr, Expected);
    EXPECT_LT(R.Work, O.MaxWork);
    if (W > 64) {
      auto Off = Input(Coeff ^ llvm::APInt::getOneBitSet(W, 64));
      EXPECT_TRUE(detail::provePartitionIdentity(C, In, Expected, O));
      EXPECT_FALSE(detail::provePartitionIdentity(C, Off, Expected, O));
      detail::WorkBudget Budget(O.MaxWork);
      auto Status = detail::ProductFold::Partial;
      EXPECT_NE(detail::foldPartitionPowers(C, Off, O, Budget, Status),
                Expected);
    }
  }
}

TEST(SymMBAProductField, CollectsAnImplicitMiddleSquareCorrection) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto A = C.mkAnd(X, Y), B = C.mkAnd(X, C.mkNot(Y));
  auto AB = C.mkMul(A, B);
  auto In = C.mkAdd({C.mkMul(A, A), C.mkMul(B, B), AB});
  auto Expected = C.mkAdd(C.mkMul(X, X), C.mkNeg(AB));
  MBAOptions O;
  O.VerifySamples = 0;
  O.MaxWork = 128;
  auto R = simplifyMBADeep(C, In, O);
  EXPECT_EQ(R.Expr, Expected);
  EXPECT_LT(R.Work, O.MaxWork);
  SymEvalPlan Plan(C, R.Expr);
  for (unsigned U = 0; U < 16; ++U)
    for (unsigned V = 0; V < 16; ++V)
      ASSERT_EQ(Plan.evalU64({U, V}), (U * U - (U & V) * (U & ~V)) & 15);
}

TEST(SymMBAProductField, PreservesParityAndSquaresAcrossSearchBudgets) {
  for (unsigned W : {2u, 3u, 8u, 64u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto S = C.mkOr(X, Z), P = C.mkXor(X, Z), A = C.mkXor(Y, Z);
    auto F = C.mkAdd(A, C.mkAnd(P, Y)), Tail = C.mkMul(X, Y);
    auto K = C.mkConst(W, uint64_t{1} << (W - 1));
    auto L = C.mkConst(W, uint64_t{1} << (W - 2));
    auto In = C.mkAdd({C.mkMul({L, S, S}), C.mkMul({K, P, F, F}), Tail});
    auto Want = C.mkAdd({C.mkMul(L, C.mkAnd(S, C.mkOne(W))),
                         C.mkMul({K, P, C.mkAdd(A, Y)}), Tail});
    MBAOptions O;
    for (unsigned M : {128u, 512u, 10000u}) {
      O.MaxWork = M;
      auto R = simplifyMBADeep(C, In, O);
      EXPECT_EQ(R.Expr, Want);
      EXPECT_LT(R.Work, M);
    }
    if (W == 3) {
      auto Extra =
          C.mkAdd({C.mkMul({L, S, S}), C.mkMul({K, P, Y, F, F}), Tail});
      auto Shifted = C.mkAdd({C.mkMul({L, S, S}), C.mkMul({L, P, F, F}), Tail});
      O.MaxWork = 128;
      O.VerifySamples = 0;
      auto Third = simplifyMBADeep(C, Extra, O);
      auto Other = simplifyMBADeep(C, Shifted, O);
      SymEvalPlan Plan(C, Want), Three(C, Third.Expr), Below(C, Other.Expr);
      for (unsigned U = 0; U < 8; ++U)
        for (unsigned V = 0; V < 8; ++V)
          for (unsigned T = 0; T < 8; ++T) {
            auto G = U | T, H = U ^ T, N = (V ^ T) + (H & V);
            auto Base = 2 * G * G + U * V;
            ASSERT_EQ(Plan.evalU64({U, V, T}), (Base + 4 * H * N * N) & 7);
            ASSERT_EQ(Three.evalU64({U, V, T}), (Base + 4 * H * V * N * N) & 7);
            ASSERT_EQ(Below.evalU64({U, V, T}), (Base + 2 * H * N * N) & 7);
          }
    }
  }
}

TEST(SymMBAProductField, SharesOnlyTheObservedLowWord) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto B = C.mkAdd({C.mkMul(X, X), C.mkMul(X, Y), C.mkMul(Y, Y)});
  auto K = [&](unsigned N) { return C.mkConst(4, N); };
  auto Check = [&](unsigned Bits, bool Signed, unsigned Bias, unsigned Offset,
                   unsigned Mask) {
    SCOPED_TRACE(::testing::Message() << Bits << ':' << Signed << ':' << Bias
                                      << ':' << Offset << ':' << Mask);
    auto Low = C.mkExtract(C.mkAdd(B, K(Bias)), Offset, Bits);
    auto View = Signed ? C.mkSExt(Low, 4) : C.mkZExt(Low, 4);
    auto Masked = C.mkAnd(B, K(Mask));
    auto In = C.mkAdd(C.mkMul(X, View), C.mkMul(Y, Masked));
    const unsigned Field = (1u << Bits) - 1;
    const bool Same = !Bias && !Offset && Mask == Field;
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    detail::WorkBudget Budget(Opts.MaxWork);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, In, Opts, Budget, Status);
    if (Same) {
      // The low extraction distributed into the arithmetic operands.
      ASSERT_EQ(C.op(Low), SymOp::Add);
      EXPECT_EQ(Status, detail::ProductFold::Local);
      EXPECT_LT(Budget.used(), Opts.MaxWork);
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(In));
      if (!Signed || Bits == 1)
        EXPECT_EQ(Out, C.mkMul(Masked, Signed ? C.mkSub(Y, X) : C.mkAdd(Y, X)));

      Opts.MaxTableBytes = 0;
      detail::WorkBudget Empty(Opts.MaxWork);
      Status = detail::ProductFold::Partial;
      EXPECT_EQ(detail::foldProductSlices(C, In, Opts, Empty, Status), In);
    }
    SymEvalPlan Plan(C, Out);
    bool Witness = false;
    for (unsigned A = 0; A < 16; ++A)
      for (unsigned D = 0; D < 16; ++D) {
        const unsigned Raw = (A * A + A * D + D * D) & 15;
        unsigned V = (((Raw + Bias) & 15) >> Offset) & Field;
        if (Signed && (V & (1u << (Bits - 1))))
          V |= ~Field;
        const unsigned Expected = (A * V + D * (Raw & Mask)) & 15;
        ASSERT_EQ(Plan.evalU64({A, D}), Expected);
        Witness |= Expected != (((A + D) * (Raw & Mask)) & 15);
      }
    EXPECT_EQ(Witness, Signed || !Same);
  };
  Check(3, false, 0, 0, 7);
  Check(1, true, 0, 0, 1);
  Check(3, true, 0, 0, 7);
  Check(3, false, 1, 0, 7);
  Check(3, false, 0, 1, 7);
  Check(3, false, 0, 0, 3);
}

TEST(SymMBAProductField, KeepsTheShiftFillInsideASignedLowWord) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto N = C.mkConst(4, 3);
  for (bool Signed : {false, true}) {
    auto Shift = Signed ? C.mkAShr(X, N) : C.mkLShr(X, N);
    auto B = C.mkMul(Shift, Y);
    auto High = C.mkSExt(C.mkExtract(B, 0, 3), 4);
    auto Masked = C.mkAnd(B, C.mkConst(4, 7));
    auto In = C.mkAdd(C.mkMul(X, High), C.mkMul(Y, Masked));
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(In));
    EXPECT_LT(Budget.used(), 128u);
    SymEvalPlan Plan(C, Out);
    for (unsigned A = 0; A < 16; ++A)
      for (unsigned D = 0; D < 16; ++D) {
        const unsigned Fill = Signed ? 0u - (A >> 3) : A >> 3;
        const unsigned Word = (Fill * D) & 7;
        const unsigned Sign = (Word ^ 4u) - 4u;
        ASSERT_EQ(Plan.evalU64({A, D}), (A * Sign + D * Word) & 15);
      }
  }
}

TEST(SymMBAProductField,
     KeepsFullShiftCountsAndOffsetSignBitsAfterCancellation) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5), Z = C.mkVar("z", 5),
       P = C.mkVar("p", 5);
  auto L = C.mkOr(X, Y), R = C.mkNot(C.mkAnd(C.mkNot(X), C.mkNot(Y)));
  auto Check = [&](SymRef Tail, auto Reference) {
    auto In = C.mkAdd({C.mkMul(P, L), C.mkMul({C.mkOnes(5), P, R}), Tail});
    SCOPED_TRACE(C.toString(In));
    for (unsigned Limit : {128u, 512u}) {
      SCOPED_TRACE(Limit);
      MBAOptions O;
      O.VerifySamples = 0;
      O.MaxWork = Limit;
      detail::WorkBudget Budget(Limit);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, O, Budget, Status);
      EXPECT_LE(Budget.used(), Limit);
      SymEvalPlan Plan(C, Out);
      for (unsigned A = 0; A < 32; ++A)
        for (unsigned B = 0; B < 32; ++B)
          for (unsigned D : {0u, 3u, 16u, 31u})
            ASSERT_EQ(Plan.evalU64({A, B, D, 1}), Reference(A, B, D) & 31);
    }
  };
  auto Field = [](unsigned N) {
    const unsigned Bits = (N >> 1) & 3;
    return (Bits ^ 2u) - 2u;
  };
  // At x=1, y=0 the shared word is 9. Only its masked use may read
  // it as 1: shifting by 9 must still clear the word or fill its sign.
  auto E = C.mkAdd(X, C.mkMul(C.mkConst(5, 8), C.mkAdd(X, Y)));
  auto Low = C.mkAnd(E, C.mkConst(5, 5));
  auto Sign = C.mkSExt(C.mkExtract(Y, 1, 2), 5);
  for (bool Arithmetic : {false, true}) {
    auto Shift = Arithmetic ? C.mkAShr(Z, E) : C.mkLShr(Z, E);
    Check(C.mkMul(Low, C.mkXor(Shift, Sign)), [&](unsigned A, unsigned B,
                                                  unsigned D) {
      const unsigned Count = (A + 8 * (A + B)) & 31;
      const uint64_t Word = Arithmetic && (D & 16) ? D | ~uint64_t{31} : D;
      return (Count & 5) * ((Word >> Count) ^ Field(B));
    });
  }
  // The high bit of the sign copy observes bit two, not bit one,
  // of its source. At x=1, y=0, z=3 the product is 16, not zero.
  auto U = C.mkAdd(X, C.mkMul(C.mkConst(5, 4), C.mkAdd(X, Y)));
  auto Copy = C.mkSExt(C.mkExtract(U, 1, 2), 5);
  Check(C.mkMul(C.mkAnd(Copy, C.mkConst(5, 16)), C.mkLShr(Z, Y)),
        [&](unsigned A, unsigned B, unsigned D) {
          return (Field(A + 4 * (A + B)) & 16) * (D >> B);
        });
}

TEST(SymMBAProductField, KeepsSharedHighLimbErrorsInBothWeightedColumns) {
  for (unsigned W : {129u, 193u, 257u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), P = C.mkVar("p", W),
         A = C.mkVar("a", W);
    auto L = C.mkOr(X, Y), R = C.mkNot(C.mkAnd(C.mkNot(X), C.mkNot(Y)));
    auto Both = C.mkAnd(X, Y), Parity = C.mkXor(X, Y);
    const llvm::APInt Zero(W, 0), One(W, 1);
    auto U = llvm::APInt::getLowBitsSet(W, 64);
    auto Check = [&](const llvm::APInt &Error) {
      // The low limbs still cancel. Both expressions must retain
      // -Error * p * (x | y), even when the two negative scales agree.
      auto Weighted =
          C.mkAdd({C.mkMul({C.mkConst(U), P, L}),
                   C.mkMul({C.mkConst(-U - Error), P, R}), C.mkMul(A, X)});
      auto K = C.mkConst(-One - Error);
      auto Transfer = C.mkAdd({C.mkMul(P, L), C.mkMul({K, P, Both}),
                               C.mkMul(C.mkAdd(A, C.mkMul(K, P)), Parity)});
      // Try the bounded high-limb scan as well as full-width addition.
      for (size_t Bytes : {44 * sizeof(SymRef), size_t(4096)}) {
        SCOPED_TRACE(Bytes);
        MBAOptions O;
        O.VerifySamples = 0;
        O.MaxTableBytes = Bytes;
        O.MaxWork = 128;
        auto Fold = [&](SymRef In) {
          detail::WorkBudget Budget(O.MaxWork);
          auto Status = detail::ProductFold::Partial;
          auto Out = detail::foldProductSlices(C, In, O, Budget, Status);
          EXPECT_LE(Budget.used(), O.MaxWork);
          return Out;
        };
        auto Sum = Fold(Weighted), Moved = Fold(Transfer);
        auto Verify = [&](const llvm::APInt &S, const llvm::APInt &T,
                          const llvm::APInt &M, const llvm::APInt &N) {
          auto Residue = Error * M * (S | T);
          EXPECT_EQ(C.eval(Sum, {S, T, M, N}), N * S - Residue);
          EXPECT_EQ(C.eval(Moved, {S, T, M, N}), N * (S ^ T) - Residue);
        };
        Verify(One, Zero, One, Zero);
        Verify(One, One, One, Zero);
        Verify(U, llvm::APInt::getSignMask(W) | One, U, ~U);
      }
    };
    Check(Zero);
    // Perturb each interior limb in turn and the one-bit top limb.
    for (unsigned Bit = 64; Bit < W; Bit += 64) {
      SCOPED_TRACE(Bit);
      Check(llvm::APInt::getOneBitSet(W, Bit));
    }
  }
}

TEST(SymMBAProductField, JoinsCarriesBeforeProjectingTheCommonWindow) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto Low = C.mkExtract(C.mkAdd(X, Y), 1, 3);
  for (bool Signed : {false, true}) {
    auto Window = Signed ? C.mkSExt(Low, 5) : C.mkZExt(Low, 5);
    auto In = shiftedGateProduct(C, X, Y, Window);
    auto Want = C.mkMul(Window, C.mkAdd(X, Y));
    for (unsigned Limit : {128u, 512u}) {
      MBAOptions O;
      O.MaxWork = Limit;
      O.VerifySamples = 0;
      detail::WorkBudget Budget(Limit);
      auto Status = detail::ProductFold::Partial;
      auto Out = detail::foldProductSlices(C, In, O, Budget, Status);
      EXPECT_EQ(Out, Want);
      EXPECT_LT(Budget.used(), Limit);
      SymEvalPlan Check(C, Out);
      for (unsigned A = 0; A < 32; ++A)
        for (unsigned B = 0; B < 32; ++B) {
          const auto Field = ((A + B) >> 1) & 7;
          const auto Scale = Signed ? ((Field ^ 4u) - 4u) : Field;
          ASSERT_EQ(Check.evalU64({A, B}), ((A + B) * Scale) & 31);
        }
    }
  }
}

TEST(SymMBAProductField, KeepsXorPolarityAndSignedShiftMasksLocal) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto Both = C.mkXor(C.mkNot(X), C.mkNot(Y));
  auto Field = C.mkExtract(C.mkAdd(X, Y), 1, 3);
  auto Count = C.mkAnd(C.mkConst(5, 3), C.mkSExt(Field, 5));
  auto In = shiftedGateProduct(C, X, Y, C.mkShl(Both, Count));
  auto Want =
      C.mkMul(C.mkAdd(X, Y),
              C.mkShl(C.mkXor(X, Y), C.mkZExt(C.mkExtract(Field, 0, 2), 5)));
  MBAOptions O;
  O.VerifySamples = 0;
  for (unsigned Limit : {128u, 512u}) {
    O.MaxWork = Limit;
    auto R = simplifyMBADeep(C, In, O);
    EXPECT_EQ(R.Expr, Want);
    EXPECT_LT(R.Work, Limit);
    SymEvalPlan Check(C, R.Expr);
    for (unsigned A = 0; A < 32; ++A)
      for (unsigned B = 0; B < 32; ++B) {
        const unsigned N = ((A + B) >> 1) & 3;
        ASSERT_EQ(Check.evalU64({A, B}), ((A + B) * ((A ^ B) << N)) & 31);
      }
  }
}

TEST(SymMBAProductField, RetainsExactlyTheLiveMixedPowerCoefficient) {
  for (unsigned W : {5u, 64u, 65u, 129u, 257u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto A = C.mkAnd(X, Y), B = C.mkAnd(X, C.mkNot(Y));
    auto Fourth = C.mkMul({X, X, X, X});
    for (unsigned Lost : {0u, 1u, 2u, 3u}) {
      SCOPED_TRACE(Lost);
      auto Delta = llvm::APInt::getOneBitSet(W, W - 1 - Lost);
      auto D = C.mkConst(Delta);
      auto Tail = C.mkMul({D, A, B});
      auto In = C.mkAdd({C.mkMul({A, A, A, A}),
                         C.mkMul({C.mkConst(W, 4), A, A, A, B}),
                         C.mkMul({C.mkConst(Delta + 6), A, A, B, B}),
                         C.mkMul({C.mkConst(W, 4), A, B, B, B}),
                         C.mkMul({B, B, B, B}), Tail});
      auto Want = Lost ? C.mkAdd(Fourth, Tail) : Fourth;
      if (Lost >= 2)
        Want = C.mkAdd(Want, C.mkMul({D, A, A, B, B}));
      MBAOptions O;
      O.MaxWork = 128;
      O.VerifySamples = 0;
      auto R = simplifyMBADeep(C, In, O);
      EXPECT_EQ(R.Expr, Want);
      EXPECT_LT(R.Work, O.MaxWork);
      // Split 3 into disjoint 1 and 2. AB loses one top bit,
      // but the square of AB loses two.
      auto U = llvm::APInt(W, 3), V = llvm::APInt(W, 1);
      EXPECT_EQ(C.eval(R.Expr, {U, V}), Delta * 6 + 81);
      EXPECT_EQ(C.eval(R.Expr, {U, U}), llvm::APInt(W, 81, false, true));
    }
  }
}

TEST(SymMBAProductField, RechecksShiftPolarityAfterFactoringALowWord) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto K = [&](unsigned N) { return C.mkConst(4, N); };
  auto Common = C.mkShl(Y, C.mkAnd(X, K(3)));
  for (bool Flip : {false, true}) {
    SCOPED_TRACE(Flip);
    auto Shift = C.mkLShr(C.mkNot(X), K(2));
    auto Gate = C.mkXor(C.mkNot(X), Flip ? C.mkNot(Y) : Y);
    auto Word = C.mkAdd(C.mkMul(Shift, Common), C.mkMul(Gate, Common));
    auto Narrow = C.mkSExt(C.mkExtract(Word, 0, 3), 4);
    auto Mask = C.mkAnd(Word, K(7));
    auto In = C.mkAdd(C.mkMul(X, Narrow), C.mkMul(Y, Mask));
    auto Status = detail::ProductFold::Partial;
    detail::WorkBudget Budget(1024);
    auto Out = detail::foldProductSlices(C, In, {}, Budget, Status);
    EXPECT_EQ(Status, detail::ProductFold::Local);
    auto Factored = C.mkMul(Common, C.mkAdd(Shift, Gate));
    auto Ref = C.mkSExt(C.mkExtract(Factored, 0, 3), 4);
    auto Expected = C.mkAdd(C.mkMul(X, Ref), C.mkMul(Y, Mask));
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Expected));
    EXPECT_LT(Budget.used(), 1024u);
    SymEvalPlan Plan(C, Out);
    for (unsigned A = 0; A < 16; ++A)
      for (unsigned B = 0; B < 16; ++B) {
        unsigned Right = ((~A) & 15) >> 2;
        unsigned Parity = (~A ^ (Flip ? ~B : B)) & 15;
        unsigned U = ((Right + Parity) * (B << (A & 3))) & 7;
        unsigned S = (U ^ 4u) - 4u;
        ASSERT_EQ(Plan.evalU64({A, B}), (A * S + B * U) & 15);
      }
  }
}

TEST(SymMBAProductField, ChecksBothPolaritiesOfAComplementedLowWord) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto S = C.mkAdd(C.mkMul(X, X), C.mkMul(Y, Y));
  for (unsigned N : {1u, 3u}) {
    auto K = C.mkConst(5, (1u << N) - 1);
    auto Low = C.mkExtract(S, 0, N);
    auto Masked = C.mkAnd(S, K);
    for (bool Signed : {false, true}) {
      for (bool Adjust : {false, true}) {
        auto D = Adjust ? C.mkAdd(Low, C.mkOne(N)) : C.mkNot(Low);
        auto View = Signed ? C.mkSExt(D, 5) : C.mkZExt(D, 5);
        auto In = C.mkAdd(C.mkMul(View, X), C.mkMul(Masked, Y));
        MBAOptions O;
        O.MaxWork = 128;
        O.VerifySamples = 0;
        auto R = simplifyMBADeep(C, In, O);
        if (N == 1 || (!Signed && !Adjust)) {
          auto Bias = Signed ? C.mkNeg(X) : C.mkMul(K, X);
          auto Factor = Signed ? C.mkAdd(Y, X) : C.mkSub(Y, X);
          EXPECT_EQ(R.Expr, C.mkAdd(Bias, C.mkMul(Masked, Factor)));
          EXPECT_LT(R.Work, O.MaxWork);
        }
        SymEvalPlan Check(C, R.Expr);
        for (unsigned A = 0; A < 32; ++A)
          for (unsigned B = 0; B < 32; ++B) {
            const auto Mask = (1u << N) - 1, Top = 1u << (N - 1);
            const auto U = (A * A + B * B) & Mask;
            const auto T = (Adjust ? U + 1 : ~U) & Mask;
            const auto V = Signed ? ((T ^ Top) - Top) : T;
            ASSERT_EQ(Check.evalU64({A, B}), (A * V + B * U) & 31);
          }
      }
    }
  }
}

TEST(SymMBAProductField, KeepsCarriesInsideTheDisplacedLowWord) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto S = C.mkAdd({C.mkMul(X, X), C.mkMul(X, Y), C.mkMul(Y, Y)});
  auto Masked = C.mkAnd(S, C.mkConst(5, 7));
  for (unsigned Delta : {1u, 3u, 7u}) {
    auto T = C.mkAdd(C.mkExtract(S, 0, 3), C.mkConst(3, Delta));
    auto In = C.mkAdd(C.mkMul(X, C.mkZExt(T, 5)), C.mkMul(Y, Masked));
    MBAOptions O;
    O.MaxWork = 128;
    O.VerifySamples = 0;
    auto R = simplifyMBADeep(C, In, O);
    EXPECT_LT(R.Work, O.MaxWork);
    EXPECT_LT(C.readabilityCost(R.Expr), C.readabilityCost(In));
    SymEvalPlan Check(C, R.Expr);
    for (unsigned A = 0; A < 32; ++A)
      for (unsigned B = 0; B < 32; ++B) {
        const auto U = (A * A + A * B + B * B) & 7;
        ASSERT_EQ(Check.evalU64({A, B}), (A * ((U + Delta) & 7) + B * U) & 31);
      }
  }
}

TEST(SymMBAProductField, ProjectsPairedFieldsWithAllCoefficientBits) {
  for (unsigned W : {193u, 49153u}) {
    SCOPED_TRACE(W);
    const auto N = W - 1;
    SymContext C;
    auto X = C.mkVar("x", 3), Y = C.mkVar("y", 2), Z = C.mkVar("z", 2);
    auto U = C.mkZExt(X, N), V = C.mkSExt(Y, N);
    auto A = C.mkZExt(X, W), B = C.mkSExt(Y, W), D = C.mkSExt(Z, W);
    auto Scale = llvm::APInt::getOneBitSet(N, 128) + 1;
    auto K = C.mkConst(Scale);
    auto Open = C.mkZExt(C.mkAdd(C.mkMul(K, U), C.mkMul(U, V)), W);
    auto Factored = C.mkZExt(C.mkMul(U, C.mkAdd(K, V)), W);
    auto P = C.mkMul(C.mkConst(llvm::APInt::getOneBitSet(W, W - 4)), A);
    auto Slice = C.mkSExt(C.mkExtract(C.mkXor(P, D), W - 3, 3), W);
    auto High = C.mkZExt(C.mkExtract(X, 1, 2), 3);
    auto Sign = C.mkSExt(C.mkExtract(Z, 1, 1), 3);
    auto Projected = C.mkSExt(C.mkXor(High, Sign), W);
    auto Axis = C.mkAdd(B, Slice);
    auto Weight = -llvm::APInt(W, 5);
    auto L = C.mkMul({C.mkConst(Weight), A, D, D, Open, C.mkXor(Axis, D)});
    auto Goal = C.mkMul(
        {C.mkConst(Weight), A, D, D, Factored, C.mkAdd({B, Projected, D})});
    MBAOptions O;
    O.VerifySamples = 0;
    O.MaxWork = 128;
    for (bool Changed : {false, true}) {
      auto H = Weight + Weight;
      if (Changed)
        H.flipBit(128);
      auto R = C.mkMul({C.mkConst(H), A, D, D, Open, C.mkAnd(Axis, D)});
      auto E = C.mkAdd(L, R);
      auto S = simplifyMBADeep(C, E, O);
      if (!Changed) {
        EXPECT_LE(S.SizeAfter, C.readabilityCost(Goal));
        EXPECT_LT(S.Work, O.MaxWork);
      }
      // x=3, y=0 and z=1 put both axes at one. All shared factors
      // are odd, so a wrong bit in either coefficient is observable.
      SymEvalPlan Plan(C, S.Expr);
      EXPECT_EQ(
          Plan.eval({llvm::APInt(3, 3), llvm::APInt(2, 0), llvm::APInt(2, 1)}),
          H * (Scale * 3).zext(W) * 3);
    }
  }
}

TEST(SymMBAProductField, RechecksHighSuffixAndScaledFactor) {
  constexpr unsigned W = 193, N = W - 1;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto U = C.mkExtract(X, 63, 3), A = C.mkZExt(U, N);
  auto B = C.mkSExt(C.mkExtract(Z, 40, 2), N);
  auto Rest = C.mkZExt(C.mkExtract(Y, 8, 2), N);
  auto K = C.mkConst(llvm::APInt::getOneBitSet(N, 128) + 1);
  auto Open = C.mkZExt(C.mkAdd({C.mkMul(A, K), C.mkMul(A, B), Rest}), W);
  auto Fill = C.mkSExt(C.mkExtract(Z, 80, 2), W);
  auto Sign = C.mkSExt(C.mkExtract(Z, 81, 1), 3);
  auto Power = llvm::APInt::getOneBitSet(W, 126);
  for (bool Signed : {false, true}) {
    auto Extend = [&](SymRef V, unsigned Width) {
      return Signed ? C.mkSExt(V, Width) : C.mkZExt(V, Width);
    };
    auto In = [&](SymRef Scale) {
      auto P = C.mkMul(Scale, Extend(U, W));
      auto L = C.mkSExt(C.mkExtract(C.mkXor(P, Fill), 127, 3), W);
      return C.mkAdd(C.mkMul({Open, Y, Y, Z, C.mkXor(L, Z)}),
                     C.mkMul({C.mkConst(W, 2), Open, Y, Y, Z, C.mkAnd(L, Z)}));
    };
    auto Out = [&](SymRef Coefficient, SymRef Part, SymRef ExtraTerm = {}) {
      auto Product = C.mkMul(A, C.mkAdd(Coefficient, B));
      auto Closed = C.mkZExt(C.mkAdd(Product, ExtraTerm ? ExtraTerm : Rest), W);
      auto R = C.mkSExt(C.mkXor(Part, Sign), W);
      return C.mkMul({Closed, Y, Y, Z, C.mkAdd(R, Z)});
    };
    // Dropping one bit of the field at 63 retains bits 64 and 65.
    auto Top = C.mkExtract(X, 64, 2), Part = Extend(Top, 3);
    auto E = In(C.mkConst(Power)), Good = Out(K, Part);
    MBAOptions O;
    auto Check = [&](SymRef L, SymRef R) {
      return detail::proveGateProductIdentity(C, L, R, O);
    };
    EXPECT_TRUE(Check(E, Good));
    auto WrongRest = C.mkZExt(C.mkExtract(Z, 0, 2), N);
    EXPECT_FALSE(Check(E, Out(K, Part, WrongRest)));
    EXPECT_FALSE(Check(E, Out(C.mkOne(N), Part)));
    auto Other = C.mkConst(llvm::APInt::getOneBitSet(N, 127) + 1);
    EXPECT_FALSE(Check(E, Out(Other, Part)));
    EXPECT_FALSE(Check(E, Out(K, Extend(C.mkExtract(X, 63, 2), 3))));
    EXPECT_FALSE(Check(E, Out(K, Extend(C.mkExtract(X, 64, 1), 3))));
    EXPECT_FALSE(Check(E, Out(K, Extend(C.mkExtract(Y, 64, 2), 3))));
    EXPECT_FALSE(
        Check(E, Out(K, Signed ? C.mkZExt(Top, 3) : C.mkSExt(Top, 3))));
    auto Extra = llvm::APInt::getOneBitSet(W, 127);
    EXPECT_FALSE(Check(In(C.mkConst(Power | Extra)), Good));
  }
}

TEST(SymMBAProductField, RechecksTheFieldsInsideSharedFactors) {
  constexpr unsigned W = 257;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto U = C.mkVar("u", 2), V = C.mkVar("v", 2);
  auto S = C.mkSExt(U, W);
  auto High = [&](unsigned D) {
    auto Scale = C.mkConst(llvm::APInt::getOneBitSet(W, D));
    return C.mkSExt(C.mkExtract(C.mkMul(Scale, S), 254, 3), W);
  };
  auto A = C.mkZExt(U, W - 1), B = C.mkSExt(V, W - 1);
  auto Open = C.mkZExt(C.mkAdd(A, C.mkMul(A, B)), W);
  auto Shared = [&](SymRef K) {
    return C.mkZExt(C.mkMul(A, C.mkAdd(K, B)), W);
  };
  auto In = [&](SymRef Field) {
    auto L = C.mkAdd(X, Field);
    return C.mkAdd(C.mkMul({Open, Y, Y, Z, C.mkXor(L, Z)}),
                   C.mkMul({C.mkConst(W, 2), Open, Y, Y, Z, C.mkAnd(L, Z)}));
  };
  auto Out = [&](SymRef K, SymRef Field) {
    return C.mkMul({Shared(K), Y, Y, Z, C.mkAdd({Field, X, Z})});
  };
  MBAOptions O;
  auto One = C.mkOne(W - 1);
  auto E = In(High(254)), Good = Out(One, S);
  EXPECT_TRUE(detail::proveGateProductIdentity(C, E, Good, O));
  EXPECT_FALSE(detail::proveGateProductIdentity(C, In(High(253)), Good, O));
  auto Suffix = C.mkSExt(C.mkExtract(U, 1, 1), W);
  EXPECT_TRUE(
      detail::proveGateProductIdentity(C, In(High(253)), Out(One, Suffix), O));
  auto BadUnit = C.mkConst(llvm::APInt::getOneBitSet(W - 1, 128) + 1);
  EXPECT_FALSE(detail::proveGateProductIdentity(C, E, Out(BadUnit, S), O));

  // A high XOR observes only the sign bit of the unshifted field.
  auto Fill = C.mkSExt(C.mkExtract(Z, 80, 2), W);
  auto P = C.mkMul(C.mkConst(llvm::APInt::getOneBitSet(W, 254)), S);
  auto Word = C.mkSExt(C.mkExtract(C.mkXor(P, Fill), 254, 3), W);
  auto Result = [&](unsigned Bit) {
    auto Sign = C.mkSExt(C.mkExtract(Z, Bit, 1), 3);
    return Out(One, C.mkSExt(C.mkXor(C.mkSExt(U, 3), Sign), W));
  };
  EXPECT_TRUE(detail::proveGateProductIdentity(C, In(Word), Result(81), O));
  EXPECT_FALSE(detail::proveGateProductIdentity(C, In(Word), Result(80), O));
}

TEST(SymMBAProductField, CertifiesFactoredTailsAndSignedGateSums) {
  constexpr unsigned W = 32769;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto U = C.mkVar("u", W), V = C.mkVar("v", W);
  auto A = C.mkAdd(X, U), Sum = C.mkAdd(A, Y);
  auto Low = C.mkConst(llvm::APInt::getLowBitsSet(W, 64));
  MBAOptions O;
  auto Check = [&](SymRef In, SymRef Out) {
    return detail::proveGateProductIdentity(C, In, Out, O);
  };

  // Only full-width cancellation leaves exactly the two factored products.
  auto L = C.mkMul(U, C.mkNot(C.mkOr(X, Y)));
  auto R = C.mkMul(U, C.mkAnd(C.mkNot(X), C.mkNot(Y)));
  auto Tail = C.mkAdd(C.mkMul(V, A), C.mkMul(V, Y));
  auto In = C.mkAdd(Tail, C.mkSub(L, R)), Out = C.mkMul(V, Sum);
  EXPECT_TRUE(Check(In, Out));
  EXPECT_FALSE(Check(In, C.mkMul(V, C.mkAdd(X, Y))));
  EXPECT_FALSE(Check(C.mkAdd({Tail, L, C.mkMul(Low, R)}), Out));

  auto P = C.mkMul({U, U, V}), Both = C.mkAnd(A, Y);
  auto Scaled = [&](SymRef T, int Scale) {
    return C.mkMul({P, T, C.mkConst(llvm::APInt(W, Scale, true))});
  };
  auto Borrow = C.mkAdd(Scaled(C.mkXor(C.mkNot(A), Y), 5), Scaled(Both, -10));
  auto Wanted = Scaled(C.mkNot(Sum), 5);
  EXPECT_TRUE(Check(Borrow, Wanted));
  EXPECT_FALSE(Check(Borrow, Scaled(C.mkNot(C.mkAdd(Sum, V)), 5)));
  auto Unit = C.mkAdd(Scaled(C.mkXor(C.mkNot(A), Y), 1), Scaled(Both, -2));
  EXPECT_TRUE(Check(Unit, C.mkMul(P, C.mkNot(Sum))));
  EXPECT_FALSE(Check(Unit, C.mkMul(P, C.mkNot(C.mkAdd(Sum, V)))));

  auto Excess = C.mkAdd(Scaled(C.mkXor(A, Y), -5), Scaled(Both, -6));
  auto Inner = C.mkAdd(C.mkMul(C.mkConst(W, 5), C.mkOr(A, Y)), Both);
  EXPECT_TRUE(Check(Excess, Scaled(Inner, -1)));
  EXPECT_FALSE(Check(Excess, C.mkMul({Low, P, Inner})));
  O.MaxTableBytes = 4096;
  EXPECT_FALSE(Check(Borrow, Wanted));
}

TEST(SymMBAProductField, MovesInversionOnlyBelowTheFirstZeroFillBit) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto D = C.mkConst(5, 2);
  auto Shift = C.mkShl(X, C.mkZExt(C.mkExtract(Y, 1, 2), 5));
  for (unsigned Mask : {7u, 15u}) {
    auto K = C.mkConst(5, Mask);
    auto Gate = C.mkAnd(K, C.mkNot(C.mkXor(C.mkLShr(C.mkNot(X), D), Shift)));
    auto In = shiftedGateProduct(C, X, Y, Gate);
    MBAOptions O;
    O.MaxWork = 512;
    O.VerifySamples = 0;
    auto R = simplifyMBADeep(C, In, O);
    auto NoFill = C.mkAnd(K, C.mkXor(C.mkLShr(X, D), Shift));
    auto Short = C.mkMul(C.mkAdd(X, Y), NoFill);
    if (Mask == 7)
      EXPECT_EQ(R.Expr, Short);
    else
      EXPECT_NE(R.Expr, Short);
    SymEvalPlan Check(C, R.Expr);
    for (unsigned A = 0; A < 32; ++A)
      for (unsigned B = 0; B < 32; ++B) {
        const auto S = A << ((B >> 1) & 3);
        const auto Field = Mask & ~((((~A) & 31) >> 2) ^ S);
        ASSERT_EQ(Check.evalU64({A, B}), ((A + B) * Field) & 31);
      }
  }
}
