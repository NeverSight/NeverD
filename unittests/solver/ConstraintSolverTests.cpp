//===- ConstraintSolverTests.cpp - Constraints written as C expressions ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Solve constraints in the symbolic syntax: shared variables, listed and
/// exhausted solutions, refusals with their position, and budgets that end in
/// an unknown answer rather than a guess.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/solver/ConstraintSolver.h"

#include <cstdint>
#include <set>
#include <string>
#include <vector>

using namespace neverd::solver;

namespace {

ConstraintRequest request(std::vector<std::string> Constraints,
                          uint32_t Width = 32, unsigned Solutions = 1) {
  ConstraintRequest Request;
  Request.Constraints = std::move(Constraints);
  Request.Width = Width;
  Request.Solutions = Solutions;
  return Request;
}

uint64_t valueOf(const std::vector<ConstraintValue> &Assignment,
                 const std::string &Name) {
  for (const auto &Value : Assignment)
    if (Value.Name == Name)
      return Value.Value.getZExtValue();
  ADD_FAILURE() << "no value for " << Name;
  return 0;
}

TEST(ConstraintSolver, SolvesAByteCheckCopiedFromC) {
  // A flag check as decompiled C reads it, two bytes and a rotation.
  const auto Report = solveConstraints(
      request({"(a ^ 0x13) == 0x55", "rol(b, 3) == 0x0b", "a + b != 0"}, 8));
  ASSERT_EQ(Report.Status, ConstraintStatus::Sat) << Report.Error;
  ASSERT_EQ(Report.Solutions.size(), 1u);
  EXPECT_EQ(valueOf(Report.Solutions[0], "a"), 0x46u);
  EXPECT_EQ(valueOf(Report.Solutions[0], "b"), 0x61u);
  EXPECT_EQ(Report.Solutions[0][0].Name, "a");
  EXPECT_EQ(Report.Solutions[0][0].Width, 8u);
}

TEST(ConstraintSolver, ListsDistinctSolutionsAndProvesThereAreNoMore) {
  const auto Report = solveConstraints(request({"x < 3"}, 8, 5));
  ASSERT_EQ(Report.Status, ConstraintStatus::Sat) << Report.Error;
  EXPECT_TRUE(Report.Exhausted);
  std::set<uint64_t> Seen;
  for (const auto &Assignment : Report.Solutions)
    Seen.insert(valueOf(Assignment, "x"));
  EXPECT_EQ(Seen, (std::set<uint64_t>{0, 1, 2}));

  const auto Some = solveConstraints(request({"x < 3"}, 8, 2));
  EXPECT_EQ(Some.Solutions.size(), 2u);
  EXPECT_FALSE(Some.Exhausted);
}

TEST(ConstraintSolver, ContradictionIsUnsatisfiable) {
  const auto Report = solveConstraints(request({"x == 1", "x == 2"}));
  EXPECT_EQ(Report.Status, ConstraintStatus::Unsat);
  EXPECT_TRUE(Report.Solutions.empty());
  EXPECT_TRUE(Report.Exhausted);
}

TEST(ConstraintSolver, AWiderConstraintHoldsWhenNonzero) {
  // As a C condition reads `if (x & 0xff)`.
  const auto Report =
      solveConstraints(request({"x & 0xff", "x < 0x100"}, 32, 300));
  ASSERT_EQ(Report.Status, ConstraintStatus::Sat) << Report.Error;
  EXPECT_TRUE(Report.Exhausted);
  EXPECT_EQ(Report.Solutions.size(), 255u);
  for (const auto &Assignment : Report.Solutions) {
    const auto X = valueOf(Assignment, "x");
    EXPECT_GE(X, 1u);
    EXPECT_LE(X, 0xffu);
  }
}

TEST(ConstraintSolver, SignedComparisonsAreCalls) {
  // The infix comparison is unsigned; slt is the signed one.
  const auto Report =
      solveConstraints(request({"slt(x, 0)", "x > 0xfffffffd"}, 32, 4));
  ASSERT_EQ(Report.Status, ConstraintStatus::Sat) << Report.Error;
  EXPECT_TRUE(Report.Exhausted);
  EXPECT_EQ(Report.Solutions.size(), 2u);
}

TEST(ConstraintSolver, AnUnreadableConstraintIsRefusedWithItsPosition) {
  const auto Report = solveConstraints(request({"x == 1", "x + * 2"}));
  EXPECT_EQ(Report.Status, ConstraintStatus::Invalid);
  EXPECT_TRUE(Report.Unreadable);
  EXPECT_EQ(Report.ErrorConstraint, 1u);
  EXPECT_EQ(Report.ErrorOffset, 4u);
  EXPECT_FALSE(Report.Error.empty());
  EXPECT_TRUE(Report.Solutions.empty());
}

TEST(ConstraintSolver, OneNameAtTwoWidthsIsRefused) {
  const auto Report = solveConstraints(request({"x#8 == 1#8", "x == 2"}));
  EXPECT_EQ(Report.Status, ConstraintStatus::Invalid);
  EXPECT_NE(Report.Error.find("'x'"), std::string::npos) << Report.Error;
}

TEST(ConstraintSolver, AnExhaustedBudgetIsUnknown) {
  // Factor a 64-bit product of two primes with one conflict allowed.
  auto Request = request(
      {"zext(p, 64) * zext(q, 64) == 0xd3ad2b1e7a6d4e4b", "p > 1", "q > 1"});
  Request.Options.Sat.MaxConflicts = 1;
  const auto Report = solveConstraints(Request);
  EXPECT_EQ(Report.Status, ConstraintStatus::Unknown);
  EXPECT_FALSE(Report.Error.empty());
}

TEST(ConstraintSolver, OneBudgetCoversEveryListedSolution) {
  // Listed without a bound, every value below 2000 is a solution.
  auto Request = request({"x < 2000"}, 16, 64);
  const auto Free = solveConstraints(Request);
  ASSERT_EQ(Free.Solutions.size(), 64u);
  // A budget that one search fits in many times over still ends the list:
  // the later searches spend what the earlier ones left.
  Request.Options.Sat.MaxPropagations = 2000;
  const auto Bounded = solveConstraints(Request);
  EXPECT_EQ(Bounded.Status, ConstraintStatus::Sat);
  EXPECT_FALSE(Bounded.Solutions.empty());
  EXPECT_LT(Bounded.Solutions.size(), 64u);
  EXPECT_FALSE(Bounded.Exhausted);
  EXPECT_FALSE(Bounded.Error.empty());
}

TEST(ConstraintSolver, AnInterruptStopsTheSearch) {
  // 2**31 - 1 is prime: deciding it has no proper factors takes a search.
  auto Request = request({"x * y == 0x7fffffff && x > 1 && y > 1"});
  Request.Options = SolverOptions();
  // Bounded, so a probe that is never asked fails the test instead of
  // running the whole search.
  Request.Options.Sat.MaxConflicts = 100000;
  int Asked = 0;
  Request.Options.Sat.Interrupt = [](void *Context) {
    ++*static_cast<int *>(Context);
    return true;
  };
  Request.Options.Sat.InterruptContext = &Asked;
  const auto Report = solveConstraints(Request);
  EXPECT_EQ(Report.Status, ConstraintStatus::Unknown);
  EXPECT_TRUE(Report.Stopped);
  EXPECT_NE(Report.Error.find("stopped"), std::string::npos) << Report.Error;
  EXPECT_GT(Asked, 0);
}

TEST(ConstraintSolver, AnInterruptAfterASolutionKeepsIt) {
  auto Request = request({"x < 2000"}, 16, 64);
  Request.Options = SolverOptions();
  int Asked = 0;
  // Each search asks before its first decision: stop at the second one.
  Request.Options.Sat.Interrupt = [](void *Context) {
    return ++*static_cast<int *>(Context) > 1;
  };
  Request.Options.Sat.InterruptContext = &Asked;
  const auto Report = solveConstraints(Request);
  EXPECT_EQ(Report.Status, ConstraintStatus::Sat);
  ASSERT_FALSE(Report.Solutions.empty());
  EXPECT_LT(Report.Solutions.size(), 64u);
  EXPECT_FALSE(Report.Exhausted);
  EXPECT_TRUE(Report.Stopped);
}

TEST(ConstraintSolver, RequestsWithoutWorkAreRefused) {
  const auto Empty = solveConstraints(request({}));
  EXPECT_EQ(Empty.Status, ConstraintStatus::Invalid);
  EXPECT_FALSE(Empty.Unreadable);
  EXPECT_EQ(solveConstraints(request({"x == 1"}, 0)).Status,
            ConstraintStatus::Invalid);
  EXPECT_EQ(solveConstraints(request({"x == 1"}, 32, 0)).Status,
            ConstraintStatus::Invalid);
}

} // namespace
