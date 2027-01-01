//===- SymMBAObservedWindowTests.cpp - Symbolic regressions
//----------------===//

#include "../../lib/symbolic/mba/SymMBADetail.h"
#include "gtest/gtest.h"

#include "neverd/solver/BitVectorSolver.h"
#include "neverd/symbolic/SymMBA.h"

#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <random>
#include <set>
#include <string>

using namespace neverd::symbolic;

static SymRef simplifyWindow(SymContext &C, SymRef Root,
                             MBAOptions Options = {}) {
  return simplifyMBADeep(C, Root, Options).Expr;
}

TEST(SymMBAObservedWindow, KeepsTheSecondCopyOfADisplacedShiftSum) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto Signed = C.mkAShr(C.mkXor(C.mkNot(Y), X), X);
  auto Shift = C.mkLShr(Y, X);
  auto Term = C.mkShl(X, Y);
  auto V = C.mkAdd({Signed, Shift, Term});
  auto M = C.mkConst(5, 3);
  for (unsigned K : {0u, 1u, 2u, 3u}) {
    auto Sum = C.mkAdd(V, C.mkConst(5, K));
    auto View = C.mkZExt(C.mkExtract(Sum, 0, 2), 5);
    auto Masked = C.mkAnd(M, V);
    auto In = C.mkAdd(C.mkMul(View, X), C.mkMul(Masked, Y));
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    auto R = simplifyMBADeep(C, In, Opts);
    EXPECT_LT(R.Work, 128u);
    auto Displaced = C.mkMul(C.mkAnd(M, Sum), X);
    auto Ref = K ? C.mkAdd(Displaced, C.mkMul(Masked, Y))
                 : C.mkMul(Masked, C.mkAdd(X, Y));
    EXPECT_LT(R.SizeAfter, C.readabilityCost(Ref));
    SymEvalPlan After(C, R.Expr);
    for (unsigned A = 0; A < 32; ++A)
      for (unsigned B = 0; B < 32; ++B) {
        auto T = (A ^ ~B) & 31u;
        auto High = T & 16 ? ~31u : 0u;
        const auto Word = (A << std::min(B, 5u)) +
                          ((High | T) >> std::min(A, 5u)) +
                          (B >> std::min(A, 5u));
        unsigned Expected = (((Word + K) & 3u) * A + (Word & 3u) * B) & 31u;
        ASSERT_EQ(After.evalU64({A, B}), Expected);
      }
  }
}

TEST(SymMBAObservedWindow,
     KeepsTheArithmeticFillAboveComplementaryShiftedBits) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto Check = [&](SymRef Arithmetic, SymRef Logical, bool Bias, bool Match) {
    auto Word = C.mkAdd({C.mkShl(Y, X), Arithmetic, Logical});
    auto Left = Bias ? C.mkAdd(Word, C.mkOne(5)) : Word;
    auto Signed = C.mkSExt(C.mkExtract(Left, 0, 2), 5);
    auto Masked = C.mkAnd(C.mkConst(5, 3), Word);
    auto Root = C.mkAdd(C.mkMul(Signed, X), C.mkMul(Masked, Y));
    MBAOptions Options;
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, Root, Options, Budget, Status);
    if (Match) {
      EXPECT_LT(Budget.used(), 128u);
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Root));
    }
    SymEvalPlan Before(C, Root), After(C, Out);
    // Counts 5..31 include overshifts of both signs.
    for (unsigned A = 0; A < 32; ++A)
      for (unsigned B = 0; B < 32; ++B)
        ASSERT_EQ(After.evalU64({A, B}), Before.evalU64({A, B}));
  };
  auto A = C.mkAShr(C.mkXor(X, C.mkNot(Y)), X);
  auto B = C.mkLShr(Y, X);
  Check(A, B, false, true);
  Check(A, B, true, true);
  Check(C.mkAShr(C.mkNot(Y), X), B, false, true);
  Check(C.mkAShr(C.mkXor(X, Y), X), B, false, false);
  Check(A, C.mkLShr(Y, C.mkExtract(X, 0, 2)), true, false);
}

TEST(SymMBAObservedWindow, DistinguishesAnInteriorFieldFromItsLowProjection) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto Word = C.mkXor(C.mkShl(X, Y), C.mkLShr(Y, X));
  auto Field = [&](unsigned At) {
    return C.mkZExt(C.mkExtract(Word, At, 2), 5);
  };
  auto Check = [&](SymRef Shifted, unsigned At, bool Common) {
    auto Masked = C.mkAnd(C.mkConst(5, 3), Shifted);
    auto Root = C.mkAdd(C.mkMul(X, Field(At)), C.mkMul(Y, Masked));
    MBAOptions Options;
    detail::WorkBudget Budget(128);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, Root, Options, Budget, Status);
    EXPECT_LT(Budget.used(), 128u);
    EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Root));
    auto Shared = C.mkMul(Field(At), C.mkAdd(X, Y));
    SymEvalPlan Before(C, Root), After(C, Out), Joined(C, Shared);
    bool Distinct = false;
    for (unsigned A = 0; A < 32; ++A)
      for (unsigned B = 0; B < 32; ++B) {
        auto Expected = Before.evalU64({A, B});
        ASSERT_EQ(After.evalU64({A, B}), Expected);
        Distinct |= Joined.evalU64({A, B}) != Expected;
      }
    EXPECT_EQ(Distinct, !Common);
  };
  auto Right = C.mkLShr(Word, C.mkOne(5));
  Check(Right, 1, true);
  Check(Right, 0, false);
  Check(Right, 2, false);
  // The arithmetic form must retain the mask above bit one.
  Check(C.mkAShr(Word, C.mkConst(5, 3)), 3, true);
}

TEST(SymMBAObservedWindow, ReserveAnExposedMaskBeforeRemovingDuplicateShifts) {
  SymContext C;
  llvm::SmallVector<SymRef, 32> Atoms;
  for (unsigned I = 0; I < 32; ++I)
    Atoms.push_back(C.mkVar("p" + std::to_string(I), 8));
  auto Word = C.mkAnd(Atoms);
  auto V = C.mkLShr(Word, C.mkConst(8, 7));
  auto W = C.mkMul(C.mkVar("x", 3), C.mkVar("y", 3));
  auto Scale = C.mkConst(8, 128);
  auto Ext = C.mkZExt(W, 8);
  auto Input = C.mkAdd(C.mkMul({Scale, V, V}), Ext);
  auto Before = C.numNodes();
  auto Fold = [&](size_t Work, size_t Bytes) {
    MBAOptions Options;
    Options.MaxTableBytes = Bytes;
    detail::WorkBudget Budget(Work);
    auto Status = detail::ProductFold::Partial;
    auto Out = detail::foldProductSlices(C, Input, Options, Budget, Status);
    EXPECT_LE(Budget.used(), Work);
    return Out;
  };
  // After V*V becomes V the product builder sees 2^7*(Word>>7).
  // Masking Word would flatten the entire operand list.
  EXPECT_EQ(Fold(3, 4096), Input);
  EXPECT_EQ(Fold(512, 28), Input);
  EXPECT_EQ(C.numNodes(), Before);
  auto Out = Fold(512, 4096);
  EXPECT_EQ(Out, C.mkAdd(C.mkAnd(Scale, Word), Ext));
}

TEST(SymMBAObservedWindow, RotationsCanMoveAProjectedWindowBackToZero) {
  SymContext C;
  llvm::SmallVector<SymRef, 32> Atoms;
  for (unsigned I = 0; I < 32; ++I)
    Atoms.push_back(C.mkVar("w" + std::to_string(I), 8));
  auto Two = C.mkConst(8, 2);
  auto R = C.mkRor(C.mkMul(Atoms), Two);
  auto Z = C.mkVar("z", 8);
  auto Check = [&](SymRef V) {
    auto Y = C.mkVar("y" + std::to_string(C.width(V)), C.width(V));
    auto Input = C.mkAdd(Z, C.mkZExt(C.mkMul(V, Y), 8));
    auto Before = C.numNodes();
    for (auto Work : {2u, 4096u}) {
      MBAOptions Options;
      Options.MaxTableBytes = Work == 2 ? 4096 : 24;
      detail::WorkBudget Budget(Work);
      auto Status = detail::ProductFold::Partial;
      EXPECT_EQ(detail::foldProductSlices(C, Input, Options, Budget, Status),
                Input);
      EXPECT_EQ(C.numNodes(), Before);
      EXPECT_LE(Budget.used(), Work);
    }
  };

  // Both projections reach bit six of R and therefore bit zero of the
  // product. Neither the small work nor the small scratch limit can
  // cover all 32 operands of that product.
  Check(C.mkExtract(C.mkLShr(R, C.mkConst(8, 6)), 0, 3));
  Check(C.mkExtract(C.mkMul(Two, R), 7, 1));
}

TEST(SymMBAObservedWindow, ChargesTheSourceBeforeProjectingAPowerDigit) {
  SymContext C;
  auto Y = C.mkVar("factor", 2), Z = C.mkVar("bias", 8);
  auto Wrap = [&](SymRef Word, unsigned Low) {
    auto Digit = C.mkExtract(Word, Low, 2);
    return C.mkAdd(Z, C.mkZExt(C.mkMul(Digit, Y), 8));
  };
  auto Fold = [&](SymRef Input, size_t Work, size_t Bytes) {
    MBAOptions Opts;
    Opts.MaxTableBytes = Bytes;
    detail::WorkBudget Budget(Work);
    auto Status = detail::ProductFold::Partial;
    auto R = detail::foldProductSlices(C, Input, Opts, Budget, Status);
    EXPECT_LE(Budget.used(), Work);
    return R;
  };

  // Removing 2 moves the window to bit zero. Projecting the sum there
  // would visit all the leaves, even though its scaled part then vanishes.
  llvm::SmallVector<SymRef, 32> Leaves;
  for (unsigned I = 0; I < 32; ++I)
    Leaves.push_back(C.mkVar("a" + std::to_string(I), 8));
  auto X = C.mkVar("x", 8);
  auto Sum = C.mkAdd(X, C.mkMul(C.mkConst(8, 4), C.mkAdd(Leaves)));
  auto Input = Wrap(C.mkMul(C.mkConst(8, 2), Sum), 1);
  auto Before = C.numNodes();
  EXPECT_EQ(Fold(Input, 8, 4096), Input);
  EXPECT_EQ(Fold(Input, 512, 32), Input);
  EXPECT_EQ(C.numNodes(), Before);
  auto Out = Fold(Input, 512, 4096);
  EXPECT_EQ(Out, Wrap(X, 0));

  // A two-bit digit can have a much wider source than its result. Borrow
  // the scale's limbs, but inspect the entire literal, including bit zero.
  constexpr unsigned W = 4099, Low = 4096;
  const auto Words = llvm::APInt::getNumWords(W);
  auto V = C.mkVar("v", W);
  const auto K = llvm::APInt::getOneBitSet(W, Low);
  auto Wide = Wrap(C.mkMul(C.mkConst(K), V), Low);
  auto Mixed = Wrap(C.mkMul(C.mkConst(K | 1), V), Low);
  Before = C.numNodes();
  EXPECT_EQ(Fold(Wide, Words - 1, 64), Wide);
  EXPECT_EQ(C.numNodes(), Before);
  EXPECT_EQ(Fold(Mixed, Words + 8, 64), Mixed);
  Out = Fold(Wide, Words + 8, 64);
  EXPECT_EQ(Out, Wrap(V, 0));
}

TEST(SymMBAObservedWindow, ReprojectsOriginalDigitsAfterFailedAlignment) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4);
  auto K = [&](unsigned N) { return C.mkConst(4, N); };
  auto A = C.mkAdd(Y, K(3)), L = C.mkAnd(X, K(3));
  auto Base = C.mkMul({L, L, C.mkAnd(A, K(3))});
  auto Digit = C.mkExtract(C.mkMul({C.mkLShr(X, K(2)), X, A}), 0, 2);
  // Project the fixed shift without losing the unrelated variable shift.
  auto Tail = C.mkMul({K(4), X, X, C.mkAShr(A, Y)});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (bool Signed : {true, false}) {
    SCOPED_TRACE(Signed);
    auto Root =
        C.mkAdd({Base, Signed ? C.mkSExt(Digit, 4) : C.mkZExt(Digit, 4), Tail});
    const auto R = simplifyMBADeep(C, Root, Opts);
    if (Signed) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, 37u);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    }
    SymEvalPlan Before(C, Root), After(C, R.Expr);
    for (unsigned U = 0; U < 16; ++U)
      for (unsigned V = 0; V < 16; ++V)
        ASSERT_EQ(After.evalU64({U, V}), Before.evalU64({U, V}));
  }
}

TEST(SymMBAObservedWindow, KeepsTheFirstLiveTwoAxisCorner) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5), A = C.mkXor(X, Y);
  auto K = [&](unsigned N) { return C.mkConst(5, N); };
  auto P = C.mkMul({C.mkLShr(A, K(1)), X, Y});
  auto Q = C.mkMul({C.mkAShr(Y, K(3)), X, A});
  auto S = C.mkMul({C.mkAShr(X, K(3)), A, Y});
  auto T = C.mkMul(K(8), C.mkZExt(C.mkExtract(P, 0, 4), 5));
  auto B = C.mkMul(K(5), C.mkZExt(C.mkExtract(Q, 0, 2), 5));
  auto D = C.mkSExt(C.mkExtract(S, 0, 2), 5);
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // At cut 3 two upper endpoints vanish. At cut 2 their product
  // reaches bit four: x=5, y=4, x^y=1 distinguishes the two readings.
  for (unsigned Mask : {7u, 3u}) {
    SCOPED_TRACE(Mask);
    auto L = [&](SymRef V) { return C.mkAnd(V, K(Mask)); };
    auto Root = C.mkAdd({T, B, D, C.mkMul({L(X), L(A), L(Y)})});
    const auto R = simplifyMBADeep(C, Root, Opts);
    if (Mask == 7) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, 51u);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    }
    SymEvalPlan Before(C, Root), After(C, R.Expr);
    for (unsigned U = 0; U < 32; ++U)
      for (unsigned V = 0; V < 32; ++V)
        ASSERT_EQ(After.evalU64({U, V}), Before.evalU64({U, V}));
  }
}

TEST(SymMBAObservedWindow, ReducesWrappedSquaresOnlyAtTheirOwnPrecision) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto K = [&](unsigned N) { return C.mkConst(5, N); };
  auto A = C.mkXor(X, Y), B = C.mkAdd(Y, K(3)), L = C.mkAnd(A, K(7));
  auto Low = C.mkMul({L, L, C.mkAnd(B, K(7))});
  auto P = C.mkMul({C.mkLShr(B, Y), A, A});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // 2^2 is zero modulo four but not eight (x=2, y=0). The third bit
  // of the product is still observable under the outer coefficient.
  for (unsigned Bits : {2u, 3u}) {
    SCOPED_TRACE(Bits);
    auto Wrap = C.mkSExt(C.mkExtract(P, 0, Bits), 5);
    auto Root = C.mkAdd(Low, C.mkMul(K(20), Wrap));
    const auto R = simplifyMBADeep(C, Root, Opts);
    if (Bits == 2) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, 34u);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned U = 0; U < 32; ++U)
      for (unsigned V = 0; V < 32; ++V) {
        unsigned W = U ^ V, J = (V + 3) & 31, Sign = 1u << (Bits - 1);
        unsigned D = ((J >> V) * W * W) & (2 * Sign - 1);
        unsigned Ref = (W & 7) * (W & 7) * (J & 7) + 20 * ((D ^ Sign) - Sign);
        ASSERT_EQ(Plan.evalU64({U, V}), Ref & 31);
      }
  }
}

TEST(SymMBAObservedWindow, ProjectsTwoBitDigitsAcrossAndBeyondSignFill) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4), K = C.mkConst(4, 3);
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (bool Signed : {false, true})
    for (unsigned Low : {0u, 1u}) {
      SCOPED_TRACE(Signed);
      SCOPED_TRACE(Low);
      auto H = Signed ? C.mkAShr(X, K) : C.mkLShr(X, K);
      auto Product = C.mkMul(C.mkExtract(H, Low, 2), C.mkExtract(Y, 0, 2));
      auto Root = C.mkAdd(X, C.mkMul(K, C.mkZExt(Product, 4)));
      const auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LT(R.SizeAfter, R.SizeBefore);
      SymEvalPlan Plan(C, R.Expr);
      for (unsigned U = 0; U < 16; ++U)
        for (unsigned V = 0; V < 16; ++V) {
          // With x[3] set: AShr gives 11 in both windows, LShr 01 then 00.
          unsigned D = (U & 8) ? (Signed ? 3u : 1u - Low) : 0u;
          ASSERT_EQ(Plan.evalU64({U, V}), (U + 3 * ((D * V) & 3)) & 15);
        }
    }
}

TEST(SymMBAObservedWindow, SelfShiftDoesNotConsumeAnArithmeticSign) {
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (unsigned W : {4u, 32u, 64u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W);
    auto R = simplifyMBADeep(C, C.mkLShr(X, X), Opts);
    EXPECT_EQ(R.Expr, C.mkZero(W));
    EXPECT_LT(R.Work, Opts.MaxWork);
    if (W == 4) {
      auto Y = C.mkVar("y", W);
      auto Sign = simplifyWindow(C, C.mkAShr(X, X), Opts);
      auto Other = simplifyWindow(C, C.mkLShr(X, Y), Opts);
      SymEvalPlan A(C, Sign), B(C, Other);
      for (unsigned U = 0; U < 16; ++U) {
        EXPECT_EQ(A.evalU64({U}), U < 8 ? 0 : 15);
        for (unsigned V = 0; V < 16; ++V)
          ASSERT_EQ(B.evalU64({U, V}), U >> V);
      }
    }
  }
}

TEST(SymMBAObservedWindow, AccountsForTheDigitBeforeRebuildingAProduct) {
  SymContext C;
  auto X = C.mkVar("x", 8), U = C.mkVar("u", 2), V = C.mkVar("v", 2);
  auto Digit = C.mkExtract(C.mkLShr(X, X), 2, 2);
  auto First = C.mkZExt(C.mkMul(Digit, U), 8);
  auto Other = C.mkZExt(C.mkMul(V, V), 8);
  auto Root = C.mkAdd(First, Other);
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto Fold = [&](size_t Bytes) {
    Opts.MaxTableBytes = Bytes;
    detail::WorkBudget Work(Opts.MaxWork);
    auto Status = detail::ProductFold::Partial;
    return detail::foldProductSlices(C, Root, Opts, Work, Status);
  };
  // After reserving two rows, the digit fits but its product does not.
  EXPECT_EQ(Fold(4 * sizeof(SymRef) + sizeof(uint64_t)), Root);
  auto Out = Fold(2048);
  EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Root));
  SymEvalPlan Plan(C, Out);
  for (unsigned A = 0; A < 16; ++A)
    for (unsigned B = 0; B < 4; ++B)
      for (unsigned D = 0; D < 4; ++D)
        ASSERT_EQ(Plan.evalU64({A, B, D}), (D * D) & 3);
}

TEST(SymMBAObservedWindow, RestoresOnlyPaidDigitsAndKeepsLiveSignedFill) {
  SymContext C;
  auto X = C.mkVar("x", 4), Y = C.mkVar("y", 4), P = C.mkMul(X, Y);
  auto K = [&](unsigned V) { return C.mkConst(4, V); };
  auto Low = C.mkMul({K(8), C.mkAnd(P, K(3)), C.mkAnd(P, K(4))});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  // A signed one-bit digit is minus its bit. At offset one a
  // two-bit digit can contribute live sign fill in the final bit.
  for (unsigned Pos : {1u, 2u})
    for (unsigned Q : {12u, 14u}) {
      auto D = C.mkSExt(C.mkExtract(P, Pos, 3 - Pos), 4);
      auto High = C.mkMul({K(Q), D, C.mkAnd(P, K(9))});
      auto R = simplifyMBADeep(C, C.mkAdd(Low, High), Opts);
      if (Q == 12 && Pos == 2) {
        auto Ref = C.mkMul(C.mkAnd(P, K(4)), C.mkAnd(P, K(1)));
        EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
        EXPECT_LT(R.Work, Opts.MaxWork);
      }
      SymEvalPlan Plan(C, R.Expr);
      for (unsigned A = 0; A < 16; ++A)
        for (unsigned B = 0; B < 16; ++B) {
          unsigned V = (A * B) & 15;
          auto Signed = ((V & 7) >> Pos) - ((V & 4) ? 8u >> Pos : 0u);
          ASSERT_EQ(Plan.evalU64({A, B}), (Q * Signed * (V & 9)) & 15);
        }
    }
}

TEST(SymMBAObservedWindow, KeepsACommonScaleAcrossAdjacentDigits) {
  SymContext C;
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 3), A = C.mkAdd(X, Y);
  auto One = C.mkConst(3, 1), Scale = C.mkConst(3, 6);
  auto L = C.mkMul({Scale, C.mkAnd(A, One), C.mkAnd(Y, One)});
  auto H = C.mkMul({Scale, C.mkAShr(A, One), Y});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, C.mkAdd(L, H), Opts);
  EXPECT_LE(R.SizeAfter, 17u);
  EXPECT_LT(R.Work, Opts.MaxWork);
  SymEvalPlan Plan(C, R.Expr);
  for (unsigned U = 0; U < 8; ++U)
    for (unsigned V = 0; V < 8; ++V) {
      unsigned S = (U + V) & 7, D = (S >> 1) - ((S & 4) ? 4u : 0u);
      ASSERT_EQ(Plan.evalU64({U, V}), (6 * ((S & V & 1) + D * V)) & 7);
    }
}

TEST(SymMBAObservedWindow, ProjectsWithinTheRemainingStorageAndWork) {
  SymContext C;
  auto Fold = [&](SymRef Root, size_t Bytes, size_t Limit) {
    MBAOptions Opts;
    Opts.MaxTableBytes = Bytes;
    detail::WorkBudget Work(Limit);
    auto Status = detail::ProductFold::Partial;
    auto R = detail::foldProductSlices(C, Root, Opts, Work, Status);
    EXPECT_LE(Work.used(), Limit);
    return R;
  };

  // The projected zero still needs a full-width literal at the exit.
  auto X = C.mkVar("x", 3), Y = C.mkVar("y", 2), Z = C.mkVar("z", 4097);
  auto Digit = C.mkExtract(C.mkLShr(X, X), 0, 2);
  auto P = C.mkMul(Digit, Y);
  for (auto Ext : {C.mkZExt(P, 4097), C.mkSExt(P, 4097)}) {
    auto Input = C.mkAdd(Z, Ext);
    EXPECT_EQ(Fold(Input, 32, 128), Input);
    EXPECT_EQ(Fold(Input, 2048, 8), Input);
    EXPECT_EQ(Fold(Input, 2048, 128), Z);
  }

  // Projecting a square through a two-bit sum may visit every leaf.
  llvm::SmallVector<SymRef, 32> Values;
  for (unsigned I = 0; I < 32; ++I)
    Values.push_back(C.mkVar("a" + std::to_string(I), 2));
  auto V = C.mkAdd(Values);
  auto Root = C.mkAdd(Z, C.mkZExt(C.mkMul(V, V), 4097));
  EXPECT_EQ(Fold(Root, 2048, 3), Root);
  EXPECT_EQ(Fold(Root, 32, 128), Root);
  auto Out = Fold(Root, 2048, 128);
  EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Root));
}

TEST(SymMBAObservedWindow, JoinsSignedDigitsInCoupledProducts) {
  for (unsigned W : {8u, 13u, 32u, 65u, 257u, 1025u, 8193u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto A = C.mkXor(X, Z);
    const unsigned K = (W + 1) / 2;
    auto Shift = C.mkConst(W, K);
    auto Low = [&](SymRef V) { return C.mkZExt(C.mkExtract(V, 0, K), W); };
    auto Signed = C.mkSExt(C.mkExtract(A, 0, K), W);
    auto Sign = C.mkZExt(C.mkExtract(A, K - 1, 1), W);
    // Each product of two high digits is zero modulo 2^W. The signed
    // low digit needs a separate correction at K, not at K - 1.
    auto Root = C.mkAdd({C.mkMul({Signed, Low(Y), Low(Z)}),
                         C.mkShl(C.mkMul({Sign, Y, Z}), Shift),
                         C.mkShl(C.mkMul({C.mkLShr(A, Shift), Z, Y}), Shift),
                         C.mkShl(C.mkMul({A, Z, C.mkAShr(Y, Shift)}), Shift),
                         C.mkShl(C.mkMul({Y, C.mkLShr(Z, Shift), A}), Shift)});
    MBAOptions Opts;
    Opts.MaxWork = 10000;
    const auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_EQ(R.Expr, C.mkMul({A, Y, Z}));
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    EXPECT_LT(R.Work, Opts.MaxWork);
  }
}

TEST(SymMBAObservedWindow, LiftsExactlyTheLivePrecisionOfGroupedProducts) {
  for (unsigned W : {8u, 31u, 64u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto A = C.mkAdd(X, Y), B = C.mkXor(Y, Z);
    const unsigned K = (W + 1) / 2;
    auto Shift = C.mkConst(W, K);
    auto Mask = C.mkConst(llvm::APInt::getLowBitsSet(W, K));
    auto Low = C.mkMul(C.mkAnd(A, Mask), C.mkAnd(B, Mask));
    auto Cross =
        C.mkAdd(C.mkMul(C.mkLShr(A, Shift), B), C.mkMul(C.mkAShr(B, Shift), A));
    auto Wrapped = C.mkSExt(C.mkExtract(Cross, 0, W - K), W);
    auto Root = C.mkAdd(Low, C.mkShl(Wrapped, Shift));
    MBAOptions Opts;
    Opts.MaxWork = 10000;
    const auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_EQ(R.Expr, C.mkMul(A, B));
    EXPECT_LT(R.Work, Opts.MaxWork);
  }
}

TEST(SymMBAObservedWindow, KeepsMissingHighRectangleAndRepeatedFactors) {
  for (unsigned W : {8u, 17u, 32u, 65u, 257u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    const unsigned I = W / 3, J = W / 4;
    auto Lo = [&](SymRef V, unsigned N) {
      return C.mkAnd(V, C.mkConst(llvm::APInt::getLowBitsSet(W, N)));
    };
    auto Hi = [&](SymRef V, unsigned N) {
      return C.mkAnd(V, C.mkConst(llvm::APInt::getHighBitsSet(W, W - N)));
    };
    auto A = C.mkConst(W, I), B = C.mkConst(W, J);
    auto Root = C.mkAdd({C.mkMul({X, Lo(X, I), Lo(Y, J)}),
                         C.mkShl(C.mkMul({X, C.mkLShr(X, A), Lo(Y, J)}), A),
                         C.mkShl(C.mkMul({Lo(X, I), X, C.mkLShr(Y, B)}), B)});
    auto Full = C.mkMul({X, X, Y});
    auto Ref = C.mkSub(Full, C.mkMul({X, Hi(X, I), Hi(Y, J)}));
    MBAOptions Opts;
    Opts.MaxWork = 10000;
    const auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_NE(R.Expr, Full);
    EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
    EXPECT_LT(R.Work, Opts.MaxWork);
    auto V = llvm::APInt::getAllOnes(W);
    EXPECT_EQ(C.eval(R.Expr, {V, V}), C.eval(Ref, {V, V}));
  }
}

TEST(SymMBAObservedWindow, RetainsAnOddScaleAcrossTruncatedCrossTerms) {
  SymContext C;
  constexpr unsigned W = 129, K = 65;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Mask = C.mkConst(llvm::APInt::getLowBitsSet(W, K));
  auto Low = [&](SymRef V) { return C.mkZExt(C.mkExtract(V, 0, K), W); };
  auto Shift = C.mkConst(W, K);
  auto Cross =
      C.mkAdd(C.mkMul(C.mkLShr(X, Shift), Y), C.mkMul(C.mkLShr(Y, Shift), X));
  auto Group = C.mkSExt(C.mkExtract(Cross, 0, W - K), W);
  // Two differently encoded low products overflow a signed 64-bit
  // accumulator. Only the cross terms may use the shorter precision.
  auto Top = llvm::APInt::getOneBitSet(W, 63);
  auto Total = C.mkConst(Top + 2);
  auto Root = C.mkAdd(
      {C.mkMul({C.mkConst(Top - 1), C.mkAnd(X, Mask), C.mkAnd(Y, Mask)}),
       C.mkMul({C.mkConst(W, 3), Low(X), Low(Y)}),
       C.mkShl(C.mkMul(Total, Group), Shift)});
  MBAOptions Opts;
  Opts.MaxWork = 10000;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_EQ(R.Expr, C.mkMul({Total, X, Y}));
  EXPECT_LT(R.Work, Opts.MaxWork);
  Opts.MaxWork = 4;
  R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LE(R.Work, Opts.MaxWork);
  auto V = llvm::APInt::getAllOnes(W);
  EXPECT_EQ(C.eval(R.Expr, {V, V}), C.eval(Root, {V, V}));
}

TEST(SymMBAObservedWindow, DropsOnlyExtensionsHiddenByTheProductScale) {
  SymContext C;
  constexpr unsigned W = 129;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto K = C.mkConst(llvm::APInt(W, 5).shl(25));
  auto A = C.mkSExt(C.mkExtract(X, 0, 104), W);
  auto B = C.mkZExt(C.mkExtract(Y, 0, 117), W);
  auto Root = C.mkMul({K, A, Z, B});
  EXPECT_EQ(simplifyWindow(C, Root), C.mkMul({K, X, Z, Y}));
  auto Narrow = C.mkZExt(C.mkExtract(Y, 0, 103), W);
  auto Near = C.mkMul({K, A, Z, Narrow});
  auto Result = simplifyWindow(C, Near);
  auto V = llvm::APInt::getAllOnes(W);
  EXPECT_NE(Result, C.mkMul({K, X, Z, Y}));
  EXPECT_EQ(C.eval(Result, {V, V, V}), C.eval(Near, {V, V, V}));
}

TEST(SymMBAObservedWindow, PreservesAMisalignedCellAsACorrection) {
  SymContext C;
  constexpr unsigned W = 6;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Scale = C.mkConst(W, 11);
  auto K = C.mkConst(W, 3);
  auto Low = C.mkMul(
      {Scale, C.mkAnd(X, C.mkConst(W, 7)), C.mkZExt(C.mkExtract(Y, 0, 3), W)});
  auto A = C.mkMul(C.mkLShr(X, K), Y);
  auto B = C.mkMul(C.mkAShr(Y, K), X);
  auto Wrapped = C.mkZExt(C.mkExtract(C.mkAdd(A, B), 0, 3), W);
  auto Full = C.mkMul({Scale, X, Y});
  MBAOptions Opts;
  Opts.MaxWork = 10000;
  Opts.VerifySamples = 0;
  for (auto Cell : {A, Wrapped}) {
    // The term has half the correct weight. Doubling it would complete
    // the whole product, so the answer must still subtract one copy.
    auto Term = C.mkShl(C.mkMul(Scale, Cell), C.mkConst(W, 2));
    auto Root = C.mkAdd(Low, Term);
    if (Cell == A)
      Root = C.mkAdd(Root, C.mkShl(C.mkMul(Scale, B), K));
    auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkSub(Full, Term)));
    EXPECT_LT(R.Work, Opts.MaxWork);
    ASSERT_NE(R.Expr, Full);
    for (unsigned I = 0; I < 64; ++I)
      for (unsigned J = 0; J < 64; ++J) {
        llvm::APInt U(W, I), V(W, J);
        ASSERT_EQ(C.eval(R.Expr, {U, V}), C.eval(Root, {U, V}));
      }
  }
}

TEST(SymMBAObservedWindow, PreservesLiveCarriesAndClippedSignFill) {
  SymContext C;
  constexpr unsigned W = 6;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = C.mkConst(W, 3);
  auto Mask = C.mkConst(W, 7);
  auto Low = C.mkMul(C.mkAnd(X, Mask), C.mkAnd(Y, Mask));
  auto Cross = C.mkAdd(C.mkMul(C.mkLShr(X, K), Y), C.mkMul(C.mkLShr(Y, K), X));
  auto Narrow = C.mkZExt(C.mkExtract(Cross, 0, 2), W);
  auto Clipped = C.mkAnd(C.mkAShr(X, K), C.mkConst(W, 15));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 10000;
  for (auto Tail : {C.mkShl(Narrow, K), C.mkShl(Cross, C.mkConst(W, 2)),
                    C.mkMul(Clipped, Y), C.mkMul(C.mkLShr(X, Y), Y)}) {
    auto Root = C.mkAdd(Low, Tail);
    auto Result = simplifyWindow(C, Root, Opts);
    ASSERT_NE(Result, C.mkMul(X, Y));
    for (unsigned I = 0; I < 64; ++I)
      for (unsigned J = 0; J < 64; ++J) {
        llvm::APInt A(W, I), B(W, J);
        ASSERT_EQ(C.eval(Root, {A, B}), C.eval(Result, {A, B}))
            << I << "," << J;
      }
  }
}

TEST(SymMBAObservedWindow, KeepsIndependentWrappedProductCorrections) {
  for (unsigned W : {5u, 6u, 32u, 65u, 513u, 2049u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    const unsigned K = (W + 1) / 2;
    auto Shift = C.mkConst(W, K);
    auto Low = [&](SymRef V) { return C.mkZExt(C.mkExtract(V, 0, K), W); };
    auto Wrap = [&](SymRef V) { return C.mkExtract(V, 0, W - K); };
    auto Three = C.mkConst(W, 3);
    // The two clipped terms have different signedness and are short
    // by one and two shifts. Neither wrap can be discarded.
    auto A = C.mkZExt(Wrap(C.mkMul({C.mkLShr(X, Shift), Y, Z})), W);
    auto B = C.mkSExt(Wrap(C.mkMul({C.mkAShr(Y, Shift), X, Z})), W);
    auto P = C.mkShl(C.mkMul(Three, A), C.mkConst(W, K - 1));
    auto Q = C.mkShl(C.mkMul(Three, B), C.mkConst(W, K - 2));
    auto Last = C.mkShl(C.mkMul({Three, X, Y, C.mkLShr(Z, Shift)}), Shift);
    auto Root = C.mkAdd({C.mkMul({Three, Low(X), Low(Y), Low(Z)}), P, Q, Last});
    auto Full = C.mkMul({Three, X, Y, Z});
    auto Reference = C.mkSub(C.mkSub(Full, P), C.mkMul(Three, Q));
    MBAOptions Opts;
    Opts.MaxWork = 1024;
    Opts.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_LT(R.Work, Opts.MaxWork);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    EXPECT_LE(R.SizeAfter, C.readabilityCost(Reference));
    ASSERT_NE(R.Expr, Full);
    if (W == 5) {
      for (unsigned I = 0; I < (1u << 15); ++I) {
        llvm::APInt U(W, I & 31), V(W, (I >> 5) & 31), T(W, I >> 10);
        auto Expected = C.eval(Root, {U, V, T});
        ASSERT_EQ(C.eval(Reference, {U, V, T}), Expected);
        ASSERT_EQ(C.eval(R.Expr, {U, V, T}), Expected);
      }
    }
  }
}

TEST(SymMBAObservedWindow, ReconcilesOverlappingCollectedColumns) {
  SymContext C;
  constexpr unsigned W = 6;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto L = C.mkAnd(Y, K(3));
  auto M = C.mkAnd(C.mkLShr(Y, K(2)), K(3));
  auto H = C.mkLShr(Y, K(4));
  // x*y*y with half of one LM and one LH missing. Both copies of
  // each product have already merged into one coefficient. Moving LM
  // changes the coefficient of LH, so the order matters.
  auto Root = C.mkAdd({C.mkMul({X, L, L}), C.mkMul({K(24), X, L, H}),
                       C.mkMul({K(6), X, L, M}), C.mkMul({K(16), X, M, M})});
  auto Reference =
      C.mkSub(C.mkSub(C.mkMul({X, Y, Y}), C.mkMul({K(2), X, L, M})),
              C.mkMul({K(8), X, L, H}));
  MBAOptions Opts;
  Opts.MaxWork = 512;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  EXPECT_LT(R.SizeAfter, C.readabilityCost(Reference));
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  for (unsigned I = 0; I < 64; ++I)
    for (unsigned J = 0; J < 64; ++J) {
      llvm::APInt U(W, I), V(W, J);
      auto V0 = C.eval(Root, {U, V});
      ASSERT_EQ(C.eval(Reference, {U, V}), V0);
      ASSERT_EQ(C.eval(R.Expr, {U, V}), V0);
    }
}

TEST(SymMBAObservedWindow, CompactsOnlyDigitsWithoutSignFill) {
  SymContext C;
  constexpr unsigned W = 6;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkXor(X, Y);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Low = C.mkAnd(X, K(7));
  auto Product = [&](SymRef V) {
    return C.mkAdd(C.mkMul(Low, Z), C.mkMul({K(4), Z, C.mkAShr(V, K(3))}));
  };
  auto Root = Product(C.mkAnd(X, K(31)));
  auto Unsigned = C.mkMul(
      Z, C.mkAdd(Low, C.mkMul(K(4), C.mkZExt(C.mkExtract(X, 3, 2), W))));
  MBAOptions Opts;
  Opts.MaxWork = 256;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_EQ(R.Expr, Unsigned);
  EXPECT_LT(R.Work, Opts.MaxWork);
  auto Signed = Product(X);
  auto Other = simplifyWindow(C, Signed, Opts);
  EXPECT_NE(Other, Unsigned);
  for (unsigned I = 0; I < 64; ++I)
    for (unsigned J = 0; J < 64; ++J) {
      llvm::APInt U(W, I), V(W, J);
      ASSERT_EQ(C.eval(Root, {U, V}), C.eval(R.Expr, {U, V}));
      ASSERT_EQ(C.eval(Signed, {U, V}), C.eval(Other, {U, V}));
    }
}

TEST(SymMBAObservedWindow, PreservesNarrowCrossSumsAtSmallBudgets) {
  SymContext C;
  constexpr unsigned W = 6;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = C.mkConst(W, 3);
  auto A = C.mkMul(C.mkLShr(X, K), Y);
  auto B = C.mkMul(C.mkAShr(Y, K), X);
  auto Low =
      C.mkMul(C.mkZExt(C.mkExtract(X, 0, 3), W), C.mkAnd(C.mkConst(W, 7), Y));
  auto Clipped = C.mkZExt(C.mkExtract(C.mkAdd(A, B), 0, 2), W);
  auto Root = C.mkAdd(Low, C.mkShl(Clipped, K));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 256;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  EXPECT_LT(R.SizeAfter, R.SizeBefore);
  EXPECT_NE(R.Expr, C.mkMul(X, Y));
  for (unsigned I = 0; I < 64; ++I)
    for (unsigned J = 0; J < 64; ++J) {
      llvm::APInt U(W, I), V(W, J);
      ASSERT_EQ(C.eval(Root, {U, V}), C.eval(R.Expr, {U, V}));
    }
}

TEST(SymMBAObservedWindow, ProjectsWrappedDigitsWithinTinyBudgets) {
  SymContext C;
  constexpr unsigned W = 4;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto A = C.mkXor(X, Y), K = C.mkConst(W, 2), Mask = C.mkConst(W, 3);
  auto Low = [&](SymRef V) { return C.mkExtract(V, 0, 2); };
  auto First = C.mkSExt(C.mkExtract(C.mkMul(C.mkAShr(A, K), X), 0, 1), W);
  auto Second = C.mkSExt(Low(C.mkMul(C.mkLShr(X, K), A)), W);
  auto Mixed = C.mkAdd({C.mkMul(C.mkAnd(A, Mask), C.mkZExt(Low(X), W)),
                        C.mkMul(C.mkConst(W, 5), First),
                        C.mkMul(C.mkConst(W, -2), Second)});
  auto Bare = C.mkZExt(Low(C.mkMul(C.mkLShr(Y, K), X)), W);
  auto Sum = C.mkAdd({C.mkMul(C.mkAnd(X, Mask), C.mkZExt(Low(Y), W)),
                      C.mkMul({K, Y, C.mkAShr(X, K)}), Bare});
  for (auto Root : {Mixed, Sum}) {
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = Root == Mixed ? 128 : 512;
    auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_LT(R.Work, Opts.MaxWork);
    EXPECT_LT(R.SizeAfter, R.SizeBefore);
    EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
    for (unsigned I = 0; I < 256; ++I) {
      llvm::APInt U(W, I & ((1u << W) - 1)), V(W, I >> W);
      ASSERT_EQ(C.eval(R.Expr, {U, V}), C.eval(Root, {U, V}));
    }
  }
}

TEST(SymMBAObservedWindow, ProjectsOnlyPayloadAndPreservesClippedSignFill) {
  SymContext C;
  constexpr unsigned W = 6;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Low = [&](SymRef V) { return C.mkExtract(V, 0, 2); };
  auto Twice = C.mkShl(X, C.mkOne(W));
  auto Payload = C.mkAShr(Twice, C.mkConst(W, 3));
  auto Fill = C.mkAShr(Y, C.mkConst(W, 5));
  // The first window reads x[2:4]. The second includes a copy of
  // the sign bit. In the two-bit product, 2*x*(x^y) equals 2*x*~y.
  auto P = C.mkMul({C.mkConst(W, 2), Payload, C.mkXor(X, Y), X});
  auto Q = C.mkSExt(Low(C.mkMul(Fill, X)), W);
  auto Root = C.mkAdd(C.mkZExt(Low(P), W), Q);
  auto Short =
      C.mkMul({C.mkConst(2, 2), C.mkExtract(X, 2, 2), Low(X), C.mkNot(Low(Y))});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  // The second digit spans the original sign bit and one copy.
  // Reconstruct those two bits, not an unsigned one-bit payload.
  auto Sign = C.mkSExt(C.mkExtract(Y, W - 1, 1), 2);
  auto Clipped = C.mkSExt(C.mkMul(Sign, Low(X)), W);
  auto Earlier = C.mkAdd(C.mkZExt(Short, W), Q);
  auto Expected = C.mkAdd(C.mkZExt(Short, W), Clipped);
  EXPECT_EQ(R.Expr, Expected);
  EXPECT_LT(C.readabilityCost(R.Expr), C.readabilityCost(Earlier));
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  for (unsigned I = 0; I < 4096; ++I) {
    llvm::APInt U(W, I & ((1u << W) - 1)), V(W, I >> W);
    ASSERT_EQ(C.eval(R.Expr, {U, V}), C.eval(Root, {U, V}));
  }
}

TEST(SymMBAObservedWindow, FactorsSquaresUsingOnlyObservableBits) {
  SymContext C;
  constexpr unsigned W = 6;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto L = C.mkAnd(Y, C.mkConst(W, 3));
  auto M = C.mkZExt(C.mkExtract(Y, 2, 2), W);
  auto H = C.mkAShr(Y, C.mkConst(W, 4));
  // The variable shift must survive. Only the square multiplied by
  // 16 observes two low bits; replacing L*L by parity would be wrong.
  auto Root = C.mkAdd({C.mkMul({C.mkConst(W, 2), C.mkAShr(X, Y), M}),
                       C.mkMul({X, L, L}), C.mkMul({C.mkConst(W, 16), X, M, M}),
                       C.mkMul({C.mkConst(W, 24), X, M, L}),
                       C.mkMul({C.mkConst(W, 32), X, L, H})});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  EXPECT_LT(R.SizeAfter, 41u);
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  for (unsigned I = 0; I < 4096; ++I) {
    llvm::APInt U(W, I & ((1u << W) - 1)), V(W, I >> W);
    ASSERT_EQ(C.eval(R.Expr, {U, V}), C.eval(Root, {U, V}));
  }
}

TEST(SymMBAObservedWindow, JoinsUnscaledAndOddWeightedWrappedColumns) {
  for (unsigned W : {4u, 13u, 65u, 257u, 4097u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto A = C.mkXor(X, Z), B = C.mkAdd(X, Y);
    const unsigned K = (W + 1) / 2;
    auto Shift = C.mkConst(W, K);
    auto Low = [&](SymRef V) { return C.mkZExt(C.mkExtract(V, 0, K), W); };
    auto P = C.mkMul({C.mkAShr(A, Shift), B, Z});
    auto Cell = C.mkSExt(C.mkExtract(P, 0, W - K), W);
    auto Q = C.mkShl(C.mkMul({A, C.mkLShr(B, Shift), Z}), Shift);
    auto T = C.mkShl(C.mkMul({A, B, C.mkLShr(Z, Shift)}), Shift);
    for (auto U : {C.mkOne(W), C.mkConst(W, 3)}) {
      // Restoring the missing outer shift would change the result by
      // (2^K - 1)*U*Cell, including the sign of the clipped product.
      auto Root = C.mkAdd({C.mkMul({U, Low(A), Low(B), Low(Z)}),
                           C.mkMul(U, Cell), C.mkMul(U, Q), C.mkMul(U, T)});
      auto Full = C.mkMul({U, A, B, Z});
      auto Delta = C.mkConst(llvm::APInt::getLowBitsSet(W, K));
      auto Ref = C.mkSub(Full, C.mkMul({Delta, U, Cell}));
      MBAOptions Opts;
      Opts.MaxWork = 2048;
      Opts.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      ASSERT_NE(R.Expr, Full);
      for (unsigned I = 0; I < (W == 4 ? 4096u : 64u); ++I) {
        llvm::APInt V(W, W == 4 ? I & 15 : I), D(W, (I >> 4) & 15),
            E(W, I >> 8);
        if (W > 4) {
          V = V.rotl(K - 2);
          D = ~llvm::APInt(W, I * 13).rotl(K);
          E = llvm::APInt(W, 2 * I + 1).rotr(K + 1) + 3;
        }
        auto Expected = C.eval(Root, {V, D, E});
        ASSERT_EQ(C.eval(Ref, {V, D, E}), Expected);
        ASSERT_EQ(C.eval(R.Expr, {V, D, E}), Expected);
      }
    }
  }
}

TEST(SymMBAObservedWindow, VerifiesWideColumnsWithCarriesAndHighPadding) {
  std::mt19937_64 Random(0x636f6c756d6e73ULL);
  for (unsigned W : {65u, 127u, 128u, 129u, 257u, 513u, 2048u, 4097u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto Plain = C.mkMul({X, Y, Z, X});
    const unsigned Shift = W / 3;
    auto Scaled = C.mkShl(C.mkMul({X, Y, Z}), C.mkConst(W, Shift));
    auto Root = C.mkAdd(Plain, Scaled);
    auto Short = simplifyWindow(C, Root);
    SymEvalPlan Plan(C, Root), Reduced(C, Short);
    auto Word = [&] {
      llvm::SmallVector<uint64_t, 8> Limbs(llvm::APInt::getNumWords(W));
      std::generate(Limbs.begin(), Limbs.end(), [&] { return Random(); });
      return llvm::APInt(W, Limbs);
    };
    for (unsigned I = 0; I < 32; ++I) {
      auto A = Word(), B = Word(), D = Word();
      if (I == 0)
        A = B = D = llvm::APInt::getAllOnes(W);
      if (I == 1)
        B.clearAllBits();
      if (I == 2)
        A = llvm::APInt::getSignMask(W);
      if (I == 3)
        D = llvm::APInt(W, 3);
      auto ABC = A * B * D;
      auto Expected = ABC * A + ABC.shl(Shift);
      EXPECT_EQ(Plan.eval({A, B, D}), Expected);
      EXPECT_EQ(Reduced.eval({A, B, D}), Expected);
    }
  }
}

TEST(SymMBAObservedWindow, KeepsTheBorrowOfASignedMiddleDigit) {
  constexpr unsigned W = 8;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto L = C.mkAnd(Y, C.mkConst(W, 7));
  auto S = C.mkSExt(C.mkExtract(Y, 3, 2), W);
  auto H = C.mkAShr(Y, C.mkConst(W, 5));
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  // Three high bits remain. Moving the sign bit across the cut
  // changes both neighboring suffixes, even on a balanced square.
  for (auto U : {16u, 17u, 24u}) {
    auto Root =
        C.mkAdd({C.mkMul({X, L, L}), C.mkMul({C.mkConst(W, 64), X, S, S}),
                 C.mkMul({C.mkConst(W, U), X, L, S}),
                 C.mkMul({C.mkConst(W, 64), X, L, H})});
    auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_LT(R.Work, Opts.MaxWork);
    EXPECT_LT(R.SizeAfter, 27u);
    SymEvalPlan Plan(C, R.Expr);
    for (uint64_t A = 0; A < 256; ++A)
      for (uint64_t B = 0; B < 256; ++B) {
        uint64_t Low = B & 7, Mid = ((B >> 3) & 1) - 2 * ((B >> 4) & 1);
        uint64_t Expected = A * (Low * Low + 64 * Mid * Mid + U * Low * Mid +
                                 64 * Low * (B >> 5));
        ASSERT_EQ(Plan.evalU64({A, B}), Expected & 255);
      }
  }
}

TEST(SymMBAObservedWindow, LiftsOnlyTheAlignedPartOfWrappedColumns) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto L = [&](SymRef V) { return C.mkAnd(V, C.mkConst(W, 7)); };
  auto H = [&](SymRef V) { return C.mkLShr(V, C.mkConst(W, 3)); };
  auto S = [&](SymRef V) { return C.mkAShr(V, C.mkConst(W, 3)); };
  auto Wrap = [&](int K, SymRef P, bool Signed) {
    auto T = C.mkExtract(P, 0, 2);
    return C.mkMul(C.mkConst(W, K), Signed ? C.mkSExt(T, W) : C.mkZExt(T, W));
  };
  auto Base =
      C.mkMul({C.mkConst(W, -5), L(X), L(X), L(Y), L(Y), L(Y), L(Y), L(Z)});
  auto PX = C.mkMul({H(X), X, Y, Y, Y, Y, Z});
  auto PY = C.mkMul({H(Y), X, X, Y, Y, Y, Z});
  auto PZ = C.mkMul({S(Z), X, X, Y, Y, Y, Y});
  // The second choice has the wrong multiplicity. Do not treat
  // a product with two high digits as a one-column replacement.
  for (auto V : {X, H(X)}) {
    auto Mixed = C.mkAdd(PX, C.mkMul({S(Y), V, X, Y, Y, Y, Z}));
    auto Root = C.mkAdd({Base, Wrap(16, PY, false), Wrap(-8, PY, true),
                         Wrap(-10, PZ, true), Wrap(12, PX, false),
                         Wrap(-10, Mixed, true)});
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Root, Opts);
    if (V == X) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, 71u);
    }
    SymEvalPlan Before(C, Root), After(C, R.Expr);
    for (uint64_t I = 0; I < (1u << 15); ++I) {
      uint64_t Values[] = {I & 31, (I >> 5) & 31, I >> 10};
      ASSERT_EQ(Before.evalU64(Values), After.evalU64(Values));
    }
  }
}

TEST(SymMBAObservedWindow, JoinsOnlyMatchingSquareDigitsUnderPressure) {
  constexpr unsigned W = 6;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Low = C.mkAnd(Y, C.mkConst(W, 3));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (unsigned End : {3u, 4u, 5u}) {
    auto Mid = C.mkZExt(C.mkExtract(Y, 2, End - 2), W);
    auto High = C.mkAShr(Y, C.mkConst(W, End));
    // An earlier cut leaves live bits in the high square. A perturbed
    // diagonal or a different cofactor must not complete the square.
    for (auto Coefficient : {16u, 17u}) {
      for (auto P : {X, Y}) {
        auto Root = C.mkAdd({C.mkMul({X, Low, Low}),
                             C.mkMul({C.mkConst(W, Coefficient), P, Mid, Mid}),
                             C.mkMul({C.mkConst(W, 6), X, Low, Mid}),
                             C.mkMul({C.mkConst(W, 24), X, Low, High}),
                             C.mkMul({C.mkConst(W, 2), C.mkAShr(X, Y), Mid})});
        auto R = simplifyMBADeep(C, Root, Opts);
        if (End == 4 && Coefficient == 16 && P == X) {
          EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
          EXPECT_LT(R.Work, Opts.MaxWork);
          EXPECT_LE(R.SizeAfter, 31u);
        }
        SymEvalPlan Plan(C, R.Expr);
        for (uint64_t A = 0; A < 64; ++A)
          for (uint64_t B = 0; B < 64; ++B) {
            auto L = B & 3, M = (B >> 2) & ((1u << (End - 2)) - 1);
            auto H = llvm::APInt(W, B).ashr(End).getZExtValue();
            auto Tail =
                llvm::APInt(W, A).ashr(std::min<uint64_t>(W, B)).getZExtValue();
            uint64_t Expected = A * L * (L + 6 * M + 24 * H) +
                                Coefficient * (P == X ? A : B) * M * M +
                                2 * Tail * M;
            ASSERT_EQ(Plan.evalU64({A, B}), Expected & 63);
          }
      }
    }
  }
}

TEST(SymMBAObservedWindow, CollectsRepeatedSignedAndUnsignedColumns) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto D = C.mkConst(W, 3);
  auto L = [&](SymRef V) { return C.mkAnd(V, C.mkConst(W, 7)); };
  auto H = [&](SymRef V) { return C.mkLShr(V, D); };
  auto S = [&](SymRef V) { return C.mkAShr(V, D); };
  auto Root = C.mkAdd({C.mkMul({D, L(X), L(X), L(Y), L(Y), L(Y), L(Y), L(Z)}),
                       C.mkMul({C.mkConst(W, -8), X, X, Y, Y, Y, Y, H(Z)}),
                       C.mkMul({C.mkConst(W, -10), X, X, Y, Y, Y, Z, S(Y)}),
                       C.mkMul({C.mkConst(W, -8), X, X, Y, Y, Y, Z, H(Y)}),
                       C.mkMul({C.mkConst(W, 12), X, Y, Y, Y, Y, Z, S(X)}),
                       C.mkMul({C.mkConst(W, 12), X, Y, Y, Y, Y, Z, H(X)})});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  EXPECT_LE(R.SizeAfter, 35u);
  SymEvalPlan Plan(C, R.Expr);
  for (uint64_t I = 0; I < (1u << 15); ++I) {
    auto A = I & 31, B = (I >> 5) & 31, V = I >> 10;
    auto LX = A & 7, LY = B & 7, LZ = V & 7;
    auto SX = llvm::APInt(W, A).ashr(3).getZExtValue();
    auto SY = llvm::APInt(W, B).ashr(3).getZExtValue();
    uint64_t Expected =
        3 * LX * LX * LY * LY * LY * LY * LZ +
        A * B * B * B *
            (12 * B * V * (SX + (A >> 3)) -
             A * (8 * B * (V >> 3) + V * (10 * SY + 8 * (B >> 3))));
    ASSERT_EQ(Plan.evalU64({A, B, V}), Expected & 31);
  }
}

TEST(SymMBAObservedWindow, ProjectsInsideAnExtendedProductFactor) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto A = C.mkXor(X, Y), B = C.mkAdd(Y, Y), K = C.mkConst(W, 3);
  auto Mask = C.mkConst(W, 7);
  auto Root = C.mkAdd(
      {C.mkMul({C.mkConst(W, 12), Z, A, C.mkLShr(B, K)}),
       C.mkMul({C.mkConst(W, 12), Y, A,
                C.mkZExt(C.mkExtract(C.mkLShr(Z, K), 0, 2), W)}),
       C.mkMul({C.mkConst(W, 12), Y, Z, C.mkSExt(C.mkExtract(A, 3, 2), W)}),
       C.mkMul({C.mkConst(W, -5), C.mkAnd(A, Mask),
                C.mkZExt(C.mkExtract(B, 0, 3), W), C.mkAnd(Z, Mask)})});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  EXPECT_LE(R.SizeAfter, 51u);
  SymEvalPlan Before(C, Root), After(C, R.Expr);
  for (uint64_t I = 0; I < (1u << 15); ++I) {
    uint64_t Values[] = {I & 31, (I >> 5) & 31, I >> 10};
    ASSERT_EQ(Before.evalU64(Values), After.evalU64(Values));
  }
}

TEST(SymMBAObservedWindow, WideResidualScalesCheckEveryLimb) {
  std::mt19937_64 Random(7326741);
  for (unsigned W : {193u, 257u, 513u, 1025u, 2049u}) {
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Negative = llvm::APInt(W, -13, true);
    auto Flat = C.mkMul({C.mkConst(Negative), X, Y, X});
    for (uint64_t Low :
         {uint64_t(3), uint64_t(-5), uint64_t(6), uint64_t(1) << 63}) {
      llvm::APInt Unit(W, Low, true);
      auto K = Unit - Unit.shl(W / 2);
      for (bool Damaged : {false, true}) {
        if (Damaged)
          K.flipBit(W - 2);
        SymEvalPlan Plan(C, C.mkAdd(Flat, C.mkMul(C.mkConst(K), Y)));
        for (unsigned I = 0; I < 12; ++I) {
          auto Word = [&] {
            llvm::SmallVector<uint64_t, 8> Words(llvm::APInt::getNumWords(W));
            std::generate(Words.begin(), Words.end(), [&] { return Random(); });
            return llvm::APInt(W, Words);
          };
          auto A = Word(), B = Word();
          EXPECT_EQ(Plan.eval({A, B}), Negative * A * B * A + K * B);
        }
      }
    }
  }
}

TEST(SymMBAObservedWindow, StreamsWideSquareRowsWithinOneSmallBudget) {
  for (unsigned W : {1025u, 2048u, 2049u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Z = C.mkVar("z", W);
    auto P = C.mkXor(X, Z);
    const auto K = llvm::APInt::getOneBitSet(W, 119) - 13;
    for (unsigned A : {63u, 64u, 65u, 193u}) {
      SCOPED_TRACE(A);
      unsigned B = W - A;
      auto L = C.mkAnd(Y, C.mkConst(llvm::APInt::getLowBitsSet(W, A)));
      auto M = C.mkZExt(C.mkExtract(Y, A, B - A), W);
      auto H = C.mkAShr(Y, C.mkConst(W, B));
      auto S = C.mkAnd(Y, C.mkConst(llvm::APInt::getHighBitsSet(W, W - A)));
      auto Row = [&](const llvm::APInt &D, const llvm::APInt &U,
                     const llvm::APInt &V) {
        return C.mkAdd({C.mkMul({C.mkConst(K), P, X, X, L, L}),
                        C.mkMul({C.mkConst(D), P, X, X, M, M}),
                        C.mkMul({C.mkConst(U), P, X, X, L, M}),
                        C.mkMul({C.mkConst(V), P, X, X, L, H})});
      };
      auto D = K.shl(2 * A), U = (K.shl(1) - 3).shl(A);
      auto V = U.shl(B - A);
      auto Full = C.mkMul({C.mkConst(K), Y, Y});
      auto Corrected = [&](SymRef R) {
        return C.mkMul({P, X, X, C.mkAdd(Full, C.mkMul(L, R))});
      };
      MBAOptions Opts;
      Opts.MaxWork = 128;
      for (auto Samples : {0u, 64u}) {
        Opts.VerifySamples = Samples;
        auto R = simplifyMBADeep(C, Row(D, U, V), Opts);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
        EXPECT_LT(R.Work, Opts.MaxWork);
        EXPECT_EQ(R.Expr,
                  Corrected(C.mkMul(C.mkConst(llvm::APInt(W, -3, true)), S)));
        auto Other = simplifyMBADeep(
            C, Row(D, K.shl(A + 1) - 5, K.shl(B + 1) + 7), Opts);
        EXPECT_EQ(
            Other.Expr,
            Corrected(C.mkAdd(C.mkMul(C.mkConst(llvm::APInt(W, -5, true)), M),
                              C.mkMul(C.mkConst(W, 7), H))));
      }
      // Both mutations are invisible in the low limbs. A changed
      // diagonal invalidates the row; a changed cross term is live.
      D.flipBit(W - 1);
      V.flipBit(W - 1);
      Opts.VerifySamples = 0;
      auto Diagonal = simplifyMBADeep(C, Row(D, U, U.shl(B - A)), Opts);
      auto Cross = simplifyMBADeep(C, Row(K.shl(2 * A), U, V), Opts);
      auto Good = Corrected(C.mkMul(C.mkConst(llvm::APInt(W, -3, true)), S));
      auto YValue = llvm::APInt::getOneBitSet(W, B);
      YValue.setBit(A);
      YValue.setBit(0);
      auto Eval = [&](SymRef E) {
        SymEvalPlan Plan(C, E);
        return Plan.eval({llvm::APInt(W, 1), YValue, llvm::APInt(W, 0)});
      };
      auto Bad = Eval(Good);
      Bad.flipBit(W - 1);
      EXPECT_EQ(Eval(Diagonal.Expr), Bad);
      EXPECT_EQ(Eval(Cross.Expr), Bad);
    }
  }
}

TEST(SymMBAObservedWindow, ReassemblesLiveUpperSquareAndCrossProducts) {
  for (unsigned W : {129u, 257u, 513u, 1025u, 2049u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    const unsigned A = W / 6;
    for (unsigned B : {W / 3, W / 2 + 1}) {
      SCOPED_TRACE(B);
      auto L = C.mkAnd(Y, C.mkConst(llvm::APInt::getLowBitsSet(W, A)));
      auto M = C.mkZExt(C.mkExtract(Y, A, B - A), W);
      auto H = C.mkLShr(Y, C.mkConst(W, B));
      auto High = C.mkAShr(Y, C.mkConst(W, B));
      auto Product = [&](unsigned Shift, SymRef J, SymRef K) {
        if (Shift >= W)
          return C.mkZero(W);
        return C.mkMul(
            {C.mkConst(llvm::APInt::getOneBitSet(W, Shift)), X, X, Z, J, K});
      };
      auto T = C.mkMul(M, C.mkAShr(Z, X));
      auto Diagonals =
          C.mkAdd({Product(0, L, L), Product(2 * A, M, M), Product(A + 1, L, M),
                   Product(B + 1, L, High), Product(2 * B, H, H), T});
      auto Cross = Product(A + B + 1, M, H);
      auto Expected = C.mkAdd(C.mkMul({X, X, Z, Y, Y}), T);
      MBAOptions Opts;
      Opts.MaxWork = 128;
      for (auto Samples : {0u, 64u}) {
        Opts.VerifySamples = Samples;
        auto R = simplifyMBADeep(C, C.mkAdd(Diagonals, Cross), Opts);
        EXPECT_EQ(R.Expr, Expected);
        EXPECT_LT(R.Work, Opts.MaxWork);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      }
      Opts.VerifySamples = 0;
      auto Input = C.mkAdd(Diagonals, Product(A + B, M, H));
      auto Short = simplifyMBADeep(C, Input, Opts);
      EXPECT_NE(Short.Expr, Expected);
      auto YValue = llvm::APInt::getOneBitSet(W, B);
      YValue.setBit(A);
      auto Eval = [&](SymRef E) {
        SymEvalPlan Plan(C, E);
        return Plan.eval({llvm::APInt(W, 1), YValue, llvm::APInt(W, 1)});
      };
      EXPECT_EQ(Eval(Short.Expr), Eval(Input));
      EXPECT_NE(Eval(Short.Expr), Eval(Expected));
    }
  }
}

TEST(SymMBAObservedWindow, RetainsTheLastBitOfAPerturbedTriangle) {
  constexpr unsigned W = 11;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto L = C.mkAnd(Y, C.mkConst(W, 7));
  auto M = C.mkZExt(C.mkExtract(Y, 3, 2), W);
  auto H = C.mkAShr(Y, C.mkConst(W, 5));
  auto U = C.mkLShr(Y, C.mkConst(W, 5));
  auto Cell = [&](unsigned K, SymRef A, SymRef B) {
    return C.mkMul({C.mkConst(W, K), X, X, X, A, B});
  };
  // The M*H coefficient is off by the top bit. Folding it as
  // 9*y^2 without a correction would lose the parity of M*H.
  auto Root = C.mkAdd({Cell(9, L, L), Cell(1536, M, U), Cell(1024, H, U),
                       Cell(147, L, M), Cell(576, M, M), Cell(571, L, H)});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Root, Opts);
  ASSERT_LT(R.Work, Opts.MaxWork);
  EXPECT_LT(R.SizeAfter, R.SizeBefore);
  EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
  SymEvalPlan Plan(C, R.Expr);
  for (uint64_t V = 0; V < 2048; ++V) {
    uint64_t A = V & 7, B = (V >> 3) & 3;
    uint64_t Top = llvm::APInt(W, V).ashr(5).getZExtValue();
    auto Value = 9 * V * V + A * (3 * B - 5 * Top) + 1024 * B * Top;
    for (uint64_t T : {1u, 2u, 37u, 2047u})
      ASSERT_EQ(Plan.evalU64({T, V}), (T * T * T * Value) & 2047);
  }
}

TEST(SymMBAObservedWindow, ChecksSplitProductsIndependentlyOfTheReading) {
  constexpr unsigned W = 257, A = 64, B = 127;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto LowBits = llvm::APInt::getLowBitsSet(W, A);
  auto Low = C.mkAnd(Y, C.mkConst(LowBits));
  auto Middle = C.mkZExt(C.mkExtract(Y, A, B - A), W);
  auto Signed = C.mkAShr(Y, C.mkConst(W, B));
  auto High = C.mkLShr(Y, C.mkConst(W, B));
  auto Power = [&](unsigned N) {
    return C.mkConst(llvm::APInt::getOneBitSet(W, N));
  };
  auto Square = C.mkMul({X, Y, Y});
  auto Row = [&](SymRef L) {
    return C.mkAdd({C.mkMul({X, L, L}),
                    C.mkMul({Power(2 * A), X, Middle, Middle}),
                    C.mkMul({Power(A + 1), X, L, Middle}),
                    C.mkMul({Power(B + 1), X, L, High}),
                    C.mkMul({Power(A + B + 1), X, Middle, Signed}),
                    C.mkMul({Power(2 * B), X, Signed, High})});
  };
  MBAOptions Opts;
  auto Source = Row(Low);
  // All digit coordinates already exist. The independent check must
  // not intern either distributed polynomial in the caller's DAG.
  C.mkAnd(Y, C.mkConst(~LowBits));
  C.mkAShr(Y, C.mkConst(W, W - 1));
  auto Count = C.numNodes();
  EXPECT_TRUE(detail::proveSplitProductIdentity(C, Source, Square, Opts));
  EXPECT_EQ(C.numNodes(), Count);
  auto WithSign = C.mkAdd(Square, C.mkMul({X, Low, Signed}));
  auto WithZero = C.mkAdd(Source, C.mkMul({X, Low, High}));
  EXPECT_FALSE(detail::proveSplitProductIdentity(C, WithZero, WithSign, Opts));
  auto Lost = C.mkMul({Power(W - 1), X, High, High});
  EXPECT_FALSE(detail::proveSplitProductIdentity(C, Source,
                                                 C.mkAdd(Square, Lost), Opts));
  LowBits.setBit(W - 2);
  auto Broken = Row(C.mkAnd(Y, C.mkConst(LowBits)));
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto Short = simplifyMBADeep(C, Broken, Opts);
  auto Input = llvm::APInt::getOneBitSet(W, W - 2);
  Input.setBit(0);
  auto Eval = [&](SymRef E) {
    return SymEvalPlan(C, E).eval({llvm::APInt(W, 1), Input});
  };
  EXPECT_EQ(Eval(Short.Expr), Eval(Broken));
  EXPECT_NE(Eval(Short.Expr), Eval(Square));
  Opts.VerifySamples = 1;
  EXPECT_FALSE(detail::proveSplitProductIdentity(C, Source, Square, Opts));
  EXPECT_EQ(simplifyMBADeep(C, Source, Opts).Expr, Square);
  Opts.VerifySamples = 64;
  Opts.MaxTableBytes = 0;
  EXPECT_FALSE(detail::proveSplitProductIdentity(C, Source, Square, Opts));
}

TEST(SymMBAObservedWindow, ReconstructsUnequallyWeightedSquares) {
  for (unsigned W : {129u, 257u, 513u, 2049u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto Word = C.mkXor(Y, Z);
    const unsigned A = W / 6, B = W / 3;
    auto Low = C.mkAnd(Word, C.mkConst(llvm::APInt::getLowBitsSet(W, A)));
    auto Upper =
        C.mkAnd(Word, C.mkConst(llvm::APInt::getHighBitsSet(W, W - A)));
    auto Mid = C.mkZExt(C.mkExtract(Word, A, B - A), W);
    auto High = C.mkAShr(Word, C.mkConst(W, B));
    auto Zero = C.mkLShr(Word, C.mkConst(W, B));
    auto Scale = [&](unsigned K, unsigned S = 0) {
      return C.mkConst(llvm::APInt(W, K).shl(S));
    };
    auto Cell = [&](unsigned K, unsigned S, SymRef F, SymRef G) {
      return C.mkMul({Scale(K, S), X, X, Z, F, G});
    };
    auto Tail = C.mkMul({Scale(3), Mid, C.mkAShr(Z, X)});
    // K L^2 + D L S + J S^2, where S = 2^A M + 2^B H.
    // The last two cells use different extensions of the same high digit.
    auto Row = [&](unsigned D) {
      return C.mkAdd({Cell(3, 0, Low, Low), Cell(D, A, Low, Mid),
                      Cell(D, B, Low, High), Cell(11, 2 * A, Mid, Mid),
                      Cell(11, A + B + 1, Mid, Zero),
                      Cell(11, 2 * B, High, Zero), Tail});
    };
    auto Sq = [&](unsigned K, SymRef F) { return C.mkMul({Scale(K), F, F}); };
    MBAOptions Opts;
    Opts.MaxWork = 128;
    auto Check = [&](unsigned D, SymRef Body) {
      SCOPED_TRACE(D);
      auto Root = Row(D), Expected = C.mkAdd(C.mkMul({X, X, Z, Body}), Tail);
      for (unsigned Samples : {0u, 64u}) {
        Opts.VerifySamples = Samples;
        auto R = simplifyMBADeep(C, Root, Opts);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
        EXPECT_EQ(R.Expr, Expected);
        EXPECT_LT(R.Work, Opts.MaxWork);
      }
      EXPECT_TRUE(detail::proveSplitProductIdentity(C, Root, Expected, Opts));
    };
    Check(0, C.mkAdd(Sq(3, Low), Sq(11, Upper)));
    Check(6, C.mkAdd(Sq(3, Word), Sq(8, Upper)));
    Check(14, C.mkMul(Word, C.mkAdd(C.mkMul(Scale(3), Word),
                                    C.mkMul(Scale(8), Upper))));
    Check(22, C.mkSub(Sq(11, Word), Sq(8, Low)));
  }
}

TEST(SymMBAObservedWindow, ChecksLiveRemaindersOnUnequalSquares) {
  constexpr unsigned W = 11, A = 2, B = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto L = C.mkAnd(Y, C.mkConst(W, 3));
  auto M = C.mkZExt(C.mkExtract(Y, A, B - A), W);
  auto H = C.mkAShr(Y, C.mkConst(W, B)), U = C.mkLShr(Y, C.mkConst(W, B));
  auto Cell = [&](unsigned N, SymRef F, SymRef G) {
    return C.mkMul({C.mkConst(W, N), X, X, F, G});
  };
  auto Build = [&](unsigned Diagonal, unsigned Cross, unsigned Upper,
                   SymRef Top) {
    return C.mkAdd({Cell(3, L, L), Cell(Diagonal, M, M), Cell(Cross, M, H),
                    Cell(Upper, U, H), Cell(5, L, Top)});
  };
  // No L*M column. An unaligned L*H still observes the sign bits.
  auto Good = Build(112, 1792, 1024, H);
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Good, Opts);
  EXPECT_LT(R.SizeAfter, R.SizeBefore);
  EXPECT_LT(R.Work, Opts.MaxWork);
  SymEvalPlan Reference(C, R.Expr);
  for (auto Source : {Good, Build(114, 1792, 1024, H), Build(112, 768, 1024, H),
                      Build(112, 1792, 0, H), Build(112, 1792, 1024, U)}) {
    auto S = simplifyMBADeep(C, Source, Opts);
    SymEvalPlan Plan(C, S.Expr), Original(C, Source);
    bool Differs = false;
    for (unsigned V = 0; V < 1u << W; ++V) {
      llvm::APInt Inputs[] = {llvm::APInt(W, 3), llvm::APInt(W, V)};
      auto Value = Original.eval(Inputs);
      ASSERT_EQ(Plan.eval(Inputs), Value) << V;
      Differs |= Value != Reference.eval(Inputs);
    }
    EXPECT_EQ(Differs, Source != Good);
  }
}

TEST(SymMBAObservedWindow, JoinsRaggedProductBands) {
  for (unsigned W : {65u, 257u, 4097u, 16387u, 65536u, 262147u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto P = C.mkXor(Y, Z);
    // A dense, even scale: whole products can vanish before the last bit.
    auto K = llvm::APInt::getBitsSet(W, 3, W / 2);
    auto Expected = C.mkMul({C.mkConst(K), X, P, X, Y, Z});
    auto Digit = [&](SymRef V, unsigned A, unsigned B) {
      if (!A)
        return C.mkAnd(V, C.mkConst(llvm::APInt::getLowBitsSet(W, B)));
      if (B == W)
        return C.mkAShr(V, C.mkConst(W, A));
      return C.mkZExt(C.mkExtract(V, A, B - A), W);
    };
    llvm::SmallVector<SymRef, 32> Terms;
    for (unsigned I = 0, A = 0; A < W; ++I) {
      const unsigned B = I == 2 ? W : (I + 1) * W / 3;
      const unsigned Cut = W / 4 + 2 * I;
      for (unsigned J = 0, D = 0; D < W; ++J) {
        const unsigned E = J == 2 ? W : (J + 1) * Cut;
        const unsigned F = W / 3 + I + J;
        for (unsigned G : {0u, F}) {
          const unsigned Shift = A + D + G;
          if (Shift >= W - K.countr_zero())
            continue;
          Terms.push_back(
              C.mkMul({C.mkConst(K.shl(Shift)), X, P, Digit(X, A, B),
                       Digit(Y, D, E), Digit(Z, G, G ? W : F)}));
        }
        D = E;
      }
      A = B;
    }
    auto Source = C.mkAdd(Terms);
    MBAOptions Opts;
    Opts.MaxWork = W > 65536 ? 10000 : 512;
    ASSERT_TRUE(detail::proveBandProduct(C, Source, Expected, Opts));
    for (unsigned Samples : {0u, 64u}) {
      Opts.VerifySamples = Samples;
      const auto R = simplifyMBADeep(C, Source, Opts);
      EXPECT_EQ(R.Expr, Expected);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Opts.MaxWork);
    }
    Terms.pop_back();
    EXPECT_FALSE(detail::proveBandProduct(C, C.mkAdd(Terms), Expected, Opts));
    Opts.MaxTableBytes = 0;
    EXPECT_FALSE(detail::proveBandProduct(C, Source, Expected, Opts));
  }
}

TEST(SymMBAObservedWindow, ReassemblesRepeatedProductBands) {
  for (unsigned W : {65u, 257u, 4097u, 65536u, 524309u, 1048583u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto K = llvm::APInt::getBitsSet(W, W / 16, W);
    K.clearBit(W / 16 + 1);
    auto Expected = C.mkMul({C.mkConst(K), X, X, X, Y});
    unsigned Cuts[] = {0, W / 7, W / 3, W};
    auto Digit = [&](unsigned I) {
      if (I == 2)
        return C.mkAShr(X, C.mkConst(W, Cuts[I]));
      return C.mkZExt(C.mkExtract(X, Cuts[I], Cuts[I + 1] - Cuts[I]), W);
    };
    // Three equal words but only one copy of each distinct product.
    // The split of the fourth word depends on the other three digits.
    llvm::SmallVector<SymRef, 20> Terms;
    for (unsigned I = 0; I < 3; ++I)
      for (unsigned J = I; J < 3; ++J)
        for (unsigned L = J; L < 3; ++L) {
          unsigned Copies = I == L ? 1 : I == J || J == L ? 3 : 6;
          unsigned Cut = W / 4 + I + J + L;
          for (unsigned S : {0u, Cut}) {
            unsigned Shift = Cuts[I] + Cuts[J] + Cuts[L] + S;
            if (Shift >= W - K.countr_zero())
              continue;
            auto Part =
                S ? C.mkLShr(Y, C.mkConst(W, S))
                  : C.mkAnd(Y, C.mkConst(llvm::APInt::getLowBitsSet(W, Cut)));
            Terms.push_back(C.mkMul({C.mkConst((K * Copies).shl(Shift)),
                                     Digit(I), Digit(J), Digit(L), Part}));
          }
        }
    auto Source = C.mkAdd(Terms);
    MBAOptions Opts;
    Opts.MaxWork = W > 65536 ? 10000 : 512;
    for (unsigned Verify : {0u, 64u}) {
      Opts.VerifySamples = Verify;
      auto Result = simplifyMBADeep(C, Source, Opts);
      EXPECT_TRUE(Result.Expr == Expected);
      EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(Result.Work, Opts.MaxWork);
    }
    if (W == 257) {
      // Preserve the proposed multiplicity in the low limb but change
      // a live coefficient bit beyond it. No sample can rescue the check.
      auto Middle = Digit(1);
      auto Delta = C.mkMul(
          {C.mkConst(llvm::APInt::getSignMask(W)), Digit(0), Middle, Middle,
           C.mkAnd(Y, C.mkConst(llvm::APInt::getLowBitsSet(W, W / 4 + 2)))});
      auto Broken = C.mkAdd(Source, Delta);
      Opts.VerifySamples = 0;
      auto R = simplifyWindow(C, Broken, Opts);
      auto VX = llvm::APInt::getOneBitSet(W, Cuts[1]) + 1;
      auto Eval = [&](SymRef E) {
        return SymEvalPlan(C, E).eval({VX, llvm::APInt(W, 1)});
      };
      EXPECT_NE(Eval(Broken), Eval(Expected));
      EXPECT_EQ(Eval(Broken), Eval(R));
    }
  }
}

TEST(SymMBAObservedWindow, ChecksWidePowersWithinTheProofBudget) {
  constexpr unsigned W = 257;
  SymContext C;
  auto X = C.mkVar("x", W);
  auto Mask = llvm::APInt::getLowBitsSet(W, 21);
  auto Low = C.mkAnd(X, C.mkConst(Mask));
  auto High = C.mkAnd(X, C.mkConst(~Mask));
  auto K = llvm::APInt::getOneBitSet(W, 128) + 11;
  auto Expected = C.mkMul({C.mkConst(K), X, X, X, X, X, X, X, X});
  // Write the multiplicities independently of either expansion. The first
  // term alone would otherwise visit 256 permutations of just nine keys.
  const unsigned Counts[] = {1, 8, 28, 56, 70, 56, 28, 8, 1};
  llvm::SmallVector<SymRef, 9> Terms;
  for (unsigned I = 0; I <= 8; ++I) {
    llvm::SmallVector<SymRef, 9> Factors(I, High);
    Factors.append(8 - I, Low);
    Factors.push_back(C.mkConst(K * Counts[I]));
    Terms.push_back(C.mkMul(Factors));
  }
  MBAOptions Opts;
  Opts.VerifySamples = 2;
  auto Source = C.mkAdd(Terms);
  ASSERT_TRUE(detail::proveBandProduct(C, Source, Expected, Opts));
  // A coefficient defect above the low limb is still observable.
  auto Wrong = C.mkConst(K + llvm::APInt::getOneBitSet(W, 190));
  EXPECT_FALSE(detail::proveBandProduct(
      C, Source, C.mkMul({Wrong, X, X, X, X, X, X, X, X}), Opts));
}

TEST(SymMBAObservedWindow, ChecksRepeatedProductBands) {
  // At width 11, four copies of the term starting at bit 9 disappear.
  constexpr unsigned W = 11;
  SymContext C;
  auto X = C.mkVar("x", W);
  auto L = C.mkAnd(X, C.mkConst(W, 7)), H = C.mkAShr(X, C.mkConst(W, 3));
  auto Full = C.mkMul({X, X, X, X});
  auto Low = C.mkMul({L, L, L, L});
  auto One = C.mkMul({C.mkConst(W, 4 << 3), L, L, L, H});
  auto Two = [&](unsigned N) {
    return C.mkMul({C.mkConst(W, N << 6), L, L, H, H});
  };
  auto Source = C.mkAdd({Low, One, Two(6)});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  EXPECT_EQ(simplifyWindow(C, Source, Opts), Full);
  SymEvalPlan Reference(C, Full);
  for (auto E : {Source, C.mkAdd({Low, One, Two(5)}), C.mkAdd({Low, Two(6)}),
                 C.mkAdd({Low, One, Two(6),
                          C.mkMul({C.mkConst(W, 512), L, H, H, H})})}) {
    auto R = simplifyWindow(C, E, Opts);
    SymEvalPlan Before(C, E), After(C, R);
    bool Different = false;
    for (unsigned I = 0; I < 1u << W; ++I) {
      llvm::APInt Arg(W, I);
      auto V = Before.eval({Arg});
      ASSERT_EQ(V, After.eval({Arg})) << I;
      Different |= V != Reference.eval({Arg});
    }
    EXPECT_EQ(Different, E != Source);
  }
}

TEST(SymMBAObservedWindow, ReassemblesPartiallyAlignedProductBands) {
  for (unsigned W : {65u, 257u, 4097u, 65536u, 1048583u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    const unsigned Cut[] = {0, W / 5, W / 3, W * 2 / 3, W};
    auto K = llvm::APInt::getHighBitsSet(W, W - W / 19);
    K.clearBit(W / 19 + 2);
    auto Expected = C.mkMul({C.mkConst(K), X, X, Y, Z});
    llvm::SmallVector<SymRef, 32> Terms;
    auto Mask = [&](SymRef V, unsigned A, unsigned B) {
      return C.mkAnd(V, C.mkConst(llvm::APInt::getBitsSet(W, A, B)));
    };
    // Leave one digit in place. Shift the other two by *part* of their
    // offset, masking before and after the shift respectively.
    for (unsigned I = 0; I < 4; ++I)
      for (unsigned J = I; J < 4; ++J)
        for (unsigned L = 0; L < 4; ++L) {
          unsigned Start = Cut[I] + Cut[J] + Cut[L];
          if (Start >= W - K.countr_zero())
            continue;
          unsigned A = Cut[J] / 2, B = Cut[L] / 3;
          auto Left = Mask(X, Cut[I], Cut[I + 1]);
          auto Right = C.mkAShr(Mask(X, Cut[J], Cut[J + 1]), C.mkConst(W, A));
          auto Part =
              Mask(C.mkLShr(Y, C.mkConst(W, B)), Cut[L] - B, Cut[L + 1] - B);
          auto Scale = C.mkConst((K * (I == J ? 1 : 2)).shl(A + B));
          auto Append = [&](SymRef Last) {
            Terms.push_back(C.mkMul({Scale, Left, Right, Part, Last}));
          };
          // Some rows consume Z whole, others have their own partition.
          if ((I + J + L) % 2) {
            unsigned Split = W / 7 + I + L;
            Append(Mask(Z, 0, Split));
            if (Start + Split < W - K.countr_zero())
              Append(Mask(Z, Split, W));
          } else
            Append(Z);
        }
    auto Source = C.mkAdd(Terms);
    MBAOptions Opts;
    Opts.MaxWork = W > 65536 ? 65536 : 1024;
    ASSERT_TRUE(detail::proveBandProduct(C, Source, Expected, Opts));
    for (unsigned Samples : {0u, 64u}) {
      Opts.VerifySamples = Samples;
      auto Result = simplifyMBADeep(C, Source, Opts);
      EXPECT_EQ(Result.Expr, Expected);
      EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(Result.Work, Opts.MaxWork);
    }
  }
}

TEST(SymMBAObservedWindow, ChecksInPlaceProductBands) {
  constexpr unsigned W = 7;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Low = C.mkMul(C.mkAnd(X, C.mkConst(W, 7)), Y);
  auto Side = [&](unsigned Mask, unsigned Scale, unsigned Field) {
    auto V = C.mkAShr(C.mkAnd(X, C.mkConst(W, Mask)), C.mkConst(W, 1));
    return C.mkMul({C.mkConst(W, Scale), V, C.mkAnd(Y, C.mkConst(W, Field))});
  };
  auto A = Side(120, 2, 3), B = Side(120, 2, 124);
  auto Source = C.mkAdd({Low, A, B}), Full = C.mkMul(X, Y);
  MBAOptions Opts;
  Opts.MaxWork = 32;
  Opts.VerifySamples = 0;
  EXPECT_EQ(simplifyWindow(C, Source, Opts), Full);
  for (auto E : {Source, C.mkAdd({Low, A}), C.mkAdd({Low, Side(104, 2, 3), B}),
                 C.mkAdd({Low, A, Side(120, 1, 124)}),
                 C.mkAdd({Low, A, Side(120, 2, 126)})}) {
    auto R = simplifyWindow(C, E, Opts);
    SymEvalPlan Before(C, E), After(C, R);
    bool Different = false;
    for (unsigned I = 0; I < 1u << W; ++I)
      for (unsigned J = 0; J < 1u << W; ++J) {
        llvm::APInt Args[] = {llvm::APInt(W, I), llvm::APInt(W, J)};
        auto V = Before.eval(Args);
        ASSERT_EQ(V, After.eval(Args)) << I << "," << J;
        Different |= V != llvm::APInt(W, (I * J) & ((1u << W) - 1));
      }
    EXPECT_EQ(Different, E != Source);
  }
}

TEST(SymMBAObservedWindow, KeepsOnlyObservableWeightsInProductBands) {
  constexpr unsigned W = 7;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Main = C.mkMul(C.mkAnd(X, C.mkConst(W, 7)), Y);
  // The mask includes sign fill, which disappears only when the
  // coefficient restores the shift. Two low zeros remain in place.
  auto Top = C.mkAnd(C.mkAShr(X, C.mkConst(W, 1)), C.mkConst(W, 124));
  auto Row = [&](unsigned K, unsigned Mask) {
    return C.mkMul({C.mkConst(W, K), Top, C.mkAnd(Y, C.mkConst(W, Mask))});
  };
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto Full = C.mkMul(X, Y);
  for (unsigned K : {2u, 34u, 18u})
    for (unsigned Last : {1u, 2u}) {
      auto E = C.mkAdd({Main, Row(K, 15), Row(Last, 112)});
      auto R = simplifyWindow(C, E, Opts);
      EXPECT_EQ(R == Full, K != 18 && Last == 2);
      SymEvalPlan Before(C, E), After(C, R);
      for (unsigned I = 0; I < 1u << W; ++I)
        for (unsigned J = 0; J < 1u << W; ++J) {
          llvm::APInt Args[] = {llvm::APInt(W, I), llvm::APInt(W, J)};
          ASSERT_EQ(Before.eval(Args), After.eval(Args)) << I << "," << J;
        }
    }
}

TEST(SymMBAObservedWindow, PreservesFactoringForIncompleteProductBands) {
  constexpr unsigned W = 32;
  SymContext C;
  llvm::SmallVector<SymRef, 6> Low, High;
  for (auto Name : {"x", "y", "z", "s", "t", "u"}) {
    auto V = C.mkVar(Name, W);
    const unsigned Cut = Low.empty() ? 8 : 1;
    Low.push_back(C.mkAnd(V, C.mkConst(llvm::APInt::getLowBitsSet(W, Cut))));
    High.push_back(
        C.mkAnd(V, C.mkConst(llvm::APInt::getHighBitsSet(W, W - Cut))));
  }
  // Neither an interior hole nor the missing all-high cell is dead.
  // A failed reconstruction must leave room for partial factoring.
  for (unsigned Gap : {32u, 63u}) {
    llvm::SmallVector<SymRef, 64> Terms;
    for (unsigned Mask = 0; Mask < 64; ++Mask) {
      if (Mask == Gap)
        continue;
      llvm::SmallVector<SymRef, 6> Factors;
      for (unsigned I = 0; I < 6; ++I)
        Factors.push_back((Mask >> I) & 1 ? High[I] : Low[I]);
      Terms.push_back(C.mkMul(Factors));
    }
    MBAOptions Opts;
    Opts.MaxWork = 10000;
    auto Result = simplifyMBADeep(C, C.mkAdd(Terms), Opts);
    EXPECT_LT(Result.Work, Opts.MaxWork);
    EXPECT_LE(Result.SizeAfter, Gap == 63 ? 35u : 305u);
    EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
  }
}

TEST(SymMBAObservedWindow, RejectsDamagedProductBands) {
  constexpr unsigned W = 257, A = 67, B = 128;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Low = [&](SymRef V, unsigned Count) {
    return C.mkAnd(V, C.mkConst(llvm::APInt::getLowBitsSet(W, Count)));
  };
  auto XL = Low(X, A), YL = Low(Y, B);
  auto XH = C.mkAShr(X, C.mkConst(W, A)), YH = C.mkLShr(Y, C.mkConst(W, B));
  auto Term = [&](unsigned Shift, SymRef U, SymRef V) {
    return C.mkMul({C.mkConst(llvm::APInt::getOneBitSet(W, Shift)), U, V});
  };
  auto Base = C.mkMul(XL, YL), Side = Term(A, XH, YL);
  auto Top = Term(B, XL, YH), Both = Term(A + B, XH, YH);
  auto Full = C.mkMul(X, Y);
  MBAOptions Opts;
  Opts.MaxWork = 128;
  auto Source = C.mkAdd({Base, Side, Top, Both});
  ASSERT_TRUE(detail::proveBandProduct(C, Source, Full, Opts));
  EXPECT_EQ(simplifyMBADeep(C, Source, Opts).Expr, Full);
  auto BrokenMask = llvm::APInt::getLowBitsSet(W, A);
  BrokenMask.setBit(W - 2);
  auto WrongLow = C.mkAnd(X, C.mkConst(BrokenMask));
  auto Extra = llvm::APInt::getOneBitSet(W, A + B);
  Extra.setBit(W - 1);
  for (auto Broken :
       {C.mkAdd({Base, Side, Top}),
        C.mkAdd({Base, Side, Top, C.mkMul({C.mkConst(Extra), XH, YH})}),
        C.mkAdd({C.mkMul(WrongLow, YL), Side, Top, Both}),
        C.mkAdd({C.mkMul(Low(X, A + 1), YL), Side, Top, Both}),
        C.mkAdd({Base, Term(A - 1, XH, YL), Top, Both})}) {
    EXPECT_FALSE(detail::proveBandProduct(C, Broken, Full, Opts));
    Opts.VerifySamples = 0;
    const auto R = simplifyMBADeep(C, Broken, Opts);
    EXPECT_NE(R.Expr, Full);
    auto VX = llvm::APInt::getAllOnes(W), VY = llvm::APInt(W, 1);
    VY.setBit(B);
    auto Eval = [&](SymRef E) { return SymEvalPlan(C, E).eval({VX, VY}); };
    EXPECT_NE(Eval(Broken), Eval(Full));
    EXPECT_EQ(Eval(R.Expr), Eval(Broken));
    Opts.VerifySamples = 64;
  }
}

TEST(SymMBAObservedWindow, DistributesSharedFactorsAcrossAlignedCells) {
  SymContext C;
  constexpr unsigned W = 32;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto Low = [&](SymRef V, uint64_t Mask) {
    return C.mkAnd(V, C.mkConst(W, Mask));
  };
  auto High = [&](SymRef V, unsigned N) {
    return C.mkLShr(V, C.mkConst(W, N));
  };
  auto Mid = Low(High(X, 6), 2047);
  auto Top = High(X, 17);
  auto Group = C.mkAdd(C.mkMul(Mid, High(Y, 11)), C.mkMul(Top, Low(Y, 127)));
  auto Row = [&](unsigned Power) {
    auto Term = [&](SymRef V, unsigned S) {
      return C.mkMul({C.mkConst(W, 1u << S), Z, Z, V});
    };
    return C.mkAdd({Term(C.mkMul(Low(X, 63), Y), 0),
                    Term(C.mkMul(Mid, Low(Y, 2047)), 6), Term(Group, Power),
                    Term(C.mkMul(Top, High(Y, 7)), 24)});
  };
  MBAOptions Opts;
  Opts.MaxWork = 512;
  Opts.VerifySamples = 0;
  auto Full = C.mkMul({X, Y, Z, Z});
  const auto Reduced = simplifyMBADeep(C, Row(17), Opts);
  EXPECT_EQ(Reduced.Expr, Full);
  EXPECT_LT(Reduced.Work, Opts.MaxWork);
  // The same factors at a smaller shift must not lose their low bit.
  auto Bad = Row(16);
  auto Partial = simplifyMBADeep(C, Bad, Opts);
  auto Eval = [&](SymRef E) {
    return SymEvalPlan(C, E).eval(
        {llvm::APInt(W, 64), llvm::APInt(W, 2048), llvm::APInt(W, 3)});
  };
  EXPECT_NE(Eval(Bad), Eval(Full));
  EXPECT_EQ(Eval(Partial.Expr), Eval(Bad));
}

TEST(SymMBAObservedWindow, NestedFieldsRetainTheLastObservableWeightBit) {
  for (unsigned W : {257u, 1025u}) {
    SCOPED_TRACE(W);
    SymContext C;
    const unsigned A = W / 3, B = W / 4, S = 3;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Low = [&](SymRef V, unsigned N) {
      return C.mkAnd(V, C.mkConst(llvm::APInt::getLowBitsSet(W, N)));
    };
    auto High = [&](SymRef V, unsigned N) {
      return C.mkAnd(V, C.mkConst(llvm::APInt::getHighBitsSet(W, W - N)));
    };
    // X keeps A-S low zeros after both masks. Y is shifted twice:
    // first by extraction, then at the narrower width before widening.
    auto XL = Low(X, A), YL = Low(Y, B);
    auto XH = High(C.mkLShr(High(X, A - 5), C.mkConst(W, S)), A - S);
    auto Part = C.mkExtract(Y, B / 2, W - B / 2);
    auto YH = C.mkZExt(C.mkLShr(Part, C.mkConst(C.width(Part), B - B / 2)), W);
    auto K = llvm::APInt::getBitsSet(W, 5, W - 7);
    K.setBit(0);
    auto Expected = C.mkMul({C.mkConst(K), X, Y});
    auto Row = [&](const llvm::APInt &Corner) {
      return C.mkAdd({C.mkMul({C.mkConst(K), XL, YL}),
                      C.mkMul({C.mkConst(K.shl(S)), XH, YL}),
                      C.mkMul({C.mkConst(K.shl(B)), XL, YH}),
                      C.mkMul({C.mkConst(Corner), XH, YH})});
    };
    const unsigned Bits = W - (A - S);
    auto Corner = K.shl(S + B);
    auto Source = Row(Corner);
    auto Dead = Row(Corner ^ llvm::APInt::getOneBitSet(W, Bits));
    auto Live = Row(Corner ^ llvm::APInt::getOneBitSet(W, Bits - 1));
    MBAOptions Opts;
    Opts.MaxWork = 512;
    EXPECT_TRUE(detail::proveBandProduct(C, Source, Expected, Opts));
    EXPECT_TRUE(detail::proveBandProduct(C, Dead, Expected, Opts));
    EXPECT_FALSE(detail::proveBandProduct(C, Live, Expected, Opts));
    for (auto Root : {Source, Dead}) {
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_EQ(R.Expr, Expected);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Opts.MaxWork);
    }
    Opts.VerifySamples = 0;
    auto Eval = [&](SymRef E) {
      return SymEvalPlan(C, E).eval(
          {llvm::APInt::getOneBitSet(W, A), llvm::APInt::getOneBitSet(W, B)});
    };
    EXPECT_NE(Eval(Live), Eval(Expected));
    EXPECT_EQ(Eval(simplifyWindow(C, Live, Opts)), Eval(Live));
  }
}

TEST(SymMBAObservedWindow, NestedArithmeticShiftKeepsNarrowSignFill) {
  constexpr unsigned W = 97;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Digit = C.mkAShr(C.mkExtract(X, 2, 4), C.mkConst(4, 1));
  auto XL = C.mkAnd(X, C.mkConst(W, 7));
  auto XH = C.mkAnd(X, C.mkConst(llvm::APInt::getHighBitsSet(W, W - 6)));
  auto YL = C.mkAnd(Y, C.mkConst(W, 31));
  auto YH = C.mkAnd(Y, C.mkConst(llvm::APInt::getHighBitsSet(W, W - 5)));
  auto Row = [&](SymRef Middle) {
    auto Scaled = C.mkMul(C.mkConst(W, 8), C.mkZExt(Middle, W));
    return C.mkAdd({C.mkMul(XL, Y), C.mkMul(XH, Y), C.mkMul(Scaled, YL),
                    C.mkMul(Scaled, YH)});
  };
  auto Clipped = Row(C.mkAnd(Digit, C.mkConst(4, 7)));
  auto Filled = Row(Digit), Expected = C.mkMul(X, Y);
  MBAOptions Opts;
  Opts.MaxWork = 512;
  EXPECT_TRUE(detail::proveBandProduct(C, Clipped, Expected, Opts));
  EXPECT_FALSE(detail::proveBandProduct(C, Filled, Expected, Opts));
  Opts.VerifySamples = 0;
  EXPECT_EQ(simplifyWindow(C, Clipped, Opts), Expected);
  // The narrow shift copies bit 5 to bit 6 before zero extension.
  auto Eval = [&](SymRef E) {
    return SymEvalPlan(C, E).eval({llvm::APInt(W, 0x20), llvm::APInt(W, 1)});
  };
  EXPECT_EQ(Eval(Expected), llvm::APInt(W, 0x20));
  EXPECT_EQ(Eval(Filled), llvm::APInt(W, 0x60));
  EXPECT_EQ(Eval(simplifyWindow(C, Filled, Opts)), Eval(Filled));
}

TEST(SymMBAObservedWindow, NestedProductsRetainAnUnsplitExtendedFactor) {
  constexpr unsigned W = 129;
  SymContext C;
  auto Narrow = C.mkVar("u", 17);
  auto Wide = C.mkVar("v", 257);
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Low = C.mkConst(llvm::APInt::getLowBitsSet(W, 65));
  auto High = C.mkConst(llvm::APInt::getHighBitsSet(W, W - 65));
  auto XL = C.mkAnd(X, Low), YL = C.mkAnd(Y, Low);
  for (auto U :
       {C.mkZExt(Narrow, W), C.mkZExt(C.mkAShr(Narrow, C.mkConst(17, 1)), W),
        C.mkZExt(C.mkAnd(Narrow, C.mkConst(17, 5)), W),
        C.mkExtract(Wide, 7, W)}) {
    auto Source =
        C.mkAdd({C.mkMul({U, XL, YL}), C.mkMul({U, C.mkAnd(X, High), YL}),
                 C.mkMul({U, XL, C.mkAnd(Y, High)})});
    MBAOptions Opts;
    Opts.MaxWork = 128;
    auto R = simplifyMBADeep(C, Source, Opts);
    EXPECT_EQ(R.Expr, C.mkMul({U, X, Y}));
    EXPECT_LT(R.Work, Opts.MaxWork);
  }
}

TEST(SymMBAObservedWindow, RepositionedFieldsRestoreTheOriginScale) {
  constexpr unsigned W = 257, A = 67, B = 71, S = 5;
  for (unsigned L : {64u, 65u}) {
    SCOPED_TRACE(L);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    // The low A bits of X land at L, even in the origin cell. The
    // narrow left shift drops the rest before the right shift.
    const unsigned N = A + L + 1;
    auto Part = C.mkShl(C.mkExtract(X, 0, N), C.mkConst(N, L + 1));
    auto XL = C.mkZExt(C.mkLShr(Part, C.mkConst(N, 1)), W);
    auto XH = C.mkLShr(X, C.mkConst(W, A));
    auto YL = C.mkAnd(Y, C.mkConst(llvm::APInt::getLowBitsSet(W, B)));
    // Move the high field back left by S, then remove the sign padding.
    // Its lost top S bits are unobservable since the scale contains 2^L.
    auto High = C.mkShl(C.mkExtract(Y, B, W - B), C.mkConst(W - B, S));
    auto YH = C.mkAnd(C.mkSExt(High, W),
                      C.mkConst(llvm::APInt::getBitsSet(W, S, W - B)));
    auto M = L == 64 ? llvm::APInt(W, 1) : llvm::APInt::getOneBitSet(W, 40) + 3;
    auto K = M.shl(L);
    auto Expected = C.mkMul({C.mkConst(K), X, Y, Z});
    auto Row = [&](const llvm::APInt &Weight) {
      return C.mkAdd({C.mkMul({C.mkConst(M), XL, YL, Z}),
                      C.mkMul({C.mkConst(K.shl(A)), XH, YL, Z}),
                      C.mkMul({C.mkConst(Weight), XL, YH, Z}),
                      C.mkMul({C.mkConst(K.shl(A + B - S)), XH, YH, Z})});
    };
    const unsigned Bits = W - L - S;
    auto Weight = M.shl(B - S);
    auto Live = Row(Weight ^ llvm::APInt::getOneBitSet(W, Bits - 1));
    MBAOptions Opts;
    Opts.MaxWork = 512;
    for (auto Root :
         {Row(Weight), Row(Weight ^ llvm::APInt::getOneBitSet(W, Bits))}) {
      EXPECT_TRUE(detail::proveBandProduct(C, Root, Expected, Opts));
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_EQ(R.Expr, Expected);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Opts.MaxWork);
    }
    EXPECT_FALSE(detail::proveBandProduct(C, Live, Expected, Opts));
    Opts.VerifySamples = 0;
    auto Eval = [&](SymRef E) {
      return SymEvalPlan(C, E).eval({llvm::APInt(W, 1),
                                     llvm::APInt::getOneBitSet(W, B),
                                     llvm::APInt(W, 1)});
    };
    EXPECT_EQ(Eval(Live) ^ Eval(Expected), llvm::APInt::getOneBitSet(W, W - 1));
    EXPECT_EQ(Eval(simplifyWindow(C, Live, Opts)), Eval(Live));
  }
}

TEST(SymMBAObservedWindow, RepositionedFieldsRejectLiveFillAndNonPowers) {
  constexpr unsigned W = 97;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Shift = C.mkConst(W, 3);
  auto Mask = llvm::APInt::getLowBitsSet(W, W - 3);
  auto XH = C.mkAnd(X, C.mkConst(~Mask));
  auto YL = C.mkAnd(Y, C.mkConst(W, 15));
  auto YH = C.mkAnd(Y, C.mkConst(~llvm::APInt(W, 15)));
  auto Row = [&](SymRef XL) {
    return C.mkAdd({C.mkMul(XL, YL), C.mkMul(XL, YH), C.mkMul(XH, YL)});
  };
  auto Expected = C.mkMul(X, Y);
  auto Signed = C.mkAShr(C.mkShl(X, Shift), Shift);
  auto Clipped = Row(C.mkAnd(Signed, C.mkConst(Mask)));
  MBAOptions Opts;
  Opts.MaxWork = 512;
  EXPECT_TRUE(detail::proveBandProduct(C, Clipped, Expected, Opts));
  Opts.VerifySamples = 0;
  EXPECT_EQ(simplifyWindow(C, Clipped, Opts), Expected);
  auto Check = [&](SymRef Field, const llvm::APInt &Input) {
    auto Source = Row(Field);
    EXPECT_FALSE(detail::proveBandProduct(C, Source, Expected, MBAOptions{}));
    auto Eval = [&](SymRef E) {
      return SymEvalPlan(C, E).eval({Input, llvm::APInt(W, 1)});
    };
    EXPECT_NE(Eval(Source), Eval(Expected));
    EXPECT_EQ(Eval(simplifyWindow(C, Source, Opts)), Eval(Source));
  };
  // A net shift of zero leaves the sign copies in the result.
  Check(Signed, llvm::APInt::getOneBitSet(W, W - 4));
  // Only the low limb of this multiplier looks like a left shift.
  auto Factor = C.mkConst(llvm::APInt::getOneBitSet(W, 67) + 8);
  Check(C.mkLShr(C.mkMul(Factor, X), Shift), llvm::APInt(W, 1));
}

TEST(SymMBAObservedWindow, RepositionedDeadCellNeedsEnoughOutputPadding) {
  constexpr unsigned W = 129;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto XH = C.mkLShr(X, C.mkConst(W, 126));
  auto YH = C.mkZExt(C.mkShl(C.mkExtract(Y, 125, 4), C.mkConst(4, 1)), W);
  auto Expected = C.mkMul(X, Y);
  // The source offsets exceed W. Only one low zero survives in the
  // operands; coefficient bit 127 can still change the product.
  auto Row = [&](const llvm::APInt &K) {
    return C.mkAdd(Expected, C.mkMul({C.mkConst(K), XH, YH}));
  };
  auto Top = llvm::APInt::getSignMask(W);
  auto Live = Row(Top | Top.lshr(1));
  EXPECT_TRUE(detail::proveBandProduct(C, Row(Top), Expected, MBAOptions{}));
  EXPECT_FALSE(detail::proveBandProduct(C, Live, Expected, MBAOptions{}));
  SymEvalPlan Plan(C, Live);
  EXPECT_EQ(Plan.eval({llvm::APInt::getOneBitSet(W, 126),
                       llvm::APInt::getOneBitSet(W, 125)}),
            Top);
}

TEST(SymMBAObservedWindow, RepositionedCoordinatesKeepOverlappingProducts) {
  for (unsigned W : {32u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto A = C.mkVar("a", W), B = C.mkVar("b", W), D = C.mkVar("d", W);
    const unsigned N = W / 2;
    auto Cut = C.mkConst(W, N);
    auto Power = [&](unsigned I) {
      return C.mkConst(llvm::APInt::getOneBitSet(W, I));
    };
    // The cut applies after multiplication. Only the complete word
    // can flatten back to its factors, with both copies of B.
    auto X = C.mkMul(A, B), Y = C.mkMul(B, D);
    auto XL = C.mkAnd(C.mkMul(Power(2), X),
                      C.mkConst(llvm::APInt::getBitsSet(W, 2, N + 2)));
    auto YL = C.mkAnd(Y, C.mkConst(llvm::APInt::getLowBitsSet(W, N)));
    auto Source =
        C.mkAdd({C.mkMul(XL, YL), C.mkMul({Power(N + 2), C.mkLShr(X, Cut), YL}),
                 C.mkMul({Power(N), XL, C.mkLShr(Y, Cut)})});
    auto Expected = C.mkMul({Power(2), A, B, B, D});
    MBAOptions Opts;
    EXPECT_TRUE(detail::proveBandProduct(C, Source, Expected, Opts));
    EXPECT_FALSE(detail::proveBandProduct(C, Source,
                                          C.mkMul({Power(2), A, B, D}), Opts));
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    EXPECT_EQ(simplifyWindow(C, Source, Opts), Expected);
  }
}

TEST(SymMBAObservedWindow, ClipsOnlyZeroPaddingAroundNarrowProducts) {
  constexpr unsigned W = 32, N = 27;
  SymContext C;
  auto A = C.mkVar("a", W), B = C.mkVar("b", W), Y = C.mkVar("y", W);
  auto X = C.mkMul(A, B);
  auto Narrow = C.mkMul(C.mkExtract(A, 0, N), C.mkExtract(B, 0, N));
  auto Shift = C.mkConst(N, 13), Scale = C.mkConst(W, 1u << 16);
  auto XL = C.mkAnd(C.mkMul(C.mkConst(W, 8), X), C.mkConst(W, 0xfff9));
  auto YL = C.mkAnd(Y, C.mkConst(W, 0xffff));
  // Split X at 13 and 27. Bit 0 of XL is padding; bit 15 of the
  // shifted middle digit reaches bit 31 and is zero only for LShr.
  auto Row = [&](SymRef Middle, unsigned Mask) {
    auto XM = C.mkZExt(C.mkAnd(Middle, C.mkConst(N, Mask)), W);
    auto XH = C.mkLShr(X, C.mkConst(W, N));
    return C.mkAdd({C.mkMul(XL, YL), C.mkMul({Scale, XM, YL}),
                    C.mkMul({C.mkConst(W, 1u << 30), XH, YL}),
                    C.mkMul({Scale, XL, C.mkLShr(Y, C.mkConst(W, 16))})});
  };
  auto Mid = C.mkLShr(Narrow, Shift);
  auto Full = C.mkMul({C.mkConst(W, 8), A, B, Y});
  auto Source = Row(Mid, 0xbfff);
  EXPECT_TRUE(detail::proveBandProduct(C, Source, Full, MBAOptions{}));
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  EXPECT_EQ(simplifyWindow(C, Source, Opts), Full);
  auto Eval = [&](SymRef E) {
    return SymEvalPlan(C, E).eval(
        {llvm::APInt::getAllOnes(W), llvm::APInt(W, 1), llvm::APInt(W, 1)});
  };
  for (auto Live : {Row(Mid, 0xbeff), Row(C.mkAShr(Narrow, Shift), 0xbfff)}) {
    EXPECT_FALSE(detail::proveBandProduct(C, Live, Full, MBAOptions{}));
    EXPECT_NE(Eval(Live), Eval(Full));
    EXPECT_EQ(Eval(simplifyWindow(C, Live, Opts)), Eval(Live));
  }
}

TEST(SymMBAObservedWindow, RepositionedProductsKeepUnalignedResiduals) {
  constexpr unsigned W = 129, N = 64;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Cut = C.mkConst(W, N);
  auto Power = [&](unsigned I) {
    return C.mkConst(llvm::APInt::getOneBitSet(W, I));
  };
  const auto Low = llvm::APInt::getLowBitsSet(W, N);
  auto XL = C.mkAnd(C.mkMul(Power(2), X), C.mkConst(Low.shl(2)));
  auto YL = C.mkAnd(Y, C.mkConst(Low));
  // The omitted high-high cell starts at bit 130. The three live
  // cells make 4*x*y, but neither extra term has their alignment.
  auto Grid =
      C.mkAdd({C.mkMul(XL, YL), C.mkMul({Power(N + 2), C.mkLShr(X, Cut), YL}),
               C.mkMul({Power(N), XL, C.mkLShr(Y, Cut)})});
  const auto Sparse = llvm::APInt::getOneBitSet(W, N) + 1;
  const auto Sign = llvm::APInt::getSignMask(W);
  for (bool Signed : {false, true}) {
    SCOPED_TRACE(Signed);
    auto Field =
        Signed ? C.mkAShr(X, C.mkConst(W, 17)) : C.mkAnd(X, C.mkConst(Sparse));
    auto Tail = C.mkMul(Field, Y);
    auto Source = C.mkAdd(Grid, Tail);
    auto Ref = C.mkAdd(C.mkMul({Power(2), X, Y}), Tail);
    MBAOptions Opts;
    Opts.MaxWork = 512;
    EXPECT_LE(simplifyMBADeep(C, Source, Opts).SizeAfter,
              C.readabilityCost(Ref));
    Opts.VerifySamples = 0;
    const size_t Full = Opts.MaxTableBytes;
    for (size_t Bytes : {size_t(256), Full})
      for (size_t Work : {0u, 32u, 64u, 96u, 512u}) {
        SCOPED_TRACE(Bytes);
        SCOPED_TRACE(Work);
        Opts.MaxWork = Work;
        Opts.MaxTableBytes = Bytes;
        const auto R = simplifyMBADeep(C, Source, Opts);
        EXPECT_LE(R.Work, Work);
        if (!Work)
          EXPECT_EQ(R.Expr, Source);
        if (Bytes == Full && Work == 512)
          EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
        // A stopped expansion must not add a partial row twice or
        // erase the live sign copies or the gap between selected bits.
        SymEvalPlan Plan(C, R.Expr);
        for (const auto &A :
             {Sign, Sparse, ~Sparse, llvm::APInt::getAllOnes(W)})
          for (const auto &B : {llvm::APInt(W, 1), Sparse}) {
            auto Extra = Signed ? A.ashr(17) : A & Sparse;
            EXPECT_EQ(Plan.eval({A, B}), (A.shl(2) + Extra) * B);
          }
      }
  }
}

TEST(SymMBAObservedWindow, MixedSingletonProductsLeaveRoomForFactoring) {
  constexpr unsigned W = 129;
  SymContext C;
  auto X = C.mkVar("x", W);
  llvm::SmallVector<SymRef, 8> Bits, Terms;
  for (unsigned I = 0; I < 8; ++I) {
    auto Bit = C.mkAnd(C.mkFreshVar(W, "y"), C.mkOne(W));
    Bits.push_back(Bit);
    Terms.push_back(C.mkMul(X, Bit));
  }
  // Each mask belongs to a different word. Only X is shared.
  MBAOptions Opts;
  auto Source = C.mkAdd(Terms);
  for (size_t Work : {64u, 128u, 192u}) {
    Opts.MaxWork = Work;
    auto R = simplifyMBADeep(C, Source, Opts);
    EXPECT_LT(R.Work, Opts.MaxWork);
    EXPECT_EQ(R.Expr, C.mkMul(X, C.mkAdd(Bits)));
  }
}

TEST(SymMBAObservedWindow, WideConjunctionLeavesRoomForCellProjection) {
  constexpr unsigned W = 8193, N = 32;
  SymContext C;
  llvm::SmallVector<SymRef, N> Inputs;
  for (unsigned I = 0; I < N; ++I)
    Inputs.push_back(C.mkFreshVar(W, "a"));
  auto Y = C.mkVar("y", W), Z = C.mkVar("z", W), T = C.mkVar("t", W);
  auto High = C.mkLShr(C.mkAnd(Inputs), C.mkConst(W, 8));
  auto Opaque = C.mkMul({C.mkConst(W, 256), High, Y});
  auto Power = [&](unsigned I) {
    return C.mkConst(llvm::APInt::getOneBitSet(W, I));
  };
  // Rebuilding the conjunction under a new mask would consume the
  // allowance for the other cell, where only two bits of Z survive.
  auto Digit = C.mkAnd(C.mkMul(Power(2), Z), C.mkConst(W, 12));
  auto Source = C.mkAdd(Opaque, C.mkMul({Power(W - 4), Digit, T}));
  auto Ref = C.mkAdd(Opaque, C.mkMul({Power(W - 2), Z, T}));
  MBAOptions Opts;
  Opts.MaxWork = 256;
  Opts.VerifySamples = 0;
  const auto Ones = llvm::APInt::getAllOnes(W);
  llvm::SmallVector<llvm::APInt, 4> Args(N + 3, Ones);
  Args[N] = Args[N + 2] = 1;
  for (size_t Bytes : {0u, 4096u, 8192u}) {
    SCOPED_TRACE(Bytes);
    Opts.MaxTableBytes = Bytes;
    auto R = simplifyMBADeep(C, Source, Opts);
    EXPECT_LE(R.Work, Opts.MaxWork);
    if (!Bytes)
      EXPECT_EQ(R.Expr, Source);
    if (Bytes == 8192)
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
    SymEvalPlan Plan(C, R.Expr);
    for (const auto &A :
         {Ones, llvm::APInt::getSignMask(W) + 1, llvm::APInt(W, 514)}) {
      Args[N - 1] = Args[N + 1] = A;
      EXPECT_EQ(Plan.eval(Args), A.lshr(8).shl(8) + A.shl(W - 2));
    }
  }
}

TEST(SymMBAObservedWindow, SeparatesInterleavedProductsBeforeFactoring) {
  constexpr unsigned W = 129, N = 64;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Z = C.mkVar("z", W), T = C.mkVar("t", W);
  auto Shift = C.mkConst(W, N);
  const auto Low = llvm::APInt::getLowBitsSet(W, N);
  auto Scale = C.mkConst(W, 4);
  auto Cross = C.mkConst(llvm::APInt::getOneBitSet(W, N + 2));
  // The first two rows cut through A*B. The third uses the entire
  // product so the builder has flattened A and B. High-high falls at
  // bit 130. Only after reassembly may the two grids share Y and Z.
  auto Grid = [&](SymRef A, SymRef B, SymRef D) {
    auto P = C.mkMul(A, B), L = C.mkAnd(D, C.mkConst(Low));
    auto M = C.mkAnd(C.mkMul(Scale, P), C.mkConst(Low.shl(2)));
    return llvm::SmallVector<SymRef, 3>{
        C.mkMul(M, L), C.mkMul({Cross, C.mkLShr(P, Shift), L}),
        C.mkMul({Cross, A, B, C.mkLShr(D, Shift)})};
  };
  auto A = Grid(X, Y, Z), B = Grid(Y, Z, T);
  auto Source = C.mkAdd({A[0], B[1], A[2], B[0], A[1], B[2]});
  auto Full = C.mkMul({Scale, Y, Z, C.mkAdd(X, T)});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  auto Joined = simplifyMBADeep(C, Source, Opts);
  EXPECT_EQ(Joined.Expr, Full);
  EXPECT_LT(Joined.Work, Opts.MaxWork);

  // An extra cell in one grid must not invalidate the other or turn
  // into part of its scale.
  auto Extra =
      C.mkMul({C.mkConst(W, 16), C.mkAnd(C.mkMul(X, Y), C.mkOne(W)), Z});
  auto Changed = C.mkAdd(Source, Extra);
  auto Expected = C.mkAdd(Full, Extra);
  Opts.MaxWork = 512;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Changed, Opts);
  EXPECT_NE(R.Expr, Full);
  EXPECT_LE(R.SizeAfter, C.readabilityCost(Expected));
  EXPECT_LT(R.Work, Opts.MaxWork);
  SymEvalPlan Plan(C, R.Expr);
  const auto Ones = llvm::APInt::getAllOnes(W);
  for (const auto &U : {Low, ~Low, Ones})
    for (const auto &V : {Low + 2, ~Low, Ones}) {
      const auto Residue = ((U * V) & 1).shl(4);
      EXPECT_EQ(Plan.eval({U, V, Ones, Low}),
                (V * (U + Low)).shl(2) * Ones + Residue * Ones);
    }
}

TEST(SymMBAObservedWindow, ClippedFieldsAreLocalToTheirProduct) {
  constexpr unsigned W = 65;
  const auto Top = llvm::APInt::getSignMask(W);
  const auto Bits = Top + 65534;
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
    auto M = C.mkAnd(C.mkMul(C.mkConst(W, 2), X), C.mkConst(Bits));
    // M selects bits 1..15 and 64. Only the first row loses bit 64.
    auto Tight = [&] {
      return C.mkMul({C.mkConst(llvm::APInt::getOneBitSet(W, 49)), M, Y});
    };
    auto Loose = [&] { return C.mkMul(M, Z); };
    auto First = Reverse ? Loose() : Tight();
    auto Second = Reverse ? Tight() : Loose();
    auto Source = C.mkAdd(First, Second);
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Source, Opts);
    EXPECT_LT(R.SizeAfter, R.SizeBefore);
    EXPECT_LT(R.Work, Opts.MaxWork);
    SymEvalPlan Plan(C, R.Expr);
    for (const auto &A : {Top.lshr(1), ~Top, Bits, Top + 1})
      for (const auto &B : {Bits, Top + 1})
        EXPECT_EQ(Plan.eval({A, B, Top + 1}),
                  (A * B).shl(50) + ((A.shl(1) & Bits) * (Top + 1)));
  }
}

TEST(SymMBAObservedWindow, PreservesSignFillUnlessTheWholeRowVanishes) {
  constexpr unsigned W = 4;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Sign = C.mkAnd(C.mkAShr(C.mkMul(K(2), X), K(1)), K(8));
  auto Tail = C.mkMul({K(4), X, C.mkAnd(C.mkMul(K(2), Y), K(2))});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  for (unsigned M : {2u, 3u}) {
    auto Source = C.mkAdd(Tail, C.mkMul(Sign, C.mkAnd(Y, K(M))));
    auto R = simplifyMBADeep(C, Source, Opts);
    auto Whole = C.mkMul({K(8), X, Y});
    if (M == 2)
      EXPECT_EQ(R.Expr, Whole);
    else
      EXPECT_NE(R.Expr, Whole);
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned A = 0; A < 16; ++A)
      for (unsigned B = 0; B < 16; ++B) {
        auto High = (A & 4) ? 8u : 0u;
        EXPECT_EQ(Plan.eval({llvm::APInt(W, A), llvm::APInt(W, B)}),
                  llvm::APInt(W, (8 * A * B + High * (B & M)) & 15));
      }
  }
}

TEST(SymMBAObservedWindow, FillsOnlyTheMissingBitOfASquare) {
  constexpr unsigned W = 4;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  for (bool Square : {true, false}) {
    auto P = C.mkMul(X, Square ? X : Y);
    auto Source = C.mkAdd(C.mkMul({K(10), C.mkAnd(P, K(1)), Y}),
                          C.mkMul({K(8), C.mkAnd(C.mkLShr(P, K(2)), K(3)), Y}));
    auto Full = C.mkMul({K(10), P, Y});
    auto R = simplifyMBADeep(C, Source, Opts);
    if (Square)
      EXPECT_EQ(R.Expr, Full);
    else
      EXPECT_NE(R.Expr, Full);
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned A = 0; A < 16; ++A)
      for (unsigned B = 0; B < 16; ++B) {
        auto Word = A * (Square ? A : B);
        EXPECT_EQ(Plan.eval({llvm::APInt(W, A), llvm::APInt(W, B)}),
                  llvm::APInt(W, (10 * B * (Word & 13)) & 15));
      }
  }
}

TEST(SymMBAObservedWindow, UsesTheUnitWeightOfTheUpperInterval) {
  constexpr unsigned W = 4;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  MBAOptions Opts;
  Opts.MaxWork = 128;
  auto Source = C.mkAdd(C.mkMul(X, C.mkAnd(Y, K(14))),
                        C.mkMul({K(5), X, C.mkAnd(Y, K(1))}));
  auto Result = C.mkMul(X, C.mkAdd(Y, C.mkMul(K(4), C.mkAnd(Y, K(1)))));
  EXPECT_EQ(simplifyWindow(C, Source, Opts), Result);
}

TEST(SymMBAObservedWindow, LeavesOnlyTheUnpaidLogicalShiftInAProduct) {
  constexpr unsigned W = 8;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Z = C.mkVar("z", W), T = C.mkVar("t", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto XL = C.mkAnd(C.mkLShr(X, K(4)), K(7));
  auto YL = C.mkAnd(C.mkMul(K(2), Y), K(62));
  auto ZL = C.mkAnd(C.mkMul(K(2), Z), K(126));
  auto Source = C.mkAdd(C.mkMul({K(2), XL, YL}), C.mkMul({K(4), ZL, T}));
  // Two of the four shifted-out bits are restored by the coefficient
  // and the low zero in YL. There are still two to shift explicitly.
  auto Ref =
      C.mkAdd(C.mkMul(C.mkLShr(C.mkAnd(X, K(112)), K(2)), C.mkAnd(Y, K(31))),
              C.mkMul({K(8), Z, T}));
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Source, Opts);
  EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
  EXPECT_LT(R.Work, Opts.MaxWork);
  SymEvalPlan Plan(C, R.Expr);
  for (unsigned A = 0; A < 256; ++A)
    for (unsigned B : {1u, 31u, 32u, 255u})
      EXPECT_EQ(Plan.eval({llvm::APInt(W, A), llvm::APInt(W, B),
                           llvm::APInt(W, (B + 3) & 255),
                           llvm::APInt(W, (A + 5) & 255)}),
                llvm::APInt(
                    W, (4 * ((A >> 4) & 7) * (B & 31) + 8 * (B + 3) * (A + 5)) &
                           255));
}

TEST(SymMBAObservedWindow, CompletesNotchedRowsWithoutLosingTheDifference) {
  for (unsigned W : {32u, 65u, 129u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto Notch = C.mkConst(llvm::APInt(W, 2));
    auto Low = C.mkConst(W, 15);
    auto YL = C.mkAnd(Y, Low), YH = C.mkAnd(Y, C.mkNot(Low));
    auto Missing = C.mkAnd(X, Notch);
    auto Field = C.mkAnd(X, C.mkNot(Notch));
    auto Scale = C.mkConst(W, 6);
    auto Source = C.mkAdd(C.mkMul({Scale, X, YL}), C.mkMul({Scale, Field, YH}));
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Source, Opts);
    EXPECT_LT(R.Work, Opts.MaxWork);
    EXPECT_EQ(R.Expr,
              C.mkMul(Scale, C.mkSub(C.mkMul(X, Y), C.mkMul(Missing, YH))));
  }
}

TEST(SymMBAObservedWindow, ChecksTheActualFieldAndScaleOfEveryRepairedRow) {
  constexpr unsigned W = 5;
  // Intern the missing word on both sides of the masked field.
  for (bool Late : {false, true}) {
    SCOPED_TRACE(Late);
    SymContext C;
    auto K = [&](unsigned N) { return C.mkConst(W, N); };
    auto A = C.mkVar("a", W), Y = C.mkVar("y", W);
    auto Early = C.mkAnd(A, K(29));
    auto B = C.mkVar("b", W);
    auto X = Late ? B : A;
    auto Field = Late ? Early : C.mkAnd(B, K(29));
    auto Low = C.mkMul(X, C.mkAnd(Y, K(3)));
    auto Mid = C.mkMul({K(3), Field, C.mkAnd(Y, K(12))});
    auto High = C.mkMul(C.mkAnd(X, K(27)), C.mkAnd(Y, K(16)));
    auto Source = C.mkAdd({Low, Mid, High});
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    auto R = simplifyMBADeep(C, Source, Opts);
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned I = 0; I < 32; ++I)
      for (unsigned J = 0; J < 32; ++J)
        for (unsigned L = 0; L < 32; ++L) {
          unsigned V = Late ? L : I, Z = Late ? I : L;
          auto Expected =
              V * (J & 3) + 3 * (Z & 29) * (J & 12) + (V & 27) * (J & 16);
          ASSERT_EQ(Plan.eval({llvm::APInt(W, I), llvm::APInt(W, J),
                               llvm::APInt(W, L)}),
                    llvm::APInt(W, Expected & 31));
        }
  }
}

TEST(SymMBAObservedWindow, ASecondClippedAxisCannotJustifyAFilledHole) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto K = [&](unsigned V) { return C.mkConst(8, V); };
  auto Source = C.mkAdd(C.mkMul(C.mkAnd(X, K(0xfa)), C.mkAnd(Y, K(0x8f))),
                        C.mkMul(X, C.mkAnd(Y, K(0xf0))));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Source, Opts);
  SymEvalPlan Plan(C, R.Expr);
  EXPECT_EQ(Plan.eval({llvm::APInt(8, 1), llvm::APInt(8, 128)}),
            llvm::APInt(8, 128));
}

TEST(SymMBAObservedWindow, SparseMaskKeepsOnlyObservableSignFill) {
  constexpr unsigned W = 7;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto Z = C.mkVar("z", W), T = C.mkVar("t", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Sign = C.mkAShr(C.mkMul(K(2), X), K(1));
  auto Tail = C.mkMul({K(4), Z, C.mkAnd(C.mkMul(K(2), T), K(62))});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  for (unsigned Scale : {1u, 2u}) {
    auto Source = C.mkAdd(C.mkMul({K(Scale), C.mkAnd(Sign, K(85)), Y}), Tail);
    auto R = simplifyMBADeep(C, Source, Opts);
    EXPECT_LT(R.Work, Opts.MaxWork);
    auto Selected = C.mkAnd(Scale == 1 ? Sign : X, K(85));
    EXPECT_EQ(R.Expr,
              C.mkAdd(C.mkMul({K(Scale), Selected, Y}), C.mkMul({K(8), Z, T})));
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned I = 0; I < 128; ++I) {
      auto U = llvm::APInt(W, I);
      auto Expected =
          Scale * (U.shl(1).ashr(1).getZExtValue() & 85) * 3 + 8 * 5 * 7;
      EXPECT_EQ(Plan.eval({U, llvm::APInt(W, 3), llvm::APInt(W, 5),
                           llvm::APInt(W, 7)}),
                llvm::APInt(W, Expected & 127));
    }
  }
}

TEST(SymMBAObservedWindow, ScaledProductCanDropAMaskOverASignedExtract) {
  SymContext C;
  auto X = C.mkVar("x", 5), Y = C.mkVar("y", 5);
  auto Digit = C.mkSExt(C.mkExtract(X, 1, 4), 5);
  auto K = C.mkConst(5, 8);
  MBAOptions Opts;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, C.mkMul({K, C.mkAnd(Digit, C.mkConst(5, 15)), Y}),
                           Opts);
  EXPECT_EQ(R.Expr, C.mkMul({K, Digit, Y}));
  EXPECT_LT(R.Work, Opts.MaxWork);
}

TEST(SymMBAObservedWindow, TopDigitSpellingDoesNotHideACarryCorrection) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto K = [&](unsigned V) { return C.mkConst(8, V); };
  auto A = C.mkLShr(X, K(4)), B = C.mkLShr(Y, K(4));
  auto Low = C.mkMul(C.mkAnd(X, K(15)), C.mkAnd(Y, K(15)));
  auto Source = C.mkAdd(
      {Low, C.mkMul({K(8), A, Y}), C.mkMul({K(16), X, C.mkAnd(B, K(15))})});
  auto Column = [&](SymRef V) { return C.mkMul(K(16), C.mkAnd(V, K(15))); };
  auto Wrapped = C.mkAdd({Low, Column(C.mkMul(A, Y)), Column(C.mkMul(B, X))});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  EXPECT_EQ(simplifyWindow(C, Source, Opts),
            C.mkMul(Y, C.mkSub(X, C.mkMul(K(8), A))));
  EXPECT_EQ(simplifyWindow(C, Wrapped, Opts), C.mkMul(X, Y));
}

TEST(SymMBAObservedWindow, ClosesAnIntervalAcrossAnInterveningCrossTerm) {
  for (auto W : {8u, 69u, 129u}) {
    for (bool Product : {false, true}) {
      SCOPED_TRACE(W);
      SCOPED_TRACE(Product);
      SymContext C;
      auto X = C.mkVar("x", W), Z = C.mkVar("z", W);
      auto A = Product ? C.mkMul(X, Z) : C.mkXor(X, Z);
      auto Y = C.mkVar("y", W);
      auto K = [&](unsigned N) { return C.mkConst(W, N); };
      const auto B = W / 3, P = B - 1;
      auto Low = C.mkConst(llvm::APInt::getLowBitsSet(W, B));
      auto AL = C.mkAnd(A, Low), YL = C.mkAnd(Y, Low);
      auto AH = C.mkLShr(A, K(P)), YH = C.mkLShr(Y, K(B));
      auto Scale = [&](unsigned N, unsigned S) {
        return C.mkConst(llvm::APInt(W, N).shl(S));
      };
      // The mixed point (P,B) separates (P,0) from (B,0).
      // Only the latter two have opposite coefficients.
      auto Source = C.mkAdd(
          {C.mkMul({K(3), AL, YL}), C.mkMul({Scale(3, P), AH, YL}),
           C.mkMul({Scale(3, B), AL, YH}), C.mkMul({Scale(5, P + B), AH, YH})});
      auto Bit = C.mkAnd(A, Scale(1, P));
      auto Cross = C.mkMul(
          {K(2), C.mkAnd(A, C.mkConst(llvm::APInt::getHighBitsSet(W, W - P))),
           C.mkAnd(Y, C.mkNot(Low))});
      auto Ref = C.mkAdd(Cross, C.mkMul({K(3), Y, C.mkAdd(A, Bit)}));
      MBAOptions Opts;
      Opts.MaxWork = 2048;
      Opts.VerifySamples = 0;
      auto R = simplifyMBADeep(C, Source, Opts);
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
      std::mt19937_64 RNG(W);
      auto Rand = [&] { return llvm::APInt(64, RNG()).zextOrTrunc(W); };
      SymEvalPlan Plan(C, R.Expr);
      for (unsigned I = 0; I < 64; ++I) {
        auto U = Rand(), V = Rand(), T = Rand();
        if (I & 1)
          U.flipAllBits();
        if (I & 2)
          T.flipAllBits();
        auto Word = Product ? U * V : U ^ V;
        auto Expected =
            (Word + (Word & llvm::APInt::getOneBitSet(W, P))) * T * 3 +
            Word.lshr(P).shl(P) * T.lshr(B).shl(B) * 2;
        ASSERT_EQ(Plan.eval({U, V, T}), Expected);
      }
    }
  }
}

TEST(SymMBAObservedWindow, TwoEqualMinimumWeightsAreNotAlwaysOpposites) {
  for (auto W : {69u, 70u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto High = [&](SymRef V, unsigned Start) {
      return C.mkAnd(V, C.mkConst(llvm::APInt::getHighBitsSet(W, W - Start)));
    };
    auto A = llvm::APInt::getOneBitSet(W, 63);
    auto K = C.mkConst(llvm::APInt(W, 1) - A);
    auto R = C.mkLShr(X, C.mkConst(W, 1));
    // Split each -2^63 weight so it fits the signed accumulator
    // after the two source contributions meet.
    auto Row = [&](unsigned I) {
      return C.mkSub(C.mkMul({K, High(X, I), Y}),
                     C.mkMul({C.mkConst(W, 2), High(R, I - 1), Y}));
    };
    auto Cross = C.mkMul({C.mkConst(W, 3), High(X, 2), High(Y, 2)});
    auto Source = C.mkAdd({Row(2), Cross, Row(5)});
    MBAOptions Opts;
    Opts.MaxWork = 2048;
    Opts.VerifySamples = 0;
    auto Result = simplifyMBADeep(C, Source, Opts);
    SymEvalPlan Plan(C, Result.Expr);
    // The carry into bit 69 survives only in the second width.
    EXPECT_EQ(Plan.eval({llvm::APInt(W, 32), llvm::APInt(W, 1)}), A.shl(6));
    for (unsigned I = 0; I < 128; ++I)
      for (unsigned J : {0u, 1u, 3u, 7u, 63u}) {
        auto U = llvm::APInt(W, I), V = llvm::APInt(W, J);
        auto Expected = llvm::APInt(W, 3 * (I & ~3u) * (J & ~3u)) -
                        A * ((I & ~3u) + (I & ~31u)) * J;
        ASSERT_EQ(Plan.eval({U, V}), Expected);
      }
  }
}

TEST(SymMBAObservedWindow, NormalizesTwoWeightsAtThePrecisionOfTheHighField) {
  for (auto W : {7u, 69u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto K = [&](unsigned N) { return C.mkConst(W, N); };
    auto Mask = C.mkNot(K(7)), Low = C.mkAnd(X, K(7)), High = C.mkAnd(X, Mask);
    MBAOptions Opts;
    Opts.MaxWork = 128;
    Opts.VerifySamples = 0;
    auto Pair = [&](SymRef A, SymRef B) {
      auto Source = C.mkAdd(C.mkMul({A, Low, Y}), C.mkMul({B, High, Y}));
      auto R = simplifyMBADeep(C, Source, Opts);
      EXPECT_LT(R.Work, Opts.MaxWork);
      return R.Expr;
    };
    // A high coefficient perturbation at bit W-3 is invisible;
    // the next lower bit still affects the result.
    auto Bump = C.mkConst(llvm::APInt::getOneBitSet(W, W - 3));
    auto Twice = C.mkMul({K(3), Y, C.mkAdd(X, High)});
    EXPECT_EQ(Pair(K(3), C.mkAdd(K(6), Bump)), Twice);
    EXPECT_EQ(Pair(K(3), C.mkNeg(K(3))),
              C.mkMul({K(3), Y, C.mkSub(C.mkXor(X, Mask), Mask)}));
    EXPECT_EQ(Pair(C.mkNeg(K(2)), C.mkNeg(K(1))),
              C.mkNeg(C.mkMul(Y, C.mkAdd(X, Low))));
    auto Diff = Pair(K(3), C.mkAdd(K(6), C.mkLShr(Bump, K(1))));
    EXPECT_NE(Diff, Twice);
    EXPECT_EQ(C.eval(Diff, {llvm::APInt(W, 8), llvm::APInt(W, 1)}),
              llvm::APInt(W, 48) + llvm::APInt::getOneBitSet(W, W - 1));
  }
}

TEST(SymMBAObservedWindow, SharesSignedSquareDigitsWithAnIndependentTail) {
  constexpr unsigned W = 7;
  for (bool Signed : {false, true}) {
    for (unsigned HighWeight : {64u, 65u}) {
      SCOPED_TRACE(Signed);
      SCOPED_TRACE(HighWeight);
      SymContext C;
      auto K = [&](unsigned V) { return C.mkConst(W, V); };
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
      auto M = C.mkSExt(C.mkExtract(Y, 2, 4), W);
      auto L = C.mkAnd(Y, K(3));
      auto H = Signed ? C.mkAShr(Y, K(6)) : C.mkLShr(Y, K(6));
      // 11 * 2^6 == 64 mod 128. Only the aligned coefficient permits
      // replacing 11*L*L + 64*L*H with 11*L*(Y & 67).
      auto Root = C.mkAdd(
          {C.mkMul({K(48), X, Z, M, M}), C.mkMul({K(76), X, Z, L, M}),
           C.mkMul({K(11), X, Z, L, L}), C.mkMul({K(HighWeight), X, Z, L, H}),
           C.mkMul({K(3), L, M, Z})});
      MBAOptions Opts;
      Opts.MaxWork = 128;
      auto R = simplifyMBADeep(C, Root, Opts);
      if (HighWeight == 64) {
        EXPECT_LT(R.Work, Opts.MaxWork);
        EXPECT_LE(R.SizeAfter, 35u);
        EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      }
      SymEvalPlan Plan(C, R.Expr);
      for (uint64_t B = 0; B < (1u << W); ++B) {
        const auto Low = B & 3;
        const auto Mid = llvm::APInt(4, (B >> 2) & 15).sext(W).getZExtValue();
        const auto High =
            Signed ? llvm::APInt(W, B).ashr(6).getZExtValue() : B >> 6;
        for (uint64_t A : {0u, 1u, 37u, 127u})
          for (uint64_t D : {1u, 14u, 91u}) {
            uint64_t Expected = A * D *
                                    (48 * Mid * Mid + 76 * Low * Mid +
                                     11 * Low * Low + HighWeight * Low * High) +
                                3 * Low * Mid * D;
            ASSERT_EQ(Plan.evalU64({A, B, D}), Expected & 127);
          }
      }
    }
  }
}

TEST(SymMBAObservedWindow, CombinesOnlyOneLiveBitByParity) {
  for (unsigned W : {7u, 16u, 65u, 129u, 1025u}) {
    SCOPED_TRACE(W);
    const unsigned P = W / 2;
    for (unsigned Kind = 0; Kind < 3; ++Kind) {
      SCOPED_TRACE(Kind);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
      auto A = Kind == 2 ? C.mkXor(X, Y) : X;
      auto B = Kind == 1 ? X : Y;
      auto Top = llvm::APInt::getSignMask(W);
      auto Low = C.mkAnd(A, C.mkConst(llvm::APInt::getLowBitsSet(W, P)));
      auto Count = C.mkConst(W, P);
      auto High = C.mkShl(C.mkAShr(A, Count), Count);
      auto Root = C.mkAdd(C.mkMul({C.mkConst(Top), Low, B}),
                          C.mkMul({C.mkConst(Top.lshr(P)), High, B}));
      MBAOptions Opts;
      Opts.MaxWork = 128;
      const auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_LT(R.Work, Opts.MaxWork);
      auto Bit = C.mkLShr(A, Count);
      auto Ref = C.mkMul({C.mkConst(Top), B, C.mkXor(A, Bit)});
      EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
      SymEvalPlan Before(C, Root), After(C, R.Expr);
      for (unsigned I = 0; I < 16; ++I) {
        auto V = llvm::APInt(W, I & 1), U = llvm::APInt(W, (I >> 1) & 1);
        V.setBitVal(P, (I & 4) != 0);
        U.setBitVal(P, (I & 8) != 0);
        V.setBit(W - 1);
        if (Kind == 1)
          EXPECT_EQ(Before.eval({V}), After.eval({V}));
        else
          EXPECT_EQ(Before.eval({V, U}), After.eval({V, U}));
      }
    }
  }
}

TEST(SymMBAObservedWindow, PreservesTheSecondProductPrecisionBesideATopBit) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  auto Low = [&](SymRef V, unsigned Bits) {
    return C.mkAnd(V, K((1u << Bits) - 1));
  };
  MBAOptions Opts;
  Opts.MaxWork = 128;
  for (unsigned Weight : {8u, 16u}) {
    SCOPED_TRACE(Weight);
    auto Origin = C.mkMul({K(Weight), Low(X, 1), Low(X, 1)});
    for (auto High : {C.mkSExt(C.mkExtract(X, 1, 1), W), C.mkLShr(X, K(1))}) {
      auto Root = C.mkAdd(Origin, C.mkMul({K(24), Low(High, 2), Low(X, 2)}));
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LT(R.SizeAfter, R.SizeBefore);
      SymEvalPlan Before(C, Root), After(C, R.Expr);
      for (uint64_t A = 0; A < 32; ++A)
        ASSERT_EQ(Before.evalU64({A}), After.evalU64({A}));
    }
  }
  // A and B cannot both be odd when A xor B is odd. Bits from
  // independent displacements do not satisfy the same implication.
  auto Z = C.mkXor(X, Y);
  auto Root = C.mkAdd(C.mkMul({K(16), Low(X, 1), Low(Y, 2), Low(Z, 3)}),
                      C.mkMul({K(16), Low(C.mkAShr(X, K(1)), 1), Low(Y, 1),
                               Low(C.mkAShr(Z, K(1)), 1)}));
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LT(R.Work, Opts.MaxWork);
  EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkMul({K(16), Y, C.mkLShr(X, K(1)),
                                                    C.mkLShr(Z, K(1))})));
  SymEvalPlan Plan(C, R.Expr);
  for (uint64_t A = 0; A < 32; ++A)
    for (uint64_t B = 0; B < 32; ++B)
      ASSERT_EQ(Plan.evalU64({A, B}),
                (16 * B * (A >> 1) * ((A ^ B) >> 1)) & 31);
}

TEST(SymMBAObservedWindow, AdjacentProductsKeepTheObservableCoefficient) {
  constexpr unsigned W = 5;
  MBAOptions Opts;
  Opts.MaxWork = 128;
  for (unsigned Cut : {1u, 2u}) {
    SCOPED_TRACE(Cut);
    const unsigned K = 1u << (W - Cut - 1);
    const unsigned Mask = (1u << Cut) - 1, HighMask = (1u << (W - Cut)) - 1;
    for (unsigned Weight : {1u, 3u, HighMask, K}) {
      SCOPED_TRACE(Weight);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
      auto V = [&](unsigned I) { return C.mkConst(W, I); };
      auto Digit = [&](SymRef A, unsigned Keep) { return C.mkAnd(A, V(Keep)); };
      auto Low = C.mkMul({V(K), Digit(X, Mask), Digit(Y, 2 * Mask + 1)});
      auto High = Digit(C.mkAShr(X, V(Cut)), HighMask);
      for (unsigned Keep : {HighMask, HighMask >> 1}) {
        SCOPED_TRACE(Keep);
        auto Root =
            C.mkAdd(Low, C.mkMul({V(Weight << Cut), High, Digit(Y, Keep)}));
        auto R = simplifyMBADeep(C, Root, Opts);
        if (Keep == HighMask) {
          EXPECT_LT(R.Work, Opts.MaxWork);
          auto Ref =
              C.mkMul(Y, C.mkAdd(C.mkMul(V(K), X),
                                 C.mkMul(V(Weight - K), Digit(X, 31 ^ Mask))));
          EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
        }
        SymEvalPlan Plan(C, R.Expr);
        for (uint64_t A = 0; A < 32; ++A)
          for (uint64_t B = 0; B < 32; ++B) {
            auto Expected = K * (A & Mask) * (B & (2 * Mask + 1)) +
                            (Weight << Cut) * (A >> Cut) * (B & Keep);
            ASSERT_EQ(Plan.evalU64({A, B}), Expected & 31);
          }
      }
    }
  }
}

TEST(SymMBAObservedWindow, AbsorbsRepeatedConjunctionsOnlyInTheLastBit) {
  constexpr unsigned W = 4;
  MBAOptions Opts;
  Opts.MaxWork = 128;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto Low = [&](SymRef R) { return C.mkExtract(R, 0, 2); };
  auto A = C.mkZExt(C.mkAnd(Low(X), Low(Y)), W);
  auto B = C.mkZExt(C.mkOr(Low(Y), Low(Z)), W);
  for (unsigned Scale : {4u, 8u}) {
    auto V = C.mkConst(W, Scale);
    auto R = simplifyMBADeep(C, C.mkMul({V, A, B, A}), Opts);
    if (Scale == 8) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkMul(V, C.mkAnd(X, Y))));
    }
    SymEvalPlan Plan(C, R.Expr);
    for (uint64_t I = 0; I < 16; ++I)
      for (uint64_t J = 0; J < 16; ++J)
        for (uint64_t L = 0; L < 16; ++L)
          ASSERT_EQ(Plan.evalU64({I, J, L}),
                    (Scale * (I & J) * (J | L) * (I & J)) & 15);
  }
}

TEST(SymMBAObservedWindow, ProjectsPackedSuffixAndKeepsExactlyTheLiveSignFill) {
  for (unsigned W : {8u, 65u, 513u, 1025u}) {
    const unsigned Shift = W / 2;
    for (unsigned Bits : {W - Shift - 1, W - Shift, W - Shift + 1}) {
      SCOPED_TRACE(W);
      SCOPED_TRACE(Bits);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
      auto K = [&](unsigned N) { return C.mkConst(W, N); };
      auto Rest = C.mkMul({K(7), C.mkAnd(X, K(1)), C.mkAnd(Y, K(2))});
      auto Mask = llvm::APInt::getLowBitsSet(W, Bits);
      auto H = C.mkAnd(C.mkAShr(Y, K(Shift)), C.mkConst(Mask));
      // The middle part of X cannot absorb a partial right shift:
      // the complete gap can be paid by the suffix of Y alone.
      auto Root = C.mkAdd(Rest, C.mkMul({K(5), C.mkAnd(X, K(6)), H}));
      MBAOptions Opts;
      Opts.MaxWork = 128;
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LT(R.SizeAfter, R.SizeBefore);
      SymEvalPlan Plan(C, R.Expr);
      for (auto B : {llvm::APInt::getSignMask(W), llvm::APInt::getAllOnes(W),
                     llvm::APInt::getSignedMaxValue(W)})
        for (unsigned A = 0; A < 8; ++A) {
          auto Expected = (B & llvm::APInt(W, 2)) * (7 * (A & 1)) +
                          (B.ashr(Shift) & Mask) * (5 * (A & 6));
          ASSERT_EQ(Plan.eval({llvm::APInt(W, A), B}), Expected);
        }
    }
  }
}

TEST(SymMBAObservedWindow, DistributedBitwiseFieldsRespectProductPrecision) {
  for (unsigned W : {8u, 65u, 129u}) {
    SCOPED_TRACE(W);
    for (unsigned Live : {1u, 4u, 5u}) {
      SCOPED_TRACE(Live);
      SymContext C;
      auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
      auto Scale = C.mkConst(llvm::APInt::getOneBitSet(W, W - Live));
      auto Low = C.mkXor(C.mkExtract(X, 0, 4), C.mkExtract(Y, 0, 4));
      for (auto Ext : {C.mkSExt(Low, W), C.mkZExt(Low, W)}) {
        auto Root = C.mkMul({Scale, Z, Ext});
        MBAOptions Opts;
        Opts.MaxWork = 128;
        auto R = simplifyMBADeep(C, Root, Opts);
        if (Live <= 4) {
          EXPECT_LT(R.Work, Opts.MaxWork);
          EXPECT_LE(R.SizeAfter,
                    C.readabilityCost(C.mkMul({Scale, Z, C.mkXor(X, Y)})));
        }
        SymEvalPlan Before(C, Root), After(C, R.Expr);
        for (unsigned I = 0; I < 32; ++I) {
          llvm::APInt A(W, I), B(W, 7), D(W, 3);
          EXPECT_EQ(After.eval({A, B, D}), Before.eval({A, B, D}));
        }
      }
    }
  }
}

TEST(SymMBAObservedWindow, ShiftedProductMasksPreserveTheFirstLiveBit) {
  constexpr unsigned W = 6;
  for (unsigned Mask : {28u, 24u, 20u}) {
    SCOPED_TRACE(Mask);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    auto K = [&](unsigned V) { return C.mkConst(W, V); };
    auto Term = C.mkAnd(K(Mask), C.mkMul(K(12), C.mkLShr(X, K(1))));
    auto Root = C.mkMul({K(2), Y, Term});
    MBAOptions Opts;
    Opts.MaxWork = 128;
    auto R = simplifyMBADeep(C, Root, Opts);
    if (Mask == 28) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_EQ(R.Expr, C.mkMul({K(24), Y, C.mkLShr(X, K(1))}));
    }
    SymEvalPlan Plan(C, R.Expr);
    for (uint64_t A = 0; A < 64; ++A)
      for (uint64_t B = 0; B < 64; ++B)
        ASSERT_EQ(Plan.evalU64({A, B}),
                  (2 * B * (Mask & (12 * (A >> 1)))) & 63);
  }
}

TEST(SymMBAObservedWindow, RetainsOriginalOperandsInMaskRepairResiduals) {
  constexpr unsigned W = 8;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  auto Z = C.mkXor(X, Y);
  // The top-weight term is identically zero. Replacing (X & 85)
  // by X while proposing the other row needs exactly one correction,
  // even if field projection falls back to the proposed whole term.
  auto Zero = C.mkMul({K(128), X, Y, C.mkAnd(Z, K(1))});
  auto Tail =
      C.mkMul({C.mkAnd(X, K(85)), C.mkAShr(Y, K(1)), C.mkLShr(Z, K(1))});
  auto Root = C.mkAdd(Zero, Tail);
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto R = simplifyMBADeep(C, Root, Opts);
  SymEvalPlan Plan(C, R.Expr);
  EXPECT_EQ(Plan.evalU64({2, 4}), 0u);
  for (uint64_t A = 0; A < 256; ++A)
    for (uint64_t B = 0; B < 256; ++B) {
      auto Expected = (A & 85) * ((B >> 1) | (B & 128)) * ((A ^ B) >> 1);
      ASSERT_EQ(Plan.evalU64({A, B}), Expected & 255);
    }
}

TEST(SymMBAObservedWindow, TransfersOnlyPaidShiftsAndCarryFreeLowConstants) {
  constexpr unsigned W = 5;
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  auto Check = [&](SymRef A, unsigned M, unsigned Scale, SymRef Expected = {}) {
    auto Root = C.mkMul({K(Scale), C.mkAnd(K(M), A), Y});
    auto R = simplifyMBADeep(C, Root, Opts);
    if (Expected) {
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_EQ(R.Expr, Expected);
    }
    SymEvalPlan Before(C, Root), After(C, R.Expr);
    for (uint64_t I = 0; I < 32; ++I)
      for (uint64_t J = 0; J < 32; ++J)
        ASSERT_EQ(Before.evalU64({I, J}), After.evalU64({I, J}));
  };
  auto T = C.mkMul(K(6), X);
  auto Product = C.mkMul({K(24), X, Y});
  // The extra low bit is erased without carrying into the kept bits.
  Check(C.mkAdd(T, K(1)), 6, 4, Product);
  Check(C.mkAdd(T, K(3)), 6, 4);
  Check(C.mkAdd(T, K(1)), 7, 4);
  // After moving one low zero to the outer product, only the low
  // bit of the inner odd factor is observable.
  Check(C.mkMul(K(18), X), 2, 4, C.mkMul({K(8), Y, C.mkAnd(K(1), X)}));
  Check(C.mkMul(K(18), X), 16, 4, C.mkZero(W));
  for (unsigned Shift : {1u, 2u})
    for (unsigned Mask : {2u, 6u, 14u}) {
      SCOPED_TRACE(Shift);
      SCOPED_TRACE(Mask);
      Check(C.mkAShr(T, K(Shift)), Mask, 2);
      Check(C.mkLShr(T, K(Shift)), Mask, 2);
    }
}

TEST(SymMBAObservedWindow, PreservesEachPackedInputOffsetAndExtension) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  for (unsigned Position : {0u, 1u, 3u}) {
    auto Low = C.mkXor(C.mkExtract(X, 1, 2), C.mkExtract(Y, Position, 2));
    for (unsigned Scale : {4u, 8u, 16u})
      for (auto View : {C.mkZExt(Low, W), C.mkSExt(Low, W)}) {
        auto Root = C.mkMul({K(Scale), View, Y});
        auto R = simplifyMBADeep(C, Root, Opts);
        if (Scale >= 8 && Position < 2) {
          EXPECT_LT(R.Work, Opts.MaxWork);
          EXPECT_LT(R.SizeAfter, R.SizeBefore);
        }
        SymEvalPlan Before(C, Root), After(C, R.Expr);
        for (uint64_t I = 0; I < 32; ++I)
          for (uint64_t J = 0; J < 32; ++J)
            ASSERT_EQ(Before.evalU64({I, J}), After.evalU64({I, J}));
      }
  }
}

TEST(SymMBAObservedWindow, ScaledShiftsKeepOnlyObservableBits) {
  constexpr unsigned W = 4;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto A = C.mkMul(K(4), X);
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto Even = C.mkAnd(C.mkAShr(A, K(1)), K(1));
  auto Low = C.mkMul({K(4), C.mkAdd(K(3), A), Y});
  EXPECT_EQ(simplifyWindow(C, C.mkMul({K(8), Even, Y}), Opts), K(0));
  EXPECT_EQ(simplifyWindow(C, Low, Opts), C.mkMul(K(12), Y));
  // Bit two of the shifted word copies x[1], not x[2].
  auto Fill = C.mkAnd(C.mkAShr(A, K(2)), K(4));
  auto R = simplifyWindow(C, C.mkMul({K(2), Fill, Y}), Opts);
  for (unsigned I = 0; I < 256; ++I) {
    llvm::APInt U(W, I & 15), V(W, I >> W);
    EXPECT_EQ(C.eval(R, {U, V}), llvm::APInt(W, (U[1] && V[0]) ? 8 : 0));
  }
}

TEST(SymMBAObservedWindow, PacksSharedDigitsOnlyAtSignMaskPrecision) {
  constexpr unsigned W = 4;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto L = C.mkExtract(X, 0, 2);
  auto A = C.mkZExt(C.mkOr(L, C.mkExtract(Y, 0, 2)), W);
  auto B = C.mkSExt(C.mkAnd(L, C.mkExtract(Y, 2, 2)), W);
  auto Bit = C.mkAnd(C.mkExtract(X, 0, 1), C.mkExtract(Y, 2, 1));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (unsigned Scale : {8u, 4u}) {
    auto K = C.mkConst(W, Scale);
    auto R = simplifyMBADeep(C, C.mkMul({K, A, B, A}), Opts);
    if (Scale == 8) {
      EXPECT_LE(R.SizeAfter, C.readabilityCost(C.mkMul(K, C.mkZExt(Bit, W))));
      EXPECT_LT(R.Work, Opts.MaxWork);
    }
    // A squared is its parity modulo four, but B may need both bits.
    for (unsigned I = 0; I < 256; ++I) {
      unsigned U = I & 15, V = I >> W;
      unsigned Value = Scale * ((U | V) & 1) * (U & (V >> 2));
      EXPECT_EQ(C.eval(R.Expr, {llvm::APInt(W, U), llvm::APInt(W, V)}),
                llvm::APInt(W, Value & 15));
    }
  }
}

TEST(SymMBAObservedWindow, JoinsASignedBitWithItsNegatedWeight) {
  constexpr unsigned W = 4;
  SymContext C;
  auto X = C.mkVar("x", W), M = C.mkAnd(X, C.mkConst(W, 7));
  auto Low = C.mkMul(C.mkAnd(X, C.mkConst(W, 3)), M);
  auto Sign = C.mkSExt(C.mkExtract(X, 2, 1), W);
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (unsigned K : {12u, 4u}) {
    auto Root = C.mkAdd(Low, C.mkMul({C.mkConst(W, K), Sign, M}));
    auto R = simplifyWindow(C, Root, Opts);
    if (K == 12)
      EXPECT_EQ(R, C.mkMul(X, X));
    for (unsigned I = 0; I < 16; ++I) {
      llvm::APInt U(W, I);
      EXPECT_EQ(C.eval(R, {U}), C.eval(Root, {U}));
    }
  }
}

TEST(SymMBAObservedWindow, SignedDigitKeepsItsResidualAndLiveCompanionBits) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  auto D = C.mkSExt(C.mkExtract(X, 2, 2), W);
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  for (unsigned A : {2u, 1u})
    for (unsigned Mask : {7u, 3u}) {
      auto L = C.mkMul({K(A), C.mkAnd(X, K(3)), C.mkAnd(Y, K(15))});
      auto H = C.mkMul({K(4), D, C.mkAnd(Y, K(Mask))});
      auto R = simplifyMBADeep(C, C.mkAdd(L, H), Opts);
      // 2*X hides bit four, but (4 - 2*4)*D still sees the sign fill.
      // Y[3] is dead in H; dropping Y[2] instead changes the product.
      if (A == 2 && Mask == 7) {
        auto Ref = C.mkMul(Y, C.mkSub(C.mkMul(K(2), X), C.mkMul(K(4), D)));
        EXPECT_LE(R.SizeAfter, C.readabilityCost(Ref));
        EXPECT_LT(R.Work, Opts.MaxWork);
      }
      SymEvalPlan Plan(C, R.Expr);
      for (unsigned U = 0; U < 32; ++U)
        for (unsigned V = 0; V < 32; ++V) {
          auto Digit = ((U >> 2) & 1) - ((U >> 2) & 2);
          auto Value = A * (U & 3) * (V & 15) + 4 * Digit * (V & Mask);
          ASSERT_EQ(Plan.evalU64({U, V}), Value & 31);
        }
    }
}

TEST(SymMBAObservedWindow, DoesNotCancelAPaddedFactorAgainstItsScale) {
  constexpr unsigned W = 4;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned V) { return C.mkConst(W, V); };
  // Replacing the arithmetic shift with a logical shift exposes 4.
  // It is a factor, not a second mention of the leading scale.
  auto Shift = C.mkAShr(C.mkOr(K(8), C.mkAnd(X, K(1))), K(1));
  auto Padded = C.mkMul({K(4), C.mkAnd(Y, K(2)), Shift});
  MBAOptions Opts;
  Opts.MaxWork = 128;
  Opts.VerifySamples = 0;
  auto Tail = C.mkMul({K(8), C.mkAnd(X, K(1)), C.mkAnd(Y, K(1))});
  auto Root = C.mkAdd(Padded, Tail);
  SymEvalPlan Plan(C, simplifyWindow(C, Root, Opts));
  for (unsigned I = 0; I < 16; ++I)
    for (unsigned J = 0; J < 16; ++J)
      ASSERT_EQ(Plan.evalU64({I, J}), 8 * (I & J & 1));
}

TEST(SymMBAObservedWindow, SharesTheMatchedSignedSquareAcrossBothReadings) {
  constexpr unsigned W = 5;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W), Z = C.mkVar("z", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Low = C.mkAnd(Y, K(1));
  auto Middle = C.mkSExt(C.mkExtract(Y, 1, 3), W);
  auto High = C.mkLShr(Y, K(4));
  auto Common = C.mkMul({X, X, Z});
  auto Root = C.mkAdd(
      {C.mkMul({K(3), Low, Middle, Z}), C.mkMul({K(22), Common, Low, Middle}),
       C.mkMul({K(13), Common, Low, Low}), C.mkMul({K(16), Common, Low, High}),
       C.mkMul({K(20), Common, Middle, Middle})});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LE(R.SizeAfter, 39u);
  EXPECT_LT(R.Work, 96u);
  SymEvalPlan Plan(C, R.Expr);
  for (unsigned A = 0; A < 32; ++A)
    for (unsigned B = 0; B < 32; ++B) {
      auto L = B & 1;
      auto M = ((B >> 1) & 7) - ((B & 8) ? 8u : 0u);
      auto P = 13 * L * L + 16 * L * (B >> 4) + 22 * L * M + 20 * M * M;
      for (unsigned D = 0; D < 32; ++D)
        ASSERT_EQ(Plan.evalU64({A, B, D}), (D * (A * A * P + 3 * L * M)) & 31);
    }
}

TEST(SymMBAObservedWindow, RebuildsOnlyTheUpperSquareOfOverlappingDigits) {
  constexpr unsigned W = 8;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  // L and M both include bit one. The M*H and H*H weights discard
  // sign fill but the odd L*H weight observes it.
  auto L = C.mkAnd(Y, K(3));
  auto M = C.mkZExt(C.mkExtract(Y, 1, 2), W);
  auto G = C.mkLShr(Y, K(3)), H = C.mkAShr(Y, K(3));
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  for (unsigned Mixed : {96u, 97u}) {
    auto Source =
        C.mkAdd({C.mkMul({K(3), X, L, L}), C.mkMul({K(12), X, M, M}),
                 C.mkMul({K(23), X, L, M}), C.mkMul({K(17), X, L, H}),
                 C.mkMul({K(Mixed), X, M, G}), C.mkMul({K(192), X, H, G})});
    auto R = simplifyMBADeep(C, Source, Opts);
    if (Mixed == 96) {
      EXPECT_LE(R.SizeAfter, 33u);
      EXPECT_LT(R.Work, 64u);
    }
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned B = 0; B < 256; ++B) {
      auto Low = B & 3, Mid = (B >> 1) & 3, High = B >> 3;
      auto Signed = High - ((B & 128) ? 32u : 0u);
      auto P = Low * (3 * Low + 23 * Mid + 17 * Signed) + 12 * Mid * Mid +
               Mixed * Mid * High + 192 * Signed * High;
      for (unsigned A = 0; A < 256; ++A)
        ASSERT_EQ(Plan.evalU64({A, B}), (A * P) & 255);
    }
  }
}

TEST(SymMBAObservedWindow, ProjectsTheLastTwoBitsOfAnOverlappingDiagonal) {
  constexpr unsigned W = 8;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto L = C.mkAnd(Y, K(15));
  auto M = C.mkZExt(C.mkExtract(Y, 3, 2), W);
  auto H = C.mkAShr(Y, K(5));
  auto Root = C.mkAdd({C.mkMul({K(187), X, L, H}), C.mkMul({K(192), X, M, M}),
                       C.mkMul({K(119), X, L, L}), C.mkMul({K(115), X, L, M})});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LE(R.SizeAfter, 29u);
  SymEvalPlan Plan(C, R.Expr);
  for (unsigned B = 0; B < 256; ++B) {
    auto Low = B & 15, Mid = (B >> 3) & 3;
    auto High = (B >> 5) - ((B & 128) ? 8u : 0u);
    auto P = Low * (119 * Low + 115 * Mid + 187 * High) + 192 * Mid * Mid;
    for (unsigned A = 0; A < 256; ++A)
      ASSERT_EQ(Plan.evalU64({A, B}), (A * P) & 255);
  }
}

TEST(SymMBAObservedWindow, PreservesOffCutWeightsAcrossWideSquareLimbs) {
  for (unsigned W : {65u, 129u, 257u, 8193u}) {
    SCOPED_TRACE(W);
    SymContext C;
    auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
    const unsigned A = W / 4 + 1, B = 3 * W / 8;
    auto Bit = [&](unsigned I) { return llvm::APInt::getOneBitSet(W, I); };
    auto Prefix = llvm::APInt::getLowBitsSet(W, A);
    auto Mask = Prefix ^ Bit(A - 2);
    auto L = C.mkAnd(Y, C.mkConst(Mask));
    auto M = C.mkZExt(C.mkExtract(Y, A, B - A), W);
    auto H = C.mkAShr(Y, C.mkConst(W, B)), U = C.mkLShr(Y, C.mkConst(W, B));
    auto Cell = [&](const llvm::APInt &K, SymRef F, SymRef G) {
      return C.mkMul({C.mkConst(K), X, F, G});
    };
    // Distinct low and upper scales. A middle-limb correction multiplies
    // M*H, not U*H; a second perturbation must survive independently.
    auto J = Bit(W - 1 - 2 * A) + 11;
    auto Sign = Bit(W - 1), Witness = Bit(B) | Bit(A) | Bit(A - 2) | 1;
    for (unsigned Faults : {0u, 1u, 2u}) {
      SCOPED_TRACE(Faults);
      auto Cross = Faults ? Bit(W / 2) : llvm::APInt(W, 0);
      // A negative correction keeps the sign fill in M*H observable.
      if (Faults && W == 65)
        Cross.setAllBits();
      auto Top = Faults == 2 ? Sign : llvm::APInt(W, 0);
      auto Root =
          C.mkAdd({Cell(llvm::APInt(W, 3), L, L), Cell(llvm::APInt(W, 7), L, M),
                   Cell(llvm::APInt(W, 5), L, H), Cell(J.shl(2 * A), M, M),
                   Cell(J.shl(A + B + 1) + Cross, M, H),
                   Cell(J.shl(2 * B) + Top, U, H)});
      MBAOptions Opts;
      Opts.VerifySamples = 0;
      Opts.MaxWork = Faults ? 512 : 128;
      auto R = simplifyMBADeep(C, Root, Opts);
      EXPECT_EQ(R.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(R.Work, Opts.MaxWork);
      EXPECT_LT(R.SizeAfter, R.SizeBefore);
      if (Faults < 2)
        EXPECT_LE(R.SizeAfter, Faults ? 43u : 33u);
      SymEvalPlan Plan(C, R.Expr);
      for (const auto &V :
           {Witness, Witness | Sign, llvm::APInt::getAllOnes(W)}) {
        auto Low = V & Mask, Upper = V & ~Prefix;
        auto Mid = V.extractBits(B - A, A).zext(W), High = V.ashr(B);
        auto Line = Low * 3 + Mid * 7 + High * 5;
        auto Expected = Low * Line + J * Upper * Upper + Cross * Mid * High +
                        Top * V.lshr(B) * High;
        ASSERT_EQ(Plan.eval({llvm::APInt(W, 3), V}), Expected * 3);
      }
    }
  }
}

TEST(SymMBAObservedWindow, SharesMiddleDigitWithoutMixingHighShifts) {
  constexpr unsigned W = 65, A = 14, B = W - A - 1;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto Mask = llvm::APInt::getLowBitsSet(W, A + 1);
  Mask.clearBit(A - 2);
  auto L = C.mkAnd(Y, C.mkConst(Mask));
  auto M = C.mkZExt(C.mkExtract(Y, A, B - A), W);
  auto H = C.mkAShr(Y, K(B)), U = C.mkLShr(Y, K(B));
  auto Sign = llvm::APInt::getOneBitSet(W, W - 1);
  // A+B+1 reaches the word boundary. The actual M*U weight is odd,
  // so this term is live even though the aligned cross weight is zero.
  auto D = llvm::APInt(W, 7).shl(2 * A), Cross = Sign | 3;
  auto Root =
      C.mkAdd({C.mkMul({K(3), X, L, L}), C.mkMul({K(11), X, L, M}),
               C.mkMul({K(5), X, L, H}), C.mkMul({C.mkConst(D), X, M, M}),
               C.mkMul({C.mkConst(Cross), X, M, U})});
  MBAOptions Opts;
  Opts.VerifySamples = 0;
  Opts.MaxWork = 128;
  auto R = simplifyMBADeep(C, Root, Opts);
  EXPECT_LE(R.SizeAfter, 40u);
  EXPECT_LT(R.Work, Opts.MaxWork);
  SymEvalPlan Plan(C, R.Expr);
  for (const auto &V : {Mask, Mask | Sign, llvm::APInt::getAllOnes(W)}) {
    auto Low = V & Mask, Mid = V.extractBits(B - A, A).zext(W);
    auto Line = Low * 3 + Mid * 11 + V.ashr(B) * 5;
    auto Expected = Low * Line + Mid * (D * Mid + Cross * V.lshr(B));
    ASSERT_EQ(Plan.eval({llvm::APInt(W, 3), V}), Expected * 3);
  }
}

TEST(SymMBAObservedWindow, PreservesAnIsolatedSignBitInOverlappingRows) {
  constexpr unsigned W = 6;
  SymContext C;
  auto X = C.mkVar("x", W), Y = C.mkVar("y", W);
  auto K = [&](unsigned N) { return C.mkConst(W, N); };
  auto L = C.mkAnd(Y, K(34));
  auto M = C.mkZExt(C.mkExtract(Y, 1, 4), W);
  // The sign bit vanishes from L*L, but not from an odd L*M.
  // An independent arithmetic shift need not follow the cut at bit 5.
  for (unsigned Mixed : {62u, 63u}) {
    const unsigned Offset = Mixed & 1 ? 4 : 5;
    auto H = C.mkAShr(Y, K(Offset));
    auto Root =
        C.mkAdd({C.mkMul({K(15), X, L, L}), C.mkMul({K(Mixed), X, L, M}),
                 C.mkMul({K(59), X, L, H}), C.mkMul({K(60), X, M, M})});
    MBAOptions Opts;
    Opts.VerifySamples = 0;
    Opts.MaxWork = 128;
    auto R = simplifyMBADeep(C, Root, Opts);
    EXPECT_LE(R.SizeAfter, 29u);
    SymEvalPlan Plan(C, R.Expr);
    for (unsigned B = 0; B < 64; ++B) {
      auto Low = B & 34, Mid = (B >> 1) & 15;
      auto High = (B >> Offset) - ((B & 32) ? (64u >> Offset) : 0u);
      auto P = Low * (15 * Low + Mixed * Mid + 59 * High) + 60 * Mid * Mid;
      for (unsigned A = 0; A < 64; ++A)
        ASSERT_EQ(Plan.evalU64({A, B}), (A * P) & 63);
    }
  }
}

TEST(SymMBAObservedWindow, ExhaustedRewriteWorkKeepsCompletedChildReductions) {
  SymContext C;
  auto High = C.mkVar("unobserved_high", 46);
  auto Flag = C.mkVar("flag", 1);
  auto Low = C.mkVar("unobserved_low", 17);
  auto Packed = C.mkConcat({High, Flag, Low});
  auto Read = C.mkExtract(C.mkLShr(Packed, C.mkConst(64, 17)), 0, 1);
  auto Tail = C.mkVar("tail", 64), Divisor = C.mkVar("divisor", 64);
  for (unsigned I = 0; I < 1000; ++I)
    Tail = C.mkUDiv(Tail, Divisor);
  auto Root = C.mkXor(C.mkZExt(Read, 64), Tail);
  MBAOptions Options;
  Options.MaxWork = 100;
  EXPECT_EQ(simplifyWindow(C, Root, Options),
            C.mkXor(C.mkZExt(Flag, 64), Tail));
}

TEST(SymMBAObservedWindow, MaskedFlagReadDropsOtherPackedLanes) {
  SymContext C;
  std::vector<SymRef> Lanes;
  for (unsigned Bit = 0; Bit < 16; ++Bit)
    Lanes.push_back(
        C.mkShl(C.mkZExt(C.mkFreshVar(1, "flag_"), 64), C.mkConst(64, Bit)));
  auto Word = C.mkOr(Lanes);
  auto Read = C.mkAnd(C.mkLShr(Word, C.mkConst(64, 6)), C.mkConst(64, 1));
  auto Expected = C.mkZExt(C.mkExtract(Lanes[6], 6, 1), 64);
  EXPECT_EQ(simplifyWindow(C, Read), simplifyWindow(C, Expected));
  neverd::solver::BitVectorSolver Proof(C);
  EXPECT_EQ(Proof.check(C.mkNe(Read, simplifyWindow(C, Read))),
            neverd::solver::SatResult::Unsat);
}

TEST(SymMBAObservedWindow, SelectedPackedFlagDropsUnobservedInputs) {
  for (unsigned Width : {32U, 64U, 128U, 256U}) {
    SymContext C;
    auto High = C.mkVar("unobserved_high", Width - 18);
    auto Flag = C.mkVar("selected_flag", 1);
    auto Low = C.mkVar("unobserved_low", 17);
    auto Word = C.mkConcat({High, Flag, Low});
    auto Read = C.mkExtract(C.mkLShr(Word, C.mkConst(64, 17)), 0, 1);
    EXPECT_EQ(simplifyWindow(C, Read), Flag) << Width;
  }
}

TEST(SymMBAObservedWindow, UnshiftedSingleBitMaskDropsOtherPackedFlags) {
  for (unsigned Width : {32U, 64U, 128U, 256U}) {
    SymContext C;
    llvm::SmallVector<SymRef> Lanes, Flags;
    for (unsigned Bit = 0; Bit < 16; ++Bit) {
      Flags.push_back(C.mkFreshVar(1, "flag_"));
      Lanes.push_back(C.mkMul(C.mkConst(llvm::APInt::getOneBitSet(Width, Bit)),
                              C.mkZExt(Flags.back(), Width)));
    }
    auto Word = C.mkOr(Lanes);
    auto Read = C.mkAnd(Word, C.mkConst(Width, 64));
    auto Expected = C.mkMul(C.mkConst(Width, 64), C.mkZExt(Flags[6], Width));
    EXPECT_EQ(simplifyWindow(C, Read), Expected) << Width;
    neverd::solver::BitVectorSolver Proof(C);
    EXPECT_EQ(Proof.check(C.mkNe(Read, simplifyWindow(C, Read))),
              neverd::solver::SatResult::Unsat);
  }
}

TEST(SymMBAObservedWindow, FinishesFlagWindowsExposedByArithmeticMeasurement) {
  for (unsigned Width : {32u, 64u, 128u, 256u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("reason", Width);
    auto Selected = C.mkEq(X, C.mkOne(Width));
    llvm::SmallVector<SymRef, 8> Lanes;
    for (unsigned Bit : {0u, 2u, 4u, 6u, 7u, 11u}) {
      auto Flag = Bit == 6 ? Selected : C.mkFreshVar(1, "other_flag_");
      Lanes.push_back(C.mkMul(C.mkConst(llvm::APInt::getOneBitSet(Width, Bit)),
                              C.mkZExt(Flag, Width)));
    }
    auto Word = C.mkOr(Lanes);
    auto Root = C.mkEq(C.mkSub(C.mkOr(Word, C.mkConst(Width, 64)), Word),
                       C.mkZero(Width));
    auto Result = simplifyMBADeep(C, Root);
    EXPECT_EQ(Result.Expr, Selected) << C.toString(Result.Expr);
    // Constructor normalization can finish the exact predicate before this
    // query starts; in that case there is no additional rewrite to report.
    if (Root == Selected) {
      EXPECT_FALSE(Result.Changed);
      EXPECT_EQ(Result.Evidence, MBAEvidence::None);
    } else {
      EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
    }
    neverd::solver::BitVectorSolver Proof(C);
    EXPECT_EQ(Proof.check(C.mkNe(Root, Result.Expr)),
              neverd::solver::SatResult::Unsat);
    auto Independent = C.mkFreshVar(1, "independent_");
    auto Combined = C.mkAnd(Root, Independent);
    auto CombinedResult = simplifyMBADeep(C, Combined);
    EXPECT_EQ(CombinedResult.Expr, C.mkAnd(Selected, Independent))
        << C.toString(CombinedResult.Expr);
    EXPECT_EQ(Proof.check(C.mkNe(Combined, CombinedResult.Expr)),
              neverd::solver::SatResult::Unsat);
    auto ComplementMask = C.mkConst(~llvm::APInt(Width, 64));
    auto Complemented =
        C.mkEq(C.mkNot(C.mkOr(ComplementMask, C.mkNot(Word))), C.mkZero(Width));
    MBAOptions Options;
    Options.MaxWork = 65536;
    auto ComplementedResult = simplifyMBADeep(C, Complemented, Options);
    EXPECT_EQ(ComplementedResult.Expr, C.mkNot(Selected))
        << C.toString(ComplementedResult.Expr);
    EXPECT_LE(ComplementedResult.Work, Options.MaxWork);
  }
}

TEST(SymMBAObservedWindow, UnreducedWindowsKeepTheirComplementedWord) {
  for (unsigned Width : {8u, 16u, 64u, 128u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto Y = C.mkVar("y", Width);
    auto K = [&](int64_t Value) {
      return C.mkConst(llvm::APInt(Width, Value, /*isSigned=*/true));
    };
    auto Low = C.mkConst(~llvm::APInt::getOneBitSet(Width, 7));
    // A window of ~(K|y) drops no lane. Keep the complement, which the
    // enclosing XOR folds into its literal instead of an extract per input.
    auto Result = simplifyMBADeep(
        C, C.mkXor(C.mkConst(Width, 8), C.mkNot(C.mkOr(Low, Y))));
    EXPECT_EQ(Result.Expr,
              C.mkXor(C.mkConst(~llvm::APInt(Width, 8)), C.mkOr(Low, Y)))
        << C.toString(Result.Expr);
    // A longer root window must not discard the shortened word beneath it.
    auto Word = C.mkSub(K(-2), C.mkAdd(K(-91), C.mkXor(K(50), Y)));
    EXPECT_EQ(simplifyWindow(C, C.mkNot(C.mkOr(K(-5), Word))),
              C.mkNot(C.mkOr(K(-5), C.mkAdd(K(90), C.mkXor(K(-51), Y)))));
  }
  SymContext C;
  auto Y = C.mkVar("y", 8);
  auto Root = C.mkXor(C.mkConst(8, 8), C.mkNot(C.mkOr(C.mkConst(8, 0x7f), Y)));
  for (unsigned Work : {0u, 1u, 8u, 64u, 512u, 65536u}) {
    MBAOptions Options;
    Options.MaxWork = Work;
    auto Result = simplifyMBADeep(C, Root, Options);
    EXPECT_LE(Result.Work, Work);
    for (unsigned Input = 0; Input != 256; ++Input)
      EXPECT_EQ(C.evalU64(Result.Expr, {Input}), (8 ^ ~(0x7fu | Input)) & 255);
  }
}

TEST(SymMBAObservedWindow, FinishedReadingsDoNotReplaceShorterWords) {
  for (unsigned Width : {8u, 16u, 64u, 128u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width);
    auto P = C.mkVar("p", 1);
    auto K = [&](uint64_t Value) { return C.mkConst(Width, Value); };
    auto Flag = C.mkMul(K(32), C.mkZExt(P, Width));
    // The comparison is finished locally after the walk. Its re-projected
    // masked terms must not replace the shortened words beneath it.
    auto Root =
        C.mkSlt(Flag, C.mkAdd(C.mkOr(K(64), C.mkAdd(K(98), C.mkNot(X))),
                              C.mkAnd(K(64), C.mkAdd(K(3), C.mkNot(X)))));
    auto Result = simplifyMBADeep(C, Root);
    EXPECT_EQ(Result.Expr,
              C.mkSlt(Flag, C.mkAdd(C.mkOr(K(64), C.mkSub(K(97), X)),
                                    C.mkAnd(K(64), C.mkSub(K(2), X)))))
        << C.toString(Result.Expr);
    EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
  }
}

TEST(SymMBAObservedWindow, LongerWindowsLeaveMasksToKnownBits) {
  // Widths within kSymKnownBitsMaxWidth, where the exact fact fold applies.
  for (unsigned Width : {16u, 64u, 128u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto P = C.mkVar("p", 1), Q = C.mkVar("q", 1);
    // At most five: bit 13 is a known zero, not a lane to project.
    auto Small = C.mkAdd(C.mkMul(C.mkConst(Width, 4), C.mkZExt(Q, Width)),
                         C.mkZExt(P, Width));
    EXPECT_EQ(simplifyWindow(C, C.mkAnd(C.mkConst(Width, 8192), Small)),
              C.mkZero(Width));
    // (K | s) - K is s & ~K: the known-OR subtraction leaves the same mask.
    auto K = C.mkConst(~llvm::APInt(Width, 8192));
    EXPECT_EQ(simplifyWindow(C, C.mkSub(C.mkOr(K, Small), K)), C.mkZero(Width));
  }
}

TEST(SymMBAObservedWindow, SingleBitObservationKeepsArithmeticCarry) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto Read = C.mkAnd(C.mkAdd(X, Y), C.mkConst(8, 64));
  auto Reduced = simplifyWindow(C, Read);
  for (unsigned A = 0; A < 256; ++A)
    for (unsigned B = 0; B < 256; ++B)
      EXPECT_EQ(C.eval(Reduced, {llvm::APInt(8, A), llvm::APInt(8, B)}),
                llvm::APInt(8, (A + B) & 64));
}

TEST(SymMBAObservedWindow, LowObservedBitsIgnoreAnUnrelatedHighAddend) {
  for (unsigned Width : {32U, 64U, 128U, 256U}) {
    SymContext C;
    auto High = C.mkVar("high_flag_bits", Width);
    auto Mask = ~llvm::APInt::getLowBitsSet(Width, 16);
    auto Word =
        C.mkAdd(C.mkAnd(High, C.mkConst(Mask)), C.mkConst(Width, 0x297));
    EXPECT_EQ(simplifyWindow(C, C.mkExtract(Word, 6, 1)), C.mkZero(1));
    EXPECT_EQ(simplifyWindow(C, C.mkExtract(Word, 0, 8)), C.mkConst(8, 0x97));
    auto HighRead = C.mkExtract(Word, 16, 1);
    EXPECT_FALSE(C.isConst(simplifyWindow(C, HighRead)));
    neverd::solver::BitVectorSolver Proof(C);
    EXPECT_EQ(Proof.check(C.mkNe(HighRead, simplifyWindow(C, HighRead))),
              neverd::solver::SatResult::Unsat);
  }
}

TEST(SymMBAObservedWindow, ExtensionWindowsKeepOnlyTheirOwnedBits) {
  SymContext C;
  auto X = C.mkVar("byte", 8);
  for (bool Signed : {false, true}) {
    auto Extended = Signed ? C.mkSExt(X, 64) : C.mkZExt(X, 64);
    EXPECT_EQ(simplifyWindow(C, C.mkExtract(Extended, 4, 4)),
              C.mkExtract(X, 4, 4));
    EXPECT_EQ(simplifyWindow(C, C.mkExtract(Extended, 16, 8)),
              Signed ? C.mkSExt(C.mkExtract(X, 7, 1), 8) : C.mkZero(8));
    auto Crossing = simplifyWindow(C, C.mkExtract(Extended, 4, 8));
    EXPECT_EQ(Crossing, Signed ? C.mkSExt(C.mkExtract(X, 4, 4), 8)
                               : C.mkZExt(C.mkExtract(X, 4, 4), 8));
  }
}

TEST(SymMBAObservedWindow, ShiftWindowsMatchAnExhaustiveIndependentOracle) {
  for (unsigned SourceWidth = 2; SourceWidth <= 5; ++SourceWidth) {
    SymContext C;
    auto X = C.mkVar("source", SourceWidth);
    for (unsigned Kind = 0; Kind < 3; ++Kind)
      for (unsigned Shift = 0; Shift <= SourceWidth + 1; ++Shift) {
        auto Count = C.mkConst(64, Shift);
        auto Value = Kind == 0   ? C.mkLShr(X, Count)
                     : Kind == 1 ? C.mkAShr(X, Count)
                                 : C.mkShl(X, Count);
        for (unsigned Low = 0; Low < SourceWidth; ++Low)
          for (unsigned Width = 1; Width <= SourceWidth - Low; ++Width) {
            auto Result = simplifyWindow(C, C.mkExtract(Value, Low, Width));
            for (unsigned Input = 0; Input < (1U << SourceWidth); ++Input) {
              llvm::APInt A(SourceWidth, Input);
              auto Expected =
                  Kind == 1 ? A.ashr(std::min(Shift, SourceWidth - 1))
                  : Shift >= SourceWidth ? llvm::APInt(SourceWidth, 0)
                  : Kind == 0            ? A.lshr(Shift)
                                         : A.shl(Shift);
              EXPECT_EQ(C.eval(Result, {A}), Expected.extractBits(Width, Low));
            }
          }
      }
  }
}

TEST(SymMBAObservedWindow, ComposesRightShiftsWithTheirSignFill) {
  for (unsigned W : {8u, 32u, 65u, 129u, 513u}) {
    SCOPED_TRACE(W);
    SymContext C;
    const SymRef X = C.mkVar("x", W);
    const SymRef First = C.mkConst(W, 2);
    for (unsigned Second : {3u, W - 2, W - 1}) {
      SCOPED_TRACE(Second);
      const SymRef Next = C.mkConst(W, Second);
      const SymRef Logical = C.mkLShr(X, First);
      const SymRef Signed = C.mkAShr(X, First);
      const SymRef ExpectLogical =
          Second + 2 >= W ? C.mkZero(W) : C.mkLShr(X, C.mkConst(W, Second + 2));
      const SymRef ExpectSigned =
          C.mkAShr(X, C.mkConst(W, std::min(W - 1, Second + 2)));
      EXPECT_EQ(simplifyWindow(C, C.mkLShr(Logical, Next)), ExpectLogical);
      EXPECT_EQ(simplifyWindow(C, C.mkAShr(Logical, Next)), ExpectLogical);
      EXPECT_EQ(simplifyWindow(C, C.mkAShr(Signed, Next)), ExpectSigned);
      // A logical outer shift exposes sign-fill bits from the inner shift.
      const SymRef Mixed = C.mkLShr(Signed, Next);
      neverd::solver::BitVectorSolver Proof(C);
      EXPECT_EQ(Proof.check(C.mkNe(Mixed, simplifyWindow(C, Mixed))),
                neverd::solver::SatResult::Unsat);
    }
    const SymRef Count = C.mkVar("count", W);
    const SymRef Variable = C.mkAShr(C.mkLShr(X, Count), First);
    neverd::solver::BitVectorSolver Proof(C);
    EXPECT_EQ(Proof.check(C.mkNe(Variable, simplifyWindow(C, Variable))),
              neverd::solver::SatResult::Unsat);
    const SymRef Once = C.mkLShr(X, C.mkConst(W, 5));
    const SymRef Twice = C.mkLShr(C.mkLShr(X, First), C.mkConst(W, 3));
    EXPECT_EQ(simplifyWindow(C, C.mkAdd(Once, Twice)),
              C.mkMul(C.mkConst(W, 2), Once));
  }
}

TEST(SymMBAObservedWindow, SymbolicCountsAndBudgetExhaustionKeepAllInputs) {
  SymContext C;
  auto X = C.mkVar("source", 64), Count = C.mkVar("count", 256);
  auto Root = C.mkExtract(C.mkLShr(X, Count), 3, 8);
  auto Reduced = simplifyWindow(C, Root);
  for (const auto &Shift :
       {llvm::APInt(256, 4), llvm::APInt::getOneBitSet(256, 200)}) {
    auto Input = llvm::APInt::getAllOnes(64);
    EXPECT_EQ(C.eval(Reduced, {Input, Shift}),
              Shift.uge(64)
                  ? llvm::APInt(8, 0)
                  : Input.lshr(Shift.getZExtValue()).extractBits(8, 3));
  }
  MBAOptions Limits;
  Limits.MaxTableBytes = 0;
  const auto Before = C.numNodes();
  EXPECT_EQ(simplifyWindow(C, Root, Limits), Root);
  EXPECT_EQ(C.numNodes(), Before);
  Limits.MaxTableBytes = size_t(1) << 28;
  Limits.MaxWork = 0;
  EXPECT_EQ(simplifyWindow(C, Root, Limits), Root);
}

TEST(SymMBAObservedWindow, DeepDagTraversalDoesNotUseTheHostStack) {
  SymContext C;
  auto X = C.mkVar("source", 64), Y = C.mkVar("divisor", 64);
  for (unsigned I = 0; I < 5000; ++I)
    X = C.mkUDiv(X, Y);
  auto Root = C.mkExtract(X, 3, 8);
  auto Before = C.numNodes();
  EXPECT_EQ(simplifyWindow(C, Root), Root);
  EXPECT_EQ(C.numNodes(), Before);
}

TEST(SymMBAObservedWindow, WideWindowsHaveBitvectorEquivalenceProofs) {
  for (unsigned Width : {8U, 16U, 32U, 64U, 128U, 256U}) {
    SymContext C;
    auto X = C.mkVar("source", Width);
    for (unsigned Shift : {1U, Width / 2, Width - 1, Width, Width + 1})
      for (unsigned Kind = 0; Kind < 3; ++Kind) {
        auto Count = C.mkConst(256, Shift);
        auto Shifted = Kind == 0   ? C.mkLShr(X, Count)
                       : Kind == 1 ? C.mkAShr(X, Count)
                                   : C.mkShl(X, Count);
        auto Root = C.mkExtract(Shifted, Width / 4, Width / 2);
        auto Result = simplifyWindow(C, Root);
        neverd::solver::BitVectorSolver Proof(C);
        EXPECT_EQ(Proof.check(C.mkNe(Root, Result)),
                  neverd::solver::SatResult::Unsat)
            << Width << ":" << Kind << ":" << Shift;
      }
  }
}

TEST(SymMBAObservedWindow, NonLowArithmeticWindowsRetainIncomingCarries) {
  SymContext C;
  auto X = C.mkVar("left", 16), Y = C.mkVar("right", 16);
  auto Sum = C.mkExtract(C.mkAdd(X, Y), 8, 8);
  auto Product = C.mkExtract(C.mkMul(X, Y), 8, 8);
  for (auto Root : {Sum, Product}) {
    auto Reduced = simplifyWindow(C, Root);
    neverd::solver::BitVectorSolver Proof(C);
    EXPECT_EQ(Proof.check(C.mkNe(Root, Reduced)),
              neverd::solver::SatResult::Unsat);
    for (unsigned A : {0U, 1U, 127U, 255U, 256U, 65535U})
      for (unsigned B : {1U, 129U, 255U, 256U, 65535U}) {
        auto Expected = Root == Sum ? A + B : A * B;
        EXPECT_EQ(C.eval(Reduced, {llvm::APInt(16, A), llvm::APInt(16, B)}),
                  llvm::APInt(8, (Expected >> 8) & 255));
      }
  }
}

TEST(SymMBAObservedWindow, PartialWindowBudgetsPreserveEveryInput) {
  SymContext C;
  auto Tag = C.mkVar("tag", 1), X = C.mkVar("signed_byte", 8);
  auto Y = C.mkVar("other_word", 64);
  auto Root = C.mkExtract(
      C.mkIte(Tag, C.mkSExt(X, 64), C.mkAShr(Y, C.mkConst(256, 3))), 4, 16);
  for (size_t Storage : {0U, 127U, 256U, 4096U})
    for (size_t Work : {0U, 1U, 4U, 128U, 4096U}) {
      MBAOptions Options;
      Options.MaxWork = Work;
      Options.MaxTableBytes = Storage;
      Options.VerifySamples = 0;
      auto Result = simplifyMBADeep(C, Root, Options);
      EXPECT_LE(Result.Work, Work);
      if (!Work || !Storage)
        EXPECT_EQ(Result.Expr, Root);
      neverd::solver::BitVectorSolver Proof(C);
      EXPECT_EQ(Proof.check(C.mkNe(Root, Result.Expr)),
                neverd::solver::SatResult::Unsat);
    }
}

TEST(SymMBAObservedWindow, ReciprocalProductsRecoverDivisionWithoutPrototypes) {
  for (unsigned Width : {8u, 16u, 32u, 64u})
    for (unsigned Divisor : {3u, 5u, 10u, 25u, 100u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Divisor);
      SymContext C;
      const auto X = C.mkVar("input", Width);
      const unsigned Shift = Width + llvm::Log2_32(Divisor) - 1;
      const auto Scale = llvm::APInt::getOneBitSet(2 * Width, Shift);
      const auto M = Scale.udiv(Divisor) + 1;
      const auto Product = C.mkMul(C.mkConst(M), C.mkZExt(X, 2 * Width));
      const auto High = C.mkExtract(Product, Width, Width);
      const auto Count = C.mkConst(256, Shift - Width);
      const auto Root = C.mkAShr(High, Count);
      const auto Want = C.mkUDiv(X, C.mkConst(Width, Divisor));
      const auto Reduced = simplifyWindow(C, Root);
      // Some divisors need a correction term at a given width. Only exact
      // rounded reciprocals qualify; an independent full-domain bound below
      // and concrete native/APInt evaluation cover both accepted/refused forms.
      std::mt19937_64 Random(Width * 127 + Divisor);
      for (unsigned I = 0; I != 4096; ++I) {
        const auto V =
            llvm::APInt(64, Width == 8 ? I % 256 : Random()).zextOrTrunc(Width);
        const auto Expected = (V.zext(2 * Width) * M).lshr(Shift).trunc(Width);
        EXPECT_EQ(C.eval(Reduced, {V}), Expected);
      }
      if (Width == 32 && Divisor == 100)
        EXPECT_EQ(Reduced, Want) << C.toString(Reduced);
      const auto Direct =
          C.mkExtract(C.mkLShr(Product, C.mkConst(2 * Width, Shift)), 0, Width);
      if (Reduced == Want)
        EXPECT_EQ(simplifyWindow(C, Direct), Want);
    }
}

TEST(SymMBAObservedWindow,
     ReciprocalRecoveryRefusesRoundingOverflowAndSignLoss) {
  SymContext C;
  const auto X = C.mkVar("input", 8);
  for (const unsigned M : {85u, 86u, 87u, 137u, 205u, 1023u})
    for (const unsigned Shift : {8u, 9u, 10u, 11u})
      for (const bool Signed : {false, true}) {
        const auto Product = C.mkMul(C.mkConst(16, M), C.mkZExt(X, 16));
        const auto High = C.mkExtract(Product, 8, 8);
        const auto Root = Signed ? C.mkAShr(High, C.mkConst(8, Shift - 8))
                                 : C.mkLShr(High, C.mkConst(8, Shift - 8));
        const auto Reduced = simplifyWindow(C, Root);
        for (unsigned V = 0; V != 256; ++V) {
          const auto HighValue =
              llvm::APInt(16, (V * M) & 65535u).extractBits(8, 8);
          const auto Expected =
              Signed ? HighValue.ashr(Shift - 8) : HighValue.lshr(Shift - 8);
          EXPECT_EQ(C.eval(Reduced, {llvm::APInt(8, V)}), Expected)
              << M << ':' << Shift << ':' << Signed << ':' << V;
        }
      }
  const auto SignedProduct = C.mkMul(C.mkConst(16, 86), C.mkSExt(X, 16));
  const auto NarrowProduct = C.mkMul(C.mkConst(8, 86), X);
  for (const auto Root : {C.mkExtract(SignedProduct, 8, 8),
                          C.mkLShr(NarrowProduct, C.mkConst(8, 7))}) {
    const auto Reduced = simplifyWindow(C, Root);
    for (unsigned V = 0; V != 256; ++V)
      EXPECT_EQ(C.eval(Reduced, {llvm::APInt(8, V)}),
                C.eval(Root, {llvm::APInt(8, V)}));
  }
}

TEST(SymMBAObservedWindow, QuotientProductsRecoverOnlyTheirOwnRemainder) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u}) {
    SymContext C;
    const auto X = C.mkVar("input", Width);
    const auto Other = C.mkVar("other", Width);
    const auto Input = C.mkAdd(X, C.mkConst(Width, 17));
    const auto D = C.mkConst(Width, 100);
    const auto Q = C.mkUDiv(Input, D);
    const auto Root = C.mkSub(Input, C.mkMul(D, Q));
    EXPECT_EQ(simplifyWindow(C, Root), C.mkURem(Input, D));
    for (auto Candidate : {C.mkSub(Other, C.mkMul(D, Q)),
                           C.mkSub(Input, C.mkMul(C.mkConst(Width, 99), Q)),
                           C.mkSub(Input, C.mkMul(D, C.mkSDiv(Input, D)))}) {
      const auto Reduced = simplifyWindow(C, Candidate);
      neverd::solver::BitVectorSolver Proof(C);
      EXPECT_EQ(Proof.check(C.mkNe(Candidate, Reduced)),
                neverd::solver::SatResult::Unsat);
    }
    for (size_t Work : {0u, 1u, 16u}) {
      MBAOptions Options;
      Options.MaxWork = Work;
      const auto Reduced = simplifyMBADeep(C, Root, Options);
      EXPECT_LE(Reduced.Work, Work);
    }
  }
}

TEST(SymMBAObservedWindow, RecoveredDivisionKeepsTheFactsOfItsProduct) {
  // Each shape reduced before quotient and remainder recovery existed. The
  // recovered operation must keep the bounds and low bits that reduction
  // used, and one value must not end up spelled two ways.
  SymContext C;
  const auto X = C.mkVar("x", 16), Y = C.mkVar("y", 16);
  const auto Equivalent = [&](SymRef A, SymRef B) {
    neverd::solver::BitVectorSolver Proof(C);
    return Proof.check(C.mkNe(A, B)) == neverd::solver::SatResult::Unsat;
  };
  const auto Contains = [&](SymRef Root, SymOp Op) {
    llvm::SmallVector<SymRef, 16> Pending{Root};
    std::set<uint32_t> Seen;
    while (!Pending.empty()) {
      const auto R = Pending.pop_back_val();
      if (!Seen.insert(R.index()).second)
        continue;
      if (C.op(R) == Op)
        return true;
      for (const auto Operand : C.operands(R))
        Pending.push_back(Operand);
    }
    return false;
  };
  // 1025 * x stays below 2^27, so this window is 0 or 1 under a mask of 3.
  const auto Bounded = C.mkZExt(
      C.mkOr(C.mkConst(7, 3),
             C.mkExtract(C.mkMul(C.mkConst(33, 1025), C.mkZExt(X, 33)), 26, 7)),
      16);
  EXPECT_EQ(simplifyWindow(C, Bounded), C.mkConst(16, 3));
  // A remainder by 152 keeps x's three low bits.
  const auto D = C.mkConst(16, 152);
  const auto Remainder = C.mkSub(X, C.mkMul(D, C.mkUDiv(X, D)));
  const auto LowBit =
      C.mkAnd({C.mkConst(16, 2), C.mkOr(C.mkConst(16, 0x3FFD), Remainder),
               C.mkOr(X, Y)});
  const auto LowReduced = simplifyWindow(C, LowBit);
  EXPECT_FALSE(Contains(LowReduced, SymOp::URem)) << C.toString(LowReduced);
  EXPECT_TRUE(Equivalent(LowBit, LowReduced));
  // The same remainder inside a longer sum takes the same spelling.
  const auto Longer = C.mkAdd(Remainder, Y);
  const auto LongerReduced = simplifyWindow(C, Longer);
  EXPECT_TRUE(Contains(LongerReduced, SymOp::URem))
      << C.toString(LongerReduced);
  EXPECT_FALSE(Contains(LongerReduced, SymOp::UDiv))
      << C.toString(LongerReduced);
  EXPECT_TRUE(Equivalent(Longer, LongerReduced));
  // A power-of-two reciprocal is a shift and stays one.
  const auto V = C.mkVar("v", 8);
  const auto Shift =
      C.mkExtract(C.mkMul(C.mkConst(16, 64), C.mkZExt(V, 16)), 8, 8);
  const auto ShiftReduced = simplifyWindow(C, Shift);
  EXPECT_FALSE(Contains(ShiftReduced, SymOp::UDiv)) << C.toString(ShiftReduced);
  EXPECT_TRUE(Equivalent(Shift, ShiftReduced));
}

TEST(SymMBAObservedWindow, ContractsOnlyMatchingBitwiseShifts) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8), Count = C.mkVar("count", 8);
  auto combine = [&](SymOp Op, SymRef A, SymRef B) {
    if (Op == SymOp::And)
      return C.mkAnd(A, B);
    return Op == SymOp::Or ? C.mkOr(A, B) : C.mkXor(A, B);
  };
  auto shift = [&](SymOp Op, SymRef V, SymRef N) {
    if (Op == SymOp::Shl)
      return C.mkShl(V, N);
    return Op == SymOp::LShr ? C.mkLShr(V, N) : C.mkAShr(V, N);
  };
  for (auto Op : {SymOp::And, SymOp::Or, SymOp::Xor}) {
    for (auto Sh : {SymOp::Shl, SymOp::AShr, SymOp::LShr}) {
      for (auto N : {Count, C.mkConst(8, 3)}) {
        auto Pair = combine(Op, shift(Sh, X, N), shift(Sh, Y, N));
        auto Reference = shift(Sh, combine(Op, X, Y), N);
        auto Difference = C.mkXor(Pair, Reference);
        EXPECT_EQ(simplifyWindow(C, Difference), C.mkZero(8))
            << C.toString(Difference);
        neverd::solver::BitVectorSolver Solver(C);
        EXPECT_EQ(Solver.check(C.mkNe(Pair, Reference)),
                  neverd::solver::SatResult::Unsat);
      }
    }
  }
  auto DifferentCounts =
      C.mkXor(C.mkLShr(X, Count), C.mkLShr(Y, C.mkConst(8, 1)));
  auto DifferentKinds = C.mkXor(C.mkLShr(X, Count), C.mkAShr(Y, Count));
  auto Three = C.mkConst(8, 3);
  auto WithCarries = C.mkXor(C.mkMul(Three, X), C.mkMul(Three, Y));
  for (auto Root : {DifferentCounts, DifferentKinds, WithCarries}) {
    auto Reduced = simplifyWindow(C, Root);
    neverd::solver::BitVectorSolver Solver(C);
    EXPECT_EQ(Solver.check(C.mkNe(Root, Reduced)),
              neverd::solver::SatResult::Unsat);
  }
}

TEST(SymMBAObservedWindow, PreservesResidualWhenShiftedSubtreesReassociate) {
  SymContext C;
  auto X = C.mkVar("x", 65), Y = C.mkVar("y", 65), Z = C.mkVar("z", 65);
  auto N = C.mkAnd(C.mkVar("count", 65), C.mkConst(65, 7));
  auto A = C.mkAnd(X, C.mkOr(Y, Z)),
       B = C.mkXor(Y, C.mkAdd(Z, C.mkConst(65, 3)));
  auto Both = C.mkOr(C.mkAShr(A, N), C.mkAShr(B, N));
  auto Reference = C.mkAShr(C.mkOr(A, B), N);
  auto Residual = C.mkAnd(Z, C.mkConst(llvm::APInt::getOneBitSet(65, 64) | 1));
  EXPECT_EQ(simplifyWindow(C, C.mkSub(C.mkAdd(Residual, Both), Reference)),
            Residual);
}

TEST(SymMBAObservedWindow, ExpandedBitwiseSourcesRespectTheRemainingBudget) {
  SymContext C;
  llvm::SmallVector<SymRef, 64> Lanes;
  for (unsigned I = 0; I < 64; ++I)
    Lanes.push_back(C.mkVar("lane" + std::to_string(I), 8));
  auto N = C.mkConst(8, 2);
  auto A = C.mkXor(llvm::ArrayRef(Lanes).take_front(32));
  auto B = C.mkXor(llvm::ArrayRef(Lanes).drop_front(32));
  auto Input = C.mkXor(C.mkLShr(A, N), C.mkLShr(B, N));
  MBAOptions Options;
  Options.MaxWork = 32;
  auto R = simplifyMBADeep(C, Input, Options);
  EXPECT_LE(R.Work, Options.MaxWork);
  neverd::solver::BitVectorSolver Solver(C);
  EXPECT_EQ(Solver.check(C.mkNe(Input, R.Expr)),
            neverd::solver::SatResult::Unsat);
}
