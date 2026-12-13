//===- SymMBAWeightedMaskTests.cpp - Full-word masked coefficients --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise full-word mask synthesis, independent proofs and resource limits.

#include "../../lib/symbolic/mba/SymMBADetail.h"
#include "gtest/gtest.h"

#include "neverd/solver/SymSynthVerifier.h"

#include <random>
#include <tuple>

using namespace neverd;
using namespace neverd::symbolic;

namespace {

llvm::APInt randomWord(unsigned Width, std::mt19937_64 &Random) {
  llvm::SmallVector<uint64_t, 8> Words(llvm::APInt::getNumWords(Width));
  for (auto &Word : Words)
    Word = Random();
  return llvm::APInt(Width, Words);
}

SymRef partition(SymContext &C, SymRef Carrier, const llvm::APInt &Scale,
                 unsigned Count, std::mt19937_64 &Random) {
  const unsigned Width = C.width(Carrier);
  std::vector<llvm::APInt> Masks(Count, llvm::APInt(Width, 0));
  for (unsigned Bit = 0; Bit != Width; ++Bit)
    Masks[Random() % Count].setBit(Bit);
  llvm::SmallVector<SymRef, 32> Terms;
  for (const auto &Mask : Masks)
    Terms.push_back(
        C.mkMul(C.mkConst(Scale), C.mkAnd(Carrier, C.mkConst(Mask))));
  return C.mkAdd(Terms);
}

std::pair<SymRef, SymRef> inclusion(SymContext &C, SymRef Carrier,
                                    unsigned Count, std::mt19937_64 &Random,
                                    bool NearMiss = false) {
  const unsigned Width = C.width(Carrier);
  std::vector<llvm::APInt> Masks;
  llvm::APInt Union(Width, 0);
  for (unsigned I = 0; I != Count; ++I) {
    Masks.push_back(randomWord(Width, Random));
    Union |= Masks.back();
  }
  llvm::SmallVector<SymRef, 32> Terms;
  for (unsigned Subset = 1; Subset != (1u << Count); ++Subset) {
    llvm::APInt Mask = llvm::APInt::getAllOnes(Width);
    unsigned Members = 0;
    for (unsigned I = 0; I != Count; ++I) {
      if ((Subset >> I) & 1) {
        Mask &= Masks[I];
        ++Members;
      }
    }
    if (NearMiss && Subset == 1)
      Mask.flipBit(Width - 1);
    auto K =
        Members & 1 ? llvm::APInt(Width, 1) : llvm::APInt::getAllOnes(Width);
    Terms.push_back(C.mkMul(C.mkConst(K), C.mkAnd(Carrier, C.mkConst(Mask))));
  }
  return {C.mkAdd(Terms), C.mkAnd(Carrier, C.mkConst(Union))};
}

TEST(SymMBAWeightedMask, RecoversOverlappingInclusionExclusionAtFullWidth) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Carrier = C.mkXor(X, Y);
    std::mt19937_64 Random(0x48534d31);
    auto [Input, Expected] = inclusion(C, Carrier, 5, Random);
    MBAOptions Options;
    Options.MaxWork = 1 << 20;
    Options.VerifySamples = 0;
    auto Result = simplifyMBADeep(C, Input, Options);
    ASSERT_TRUE(Result.Changed) << C.toString(Result.Expr);
    EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
    EXPECT_LE(C.readabilityCost(Result.Expr), C.readabilityCost(Expected));
    solver::SolverOptions ProofOptions;
    ProofOptions.Blast.MaxWidth = Width;
    solver::SymSynthVerifier Verify(ProofOptions);
    EXPECT_EQ(Verify(C, Expected, Result.Expr), SynthVerification::Equivalent);
    for (unsigned Sample = 0; Sample != 128; ++Sample) {
      llvm::SmallVector<llvm::APInt, 8> Values(C.numVars(),
                                               llvm::APInt(Width, 0));
      Values[0] = randomWord(Width, Random);
      Values[1] = randomWord(Width, Random);
      EXPECT_EQ(C.eval(Input, Values), C.eval(Result.Expr, Values));
    }
  }
}

TEST(SymMBAWeightedMask, PreservesOpaqueNonlinearAndFlattenedCarriers) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Z = C.mkVar("z", Width);
    for (SymRef Carrier : {C.mkAdd(X, Y), C.mkMul(X, Y), C.mkAnd({X, Y, Z})}) {
      SCOPED_TRACE(C.toString(Carrier));
      for (int Weight : {37, -11, 182}) {
        SCOPED_TRACE(Weight);
        std::mt19937_64 Random(0x121357);
        const llvm::APInt Scale(Width, Weight, true);
        auto Input = partition(C, Carrier, Scale, 16, Random);
        auto Expected = C.mkMul(C.mkConst(Scale), Carrier);
        MBAOptions Options;
        Options.MaxWork = 1 << 20;
        Options.VerifySamples = 0;
        detail::WorkBudget Budget(Options.MaxWork);
        detail::SolveReport Report;
        auto Result =
            detail::solveWeightedMasks(C, Input, Options, Budget, Report);
        EXPECT_EQ(Result, Expected) << C.toString(Result);
        EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
        detail::WorkBudget Proof(1 << 20);
        EXPECT_TRUE(
            detail::proveMaskedSumIdentity(C, Input, Result, Carrier, Proof));
        for (unsigned Sample = 0; Sample != 64; ++Sample) {
          std::vector<llvm::APInt> Values(C.numVars(), llvm::APInt(Width, 0));
          for (auto &Value : Values)
            Value = randomWord(Width, Random);
          EXPECT_EQ(C.eval(Input, Values), C.eval(Result, Values));
        }
      }
    }
  }
}

TEST(SymMBAWeightedMask, CompletesSixteenPartitionsWithinSmallWorkAllowance) {
  SymContext C;
  auto Carrier = C.mkAdd(C.mkVar("x", 64), C.mkVar("y", 64));
  std::mt19937_64 Random(0x471246);
  auto Input = partition(C, Carrier, llvm::APInt(64, 37), 16, Random);
  auto Expected = C.mkMul(C.mkConst(llvm::APInt(64, 37)), Carrier);
  MBAOptions Options;
  Options.MaxWork = 8192;
  Options.VerifySamples = 0;
  auto Result = simplifyMBADeep(C, Input, Options);
  EXPECT_EQ(Result.Expr, Expected) << C.toString(Result.Expr);
  EXPECT_LT(Result.Work, Options.MaxWork);
  EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
}

TEST(SymMBAWeightedMask, FoldedLiteralKeepsTheShortestCarrierOrientation) {
  std::mt19937_64 Random(0x464f4c4445444d41);
  for (unsigned Width : {8u, 16u, 32u, 64u, 65u, 128u, 257u})
    for (bool Residual : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Width << ':' << Residual);
      SymContext C;
      const auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
      const auto Z = C.mkVar("z", Width), Carrier = C.mkMul(X, Y);
      const auto Scale = llvm::APInt(Width, 182).shl(Width - 8);
      const auto Bias = llvm::APInt(Width, 162).shl(Width - 8);
      llvm::SmallVector<SymRef, 8> Terms{C.mkConst(Bias)};
      for (const auto &[Mask, Flip] :
           {std::pair{32u, 50u}, std::pair{132u, 56u}, std::pair{8u, 19u},
            std::pair{16u, 17u}})
        Terms.push_back(C.mkMul(
            C.mkConst(Scale),
            C.mkAnd(C.mkConst(Width, Mask),
                    C.mkNot(C.mkXor(Carrier, C.mkConst(Width, Flip))))));
      if (Residual)
        Terms.push_back(Z);
      const auto Input = C.mkAdd(Terms);
      auto Expected =
          C.mkMul(C.mkConst(Scale),
                  C.mkNot(C.mkAnd(C.mkConst(Width, 188),
                                  C.mkXor(Carrier, C.mkConst(Width, 48)))));
      if (Residual)
        Expected = C.mkAdd(Expected, Z);
      MBAOptions Options;
      Options.VerifySamples = 0;
      const auto Result = simplifyMBADeep(C, Input, Options);
      EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
      EXPECT_LE(Result.SizeAfter, C.readabilityCost(Expected))
          << C.toString(Result.Expr);
      for (unsigned Trial = 0; Trial != 128; ++Trial) {
        std::vector<llvm::APInt> Values(C.numVars(), llvm::APInt(Width, 0));
        for (auto &V : Values)
          V = randomWord(Width, Random);
        const auto Word = Values[0] * Values[1];
        auto Want = Scale * ~(llvm::APInt(Width, 188) &
                              (llvm::APInt(Width, 48) ^ Word));
        if (Residual)
          Want += Values[2];
        EXPECT_EQ(C.eval(Input, Values), Want);
        EXPECT_EQ(C.eval(Result.Expr, Values), Want);
      }
    }
}

TEST(SymMBAWeightedMask, RecoversScaledAndNegatedGroupsWithOpaqueResiduals) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    auto Z = C.mkVar("z", Width), Carrier = C.mkXor(X, Y);
    std::mt19937_64 Random(0x742531);
    auto [Flat, Reduced] = inclusion(C, Carrier, 5, Random);
    llvm::SmallVector<SymRef, 32> Positive, Negative;
    for (auto Term : C.operands(Flat)) {
      if (C.op(Term) == SymOp::Mul && C.numOperands(Term) == 2 &&
          C.isConstOnes(C.operand(Term, 0)))
        Negative.push_back(C.operand(Term, 1));
      else
        Positive.push_back(Term);
    }
    ASSERT_FALSE(Positive.empty());
    ASSERT_FALSE(Negative.empty());
    auto Grouped = C.mkSub(C.mkAdd(Positive), C.mkAdd(Negative));
    auto Residual = C.mkXor(Z, C.mkLShr(Z, C.mkConst(llvm::APInt(Width, 3))));
    auto Scale = C.mkConst(llvm::APInt(Width, -5, true));
    auto Input = C.mkAdd(C.mkMul(Scale, Grouped), Residual);
    auto Expected = C.mkAdd(C.mkMul(Scale, Reduced), Residual);
    detail::WorkBudget Budget(1 << 20);
    detail::SolveReport Report;
    auto Result = detail::solveWeightedMasks(C, Input, {}, Budget, Report);
    EXPECT_EQ(Result, Expected);
    EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
    for (unsigned Sample = 0; Sample != 128; ++Sample) {
      std::vector<llvm::APInt> Values(C.numVars(), llvm::APInt(Width, 0));
      for (auto &Value : Values)
        Value = randomWord(Width, Random);
      EXPECT_EQ(C.eval(Input, Values), C.eval(Result, Values));
    }
  }
}

TEST(SymMBAWeightedMask, ResidualWordsMustCancelExactlyInTheIndependentProof) {
  SymContext C;
  auto X = C.mkVar("x", 64), Y = C.mkVar("y", 64), Z = C.mkVar("z", 64);
  auto Residual = C.mkXor(Y, Z);
  auto Before = C.mkSub(X, C.mkAdd(Y, Residual));
  auto After = C.mkAdd({X, C.mkNeg(Y), C.mkNeg(Residual)});
  detail::WorkBudget Proof(1 << 16);
  EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Before, After, X, Proof));
  auto Wrong = C.mkAdd({X, C.mkNeg(Y), C.mkNeg(C.mkOr(Y, Z))});
  detail::WorkBudget Counterexample(1 << 16);
  EXPECT_FALSE(
      detail::proveMaskedSumIdentity(C, Before, Wrong, X, Counterexample));
}

TEST(SymMBAWeightedMask, ContinuesInsideRecoveredCarrierAndCachesCompleteRoot) {
  SymContext C;
  auto X = C.mkVar("x", 32), Y = C.mkVar("y", 32);
  auto Carrier = C.mkAdd(C.mkOr(X, Y), C.mkAnd(X, Y));
  std::mt19937_64 Random(0x984275);
  auto Input = partition(C, Carrier, llvm::APInt(32, 37), 8, Random);
  auto Expected = C.mkMul(C.mkConst(llvm::APInt(32, 37)), C.mkAdd(X, Y));
  MBARewriteCache Cache(C, 128);
  auto First = simplifyMBADeep(C, Input, {}, Cache);
  EXPECT_EQ(First.Expr, Expected);
  EXPECT_EQ(First.Evidence, MBAEvidence::Derivation);
  auto Again = simplifyMBADeep(C, Input, {}, Cache);
  EXPECT_EQ(Again.Expr, Expected);
  EXPECT_EQ(Again.Work, 1u);
  EXPECT_GT(Cache.reusedRoots(), 0u);
}

TEST(SymMBAWeightedMask, ReconstructsManyPreviouslyAbsentFlattenedCarriers) {
  SymContext C;
  constexpr unsigned Width = 16;
  auto Scale = C.mkConst(llvm::APInt(Width, 37));
  llvm::SmallVector<SymRef, 128> Terms, ExpectedTerms;
  std::mt19937_64 Random(0x793125);
  for (unsigned Group = 0; Group != 64; ++Group) {
    auto X = C.mkVar("x" + std::to_string(Group), Width);
    auto Y = C.mkVar("y" + std::to_string(Group), Width);
    auto Z = C.mkVar("z" + std::to_string(Group), Width);
    std::vector<llvm::APInt> Masks(4, llvm::APInt(Width, 0));
    for (unsigned Bit = 0; Bit != Width; ++Bit)
      Masks[Random() % Masks.size()].setBit(Bit);
    // Construct the masked flattened uses without interning their shared AND.
    for (const auto &Mask : Masks)
      Terms.push_back(C.mkMul(Scale, C.mkAnd({C.mkConst(Mask), X, Y, Z})));
    ExpectedTerms.push_back(X);
    ExpectedTerms.push_back(Y);
    ExpectedTerms.push_back(Z);
  }
  auto Input = C.mkAdd(Terms);
  detail::WorkBudget Budget(1 << 22);
  detail::SolveReport Report;
  auto Result = detail::solveWeightedMasks(C, Input, {}, Budget, Report);
  Terms.clear();
  for (size_t I = 0; I != ExpectedTerms.size(); I += 3)
    Terms.push_back(
        C.mkMul(Scale, C.mkAnd(llvm::ArrayRef(ExpectedTerms).slice(I, 3))));
  EXPECT_NE(Result, Input);
  EXPECT_EQ(Result, C.mkAdd(Terms));
  EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
  for (unsigned Sample = 0; Sample != 64; ++Sample) {
    std::vector<llvm::APInt> Values(C.numVars(), llvm::APInt(Width, 0));
    for (auto &Value : Values)
      Value = randomWord(Width, Random);
    EXPECT_EQ(C.eval(Input, Values), C.eval(Result, Values));
  }
}

TEST(SymMBAWeightedMask, IndependentVerifierRejectsHighBitAndNonlinearChanges) {
  for (unsigned Width : {8u, 32u, 64u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    const auto Top = C.mkConst(llvm::APInt::getOneBitSet(Width, Width - 1));
    for (SymRef Wrong :
         {C.mkAdd(X, C.mkAnd(X, Top)), C.mkMul(X, X), C.mkAnd(X, Y)}) {
      detail::WorkBudget Proof(1 << 20);
      EXPECT_FALSE(detail::proveMaskedSumIdentity(C, X, Wrong, X, Proof));
    }
    // Twice the top bit really is zero modulo the complete word width.
    auto Overflow = C.mkMul(C.mkConst(llvm::APInt(Width, 2)), C.mkAnd(X, Top));
    detail::WorkBudget Proof(1 << 20);
    EXPECT_TRUE(
        detail::proveMaskedSumIdentity(C, Overflow, C.mkZero(Width), X, Proof));
    detail::WorkBudget Incomplete(1);
    EXPECT_FALSE(detail::proveMaskedSumIdentity(C, X, X, X, Incomplete));
    detail::WorkBudget NoStorage(1 << 20);
    EXPECT_FALSE(detail::proveMaskedSumIdentity(C, X, X, X, NoStorage, 0));
  }
}

TEST(SymMBAWeightedMask, ExhaustiveBytePairsKeepNearbyNonidentities) {
  for (bool NearMiss : {false, true}) {
    SymContext C;
    auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
    auto Carrier = C.mkXor(X, Y);
    std::mt19937_64 Random(0x781269);
    auto [Input, Expected] = inclusion(C, Carrier, 4, Random, NearMiss);
    MBAOptions Options;
    Options.VerifySamples = 0;
    auto Result = simplifyMBADeep(C, Input, Options);
    bool Different = false;
    for (unsigned A = 0; A != 256; ++A) {
      for (unsigned B = 0; B != 256; ++B) {
        llvm::SmallVector<uint64_t, 8> Values(C.numVars(), 0);
        Values[0] = A;
        Values[1] = B;
        auto Original = C.evalU64(Input, Values);
        ASSERT_EQ(C.evalU64(Result.Expr, Values), Original);
        Different |= Original != C.evalU64(Expected, Values);
      }
    }
    EXPECT_EQ(Different, NearMiss);
  }
}

TEST(SymMBAWeightedMask, ExhaustiveRandomWeightedOverlaps) {
  std::mt19937_64 Random(0x746321);
  for (unsigned Case = 0; Case != 64; ++Case) {
    SCOPED_TRACE(Case);
    SymContext C;
    auto X = C.mkVar("x", 8);
    llvm::SmallVector<SymRef, 16> Terms;
    for (unsigned I = 0; I != 16; ++I) {
      auto Weight = C.mkConst(randomWord(8, Random));
      auto Mask = C.mkConst(randomWord(8, Random));
      Terms.push_back(C.mkMul(Weight, C.mkAnd(X, Mask)));
    }
    auto Input = C.mkAdd(Terms);
    MBAOptions Options;
    Options.MaxWork = 32768;
    Options.VerifySamples = 0;
    auto Result = simplifyMBADeep(C, Input, Options);
    EXPECT_LT(Result.SizeAfter, Result.SizeBefore);
    for (unsigned Value = 0; Value != 256; ++Value) {
      std::vector<uint64_t> Values(C.numVars(), Value);
      ASSERT_EQ(C.evalU64(Input, Values), C.evalU64(Result.Expr, Values));
    }
  }
}

TEST(SymMBAWeightedMask, KeepsGroupsSeparateAndPreservesOrdinaryTerms) {
  SymContext C;
  auto X = C.mkVar("x", 32), Y = C.mkVar("y", 32), Z = C.mkVar("z", 32);
  std::mt19937_64 Random(0x781245);
  auto Left = partition(C, X, llvm::APInt(32, 7), 8, Random);
  auto Right = partition(C, Y, llvm::APInt(32, -11), 8, Random);
  auto Input = C.mkAdd({Left, Right, Z, C.mkConst(llvm::APInt(32, 97))});
  auto Expected = C.mkAdd({C.mkMul(C.mkConst(llvm::APInt(32, 7)), X),
                           C.mkMul(C.mkConst(llvm::APInt(32, -11)), Y), Z,
                           C.mkConst(llvm::APInt(32, 97))});
  auto Result = simplifyMBADeep(C, Input);
  solver::SymSynthVerifier Verify;
  EXPECT_EQ(Verify(C, Expected, Result.Expr), SynthVerification::Equivalent);
  EXPECT_LE(C.readabilityCost(Result.Expr), C.readabilityCost(Expected));
}

TEST(SymMBAWeightedMask,
     RefusesIncompleteWorkAndStorageWithoutPartialRewrites) {
  for (size_t Limit : {size_t(0), size_t(1), size_t(64), size_t(256)}) {
    SymContext C;
    auto X = C.mkVar("x", 8);
    std::mt19937_64 Random(0x51235);
    auto Input = partition(C, X, llvm::APInt(8, 37), 8, Random);
    MBAOptions Options;
    Options.MaxWork = Limit;
    auto Result = simplifyMBADeep(C, Input, Options);
    EXPECT_LE(Result.Work, Limit);
    solver::SymSynthVerifier Verify;
    EXPECT_EQ(Verify(C, Input, Result.Expr), SynthVerification::Equivalent);
    for (size_t Bytes : {size_t(0), size_t(64), size_t(4096)}) {
      Options.MaxTableBytes = Bytes;
      detail::WorkBudget Budget(1 << 20);
      detail::SolveReport Report;
      EXPECT_EQ(detail::solveWeightedMasks(C, Input, Options, Budget, Report),
                Input);
    }
  }
}

TEST(SymMBAWeightedMask, DenseEvenWeightsHaveCompleteProofsWithinSmallBudgets) {
  for (unsigned Width : {32u, 64u}) {
    for (unsigned Count : {2u, 4u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Count);
      SymContext C;
      auto X = C.mkVar("x", Width);
      std::mt19937_64 Random(0x123487);
      Random.discard(2 * Width);
      auto Input = partition(C, X, llvm::APInt(Width, 182), Count, Random);
      MBAOptions Options;
      Options.MaxWork = 8192;
      Options.VerifySamples = 0;
      auto Result = simplifyMBADeep(C, Input, Options);
      EXPECT_EQ(Result.Expr, C.mkMul(C.mkConst(llvm::APInt(Width, 182)), X));
      EXPECT_LT(Result.Work, Options.MaxWork);
      EXPECT_EQ(Result.Evidence, MBAEvidence::Derivation);
      detail::WorkBudget Proof(8192);
      EXPECT_TRUE(
          detail::proveMaskedSumIdentity(C, Input, Result.Expr, X, Proof));
      auto check = [&](const llvm::APInt &Value) {
        std::vector<llvm::APInt> Values(C.numVars(), Value);
        EXPECT_EQ(C.eval(Input, Values), C.eval(Result.Expr, Values));
      };
      check(llvm::APInt::getAllOnes(Width));
      for (unsigned A = 0; A != Width; ++A)
        for (unsigned B = 0; B != Width; ++B)
          check(llvm::APInt::getOneBitSet(Width, A) |
                llvm::APInt::getOneBitSet(Width, B));
      for (unsigned Sample = 0; Sample != 512; ++Sample)
        check(randomWord(Width, Random));
    }
  }
}

TEST(SymMBAWeightedMask, ProvesSparseMasksAcrossWordBoundariesWithinBudget) {
  constexpr unsigned Width = 257;
  SymContext C;
  const auto X = C.mkVar("x", Width), Scale = C.mkConst(Width, 3);
  llvm::APInt Union(Width, 0);
  llvm::SmallVector<SymRef, 16> Terms;
  for (const unsigned Bit :
       {0u, 19u, 63u, 64u, 83u, 127u, 128u, 163u, 191u, 192u, 237u, 256u}) {
    const auto Mask = llvm::APInt::getOneBitSet(Width, Bit);
    Union |= Mask;
    Terms.push_back(C.mkMul(Scale, C.mkAnd(X, C.mkConst(Mask))));
  }
  auto Input = C.mkAdd(Terms);
  detail::WorkBudget Budget(4096);
  detail::SolveReport Report;
  auto Out = detail::solveWeightedMasks(C, Input, {}, Budget, Report);
  EXPECT_EQ(Out, C.mkMul(Scale, C.mkAnd(X, C.mkConst(Union))));
  EXPECT_LT(Budget.used(), 4096u);
  for (unsigned Bit = 0; Bit < Width; ++Bit) {
    const auto Word = llvm::APInt::getOneBitSet(Width, Bit);
    EXPECT_EQ(C.eval(Out, {Word}), (Word & Union) * 3);
  }
}

TEST(SymMBAWeightedMask, IndependentZ3ProvesFullWidthWeightedPartitions) {
  if (!solver::proofBackendAvailable(solver::ProofBackend::Z3))
    GTEST_SKIP() << "Z3 is unavailable";
  for (unsigned Width : {8u, 16u, 32u, 64u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width);
    std::mt19937_64 Random(0x123487);
    for (int Scale : {37, -11, 182}) {
      // Dense even products at 32/64 bits exceed the fixed SMT time allowance.
      // Keep those exact cases in the complete certificate test above.
      if (Scale == 182 && Width > 16)
        continue;
      SCOPED_TRACE(Scale);
      auto Input = partition(C, X, llvm::APInt(Width, Scale), 4, Random);
      auto Result = simplifyMBADeep(C, Input);
      ASSERT_TRUE(Result.Changed);
      EXPECT_EQ(Result.Expr, C.mkMul(C.mkConst(llvm::APInt(Width, Scale)), X));
      solver::SymSynthVerifier Verify({}, solver::ProofBackend::Z3, 5000);
      EXPECT_EQ(Verify(C, Input, Result.Expr), SynthVerification::Equivalent);
    }
  }
}

TEST(SymMBAWeightedMask, IndependentCountsCheckEveryLimbAcrossThePartialTail) {
  constexpr unsigned Width = 1031;
  SymContext C;
  const auto X = C.mkVar("x", Width);
  std::mt19937_64 Rng(9763);
  const auto A = randomWord(Width, Rng), B = randomWord(Width, Rng);
  const auto Target = randomWord(Width, Rng);
  auto term = [&](int Weight, const llvm::APInt &Mask) {
    return C.mkMul(C.mkConst(llvm::APInt(Width, Weight, true)),
                   C.mkAnd(X, C.mkConst(Mask)));
  };
  const auto Ref = term(3, Target);
  const auto Sum =
      C.mkAdd({Ref, term(7, A), term(7, B), term(-7, A ^ B), term(-14, A & B)});
  auto proved = [&](SymRef Candidate) {
    detail::WorkBudget Work(1 << 20);
    return detail::proveMaskedSumIdentity(C, Sum, Candidate, X, Work, 1 << 20);
  };
  EXPECT_TRUE(proved(Ref));
  for (unsigned Bit : {0u, 63u, 64u, 127u, 128u, 192u, 255u, 256u, 511u, 767u,
                       1023u, 1024u, Width - 1}) {
    auto Wrong = Target;
    Wrong.flipBit(Bit);
    EXPECT_FALSE(proved(term(3, Wrong))) << Bit;
  }
}

TEST(SymMBAWeightedMask, MixedScalesRecoverOnlyWholeWordEqualities) {
  for (unsigned Width : {8u, 31u, 65u, 255u, 256u, 257u, 513u, 4097u, 65536u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    std::mt19937_64 Random(147739);
    const auto Target = randomWord(Width, Random);
    auto field = [&](SymRef Word, int Weight, const llvm::APInt &Mask) {
      return C.mkMul(C.mkConst(llvm::APInt(Width, Weight, true)),
                     C.mkAnd(Word, C.mkConst(Mask)));
    };
    for (int Sign : {-1, 1}) {
      llvm::SmallVector<SymRef, 16> Terms;
      const auto Ref = field(X, Sign * 2, Target);
      Terms.push_back(Ref);
      for (int K : {2, -6, 10}) {
        auto A = randomWord(Width, Random), B = randomWord(Width, Random);
        Terms.push_back(field(X, K, A));
        Terms.push_back(field(X, K, B));
        Terms.push_back(field(X, -K, A ^ B));
        auto Intersection = A & B;
        Intersection.flipBit(Width - 1);
        Terms.push_back(field(X, -2 * K, Intersection));
      }
      const auto Input = C.mkAdd(Terms);
      detail::WorkBudget Small(8), Enough(10000);
      EXPECT_EQ(detail::foldBalancedMaskSum(C, Input, Small, 16), Input);
      auto Output = detail::foldBalancedMaskSum(C, Input, Enough, 1 << 20);
      EXPECT_LE(C.readabilityCost(Output), C.readabilityCost(Ref));
      EXPECT_LT(Enough.used(), 10000u);
      detail::WorkBudget Proof(1 << 22);
      EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Input, Output, X, Proof));
      const auto LiveBit = llvm::APInt::getOneBitSet(Width, Width / 2);
      Terms.push_back(field(X, 4, LiveBit));
      const auto Changed = C.mkAdd(Terms);
      detail::WorkBudget Guard(10000);
      const auto Checked =
          detail::foldBalancedMaskSum(C, Changed, Guard, 1 << 20);
      EXPECT_EQ(C.eval(Checked, {LiveBit}), C.eval(Changed, {LiveBit}));
      EXPECT_NE(C.eval(Checked, {LiveBit}), C.eval(Ref, {LiveBit}));
      detail::WorkBudget Counterexample(1 << 22);
      EXPECT_FALSE(
          detail::proveMaskedSumIdentity(C, Changed, Ref, X, Counterexample));
      Terms.back() = field(Y, 4, LiveBit);
      const auto Other = C.mkAdd(Terms);
      detail::WorkBudget Separate(10000);
      EXPECT_EQ(detail::foldBalancedMaskSum(C, Other, Separate, 1 << 20),
                Other);
      if (Width == 8) {
        for (unsigned V = 0; V < 256; ++V) {
          const llvm::APInt Word(Width, V);
          EXPECT_EQ(C.eval(Output, {Word}), C.eval(Ref, {Word}));
          EXPECT_EQ(C.eval(Checked, {Word}), C.eval(Changed, {Word}));
        }
      } else {
        for (unsigned T = 0; T < 12; ++T) {
          const auto Word = randomWord(Width, Random);
          EXPECT_EQ(C.eval(Output, {Word}), C.eval(Input, {Word}));
        }
      }
    }
  }
}

TEST(SymMBAWeightedMask, RecoversACommonScaleAbsentFromEveryTerm) {
  for (unsigned Width : {8u, 65u, 513u, 65536u}) {
    SymContext C;
    const auto X = C.mkVar("x", Width);
    const llvm::APInt Mask(Width, 0x7b), A(Width, 0x0f), B(Width, 0x55);
    // Both signs partition the same mask differently. Its net coefficient is
    // one unit and has fewer significant bits than any input coefficient.
    const auto Unit = llvm::APInt::getOneBitSet(Width, Width - 8);
    auto term = [&](int K, const llvm::APInt &Bits) {
      return C.mkMul(C.mkConst(Unit * llvm::APInt(Width, K, true)),
                     C.mkAnd(X, C.mkConst(Bits)));
    };
    const auto Input = C.mkAdd({term(3, Mask & A), term(3, Mask & ~A),
                                term(-2, Mask & B), term(-2, Mask & ~B)});
    detail::WorkBudget Budget(10000);
    const auto Out = detail::foldBalancedMaskSum(C, Input, Budget, 1 << 20);
    EXPECT_EQ(Out, term(1, Mask));
    for (unsigned V = 0; V != 256; ++V)
      EXPECT_EQ(C.eval(Out, {llvm::APInt(Width, V)}),
                C.eval(Input, {llvm::APInt(Width, V)}));
  }
}

TEST(SymMBAWeightedMask, RecoversPositiveAndNegativeColumnsOfOneWord) {
  for (unsigned Width : {8u, 16u, 513u, 1031u, 4097u, 65536u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    const auto X = C.mkVar("x", Width);
    std::mt19937_64 Random(0x5172 + Width);
    auto Positive = randomWord(Width, Random);
    auto Negative = randomWord(Width, Random) & ~Positive;
    if (Width > 1024) {
      // The sign changes after a full block of single-sign columns.
      const auto Low = llvm::APInt::getLowBitsSet(Width, 512);
      if (Width == 1031)
        Positive &= ~Low;
      else
        Negative &= ~Low;
    }
    auto field = [&](int Weight, const llvm::APInt &Mask, SymRef Word) {
      return C.mkMul(C.mkConst(llvm::APInt(Width, Weight, true)),
                     C.mkAnd(Word, C.mkConst(Mask)));
    };
    auto sum = [&](SymRef Word) {
      llvm::SmallVector<SymRef, 12> Terms;
      for (int Sign : {1, -1}) {
        const auto &M = Sign > 0 ? Positive : Negative;
        const auto A = randomWord(Width, Random), B = randomWord(Width, Random);
        for (auto Part : {M & A, M & ~A})
          Terms.push_back(field(36 * Sign, Part, Word));
        for (auto Part : {M & B, M & ~B})
          Terms.push_back(field(-24 * Sign, Part, Word));
      }
      const auto A = randomWord(Width, Random), B = randomWord(Width, Random);
      for (auto Part : {A, B})
        Terms.push_back(field(60, Part, Word));
      Terms.push_back(field(-60, A ^ B, Word));
      Terms.push_back(field(-120, A & B, Word));
      return C.mkAdd(Terms);
    };
    const auto Source = sum(X);
    const auto Reference =
        C.mkAdd(field(12, Positive, X), field(-12, Negative, X));
    detail::WorkBudget Work(10000), Proof(1 << 22), Tiny(1), NoTable(10000);
    const auto Folded = detail::foldBalancedMaskSum(C, Source, Work, 1 << 20);
    ASSERT_LE(C.readabilityCost(Folded), C.readabilityCost(Reference));
    EXPECT_LT(Work.used(), 10000u);
    EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Source, Folded, X, Proof));
    EXPECT_EQ(detail::foldBalancedMaskSum(C, Source, Tiny, 1 << 20), Source);
    EXPECT_EQ(detail::foldBalancedMaskSum(C, Source, NoTable, 0), Source);
    const auto Probe = llvm::APInt::getOneBitSet(Width, Width / 3);
    // Four additional units leave both low planes unchanged.
    const auto Wrong = C.mkAdd(Source, field(48, Probe, X));
    detail::WorkBudget Reject(10000), Counterexample(1 << 22);
    const auto Kept = detail::foldBalancedMaskSum(C, Wrong, Reject, 1 << 20);
    EXPECT_EQ(C.eval(Kept, {Probe}), C.eval(Wrong, {Probe}));
    EXPECT_NE(C.eval(Kept, {Probe}), C.eval(Folded, {Probe}));
    EXPECT_FALSE(
        detail::proveMaskedSumIdentity(C, Wrong, Folded, X, Counterexample));
    if (Width == 8) {
      for (unsigned V = 0; V != 256; ++V) {
        const llvm::APInt Word(Width, V);
        EXPECT_EQ(C.eval(Folded, {Word}), C.eval(Reference, {Word}));
        EXPECT_EQ(C.eval(Kept, {Word}), C.eval(Wrong, {Word}));
      }
    }
    if (Width <= 16 &&
        solver::proofBackendAvailable(solver::ProofBackend::Z3)) {
      solver::SymSynthVerifier Verify({}, solver::ProofBackend::Z3, 5000);
      EXPECT_EQ(Verify(C, Source, Folded), SynthVerification::Equivalent);
      EXPECT_EQ(Verify(C, Wrong, Folded), SynthVerification::Different);
    }
    if (Width == 1031) {
      const auto Y = C.mkVar("y", Width);
      const auto Carrier = C.mkAdd(C.mkOr(X, Y), C.mkAnd(X, Y));
      const auto Nested = sum(Carrier);
      MBAOptions Options;
      Options.MaxWork = 10000;
      const auto Answer = simplifyMBADeep(C, Nested, Options);
      EXPECT_EQ(Answer.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(Answer.Work, Options.MaxWork);
      detail::WorkBudget Refined(1 << 22);
      const auto Simple = C.mkAdd(X, Y);
      const auto Expected =
          C.mkAdd(field(12, Positive, Simple), field(-12, Negative, Simple));
      EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Expected, Answer.Expr,
                                                 Simple, Refined));
    }
  }
}

TEST(SymMBAWeightedMask, RecoversSeveralSignedMagnitudesAfterCancellation) {
  for (unsigned Width : {8u, 13u, 32u, 65u, 257u, 1031u, 4097u, 65536u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    const auto X = C.mkVar("x", Width);
    std::mt19937_64 Random(0x7261 + Width);
    const auto Low = llvm::APInt::getLowBitsSet(Width, 3);
    auto P = (randomWord(Width, Random) & ~Low) | 1;
    auto N = (randomWord(Width, Random) & ~Low & ~P) | 2;
    auto M = (randomWord(Width, Random) & ~(P | N)) | 4;
    if (Width > 2048) {
      // The second magnitude first appears outside the first count block.
      M.clearLowBits(1024);
      M.setBit(1024);
      P.clearBit(1024);
      N.clearBit(1024);
    }
    const int Unit = Width == 65 || Width == 4097 ? 4 : 1;
    auto field = [&](int K, const llvm::APInt &Bits, SymRef Word) {
      return C.mkMul(C.mkConst(llvm::APInt(Width, Unit * K, true)),
                     C.mkAnd(Word, C.mkConst(Bits)));
    };
    auto sum = [&](SymRef Word) {
      llvm::SmallVector<SymRef, 12> Terms;
      auto split = [&](const llvm::APInt &Mask, int K) {
        const auto A = randomWord(Width, Random);
        Terms.push_back(field(K, Mask & A, Word));
        Terms.push_back(field(K, Mask & ~A, Word));
      };
      // Coprime input weights leave +3, -3 and +7 on disjoint positions.
      for (auto K : {13, -10})
        split(P, K);
      for (auto K : {13, -16})
        split(N, K);
      for (auto K : {13, -6})
        split(M, K);
      return C.mkAdd(Terms);
    };
    auto reference = [&](SymRef Word) {
      return C.mkAdd(
          {field(3, P, Word), field(-3, N, Word), field(7, M, Word)});
    };
    const auto Source = sum(X), Expected = reference(X);
    detail::WorkBudget Work(10000), Tiny(1), NoTable(10000), Proof(1 << 22);
    const auto Out = detail::foldBalancedMaskSum(C, Source, Work, 1 << 20);
    EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
    EXPECT_LT(Work.used(), 10000u);
    EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Expected, Out, X, Proof));
    EXPECT_EQ(detail::foldBalancedMaskSum(C, Source, Tiny, 1 << 20), Source);
    EXPECT_EQ(detail::foldBalancedMaskSum(C, Source, NoTable, 0), Source);

    // Change +3 into +7 in just one column. Its low two count bits agree.
    const llvm::APInt Probe(Width, 1);
    const auto Changed = C.mkAdd(Source, field(4, Probe, X));
    detail::WorkBudget Retry(10000), Reject(1 << 22);
    const auto Other = detail::foldBalancedMaskSum(C, Changed, Retry, 1 << 20);
    EXPECT_EQ(C.eval(Other, {Probe}), C.eval(Changed, {Probe}));
    EXPECT_NE(C.eval(Other, {Probe}), C.eval(Out, {Probe}));
    EXPECT_FALSE(detail::proveMaskedSumIdentity(C, Changed, Out, X, Reject));
    if (Width == 8) {
      for (unsigned V = 0; V != 256; ++V) {
        const llvm::APInt Word(Width, V);
        EXPECT_EQ(C.eval(Out, {Word}), C.eval(Expected, {Word}));
        EXPECT_EQ(C.eval(Other, {Word}), C.eval(Changed, {Word}));
      }
      if (solver::proofBackendAvailable(solver::ProofBackend::Z3)) {
        solver::SymSynthVerifier Verify({}, solver::ProofBackend::Z3, 5000);
        EXPECT_EQ(Verify(C, Source, Out), SynthVerification::Equivalent);
        EXPECT_EQ(Verify(C, Changed, Out), SynthVerification::Different);
      }
    }
    if (Width == 1031) {
      const auto Y = C.mkVar("y", Width);
      const auto Carrier = C.mkAdd(C.mkOr(X, Y), C.mkAnd(X, Y));
      MBAOptions Opts;
      Opts.MaxWork = 10000;
      const auto Answer = simplifyMBADeep(C, sum(Carrier), Opts);
      EXPECT_EQ(Answer.Evidence, MBAEvidence::Derivation);
      EXPECT_LT(Answer.Work, Opts.MaxWork);
      const auto Simple = C.mkAdd(X, Y);
      detail::WorkBudget Refined(1 << 22);
      EXPECT_TRUE(detail::proveMaskedSumIdentity(C, reference(Simple),
                                                 Answer.Expr, Simple, Refined));
    }
  }
}

TEST(SymMBAWeightedMask, CompleteTwoScaleCoverOnlyNeedsOneSelection) {
  SymContext C;
  const auto X = C.mkVar("x", 13);
  auto field = [&](int Weight, unsigned Bits) {
    return C.mkMul(C.mkConst(llvm::APInt(13, Weight, true)),
                   C.mkAnd(X, C.mkConst(llvm::APInt(13, Bits))));
  };
  const unsigned M = 0x114, N = 0x18c2, P = 0x1fff ^ M ^ N;
  const auto Source =
      C.mkAdd({field(8, P & 0x1555), field(8, P & 0xaaa), field(-5, P),
               field(7, M), field(-4, N), field(1, N)});
  const auto Reference =
      C.mkAdd(C.mkMul(C.mkConst(llvm::APInt(13, 3)),
                      C.mkSub(C.mkXor(X, C.mkConst(llvm::APInt(13, N))),
                              C.mkConst(llvm::APInt(13, N)))),
              field(4, M));
  detail::WorkBudget Work(10000), Proof(10000);
  const auto Out = detail::foldBalancedMaskSum(C, Source, Work, 1 << 16);
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Reference));
  EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Source, Out, X, Proof));
}

TEST(SymMBAWeightedMask, NarrowWeightsWrapBeforeTheirSignsAreKnown) {
  SymContext C;
  const auto X = C.mkVar("x", 8);
  auto field = [&](int K, unsigned M) {
    return C.mkMul(C.mkConst(llvm::APInt(8, K, true)),
                   C.mkAnd(X, C.mkConst(llvm::APInt(8, M))));
  };
  // The inputs have gcd 4. Counts 3 and 61 are opposite modulo 64.
  const auto Source = C.mkAdd(
      {field(120, 0x3f), field(124, 0x12), field(-108, 1), field(-108, 0x2c)});
  const auto Negative = C.mkConst(llvm::APInt(8, 0x12));
  const auto Expected = C.mkMul(C.mkConst(llvm::APInt(8, 12)),
                                C.mkSub(C.mkXor(X, Negative), Negative));
  detail::WorkBudget Work(10000);
  const auto Out = detail::foldBalancedMaskSum(C, Source, Work, 1 << 16);
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
  for (unsigned I = 0; I != 256; ++I) {
    const llvm::APInt Word(8, I);
    EXPECT_EQ(C.eval(Out, {Word}), C.eval(Expected, {Word}));
  }
}

TEST(SymMBAWeightedMask, FullCountRangeDoesNotAliasOppositeSigns) {
  constexpr unsigned Width = 129;
  SymContext C;
  const auto X = C.mkVar("x", Width);
  for (bool Reverse : {false, true}) {
    auto field = [&](uint64_t K, unsigned Mask) {
      llvm::APInt Scale(Width, K);
      return C.mkMul(C.mkConst(Reverse ? -Scale : Scale),
                     C.mkAnd(X, C.mkConst(llvm::APInt(Width, Mask))));
    };
    for (uint64_t K : {(UINT64_C(1) << 63) - 5, (UINT64_C(1) << 63) + 9}) {
      // At the first K the low two weights look opposite in a 64-bit
      // counter. They are distinct at the width of the carrier.
      const auto Source =
          C.mkAdd({field(K, 3), field(10, 1), field(7, 60),
                   C.mkNeg(field(7, 48)), C.mkNeg(field(7, 12))});
      const auto Expected = C.mkAdd(field(K + 10, 1), field(K, 2));
      detail::WorkBudget Work(10000);
      const auto Out = detail::foldBalancedMaskSum(C, Source, Work, 1 << 16);
      EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Expected));
      for (unsigned I = 0; I < 64; ++I) {
        const llvm::APInt Word(Width, I);
        EXPECT_EQ(C.eval(Out, {Word}), C.eval(Source, {Word}));
        EXPECT_EQ(C.eval(Out, {Word}), C.eval(Expected, {Word}));
      }
    }
  }
}

TEST(SymMBAWeightedMask, SparseCountsFitTheWideVerificationAllowance) {
  constexpr unsigned Width = 65536;
  SymContext C;
  const auto X = C.mkVar("x", Width);
  std::mt19937_64 Random(0x4b71);
  llvm::SmallVector<SymRef, 32> Terms, Expected;
  auto field = [&](int K, const llvm::APInt &Bits) {
    return C.mkMul(C.mkConst(llvm::APInt(Width, K, true)),
                   C.mkAnd(X, C.mkConst(Bits)));
  };
  auto Free = llvm::APInt::getAllOnes(Width);
  for (int K : {9, 19, 37, 73, 137, 277, 529}) {
    auto M = Free & randomWord(Width, Random) & randomWord(Width, Random);
    Free ^= M;
    Expected.push_back(field(5 * K, M));
    for (int V : {2 * K + 1, -K - 1}) {
      auto Cut = randomWord(Width, Random);
      Terms.push_back(field(5 * V, M & Cut));
      Terms.push_back(field(5 * V, M & ~Cut));
    }
  }
  for (int K : {35, 45}) {
    auto A = randomWord(Width, Random), B = randomWord(Width, Random);
    Terms.push_back(field(K, A));
    Terms.push_back(field(K, B));
    Terms.push_back(field(-K, A ^ B));
    Terms.push_back(field(-2 * K, A & B));
  }
  const auto Source = C.mkAdd(Terms), Reference = C.mkAdd(Expected);
  detail::WorkBudget Work(10000);
  const auto Out = detail::foldBalancedMaskSum(C, Source, Work, 1 << 20);
  EXPECT_LE(C.readabilityCost(Out), C.readabilityCost(Reference));
  EXPECT_LT(Work.used(), 10000u);
  // Use the same verification allowance as the bounded deep walk.
  const size_t Checks = 1 + C.numOperands(Source) + C.numOperands(Reference);
  const size_t Allowance =
      llvm::APInt::getNumWords(Width) * Checks * MBAOptions{}.VerifySamples;
  detail::WorkBudget Proof(Allowance), Reject(Allowance);
  EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Source, Reference, X, Proof));
  const auto Wrong =
      C.mkAdd(Reference, field(1, llvm::APInt::getOneBitSet(Width, Width - 1)));
  EXPECT_FALSE(detail::proveMaskedSumIdentity(C, Source, Wrong, X, Reject));
}

TEST(SymMBAWeightedMask, ShiftedLiteralFieldsKeepTheirSourceBitAndOffset) {
  for (unsigned Width : {8u, 32u, 65u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    const auto X = C.mkVar("x", Width);
    const auto Y = C.mkVar("y", Width);
    const auto Word = C.mkXor(X, Y);
    std::mt19937_64 Random(430013 + Width);
    const auto Mask = randomWord(Width, Random);
    const auto Flip = Mask & randomWord(Width, Random);
    const auto Bits = randomWord(Width, Random);
    const auto Reference = C.mkAnd(Word, C.mkConst(Bits));
    for (unsigned Shift : {1u, 3u}) {
      const auto Weight = C.mkConst(llvm::APInt::getOneBitSet(Width, Shift));
      const auto Low = llvm::APInt::getLowBitsSet(Width, Shift);
      const auto Literal = C.mkConst(Flip.shl(Shift) | Low);
      auto moved = [&](SymRef Carrier) {
        const auto Field =
            C.mkAnd(C.mkConst(Mask.shl(Shift)), C.mkMul(Weight, Carrier));
        return C.mkXor(Field, Literal);
      };
      const auto Positive =
          C.mkMul(Weight, C.mkAnd(Word, C.mkConst(Mask ^ Flip)));
      const auto Negative = C.mkMul(Weight, C.mkAnd(Word, C.mkConst(Flip)));
      const auto Input = C.mkAdd({Reference, moved(Word), C.mkNeg(Literal),
                                  C.mkNeg(Positive), Negative});
      detail::WorkBudget Exact(1 << 20), WrongWord(1 << 20),
          OtherShift(1 << 20);
      EXPECT_TRUE(
          detail::proveMaskedSumIdentity(C, Input, Reference, Word, Exact));
      EXPECT_FALSE(detail::proveMaskedSumIdentity(C, moved(X), moved(Word),
                                                  Word, WrongWord));
      // The zero/all-ones values of this XOR agree with the low mask.
      // Its two operands observe different source positions.
      EXPECT_FALSE(detail::proveMaskedSumIdentity(
          C, C.mkXor(Word, C.mkMul(Weight, Word)),
          C.mkAnd(Word, C.mkConst(Low)), Word, OtherShift));
      const auto Output = simplifyMBADeep(C, Input);
      EXPECT_LE(C.readabilityCost(Output.Expr), C.readabilityCost(Reference));
      detail::WorkBudget NoTable(1 << 20);
      EXPECT_EQ(detail::foldBalancedMaskSum(C, Input, NoTable, 0), Input);
      const auto Bias = C.mkConst(llvm::APInt(Width, 37));
      const auto Biased = C.mkAdd(Input, Bias);
      const auto BiasedRef = C.mkAdd(Reference, Bias);
      const auto BiasedOut = simplifyMBADeep(C, Biased).Expr;
      detail::WorkBudget WithOffset(1 << 20);
      EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Biased, BiasedOut, Word,
                                                 WithOffset));
      EXPECT_LE(C.readabilityCost(BiasedOut), C.readabilityCost(BiasedRef));
      if (Width == 8) {
        for (unsigned V = 0; V < 256; ++V) {
          const llvm::APInt A(Width, V), B(Width, 121);
          EXPECT_EQ(C.eval(Output.Expr, {A, B}), C.eval(Reference, {A, B}));
        }
      }
    }
  }
}

TEST(SymMBAWeightedMask, ShiftedViewsCheckTheCompleteMultiplier) {
  constexpr unsigned Width = 129, Shift = 71;
  SymContext C;
  const auto Word = C.mkVar("word", Width);
  const auto Weight = llvm::APInt::getOneBitSet(Width, Shift);
  const auto Mask = llvm::APInt::getBitsSet(Width, 77, 101);
  auto view = [&](const llvm::APInt &K) {
    return C.mkAnd(C.mkMul(C.mkConst(K), Word), C.mkConst(Mask));
  };
  const auto Reference =
      C.mkMul(C.mkConst(Weight), C.mkAnd(Word, C.mkConst(Mask.lshr(Shift))));
  detail::WorkBudget Good(1 << 20), ExtraBit(1 << 20);
  EXPECT_TRUE(
      detail::proveMaskedSumIdentity(C, view(Weight), Reference, Word, Good));
  EXPECT_FALSE(detail::proveMaskedSumIdentity(C, view(Weight | 4), Reference,
                                              Word, ExtraBit));
}

TEST(SymMBAWeightedMask, ChecksSignExtendedNativeCoefficientsAtFullWidth) {
  constexpr unsigned Width = 65536;
  SymContext C;
  const auto X = C.mkVar("x", Width);
  std::mt19937_64 Random(75031);
  const auto Mask = randomWord(Width, Random),
             Flip = Mask & randomWord(Width, Random);
  const auto Selected = C.mkAnd(X, C.mkConst(Mask));
  const auto Field =
      C.mkSub(C.mkXor(Selected, C.mkConst(Flip)), C.mkConst(Flip));
  for (int64_t Weight : {int64_t(-7), INT64_MIN}) {
    const auto K = llvm::APInt(Width, Weight, true);
    const auto Input = C.mkMul(C.mkConst(K), Field);
    const auto Positive =
        C.mkMul(C.mkConst(K), C.mkAnd(X, C.mkConst(Mask ^ Flip)));
    const auto Negative = C.mkMul(C.mkConst(-K), C.mkAnd(X, C.mkConst(Flip)));
    detail::WorkBudget Exact(256 * 1024), Counterexample(256 * 1024);
    EXPECT_TRUE(detail::proveMaskedSumIdentity(
        C, Input, C.mkAdd(Positive, Negative), X, Exact));
    const auto Perturbed =
        C.mkMul(C.mkConst(K ^ llvm::APInt::getOneBitSet(Width, 71)), Field);
    EXPECT_FALSE(detail::proveMaskedSumIdentity(
        C, Perturbed, C.mkAdd(Positive, Negative), X, Counterexample));
  }
}

TEST(SymMBAWeightedMask, KeepsTheHighLimbsOfADyadicScale) {
  constexpr unsigned Width = 257;
  SymContext C;
  const auto X = C.mkVar("x", Width);
  const auto K = llvm::APInt::getOneBitSet(Width, 193) | 5;
  std::mt19937_64 Random(193257);
  const auto A = randomWord(Width, Random), B = randomWord(Width, Random);
  auto Mask = randomWord(Width, Random);
  Mask.setBit(0);
  auto field = [&](const llvm::APInt &Scale, const llvm::APInt &Bits) {
    return C.mkMul(C.mkConst(Scale), C.mkAnd(X, C.mkConst(Bits)));
  };
  const auto Ref = field(K, Mask);
  const auto E = C.mkAdd({Ref, field(K, A), field(K, B), field(-K, A ^ B),
                          field(-K.shl(1), A & B)});
  detail::WorkBudget Budget(10000), Proof(1 << 20);
  EXPECT_EQ(detail::foldBalancedMaskSum(C, E, Budget, 1 << 20), Ref);
  EXPECT_FALSE(detail::proveMaskedSumIdentity(
      C, E, field(llvm::APInt(Width, 5), Mask), X, Proof));
}

} // namespace

TEST(SymMBAWeightedMask, WideDisconnectedMasksShareACoefficientProof) {
  for (unsigned Width : {257u, 2049u, 8193u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    llvm::APInt Mask = llvm::APInt::getBitsSet(Width, 1, 65);
    Mask.setBits(126, 193);
    Mask.setBit(Width - 1);
    auto M = C.mkConst(Mask);
    auto Complement = C.mkConst(~Mask);
    auto Word = C.mkLShr(X, C.mkConst(Width, 1));
    auto Input =
        C.mkSub(C.mkAdd({Y, Word, C.mkAnd(M, Word)}), C.mkOr(Word, Complement));
    auto Expected = C.mkSub(C.mkAdd(Y, C.mkAnd(M, Word)),
                            C.mkAnd(Complement, C.mkNot(Word)));
    detail::WorkBudget Budget(65536);
    auto Reduced =
        detail::contractMaskedUnionDifference(C, Input, Budget, 1 << 20);
    ASSERT_EQ(Reduced, Expected);
    for (unsigned Bit : {0u, 64u, 128u, Width - 1}) {
      auto Delta = C.mkAnd(Y, C.mkConst(llvm::APInt::getOneBitSet(Width, Bit)));
      detail::WorkBudget Check(65536);
      EXPECT_FALSE(detail::proveMaskedSumIdentity(
          C, Input, C.mkAdd(Expected, Delta), Word, Check));
    }
    detail::WorkBudget Tiny(1);
    EXPECT_EQ(detail::contractMaskedUnionDifference(C, Input, Tiny, 128),
              Input);

    // Overlapping runs with a repeated membership class at opposite ends.
    auto A = C.mkConst(Width, 3);
    auto B = C.mkConst(Width, 7);
    auto Slices =
        C.mkAdd({C.mkMul(A, C.mkAnd(M, X)), C.mkMul(A, C.mkAnd(Complement, X)),
                 C.mkMul(B, C.mkAnd(M, X))});
    auto Reference = C.mkAdd(C.mkMul(A, X), C.mkMul(B, C.mkAnd(M, X)));
    if (Width >= 2049) {
      auto Partition = C.mkAdd(C.mkMul(A, C.mkAnd(M, X)),
                               C.mkMul(A, C.mkAnd(Complement, X)));
      MBAOptions Options;
      Options.MaxTableBytes = 1 << 20;
      detail::WorkBudget Construction(65536);
      detail::SolveReport Report;
      EXPECT_EQ(detail::solveWeightedMasks(C, Partition, Options, Construction,
                                           Report),
                C.mkMul(A, X));
      EXPECT_EQ(Report.Evidence, MBAEvidence::Derivation);
    }
    detail::WorkBudget Full(65536);
    EXPECT_TRUE(
        detail::proveMaskedSumIdentity(C, Slices, Reference, X, Full, 1 << 20));
    for (unsigned Bit : {63u, 126u, Width - 1}) {
      auto Extra = C.mkAnd(X, C.mkConst(llvm::APInt::getOneBitSet(Width, Bit)));
      detail::WorkBudget FullNegative(65536);
      EXPECT_FALSE(detail::proveMaskedSumIdentity(
          C, Slices, C.mkAdd(Reference, Extra), X, FullNegative, 1 << 20));
    }
  }
}

TEST(SymMBAWeightedMask, WideUnionKeepsItsReferenceUnderSmallWorkBudget) {
  constexpr unsigned Width = 65536;
  SymContext C;
  auto U = C.mkLShr(C.mkVar("x", Width), C.mkConst(Width, 1));
  auto M = C.mkConst(llvm::APInt::getOneBitSet(Width, Width - 5) | 65);
  auto K = C.mkConst(llvm::APInt::getOneBitSet(Width, Width - 1) | 11);
  auto Input = C.mkSub(C.mkAdd(U, C.mkAnd(K, U)), C.mkOr(M, U));
  auto Reference =
      C.mkSub(C.mkAnd(U, C.mkConst(Width, 11)), C.mkAnd(M, C.mkNot(U)));
  MBAOptions Options;
  Options.MaxWork = 10000;
  auto Reduced = simplifyMBADeep(C, Input, Options);
  EXPECT_LT(Reduced.SizeAfter, C.readabilityCost(Reference));
  EXPECT_LT(Reduced.Work, Options.MaxWork);
  EXPECT_EQ(Reduced.Evidence, MBAEvidence::Derivation);
  EXPECT_EQ(C.op(Reduced.Expr), SymOp::AShr);
}

TEST(SymMBAWeightedMask, ShiftedDifferencesCoverAllSignedAndUnsignedEdges) {
  constexpr unsigned W = 8;
  SymContext C;
  const auto X = C.mkVar("x", W);
  // Overlap, disjoint fields, identical live fields with unreachable bits,
  // forced ones above a logical shift, unsigned-only bounds and carry.
  for (auto [Shift, A, B] : {std::tuple{2u, 139u, 17u},
                             {2u, 135u, 216u},
                             {2u, 135u, 199u},
                             {2u, 139u, 145u},
                             {2u, 165u, 7u},
                             {1u, 203u, 81u},
                             {2u, 171u, 53u}}) {
    const auto U = C.mkLShr(X, C.mkConst(W, Shift));
    const auto M = C.mkConst(W, B), K = C.mkConst(W, A);
    const auto Pos = C.mkAnd(K, U);
    const auto Plain = C.mkSub(Pos, C.mkAnd(M, C.mkNot(U)));
    const auto Union = C.mkSub(C.mkAdd(U, Pos), C.mkOr(U, M));
    for (auto Input : {Plain, Union}) {
      SCOPED_TRACE(C.toString(Input));
      detail::WorkBudget Budget(128);
      const auto Out =
          detail::factorShiftedMaskDifference(C, Input, Budget, 4096, true);
      ASSERT_NE(Out, Input);
      EXPECT_LT(C.readabilityCost(Out), C.readabilityCost(Input));
      for (unsigned Value = 0; Value != 256; ++Value) {
        const auto Word = llvm::APInt(W, Value);
        const unsigned Field = Value >> Shift;
        EXPECT_EQ(C.eval(Out, {Word}),
                  llvm::APInt(W, (Field & A) - ((~Field) & B)));
      }
      detail::WorkBudget Tiny(1), EmptyStorage(128);
      EXPECT_EQ(detail::factorShiftedMaskDifference(C, Input, Tiny, 4096, true),
                Input);
      EXPECT_EQ(
          detail::factorShiftedMaskDifference(C, Input, EmptyStorage, 0, true),
          Input);
    }
  }
}

TEST(SymMBAWeightedMask, CompleteLiveUnionKeepsTheUnmaskedShift) {
  for (unsigned W : {65u, 129u, 513u, 65536u}) {
    SCOPED_TRACE(W);
    SymContext C;
    const auto U = C.mkLShr(C.mkVar("x", W), C.mkConst(W, 16));
    const auto Live = llvm::APInt::getLowBitsSet(W, W - 16);
    const auto A = C.mkConst((Live ^ 8) | llvm::APInt::getSignMask(W));
    const auto B = C.mkConst(Live ^ 2);
    const auto Input = C.mkSub(C.mkAdd(U, C.mkAnd(A, U)), C.mkOr(U, B));
    const auto Expected = C.mkSub(C.mkAdd(U, C.mkAnd(U, C.mkAnd(A, B))), B);
    MBAOptions Opts;
    Opts.MaxWork = 10000;
    const auto Out = simplifyMBADeep(C, Input, Opts);
    EXPECT_EQ(Out.Expr, Expected);
    EXPECT_LT(Out.Work, Opts.MaxWork);
  }
}

TEST(SymMBAWeightedMask, ShiftedDifferenceRequiresIdenticalWordsAndSafeRanges) {
  constexpr unsigned W = 8;
  SymContext C;
  const auto X = C.mkVar("x", W), Y = C.mkVar("y", W), S = C.mkConst(W, 2);
  const auto U = C.mkLShr(X, S), V = C.mkLShr(Y, S);
  const auto A = C.mkConst(W, 43), B = C.mkConst(W, 37);
  const auto Pos = C.mkAnd(U, A), N = C.mkOr(U, B);
  // Overflowing lifted fields keep U in the complete identity.
  const auto Unlifted = C.mkSub(Pos, C.mkAnd(B, C.mkNot(U)));
  detail::WorkBudget Basic(128);
  EXPECT_EQ(detail::factorShiftedMaskDifference(C, C.mkSub(C.mkAdd(U, Pos), N),
                                                Basic, 4096, true),
            Unlifted);
  for (auto Input :
       {Unlifted, C.mkSub(C.mkAdd(V, Pos), N),
        C.mkSub(C.mkAdd(U, Pos), C.mkOr(C.mkLShr(X, C.mkOne(W)), B)),
        C.mkAdd(C.mkAdd(U, Pos), C.mkMul(C.mkConst(W, 254), N)),
        C.mkSub(Pos, C.mkAnd(B, C.mkNot(C.mkAShr(X, S))))}) {
    detail::WorkBudget Budget(128);
    EXPECT_EQ(detail::factorShiftedMaskDifference(C, Input, Budget, 4096, true),
              Input);
  }
}

TEST(SymMBAWeightedMask, BalancedFieldDigitsPreserveEveryCarrierBit) {
  SymContext C;
  auto X = C.mkVar("x", 8), Y = C.mkVar("y", 8);
  auto field = [&](unsigned Scale, unsigned Mask, SymRef Word) {
    return C.mkMul(C.mkConst(8, Scale), C.mkAnd(Word, C.mkConst(8, Mask)));
  };
  constexpr unsigned A = 0xb6, B = 0x6b;
  for (unsigned K : {1u, 3u, 4u, 128u, 253u}) {
    for (unsigned L : {K, 2 * K}) {
      for (unsigned Mask = 0; Mask != 256; ++Mask) {
        const auto Input =
            C.mkSub(C.mkAdd(field(K, A, X), field(K, B, X)), field(L, Mask, X));
        detail::WorkBudget Budget(256);
        const auto Out = detail::foldBalancedMaskSum(C, Input, Budget, 4096);
        // The grammar is affine in the eight independent carrier bits.
        // Check its offset and every coefficient against unsigned arithmetic.
        for (unsigned Word : {0u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u, 255u})
          ASSERT_EQ(C.evalU64(Out, {Word}),
                    (K * ((Word & A) + (Word & B)) - L * (Word & Mask)) & 255)
              << K << " " << L << " " << Mask;
      }
    }
  }
  auto Input =
      C.mkSub(C.mkAdd(field(3, A, X), field(3, B, X)), field(6, A & B, X));
  auto Reference = field(3, A ^ B, X);
  detail::WorkBudget Full(256), Tiny(1), NoStorage(256), Foreign(256);
  EXPECT_EQ(detail::foldBalancedMaskSum(C, Input, Full, 4096), Reference);
  EXPECT_EQ(detail::foldBalancedMaskSum(C, Input, Tiny, 4096), Input);
  EXPECT_EQ(detail::foldBalancedMaskSum(C, Input, NoStorage, 0), Input);
  // Removing one common bit from the subtrahend leaves two unit fields
  // that overlap at that bit. Their sum needs no explicit multiplication.
  const auto Common = A & B;
  const auto Bit = Common & -Common;
  const auto Overlap = C.mkSub(C.mkAdd(field(1, A, X), field(1, B, X)),
                               field(2, Common ^ Bit, X));
  detail::WorkBudget Enough(256);
  EXPECT_EQ(detail::foldBalancedMaskSum(C, Overlap, Enough, 4096),
            C.mkAdd(field(1, (A ^ B) | Bit, X), field(1, Bit, X)));
  auto ScaledWord = C.mkMul(C.mkConst(8, 2), X);
  auto ShiftInside = C.mkSub(C.mkAdd(field(1, A, X), field(1, B, X)),
                             field(1, ((A & B) << 1) | 1, ScaledWord));
  detail::WorkBudget ShiftBudget(256), WrongBudget(256);
  EXPECT_EQ(detail::foldBalancedMaskSum(C, ShiftInside, ShiftBudget, 4096),
            field(1, A ^ B, X));
  auto WrongMultiplier =
      C.mkSub(C.mkAdd(field(1, A, X), field(1, B, X)),
              field(1, (A & B) << 1, C.mkMul(C.mkConst(8, 3), X)));
  EXPECT_EQ(detail::foldBalancedMaskSum(C, WrongMultiplier, WrongBudget, 4096),
            WrongMultiplier);
  auto Other =
      C.mkSub(C.mkAdd(field(3, A, X), field(3, B, Y)), field(6, A & B, X));
  EXPECT_EQ(detail::foldBalancedMaskSum(C, Other, Foreign, 4096), Other);
}

TEST(SymMBAWeightedMask, ShiftInsideTheMaskChecksAllMultiplierLimbs) {
  constexpr unsigned Width = 65;
  SymContext C;
  const auto X = C.mkVar("x", Width);
  const auto Boundary = llvm::APInt::getOneBitSet(Width, 63);
  const auto A = Boundary | 5, B = Boundary | 17;
  const auto Sum = C.mkAdd(C.mkAnd(X, C.mkConst(A)), C.mkAnd(X, C.mkConst(B)));
  const auto Mask = C.mkConst(((A & B) << 1) | 1);
  const auto Twice = llvm::APInt(Width, 2);
  auto subtractField = [&](const llvm::APInt &Factor) {
    return C.mkSub(Sum, C.mkAnd(C.mkMul(C.mkConst(Factor), X), Mask));
  };
  const auto Good = subtractField(Twice);
  const auto Bad = subtractField(Twice | llvm::APInt::getOneBitSet(Width, 64));
  detail::WorkBudget Exact(100), Foreign(100);
  EXPECT_EQ(detail::foldBalancedMaskSum(C, Good, Exact, 4096),
            C.mkAnd(X, C.mkConst(A ^ B)));
  EXPECT_EQ(detail::foldBalancedMaskSum(C, Bad, Foreign, 4096), Bad);
  const auto Witness = llvm::APInt(Width, 1);
  EXPECT_NE(C.eval(Good, {Witness}), C.eval(Bad, {Witness}));
}

TEST(SymMBAWeightedMask, ChecksShiftedMasksAgainstTheEmittedExpression) {
  constexpr unsigned Width = 129;
  SymContext C;
  const auto X = C.mkVar("x", Width);
  const auto Top = llvm::APInt::getOneBitSet(Width, Width - 1);
  for (unsigned Shift : {1u, 63u, 64u, 65u, 128u}) {
    SCOPED_TRACE(Shift);
    const auto K = llvm::APInt::getOneBitSet(Width, Shift);
    const auto Mask = Top | K | 1;
    const auto Shifted = C.mkMul(C.mkConst(K), X);
    const auto Before = C.mkAnd(Shifted, C.mkConst(Mask));
    const auto After =
        C.mkMul(C.mkConst(K), C.mkAnd(X, C.mkConst(Mask.lshr(Shift))));
    const auto Wrong = C.mkAdd(After, C.mkConst(Top));
    detail::WorkBudget Exact(4096), Damaged(4096), Tiny(1);
    EXPECT_TRUE(detail::proveMaskedSumIdentity(C, Before, After, X, Exact));
    EXPECT_FALSE(detail::proveMaskedSumIdentity(C, Before, Wrong, X, Damaged));
    EXPECT_FALSE(detail::proveMaskedSumIdentity(C, Before, After, X, Tiny));
  }
}

TEST(SymMBAWeightedMask, AlternatingMasksFinishBelowTheirBoundedAllowance) {
  std::mt19937_64 Random(610139);
  for (unsigned Width : {65u, 129u, 513u, 4097u, 65536u}) {
    SCOPED_TRACE(Width);
    SymContext C;
    auto X = C.mkVar("x", Width);
    auto A = randomWord(Width, Random), B = randomWord(Width, Random);
    auto field = [&](unsigned K, const llvm::APInt &Mask) {
      return C.mkMul(C.mkConst(Width, K), C.mkAnd(X, C.mkConst(Mask)));
    };
    auto Shared = A & B;
    // An even scale cannot see this change at the non-native top boundary.
    Shared.flipBit(Width - 1);
    auto Input = C.mkSub(C.mkAdd(field(4, A), field(4, B)), field(8, Shared));
    auto Ref = field(4, (A ^ B) & llvm::APInt::getLowBitsSet(Width, Width - 2));
    MBAOptions Opts;
    Opts.MaxWork = 10000;
    auto Out = simplifyMBADeep(C, Input, Opts);
    EXPECT_EQ(Out.Expr, Ref);
    EXPECT_LT(Out.Work, Opts.MaxWork);
    EXPECT_EQ(Out.Evidence, MBAEvidence::Derivation);
    Shared.flipBit(Width / 2);
    Input = C.mkSub(C.mkAdd(field(4, A), field(4, B)), field(8, Shared));
    Out = simplifyMBADeep(C, Input, Opts);
    const auto Witness = llvm::APInt::getOneBitSet(Width, Width / 2);
    EXPECT_NE(C.eval(Out.Expr, {Witness}), C.eval(Ref, {Witness}));
    EXPECT_EQ(C.eval(Out.Expr, {Witness}), C.eval(Input, {Witness}));
  }
}

TEST(SymMBAWeightedMask, SignedMaskCountsMatchEveryInputAtEightBits) {
  constexpr unsigned Width = 8;
  SymContext C;
  auto X = C.mkVar("x", Width);
  std::mt19937_64 Random(88031);
  for (unsigned Count : {4u, 7u, 8u, 15u, 16u, 31u}) {
    for (unsigned Scale : {1u, 5u, 12u, 251u}) {
      llvm::SmallVector<SymRef, 32> Terms;
      for (unsigned I = 0; I != Count; ++I) {
        auto Mask = C.mkConst(Width, 1 + Random() % 254);
        auto Weight = C.mkConst(Width, I % 3 ? Scale : -Scale);
        Terms.push_back(C.mkMul(Weight, C.mkAnd(Mask, X)));
      }
      const auto Input = C.mkAdd(Terms);
      detail::WorkBudget Enough(4096);
      const auto Result = detail::foldBalancedMaskSum(C, Input, Enough, 16384);
      for (unsigned I = 0; I != 256; ++I) {
        const llvm::APInt Word(Width, I);
        EXPECT_EQ(C.eval(Input, {Word}), C.eval(Result, {Word}))
            << Count << " fields at scale " << Scale << " for " << I;
      }
    }
  }
}

TEST(SymMBAWeightedMask, RedistributedOverlapsCancelAcrossWordBoundaries) {
  for (unsigned Width : {127u, 128u, 129u, 191u, 192u, 193u, 4097u, 65536u}) {
    SCOPED_TRACE(Width);
    std::mt19937_64 Random(88639);
    SymContext C;
    const auto X = C.mkVar("x", Width), Y = C.mkVar("y", Width);
    const auto Expected = randomWord(Width, Random);
    std::vector<llvm::APInt> Positive, Negative;
    for (unsigned I = 0; I != 7; ++I)
      Negative.push_back(randomWord(Width, Random));
    Positive = Negative;
    Positive.push_back(Expected);
    // Exchange bits independently between fields. The sum at every input bit
    // survives, while neither list retains the original partition.
    for (auto *Side : {&Positive, &Negative}) {
      for (size_t I = 0; I != 2 * Side->size(); ++I) {
        auto &A = (*Side)[I % Side->size()];
        auto &B = (*Side)[(I + 1) % Side->size()];
        auto Exchange = (A ^ B) & randomWord(Width, Random);
        A ^= Exchange;
        B ^= Exchange;
      }
    }
    auto sum = [&](SymRef Word, SymRef LastWord) {
      llvm::SmallVector<SymRef, 16> Terms;
      for (const auto &M : Positive)
        Terms.push_back(C.mkAnd(Word, C.mkConst(M)));
      for (size_t I = 0; I != Negative.size(); ++I) {
        const auto Field = C.mkAnd(I ? Word : LastWord, C.mkConst(Negative[I]));
        Terms.push_back(C.mkNeg(Field));
      }
      return C.mkAdd(Terms);
    };
    const auto Input = sum(X, X);
    MBAOptions Opts;
    Opts.MaxWork = 10000;
    const auto Answer = simplifyMBADeep(C, Input, Opts);
    EXPECT_EQ(Answer.Expr, C.mkAnd(X, C.mkConst(Expected)));
    EXPECT_EQ(Answer.Evidence, MBAEvidence::Derivation);
    EXPECT_LT(Answer.Work, Opts.MaxWork);
    detail::WorkBudget Tiny(1), NoTable(10000), Foreign(10000);
    EXPECT_EQ(detail::foldBalancedMaskSum(C, Input, Tiny, 16384), Input);
    EXPECT_EQ(detail::foldBalancedMaskSum(C, Input, NoTable, 0), Input);
    const auto Mixed = sum(X, Y);
    EXPECT_EQ(detail::foldBalancedMaskSum(C, Mixed, Foreign, 16384), Mixed);

    if (Width == 4097) {
      const auto Hidden = C.mkAdd(C.mkOr(X, Y), C.mkAnd(X, Y));
      const auto Nested = sum(Hidden, Hidden);
      detail::WorkBudget Measure(10000);
      ASSERT_NE(
          detail::foldBalancedMaskSum(C, Nested, Measure, Opts.MaxTableBytes),
          Nested);
      MBAOptions Tight = Opts;
      Tight.MaxWork = Measure.used() + 64;
      const auto Refined = simplifyMBADeep(C, Nested, Tight);
      EXPECT_EQ(Refined.Expr, C.mkAnd(C.mkAdd(X, Y), C.mkConst(Expected)));
      EXPECT_EQ(Refined.Evidence, MBAEvidence::Derivation);
      EXPECT_LE(Refined.Work, Tight.MaxWork);
    }

    detail::WorkBudget Verify(2 * 1024 * 1024);
    EXPECT_TRUE(
        detail::proveMaskedSumIdentity(C, Input, Answer.Expr, X, Verify));
    auto HiddenHigh = Expected;
    HiddenHigh.flipBit(Width - 1);
    const auto Even = C.mkConst(Width, 12);
    const auto ScaledInput = C.mkMul(Even, Input);
    auto masked = [&](const llvm::APInt &M) {
      return C.mkMul(Even, C.mkAnd(X, C.mkConst(M)));
    };
    detail::WorkBudget Top(2 * 1024 * 1024), Observable(2 * 1024 * 1024);
    EXPECT_TRUE(detail::proveMaskedSumIdentity(C, ScaledInput,
                                               masked(HiddenHigh), X, Top));
    HiddenHigh.flipBit(Width - 3);
    EXPECT_FALSE(detail::proveMaskedSumIdentity(
        C, ScaledInput, masked(HiddenHigh), X, Observable));

    Negative.front().flipBit(64);
    const auto Perturbed = sum(X, X);
    const auto Kept = simplifyMBADeep(C, Perturbed, Opts);
    const auto Bit = llvm::APInt::getOneBitSet(Width, 64);
    EXPECT_EQ(C.eval(Kept.Expr, {Bit, Bit}), C.eval(Perturbed, {Bit, Bit}));
    EXPECT_NE(C.eval(Kept.Expr, {Bit, Bit}), C.eval(Answer.Expr, {Bit, Bit}));
  }
}
