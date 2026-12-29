//===- SymBitwise.cpp - Truth tables and bitwise synthesis ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements synthesis of a bitwise expression from its truth table.
///
/// Exact constructions, chosen by what the caller can
/// afford and then by which answer reads better:
///
///   - Up to \c BitwiseSynthesisLimits::MaxOptimalAtoms inputs, an exhaustive
///     search.  There are only 2^(2^3) = 256 functions of three inputs, so
///     relaxing every pairwise combination until no cost improves settles the
///     shortest form of all of them at once.  The table is built once and
///     reused.  Each further input squares the count and then squares the
///     work, which is why the default stops at three and the ceiling at four.
///
///   - Otherwise, two exact constructions are costed against each other.  A
///     cover by prime implicants, grown by merging adjacent product terms and
///     then selected greedily, is short for functions close to a union of
///     cubes.  An exclusive-or normal form, the table inverted over the subset
///     lattice in the two-element field, is short for functions close to a
///     parity.  Running only one of them would make the quality of the answer
///     depend on which family the obfuscator happened to use: a seven-input
///     parity is sixty-four seven-literal products one way and a single
///     exclusive-or of seven atoms the other.
///     Independent parity arms can also be removed from that normal form to
///     expose a kernel of at most three inputs for the cached exact recipes.
///
/// Both of the general constructions are polynomial in the number of patterns
/// the function is true on, which is itself exponential in the arity, so each
/// is costed before it is started and the whole of synthesis reports failure
/// rather than beginning a search that would not finish.  That failure is a
/// resource answer: the caller drops the candidate form and keeps the ones it
/// could afford.
///
//===----------------------------------------------------------------------===//

#include "neverd/symbolic/SymBitwise.h"

#include "Limits.h"
#include "SymMBADetail.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::symbolic {

namespace {

constexpr size_t kCostCeiling = std::numeric_limits<size_t>::max();

// Input columns repeat these exact patterns within each storage word.
constexpr std::array<uint64_t, 6> WordColumns{
    0xaaaaaaaaaaaaaaaaULL, 0xccccccccccccccccULL, 0xf0f0f0f0f0f0f0f0ULL,
    0xff00ff00ff00ff00ULL, 0xffff0000ffff0000ULL, 0xffffffff00000000ULL};

/// Saturating arithmetic, so an estimate that overflows reads as "more than
/// any budget" rather than wrapping into an affordable-looking number.  Every
/// affordability test in this file is a comparison against a budget, and a
/// wrapped estimate is exactly how one of those quietly says yes to work that
/// would not finish.
size_t saturatingAdd(size_t A, size_t B) {
  return B > kCostCeiling - A ? kCostCeiling : A + B;
}

size_t saturatingMul(size_t A, size_t B) {
  if (A == 0 || B == 0)
    return 0;
  return B > kCostCeiling / A ? kCostCeiling : A * B;
}

//===----------------------------------------------------------------------===//
// Exhaustive search over the small arities
//===----------------------------------------------------------------------===//

/// How one truth table was reached during the search.
struct Recipe {
  enum Kind : uint8_t { Unreached, Zero, Ones, Atom, Not, And, Or, Xor };
  Kind K = Unreached;
  /// Atom index for \c Atom; otherwise the operand tables, packed.
  uint32_t A = 0;
  uint32_t B = 0;
};

#include "SymBitwiseRecipes.inc"

constexpr unsigned kUnreachable = ~0u;

/// A lower bound on the work needed to settle the optimal table.
///
/// Every function is compared with every other function at least once before
/// the relaxation can be known to have reached a fixed point.  Charging that
/// first sweep up front keeps a request with no work budget from triggering a
/// lazily-built table, especially the four-input table that is intentionally
/// expensive.
size_t optimalTableWork(unsigned NumVars) {
  assert(NumVars <=
         ::neverd::symbolic::detail::limits::kSymBitwiseMaxTabulatedAtoms);
  if (NumVars < std::size(SmallRecipeMaxNodes))
    return (size_t(1) << NumVars) * NumVars + 2 * SmallRecipeMaxNodes[NumVars] +
           NumVars + 2;
  const size_t NumFunctions = size_t(1) << (size_t(1) << NumVars);
  return saturatingMul(NumFunctions, NumFunctions);
}

/// The shortest expression for every boolean function of a given small arity.
///
/// Recipes minimize printed tree nodes over independent unit-cost atoms,
/// breaking node-count ties by operations. Restoring compound atoms can change
/// their costs, so completed candidates are still compared with actual scores.
class SynthTable {
public:
  explicit SynthTable(unsigned NumVars);
  explicit SynthTable(llvm::ArrayRef<Recipe> Prepared)
      : Recipes(Prepared.begin(), Prepared.end()) {}

  const Recipe &recipe(uint32_t Packed) const { return Recipes[Packed]; }
  llvm::ArrayRef<Recipe> recipes() const { return Recipes; }

private:
  void relax(uint32_t T, unsigned Cost, unsigned OpCount, Recipe R) {
    if (Cost > Costs[T] || (Cost == Costs[T] && OpCount >= Operations[T]))
      return;
    Costs[T] = Cost;
    Operations[T] = OpCount;
    Recipes[T] = R;
    Improved = true;
  }

  std::vector<Recipe> Recipes;
  std::vector<unsigned> Costs;
  std::vector<unsigned> Operations;
  bool Improved = false;
};

SynthTable::SynthTable(unsigned NumVars) {
  const auto Mask = static_cast<uint32_t>(TruthTable::ones(NumVars).packed());
  const uint32_t Count = Mask + 1;
  Costs.assign(Count, kUnreachable);
  Operations.assign(Count, kUnreachable);
  Recipes.assign(Count, Recipe{});

  relax(0, 1, 0, Recipe{Recipe::Zero, 0, 0});
  relax(Mask, 1, 0, Recipe{Recipe::Ones, 0, 0});
  for (unsigned J = 0; J < NumVars; ++J)
    relax(static_cast<uint32_t>(atomTruthTable(J, NumVars).packed()), 1, 0,
          Recipe{Recipe::Atom, J, 0});

  // Relax to a fixed point.  Costs only ever fall and are bounded below, so
  // this terminates; at 256 functions the handful of passes it takes is not
  // worth a priority queue.
  for (Improved = true; Improved;) {
    Improved = false;
    for (uint32_t A = 0; A < Count; ++A) {
      if (Costs[A] == kUnreachable)
        continue;
      relax(~A & Mask, Costs[A] + 1, Operations[A] + 1,
            Recipe{Recipe::Not, A, 0});
      for (uint32_t B = A + 1; B < Count; ++B) {
        if (Costs[B] == kUnreachable)
          continue;
        unsigned Cost = Costs[A] + Costs[B] + 1;
        unsigned OpCount = Operations[A] + Operations[B] + 1;
        relax(A & B, Cost, OpCount, Recipe{Recipe::And, A, B});
        relax(A | B, Cost, OpCount, Recipe{Recipe::Or, A, B});
        relax(A ^ B, Cost, OpCount, Recipe{Recipe::Xor, A, B});
      }
    }
  }
}

const SynthTable &synthTable(unsigned NumVars) {
  assert(NumVars <=
         ::neverd::symbolic::detail::limits::kSymBitwiseMaxTabulatedAtoms);
  if (NumVars ==
      ::neverd::symbolic::detail::limits::kSymBitwiseMaxTabulatedAtoms) {
    // Built only when a caller has asked for four-input optimality, because
    // building it is minutes where the smaller arities are microseconds.  A
    // caller that never raises the dial must not pay for the possibility.
    static const SynthTable Widest(
        ::neverd::symbolic::detail::limits::kSymBitwiseMaxTabulatedAtoms);
    return Widest;
  }
  // Built once on first use and shared thereafter: the search is cheap but not
  // free, and the simplifier calls into it in a loop.
  static const SynthTable Tables[] = {
      SynthTable(SmallRecipes0), SynthTable(SmallRecipes1),
      SynthTable(SmallRecipes2), SynthTable(SmallRecipes3)};
  return Tables[NumVars];
}

// Every prepared recipe has at most eight distinct nodes. Keep their memo
// inline; the optional four-input search can still grow it when needed.
constexpr unsigned RecipeBuckets = 16;
using RecipeMemo = llvm::SmallDenseMap<uint32_t, SymRef, RecipeBuckets>;

SymRef buildRecipe(SymContext &Ctx, llvm::ArrayRef<Recipe> Table,
                   uint32_t Packed, llvm::ArrayRef<SymRef> Atoms,
                   uint32_t Width, RecipeMemo &Memo,
                   llvm::function_ref<void(unsigned)> Reuse = nullptr) {
  auto It = Memo.find(Packed);
  if (It != Memo.end()) {
    if (Reuse)
      Reuse(Packed);
    return It->second;
  }

  const Recipe &R = Table[Packed];
  SymRef Result;
  switch (R.K) {
  case Recipe::Zero:
    Result = Ctx.mkZero(Width);
    break;
  case Recipe::Ones:
    Result = Ctx.mkOnes(Width);
    break;
  case Recipe::Atom:
    Result = Atoms[R.A];
    break;
  case Recipe::Not:
    Result = Ctx.mkNot(buildRecipe(Ctx, Table, R.A, Atoms, Width, Memo, Reuse));
    break;
  case Recipe::And:
  case Recipe::Or:
  case Recipe::Xor: {
    SymRef L = buildRecipe(Ctx, Table, R.A, Atoms, Width, Memo, Reuse);
    SymRef Rhs = buildRecipe(Ctx, Table, R.B, Atoms, Width, Memo, Reuse);
    Result = R.K == Recipe::And  ? Ctx.mkAnd(L, Rhs)
             : R.K == Recipe::Or ? Ctx.mkOr(L, Rhs)
                                 : Ctx.mkXor(L, Rhs);
    break;
  }
  case Recipe::Unreached:
    llvm_unreachable("every function of this arity is reachable");
  }
  // Stay below the inline table's three-quarter growth threshold
  // across leaves. A miss can always rebuild the same subtree.
  if (!Reuse || (Memo.size() + 1) * 4 < 3 * RecipeBuckets)
    Memo[Packed] = Result;
  return Result;
}

// A fixed split order keeps the same low three inputs in every leaf.
// The terminal table minimizes printed nodes, then operations. Eight leaves
// of at most ten nodes and seven joins of at most six fit under 256 nodes.
constexpr unsigned WordLeaf = 256, WordOp = WordLeaf + 1;

constexpr unsigned ternaryReading(unsigned T) {
  const auto &R = SmallRecipes3[T];
  switch (R.K) {
  case Recipe::Zero:
  case Recipe::Ones:
  case Recipe::Atom:
    return WordLeaf;
  case Recipe::Not:
    return WordOp + ternaryReading(R.A);
  case Recipe::And:
  case Recipe::Or:
  case Recipe::Xor:
    return WordOp + ternaryReading(R.A) + ternaryReading(R.B);
  case Recipe::Unreached:
    break;
  }
  return 0;
}

constexpr auto TernaryReadings = [] {
  std::array<unsigned, std::size(SmallRecipes3)> Cost{};
  for (unsigned I = 0; I != Cost.size(); ++I)
    Cost[I] = ternaryReading(I);
  return Cost;
}();

// The low three inputs are distinct. A signed literal names the
// same input as its positive spelling. Zero denotes a compound recipe.
constexpr int ternaryLiteral(unsigned T) {
  auto R = SmallRecipes3[T];
  if (R.K == Recipe::Atom)
    return int(R.A) + 1;
  if (R.K == Recipe::Not && SmallRecipes3[R.A].K == Recipe::Atom)
    return -1 - int(SmallRecipes3[R.A].A);
  return 0;
}

// Count only builders that do not reach the wide accumulator:
// NOT of a variable, AND/OR of distinct signed literals and
// XOR of two different bare variables (wideLogicPair).
// A nonconstant ternary recipe has no constant child. Each
// nontrivial split introduces a fresh selector; only a constant
// cofactor passed through a parity edge can reintroduce a mask.
static_assert([] {
  for (unsigned T = 1; T < 255; ++T) {
    const auto &R = SmallRecipes3[T];
    if (R.K == Recipe::Atom)
      continue;
    if (!R.A || R.A == 255)
      return false;
    if (R.K != Recipe::Not && (!R.B || R.B == 255))
      return false;
  }
  return true;
}());

struct TerminalPrice {
  uint8_t Interns;
  int8_t Literal;
};
constexpr auto TerminalPrices = [] {
  auto Count = [](auto &Self, unsigned T) -> unsigned {
    const auto &R = SmallRecipes3[T];
    if (R.K == Recipe::Not)
      return Self(Self, R.A) + (SmallRecipes3[R.A].K == Recipe::Atom);
    if (R.K != Recipe::And && R.K != Recipe::Or && R.K != Recipe::Xor)
      return 0;
    const int L = ternaryLiteral(R.A), H = ternaryLiteral(R.B);
    bool Direct =
        L && H && L != H && L != -H && (R.K != Recipe::Xor || (L > 0 && H > 0));
    return Self(Self, R.A) + Self(Self, R.B) + Direct;
  };
  std::array<TerminalPrice, std::size(SmallRecipes3)> Counts{};
  for (unsigned T = 0; T != Counts.size(); ++T)
    Counts[T] = {uint8_t(Count(Count, T)), int8_t(ternaryLiteral(T))};
  return Counts;
}();

// Entries 2*i and 2*i+1 are a column and its complement. Each split
// prices its low, high and difference columns once, in both polarities.
// The largest tree has 1+3+9+27 states; only the winning joins are built.
struct WordPlan {
  enum Form : uint8_t {
    Terminal,
    Pass,
    Parity,
    And,
    AndNot,
    Or,
    OrNot,
    Positive,
    Negative,
    DualPositive,
    DualNegative,
    Rising,
    Falling,
    Shannon
  };
  struct Step {
    unsigned Cost, Work;
    unsigned A, B;
    Form Kind;
    uint8_t Interns;
    int8_t Literal;
    bool NoMask;
  };
  std::array<Step, 80> Steps;

  static unsigned planningWork(unsigned N, bool Direct = false) {
    // The two ternary lookups, or a split with two or three child
    // columns. Reserve all join and implication checks in a full split.
    unsigned Work = 2;
    for (unsigned I = 3; I < N; ++I)
      Work = Direct ? 6 + 2 * Work : 16 + 3 * Work;
    return Work;
  }

  unsigned plan(uint64_t F, unsigned N, unsigned I = 0, bool Direct = false) {
    if (N == 3) {
      for (unsigned S = 0; S != 2; ++S) {
        const unsigned T = (F & 255) ^ (S ? 255 : 0);
        // The column already is the recipe index. No atom packing or
        // dynamic table preparation: visit each node and incoming edge.
        unsigned Cost = TernaryReadings[T];
        Steps[I + S] = {Cost,
                        2 * (Cost / WordLeaf) - 1,
                        T,
                        0,
                        Terminal,
                        TerminalPrices[T].Interns,
                        TerminalPrices[T].Literal,
                        T != 0 && T != 255};
      }
      return 2;
    }
    const unsigned Half = 1u << (N - 1);
    const uint64_t All = (uint64_t{1} << Half) - 1;
    const uint64_t Lo = F & All, Hi = (F >> Half) & All, Diff = Lo ^ Hi;
    const unsigned L = 3 * I + 2, H = L + 2, D = L + 4;
    // A literal cofactor or constant difference needs only one
    // subtree. Pick both signs together without reclassifying the
    // complemented column.
    auto Single = [&](unsigned J, uint64_t T, Form Pos, Form Neg) {
      unsigned Used = 6 + plan(T, N - 1, J, Direct);
      for (unsigned S = 0; S != 2; ++S) {
        auto K = S ? Neg : Pos;
        const auto Extra =
            K == Pass
                ? 0u
                : WordLeaf + ((K == AndNot || K == OrNot) ? 2 : 1) * WordOp;
        const auto &Child = Steps[J + S];
        // An inverted edge also interns the selector's NOT.
        const bool Inverted = K == AndNot || K == OrNot;
        const bool Pair =
            K == Parity ? Child.Literal > 0 : K != Pass && Child.Literal;
        Steps[I + S] = {Child.Cost + Extra,
                        Child.Work + Extra / WordLeaf,
                        J + S,
                        0,
                        K,
                        uint8_t(Child.Interns + Inverted + Pair),
                        int8_t(K == Pass ? Child.Literal : 0),
                        Child.NoMask};
      }
      return Used;
    };
    if (!Diff)
      return Single(L, Lo, Pass, Pass);
    if (Diff == All)
      return Single(L, Lo, Parity, Parity);
    if (!Lo)
      return Single(H, Hi, And, OrNot);
    if (!Hi)
      return Single(L, Lo, AndNot, Or);
    if (Lo == All)
      return Single(H, Hi, OrNot, And);
    if (Hi == All)
      return Single(L, Lo, Or, AndNot);
    unsigned Work = 6 + plan(Lo, N - 1, L, Direct);
    if (!Direct)
      Work += 10 + plan(Hi, N - 1, H, Direct);
    Work += plan(Diff, N - 1, D, Direct);
    const auto Both = Lo & Hi;
    for (unsigned S = 0; S != 2; ++S) {
      const unsigned A = L + S, B = H + S;
      const unsigned Join = WordLeaf + 2 * WordOp;
      Step Best = {Join + Steps[A].Cost + Steps[D].Cost,
                   Join / WordLeaf,
                   A,
                   D,
                   Positive,
                   0,
                   0,
                   false};
      if (!Direct) {
        // F = L ^ (x & D) = H ^ (~x & D). Complementing both XOR
        // arguments exposes the OR duals without negating the result.
        auto Offer = [&](Form K, unsigned Extra, unsigned P, unsigned Q) {
          const unsigned Cost = Extra + Steps[P].Cost + Steps[Q].Cost;
          if (Cost < Best.Cost)
            Best = {Cost, Extra / WordLeaf, P, Q, K, 0, 0, false};
        };
        Offer(Negative, WordLeaf + 3 * WordOp, B, D);
        Offer(DualPositive, WordLeaf + 3 * WordOp, A ^ 1, D + 1);
        Offer(DualNegative, WordLeaf + 2 * WordOp, B ^ 1, D + 1);
        // The two-arm joins use the same children. When one cofactor
        // implies the other a single selector is strictly cheaper.
        // Complementation reverses the direction of implication.
        if (Both == (S ? Hi : Lo))
          Offer(Rising, WordLeaf + 2 * WordOp, A, B);
        else if (Both == (S ? Lo : Hi))
          Offer(Falling, WordLeaf + 3 * WordOp, B, A);
        else
          Offer(Shannon, 2 * WordLeaf + 4 * WordOp, A, B);
      }
      Best.Work += Steps[Best.A].Work + Steps[Best.B].Work;
      // Every join pairs its second child with a fresh literal.
      // Shannon pairs both children. Count the selector NOT once.
      const bool Neg = Best.Kind == Negative || Best.Kind == DualPositive ||
                       Best.Kind == Falling || Best.Kind == Shannon;
      Best.Interns = Steps[Best.A].Interns + Steps[Best.B].Interns +
                     bool(Steps[Best.B].Literal) + Neg +
                     (Best.Kind == Shannon && Steps[Best.A].Literal);
      Best.NoMask = Steps[Best.A].NoMask && Steps[Best.B].NoMask;
      Steps[I + S] = Best;
    }
    return Work;
  }

  SymRef build(SymContext &Ctx, llvm::ArrayRef<SymRef> Atoms, uint32_t Width,
               unsigned I, RecipeMemo &Memo,
               llvm::function_ref<void(unsigned)> Reuse) const {
    const Step &P = Steps[I];
    if (P.Kind == Terminal) {
      if (!Reuse)
        Memo.clear();
      return buildRecipe(Ctx, SmallRecipes3, P.A, Atoms, Width, Memo, Reuse);
    }
    const SymRef X = Atoms.back();
    Atoms = Atoms.drop_back();
    const SymRef A = build(Ctx, Atoms, Width, P.A, Memo, Reuse);
    auto B = [&] { return build(Ctx, Atoms, Width, P.B, Memo, Reuse); };
    switch (P.Kind) {
    case Pass:
      return A;
    case Parity:
      return Ctx.mkXor(A, X);
    case And:
      return Ctx.mkAnd(X, A);
    case AndNot:
      return Ctx.mkAnd(Ctx.mkNot(X), A);
    case Or:
      return Ctx.mkOr(X, A);
    case OrNot:
      return Ctx.mkOr(Ctx.mkNot(X), A);
    case Positive:
      return Ctx.mkXor(A, Ctx.mkAnd(X, B()));
    case Negative:
      return Ctx.mkXor(A, Ctx.mkAnd(Ctx.mkNot(X), B()));
    case DualPositive:
      return Ctx.mkXor(A, Ctx.mkOr(Ctx.mkNot(X), B()));
    case DualNegative:
      return Ctx.mkXor(A, Ctx.mkOr(X, B()));
    case Rising:
      return Ctx.mkOr(A, Ctx.mkAnd(X, B()));
    case Falling:
      return Ctx.mkOr(A, Ctx.mkAnd(Ctx.mkNot(X), B()));
    case Shannon: {
      const auto Left = Ctx.mkAnd(Ctx.mkNot(X), A);
      return Ctx.mkOr(Left, Ctx.mkAnd(X, B()));
    }
    case Terminal:
      llvm_unreachable("terminal already built");
    }
    llvm_unreachable("unknown decomposition");
  }
};

// The same Boolean function governs every bit position. A shifted or
// resized word is an independent whole input: no commuting through the
// shift, truncation or extension is needed. WordColumns covers every
// joint assignment even when real inputs happen to be correlated.
// Limit the number of distinct gates including those active in recursion.
using WordMemo =
    llvm::SmallDenseMap<uint32_t, uint64_t,
                        2 * detail::limits::kMaxBooleanBoundaryNodes>;
using WordAtoms = llvm::SmallVector<SymRef, WordColumns.size()>;

struct XorPrefix {
  SymRef Root;
  uint64_t Bits = 0;
};

std::optional<uint64_t> readWord(const SymContext &Ctx, SymRef Root,
                                 WordAtoms &Atoms, unsigned Limit,
                                 detail::WorkBudget &Budget, WordMemo &Seen,
                                 XorPrefix *LastXor = nullptr) {
  size_t Slots = detail::limits::kMaxBooleanBoundaryNodes - Seen.size();
  auto Visit = [&](auto &Self, SymRef V) -> std::optional<uint64_t> {
    if (auto It = Seen.find(V.index()); It != Seen.end())
      return It->second;
    auto Terms = Ctx.operands(V);
    const auto Op = Ctx.op(V);
    uint64_t F = 0;
    // Canonical XOR chains may differ only by a suffix. Compare the
    // contiguous reference arrays in blocks instead of looking up each
    // shared child. Removing a suffix uses the same XOR as adding one.
    constexpr size_t Block = detail::limits::kSynthesisMaskBlockLimbs *
                             sizeof(uint64_t) / sizeof(SymRef);
    if (LastXor && Op == SymOp::Xor && Terms.size() > Block && LastXor->Root) {
      auto Long = Terms, Short = Ctx.operands(LastXor->Root);
      if (Long.size() < Short.size())
        std::swap(Long, Short);
      const auto Check = 2 * llvm::divideCeil(Short.size(), Block);
      const auto Tail = Long.size() - Short.size();
      if (Tail && Check + Tail < Terms.size() &&
          Long.front() == Short.front() &&
          Long[Short.size() - 1] == Short.back() && Budget.canConsume(Check)) {
        Budget.consume(Check);
        if (std::memcmp(Long.data(), Short.data(),
                        Short.size() * sizeof(SymRef)) == 0) {
          F = LastXor->Bits;
          Terms = Long.drop_front(Short.size());
        }
      }
    }
    const size_t Work = size_t(1) + Terms.size();
    if (!Slots || !Budget.canConsume(Work))
      return std::nullopt;
    --Slots;
    Budget.consume(Work);
    if (Ctx.width(V) != Ctx.width(Root))
      return std::nullopt;
    if (Op == SymOp::Var || Op == SymOp::AShr || Op == SymOp::LShr ||
        Op == SymOp::Shl || Op == SymOp::Extract || Op == SymOp::SExt ||
        Op == SymOp::ZExt) {
      const size_t I = std::find(Atoms.begin(), Atoms.end(), V) - Atoms.begin();
      if (I == Atoms.size()) {
        if (I == Limit)
          return std::nullopt;
        Atoms.push_back(V);
      }
      F = WordColumns[I];
    } else {
      if (Op != SymOp::And && Op != SymOp::Or && Op != SymOp::Xor &&
          Op != SymOp::Not)
        return std::nullopt;
      if (Op == SymOp::And)
        F = ~uint64_t{0};
      for (auto Operand : Terms) {
        auto T = Self(Self, Operand);
        if (!T)
          return std::nullopt;
        if (Op == SymOp::And)
          F &= *T;
        else if (Op == SymOp::Or)
          F |= *T;
        else if (Op == SymOp::Xor)
          F ^= *T;
        else
          F = ~*T;
      }
    }
    Seen[V.index()] = F;
    if (LastXor && Op == SymOp::Xor && Ctx.numOperands(V) > Block)
      *LastXor = {V, F};
    return F;
  };
  return Visit(Visit, Root);
}

bool chargeWordScore(const SymContext &Ctx, detail::WorkBudget &Work) {
  // Reading the new score extends the complete uncached prefix.
  const size_t First = Ctx.numCachedReadabilityNodes();
  if (!Work.canConsume(2 + Ctx.numNodes() - First))
    return false;
  Work.consume(2 + Ctx.numNodes() - First);
  for (size_t I = First; I < Ctx.numNodes(); ++I) {
    const auto N = Ctx.numOperands(SymRef(I));
    if (!Work.canConsume(N))
      return false;
    Work.consume(N);
  }
  return true;
}

// With little work left a complete truth table can cost more than
// the root. Group literal products P and P&q around a pivot q.
// The two sets are disjoint and XOR(P ^ P&q) = XOR(P) & ~q.
// Recheck the gate for a single split or the entire joined word
// when splitting further, using the original products as leaves.
SymRef pairWordProducts(SymContext &Ctx, SymRef E, unsigned Max,
                        detail::WorkBudget &Work, unsigned *Inputs,
                        bool AllowPrefix = false) {
  const bool Invert = Ctx.op(E) == SymOp::Not;
  const auto Root = Invert ? Ctx.operand(E, 0) : E;
  const size_t N = Ctx.numOperands(Root);
  const size_t Blocks =
      llvm::divideCeil(llvm::APInt::getNumWords(Ctx.width(E)),
                       detail::limits::kSynthesisMaskBlockLimbs);
  constexpr size_t Keys = size_t(1) << WordColumns.size();
  // There is at most one product per non-empty support.
  const auto Scan = 2 * N + 3 * Max + 5 * Blocks + 2;
  const auto Local = Scan - 5 * (Blocks - 1);
  if (Ctx.op(Root) != SymOp::Xor || N < 2 || N >= Keys ||
      !Work.canConsume(AllowPrefix ? Local : Scan))
    return E;
  bool Prefix = !Work.canConsume(Scan) ||
                detail::readingCost(Ctx, E) / 2 > Work.available() - Scan;
  if (Prefix && !AllowPrefix)
    return E;
  constexpr size_t CheckSplit = 2 * (3 + 4 + 1);
  // When the whole cone cannot fit, prove just one gate over a
  // prefix. Hold room for selecting its axis, copying and scoring
  // the entire root, and checking the new gate. These are estimates;
  // builders and both actual checks below still pay their own costs.
  // A flattened AND or an absorbed XOR can reopen one negative
  // literal per input: include the NOT and its incoming edge.
  const size_t Unit = Prefix ? 1 : Blocks;
  const size_t Held = AllowPrefix ? 2 * N + Max + (4 + Invert) * Unit +
                                        CheckSplit + 2 * (Invert + Max)
                                  : 0;
  WordAtoms Atoms;
  WordMemo Memo;
  uint64_t Present = 0;
  std::array<SymRef, Keys> Terms;
  unsigned Positive = 0, Negative = 0;
  uint64_t Original = 0;
  SymRef Opaque;
  unsigned SignedKey = 0, Degrees = 0, Inversions = 0;
  size_t SignsWork = 0;
  bool Flip = false;
  std::array<uint64_t, Keys> Columns;
  size_t Read = 0;
  for (; Read < N; ++Read) {
    auto Term = Ctx.operand(Root, Read);
    auto Factors = Ctx.op(Term) == SymOp::And ? Ctx.operands(Term)
                                              : llvm::ArrayRef<SymRef>(Term);
    const auto Cost = 1 + Ctx.numOperands(Term);
    if (Factors.size() > Max)
      return E;
    // A saturated binding set can still leave room for more
    // terms than for the final readback. Protect that readback
    // even when the initial tree estimate was optimistic.
    // With no adjacent degrees there is no axis to search yet.
    // For a single saved NOT, try one more product instead. The
    // resulting group still has to pass the reserve check below.
    const bool Look =
        Prefix && Inversions == 2 && !Flip && !(Degrees & (Degrees >> 1));
    const auto Axis = Look ? 0u : Max;
    // The pivot and its NOT are already included in CheckSplit.
    // Before finding a signed alternative we can spend that NOT
    // and its edge on the scan, rather than reserve them twice.
    const auto Hold = Prefix && !SignsWork ? Held - 2 : Held;
    const auto Reserve =
        (Prefix || Atoms.size() == Max)
            ? std::max(Hold, SignsWork ? SignsWork + Axis + 1 : size_t(0))
            : 0;
    if (!Work.canConsume(Cost + Reserve)) {
      if (!AllowPrefix)
        return E;
      Prefix = true;
      Work.consume(); // The last arity probe did not open its operands.
      break;
    }
    Work.consume(Cost);
    // X ^ (X & M) can become X & ~M before this scan.
    // Keep one such binary product outside the group. Its
    // factors are paid for but the hidden mask stays opaque.
    // A short list of terms still admits local normalization.
    if (AllowPrefix && N > Max && !Opaque && Factors.size() == 2 &&
        llvm::any_of(Factors, [&](auto T) {
          return Ctx.op(T) == SymOp::Not &&
                 Ctx.op(Ctx.operand(T, 0)) == SymOp::And;
        })) {
      Opaque = Term;
      Prefix = true;
      continue;
    }
    unsigned Key = 0, Signs = 0;
    uint64_t Column = ~uint64_t{0};
    for (auto T : Factors) {
      const bool Neg = Ctx.op(T) == SymOp::Not;
      auto U = Neg ? Ctx.operand(T, 0) : T;
      if (!Ctx.isVar(U))
        return E;
      size_t J = llvm::find(Atoms, U) - Atoms.begin();
      if (J == Atoms.size()) {
        if (J == Max)
          return E;
        Atoms.push_back(U);
        // The scan has already paid for this immutable variable
        // and its literal. Read back only new nodes of the gate.
        if (Prefix)
          Memo.try_emplace(U.index(), WordColumns[J]);
      }
      if (Prefix && Neg && !(Negative & (1u << J)))
        Memo.try_emplace(T.index(), ~WordColumns[J]);
      (Neg ? Negative : Positive) |= 1u << J;
      Signs += Neg;
      Key |= 1u << J;
      Column &= Neg ? ~WordColumns[J] : WordColumns[J];
    }
    if (Present & (uint64_t{1} << Key))
      return E;
    Present |= uint64_t{1} << Key;
    Terms[Key] = Term;
    Original ^= Column;
    Columns[Key] = Column;
    Degrees |= 1u << Factors.size();
    if (AllowPrefix && Signs >= 2) {
      // Prefer a short product. With an outer complement a wholly
      // negative product can put that complement on the inputs.
      const bool All = Invert && Signs == Factors.size();
      // Allow for the general case: up to four visits per input
      // (emission, edges and variables of the proof, scoring), the
      // entire XOR twice, and the OR, NOT, AND and XOR builders.
      const auto Price =
          2 * N + 4 * Factors.size() + 13 + 2 * Invert + (4 + Invert) * Unit;
      if (!SignedKey || (All && !Flip) || (All == Flip && Price < SignsWork)) {
        SignedKey = Key;
        SignsWork = Price;
        Flip = All;
        Inversions = Signs;
      }
    }
  }
  // P and P&q have consecutive degrees. Without such a pair,
  // do not pay for axis selection. If a single saved NOT would
  // use up the reserve, keep the ordinary per-term simplifier.
  // The final arity probe, if any, was already charged above.
  const bool NoPair = Prefix && !(Degrees & (Degrees >> 1));
  if (NoPair && Inversions == 2 && !Flip &&
      !Work.canConsume(SignsWork + Atoms.size()))
    return E;
  if (!NoPair) {
    if (!Work.canConsume(Atoms.size()))
      return E;
    Work.consume(Atoms.size());
  }
  // Supports only nominate a group. A previous rewrite may
  // have flipped just one literal: check each eligible pair in that
  // case, and keep looking if the first pivot has no legal join.
  struct Selection {
    unsigned Axis;
    uint64_t Pairs;
    bool Negative;
  };
  auto Select = [&](uint64_t Mask, size_t Hold, unsigned Axes) {
    // A support with just one literal is encoded at a power-of-two
    // position. Larger supports cost at least one extra AND.
    constexpr auto Singletons = [] {
      uint64_t Bits = 0;
      for (size_t I = 1; I < Keys; I *= 2)
        Bits |= uint64_t{1} << I;
      return Bits;
    }();
    const bool Wide = Inputs && !Hold && !(Positive & Negative) &&
                      Blocks >= Atoms.size() && Work.canConsume(2 * Scan);
    unsigned Best = 0;
    unsigned Pivot = 0;
    uint64_t Pairs = 0;
    bool Negated = false;
    for (; Axes; Axes &= Axes - 1) {
      const unsigned J = std::countr_zero(Axes);
      const auto Bit = WordColumns[J];
      uint64_t Match = Mask & ((Mask & Bit) >> (1u << J));
      bool Negate = Negative & (1u << J);
      if (Wide) {
        const unsigned Count = std::popcount(Match);
        if (!Count || Count < Best)
          continue;
        if (Count == Best) {
          if (Negate != Negated)
            continue;
          // Rename J to Pivot in the old bases. Each side now omits J,
          // so common products have exactly the same reading cost.
          const auto Step = 1u << Pivot;
          const auto Old =
              (Pairs & ~Bit) | (((Pairs & Bit) >> (1u << J)) << Step);
          const auto Added = Match & ~Old;
          if (Added & Singletons)
            continue;
          auto Released = Old & ~Match;
          if (Old & ~Singletons) {
            // Only promote a shared compound subgroup P -> P & Pivot,
            // not an isolated product at the expense of a later split.
            const auto Group = Released & ~Singletons;
            if (!Group || std::has_single_bit(Group) ||
                (Added & ~WordColumns[Pivot]))
              continue;
            Released &= ~(Added >> Step);
          }
          // At least one literal must actually give way to an unrelated
          // product. Equal pair counts make this a strict local saving.
          if (!Released || (Released & ~Singletons))
            continue;
        }
        Best = Count;
      } else if (std::popcount(Match) <= std::popcount(Pairs)) {
        // X ^ (X & ~Y) removes a NOT as well as the duplicate X.
        if (!Prefix || (Positive & Negative) || !Negate || Negated ||
            !std::has_single_bit(Match) || !std::has_single_bit(Pairs))
          continue;
      }
      if (Positive & Negative) {
        if (!Work.canConsume(Hold + std::popcount(Match)))
          break;
        Work.consume(std::popcount(Match));
        uint64_t Pos = 0, Neg = 0;
        for (auto Bits = Match; Bits; Bits &= Bits - 1) {
          unsigned P = std::countr_zero(Bits);
          auto Joined = Columns[P | (1u << J)];
          if ((Columns[P] & Bit) == Joined)
            Pos |= uint64_t{1} << P;
          if ((Columns[P] & ~Bit) == Joined)
            Neg |= uint64_t{1} << P;
        }
        Negate = std::popcount(Neg) >= std::popcount(Pos);
        Match = Negate ? Neg : Pos;
        if (std::popcount(Match) <= std::popcount(Pairs))
          continue;
      }
      Pairs = Match;
      Pivot = J;
      Negated = Negate;
    }
    return Selection{Pivot, Pairs, Negated};
  };
  const unsigned Axes = NoPair ? 0 : (1u << Atoms.size()) - 1;
  auto [Pivot, Pairs, Negated] = Select(Present, Prefix ? SignsWork : 0, Axes);
  if (Prefix && std::popcount(Pairs) == 2) {
    // X XOR (X & M) can cause a mask to be rebuilt and flattened
    // again during the readback. Only group the compound base here.
    const unsigned Base = std::countr_zero(Pairs);
    const auto Other = Pairs & (Pairs - 1);
    if (std::has_single_bit(Base) && (std::countr_zero(Other) & Base))
      Pairs = Other;
  }
  // Keep unexamined terms opaque. A newly built gate can
  // cancel one other operand of the canonical XOR. Do not let
  // that expose a binary XOR that can reopen an entire mask.
  const bool Small = N <= 4 || N <= 2 * size_t(std::popcount(Pairs)) + 3;
  if ((Opaque || Read != N) && Small)
    return E;
  // Literal products cannot introduce a constant. With at least
  // three surviving operands neither cancellation nor the XOR of
  // a value with its masked copy can expose a hidden wide mask.
  const bool Maskless = Prefix && !Small;
  const auto BuildBlocks = Maskless ? 1 : Blocks;
  auto CanCopy = [&](SymRef V) {
    // A root consisting only of zero extensions, for example,
    // can be flattened at another width after cancellation.
    return Ctx.isVar(V) ||
           (Ctx.op(V) == SymOp::Not && Ctx.isVar(Ctx.operand(V, 0))) ||
           (Ctx.op(V) == SymOp::And && Ctx.numOperands(V) <= Max);
  };
  // A prefix without matching supports may still have a product
  // with multiple inverted inputs. Share their NOT using De Morgan
  // and check the new gate against the measured column.
  if (Prefix && SignedKey &&
      (!Pairs || (Flip && std::has_single_bit(Pairs) &&
                  std::has_single_bit(unsigned(std::countr_zero(Pairs)))))) {
    const auto T = Terms[SignedKey];
    const size_t F = Ctx.numOperands(T);
    // Two distinct variables go straight to a canonical OR.
    // Its complement needs no mask. A wholly negative product
    // has no positive factors to join, so omit that AND as well.
    const auto Emit = N + F + (Inversions == 2 ? 1 : BuildBlocks) + !Flip +
                      (1 + (F != Inversions) + (Invert && !Flip)) * BuildBlocks;
    if (!Work.canConsume(Emit + N + 2))
      return E;
    Work.consume(Emit);
    std::array<SymRef, Keys> Rebuilt;
    unsigned Pos = 0, Neg = 0;
    for (auto V : Ctx.operands(T)) {
      if (Ctx.op(V) == SymOp::Not)
        Rebuilt[Keys - 1 - Neg++] = Ctx.operand(V, 0);
      else
        Rebuilt[Pos++] = V;
    }
    auto X = Ctx.mkOr(llvm::ArrayRef(Rebuilt).take_back(Neg));
    auto Gate = X;
    if (!Flip) {
      Rebuilt[Pos++] = Ctx.mkNot(X);
      Gate = Pos == 1 ? Rebuilt.front()
                      : Ctx.mkAnd(llvm::ArrayRef(Rebuilt).take_front(Pos));
    }
    auto Expected = Flip ? ~Columns[SignedKey] : Columns[SignedKey];
    if (readWord(Ctx, Gate, Atoms, Atoms.size(), Work, Memo) != Expected)
      return E;
    size_t Count = 0;
    for (auto V : Ctx.operands(Root)) {
      if (Count >= Read && !CanCopy(V))
        return E;
      Rebuilt[Count++] = V == T ? Gate : V;
    }
    auto Out = Ctx.mkXor(llvm::ArrayRef(Rebuilt).take_front(Count));
    if (Invert && !Flip)
      Out = Ctx.mkNot(Out);
    if (!chargeWordScore(Ctx, Work) ||
        detail::readingScore(Ctx, Out) >= detail::readingScore(Ctx, E))
      return E;
    *Inputs = Atoms.size();
    return Out;
  }
  if (!Pairs)
    return E;
  const size_t K = std::popcount(Pairs);
  const auto Untouched = Present & ~(Pairs | (Pairs << (1u << Pivot)));
  const size_t Emit = N - K +
                      BuildBlocks * (1 + Invert + !Negated + (K > 1) +
                                     (Untouched || Opaque || Read != N));
  if (!Work.canConsume(Emit + N + 2))
    return E;

  std::array<SymRef, Keys> Args;
  static_assert(sizeof(Terms) + sizeof(Columns) + sizeof(Args) <=
                sizeof(WordPlan) + sizeof(RecipeMemo));
  static_assert(Keys <= 64);
  // A binary XOR may expose A ^ (A & M). The builder then masks
  // A again and can also materialize M from several literal factors.
  // Account for those full-width operations on either side of the gate.
  auto Join = [&](llvm::ArrayRef<SymRef> Parts) -> SymRef {
    if (Parts.size() == 2) {
      for (unsigned I = 0; I < 2; ++I) {
        auto P = Parts[I];
        if (Ctx.op(P) != SymOp::And ||
            !llvm::is_contained(Ctx.operands(P), Parts[1 - I]))
          continue;
        const size_t Extra = (1 + size_t(Ctx.numOperands(P) > 2)) * BuildBlocks;
        if (!Work.canConsume(Extra))
          return {};
        Work.consume(Extra);
        break;
      }
    }
    return Ctx.mkXor(Parts);
  };
  // A second pass is useful only when the caller wants the
  // whole word. Estimate one proof and one score over the
  // remaining terms, both polarities, and each new split
  // (XOR, AND, NOT, their four edges and the pivot). Charge
  // actual visits and full-width builders separately.
  const size_t Check = 2 * (N - K + 2 * Atoms.size());
  auto CanSplit = [&](size_t Hold) {
    return Work.canConsume(Hold + Atoms.size() + CheckSplit + 2 + Blocks);
  };
  // Keep the first proved gate even if a nested split cannot
  // pay for its reconstruction, output proof or final score.
  auto Build = [&](SymRef Incumbent) -> SymRef {
    const bool Refine = Incumbent != E;
    Work.consume(Emit);
    size_t Count = 0;
    bool Nested = false;
    size_t Reserve = Check;
    // Each recursive call receives at most half as many terms.
    // A group appends one gate instead of its paired products.
    auto Append = [&](auto &Self, uint64_t Mask, unsigned Remaining) -> bool {
      while (Refine && Mask && !std::has_single_bit(Mask) &&
             CanSplit(Reserve)) {
        // Keep the avoided axes for deciding whether another split can fit.
        // Finish checking the selected groups before spending these savings.
        Reserve += Atoms.size() - std::popcount(Remaining);
        Work.consume(std::popcount(Remaining));
        auto [Axis, Best, Inverted] =
            Select(Mask, Reserve + CheckSplit, Remaining);
        if (!Best)
          break;
        const auto Price =
            2 + Blocks * (1 + !Inverted + !std::has_single_bit(Best));
        if (!Work.canConsume(Reserve + Price + CheckSplit))
          break;
        Work.consume(Price);
        Reserve += CheckSplit;
        Nested = true;
        const auto Begin = Count;
        if (!Self(Self, Best, Remaining & ~(1u << Axis)))
          return false;
        auto X = Count == Begin + 1
                     ? Args[Begin]
                     : Join(llvm::ArrayRef(Args).slice(Begin, Count - Begin));
        if (!X)
          return false;
        auto Gate = Atoms[Axis];
        Count = Begin;
        Args[Count++] = Ctx.mkAnd(X, Inverted ? Gate : Ctx.mkNot(Gate));
        Mask &= ~(Best | (Best << (1u << Axis)));
        // Every pair on this axis has gone unless incompatible
        // literal polarities forced Select to retain a subgroup.
        if (!(Positive & Negative))
          Remaining &= ~(1u << Axis);
      }
      for (; Mask; Mask &= Mask - 1) {
        unsigned P = std::countr_zero(Mask);
        // Known columns are leaves. The second pass uses the same
        // binding order, but can encounter a previously untouched term.
        if (Memo.size() < detail::limits::kMaxBooleanBoundaryNodes)
          Memo.try_emplace(Terms[P].index(), Columns[P]);
        Args[Count++] = Terms[P];
      }
      return true;
    };
    // The support bases never include the pivot itself.
    const auto Inner = Axes & ~(1u << Pivot);
    if (!Append(Append, Pairs, Inner))
      return Incumbent;
    auto Q = Atoms[Pivot];
    auto X = Count > 1 ? Join(llvm::ArrayRef(Args).take_front(Count)) : Args[0];
    if (!X)
      return Incumbent;
    auto Gate = Ctx.mkAnd(X, Negated ? Q : Ctx.mkNot(Q));
    Count = 1;
    Args[0] = Gate;
    if (Refine) {
      if (!Append(Append, Untouched, (Positive & Negative) ? Axes : Inner) ||
          !Nested)
        return Incumbent;
    } else {
      // A single split copies the untouched terms unchanged.
      // Only its gate needs a column proof. After regrouping, prove
      // the entire word against the original assignment vector.
      auto Expected = Original;
      for (auto T = Untouched; T; T &= T - 1) {
        unsigned P = std::countr_zero(T);
        Args[Count++] = Terms[P];
        Expected ^= Columns[P];
      }
      if (readWord(Ctx, Gate, Atoms, Atoms.size(), Work, Memo) != Expected)
        return Incumbent;
      if (Opaque)
        Args[Count++] = Opaque;
      // Original contains only the scanned terms. Copy every other
      // operand unchanged, using a fresh view after interning the gate.
      if (Read != N)
        for (auto V : Ctx.operands(Root).drop_front(Read)) {
          if (!CanCopy(V))
            return Incumbent;
          Args[Count++] = V;
        }
    }
    auto Out = Count > 1 ? Join(llvm::ArrayRef(Args).take_front(Count)) : Gate;
    if (!Out || (Refine && readWord(Ctx, Out, Atoms, Atoms.size(), Work,
                                    Memo) != Original))
      return Incumbent;
    if (Invert)
      Out = Ctx.mkNot(Out);
    if (!chargeWordScore(Ctx, Work) ||
        detail::readingScore(Ctx, Out) >= detail::readingScore(Ctx, Incumbent))
      return Incumbent;
    return Out;
  };
  auto Result = Build(E);
  if (Result == E || !Inputs)
    return Result;
  *Inputs = Atoms.size();
  if (Prefix || (K < 2 && std::popcount(Untouched) < 2) ||
      !CanSplit(Emit + Check))
    return Result;
  return Build(Result);
}

/// Independent free inputs need one leaf each and binary joins connecting
/// them. Repeated or compound inputs may be related and collapse after
/// substitution, so only a literal's cost is a sound bound in that case.
/// The separate table-work gate still runs before this inexpensive check.
size_t minimumRecipeCost(const SymContext &Ctx, llvm::ArrayRef<SymRef> Atoms) {
  if (Atoms.empty())
    return 1;
  for (size_t I = 0; I < Atoms.size(); ++I) {
    if (!Ctx.isVar(Atoms[I]))
      return 1;
    for (size_t J = 0; J < I; ++J)
      if (Atoms[I] == Atoms[J])
        return 1;
  }
  return saturatingAdd(Atoms.size(), Atoms.size() - 1);
}

//===----------------------------------------------------------------------===//
// What the atoms themselves cost
//===----------------------------------------------------------------------===//

/// The reading cost of each atom, and of its complement.
///
/// Synthesis is offered atoms that are whole expressions as often as it is
/// offered variables — a placeholder standing for a division, say — so costing
/// a candidate form by counting its literals would rank two forms by which one
/// mentions the cheap-looking atom.  Asking the context is exact and cached.
struct AtomCosts {
  llvm::SmallVector<size_t, 8> Plain;
  llvm::SmallVector<size_t, 8> Complemented;

  AtomCosts(const SymContext &Ctx, llvm::ArrayRef<SymRef> Atoms) {
    for (SymRef A : Atoms) {
      const size_t Cost = Ctx.readabilityCost(A);
      Plain.push_back(Cost);
      // These complements fold during construction without building a
      // candidate: double complement, literal complement, and != spelling.
      if (Ctx.op(A) == SymOp::Not)
        Complemented.push_back(Ctx.readabilityCost(Ctx.operand(A, 0)));
      else if (Ctx.isConst(A) || Ctx.op(A) == SymOp::Eq)
        Complemented.push_back(Cost);
      else
        Complemented.push_back(saturatingAdd(Cost, 1));
    }
  }
};

/// A flattened infix operator still prints one binary join between each
/// adjacent pair. A single part needs no join.
size_t joinCost(llvm::ArrayRef<size_t> Parts) {
  size_t Total = 0;
  for (size_t Part : Parts)
    Total = saturatingAdd(Total, Part);
  return Parts.empty() ? Total : saturatingAdd(Total, Parts.size() - 1);
}

//===----------------------------------------------------------------------===//
// Prime implicant cover
//===----------------------------------------------------------------------===//

/// A product term: \c Care says which inputs the term constrains, \c Value
/// says what it constrains them to.  Uncared positions of \c Value are zero,
/// which is what lets two implicants be compared for equality directly.
struct Implicant {
  uint32_t Value = 0;
  uint32_t Care = 0;
};

/// The minterms an implicant covers.
TruthTable coverage(Implicant P, unsigned NumVars) {
  TruthTable Covered = TruthTable::zero(NumVars);
  const auto Free = static_cast<uint32_t>(Covered.entries() - 1) & ~P.Care;
  // Only the uncared inputs vary. Visit the exact covered subcube instead
  // of scanning every assignment and rejecting the constrained ones.
  uint32_t Subset = Free;
  for (;;) {
    Covered.set(P.Value | Subset);
    if (!Subset)
      break;
    Subset = (Subset - 1) & Free;
  }
  return Covered;
}

/// Merge product terms that differ in exactly one constrained input, dropping
/// that input from the pair, until nothing can grow any further.  Whatever
/// survives a round un-merged is prime.
///
/// Deduplication uses exact membership tables rather than scanning what has
/// already been grown. The scan made a round cubic in the number of terms,
/// which is only invisible while the arity keeps that number in the dozens.
LLVM_ATTRIBUTE_NOINLINE
llvm::SmallVector<Implicant, 16> primeImplicants(const TruthTable &Table,
                                                 unsigned NumVars, size_t &Work,
                                                 size_t Budget) {
  const auto Full = static_cast<uint32_t>((size_t(1) << NumVars) - 1);
  if (Table.entries() <= std::numeric_limits<uint64_t>::digits) {
    const auto Missing =
        ~Table.packed() & (~uint64_t(0) >> (64 - Table.entries()));
    if (std::has_single_bit(Missing)) {
      // Excluding one corner leaves precisely one essential literal per
      // input. A round with C cared inputs contains choose(N,C)*(2^C-1)
      // cubes. Preserve every old round's admission before emitting those
      // primes directly; even a short allowance keeps its original answer.
      size_t Masks = 1;
      for (unsigned Care = NumVars; Care; --Care) {
        const size_t Count = Masks * ((size_t(1) << Care) - 1);
        Work = saturatingAdd(Work, saturatingMul(Count, Count));
        if (Work > Budget)
          return {};
        Masks = Masks * Care / (NumVars - Care + 1);
      }
      const auto Corner = uint32_t(std::countr_zero(Missing));
      llvm::SmallVector<Implicant, 16> Primes;
      // The ordinary frontier discovers zero-valued cubes by descending
      // remaining care bit, then positive literals in ascending value order.
      for (unsigned J = NumVars; J-- > 0;)
        if (Corner & (1u << J))
          Primes.push_back({0, 1u << J});
      for (unsigned J = 0; J < NumVars; ++J)
        if (!(Corner & (1u << J)))
          Primes.push_back({1u << J, 1u << J});
      return Primes;
    }
  }
  llvm::SmallVector<Implicant, 16> Frontiers[2];
  for (size_t K = 0, E = Table.entries(); K < E; ++K)
    if (Table.at(K))
      Frontiers[0].push_back(Implicant{static_cast<uint32_t>(K), Full});

  llvm::SmallVector<Implicant, 16> Primes;
  // Reuse each round's scratch storage. The current and next frontiers stay
  // distinct and alternate without copying their inline elements. Clearing
  // the lookup tables preserves discovery order.
  llvm::SmallVector<char, 16> Merged;
  constexpr unsigned DirectAtoms =
      detail::limits::kSymBitwiseDirectImplicantAtoms;
  constexpr size_t DirectWords = (size_t(1) << (2 * DirectAtoms)) / 64;
  const size_t SeenWords =
      NumVars <= DirectAtoms ? ((size_t(1) << (2 * NumVars)) + 63) / 64 : 0;
  std::array<uint64_t, DirectWords> DirectSeen;
  std::optional<llvm::SmallDenseSet<uint64_t, 64>> Seen;
  if (!SeenWords)
    Seen.emplace();
  std::optional<llvm::SmallDenseMap<uint64_t, size_t, 64>> IndexedPositions;
  unsigned Active = 0;
  while (!Frontiers[Active].empty()) {
    auto &Current = Frontiers[Active];
    auto &Next = Frontiers[Active ^ 1];
    Work = saturatingAdd(Work, saturatingMul(Current.size(), Current.size()));
    if (Work > Budget)
      return {};

    // Small cover rounds stay inline; larger tables retain ordinary growth.
    // Both membership representations retain the complete care/value pair.
    Merged.assign(Current.size(), 0);
    Next.clear();
    if (SeenWords)
      std::fill_n(DirectSeen.begin(), SeenWords, uint64_t(0));
    else
      Seen->clear();
    auto grow = [&](Implicant P, uint32_t Diff) {
      Implicant Grown{P.Value & ~Diff, P.Care & ~Diff};
      bool New;
      if (SeenWords) {
        // Both fields fit in NumVars bits. This is an exact membership bit,
        // with the same first-discovery order as the general hash set.
        const auto Key = (Grown.Care << NumVars) | Grown.Value;
        auto &Word = DirectSeen[Key / 64];
        const uint64_t Bit = uint64_t(1) << (Key % 64);
        New = !(Word & Bit);
        Word |= Bit;
      } else {
        New = Seen->insert((uint64_t(Grown.Care) << 32) | Grown.Value).second;
      }
      if (New)
        Next.push_back(Grown);
    };
    // Every round removes exactly one cared bit. When indexing each term and
    // looking up its possible one-bit neighbors needs fewer probes than the
    // complete pair scan, visit only those exact neighbors. The original
    // quadratic work admission stays in force.
    const auto CareBits = std::popcount(Current.front().Care);
    const bool IndexNeighbors = Current.size() - 1 > 2 * size_t(CareBits + 1);
    if (IndexNeighbors && SeenWords) {
      // Current terms have one more cared bit than every grown term. Their
      // complete care/value keys therefore occupy disjoint bits in the same
      // table: exact neighbor membership and next-round deduplication can
      // share it without another index, allocation or clearing pass.
      for (Implicant P : Current) {
        const auto Key = (P.Care << NumVars) | P.Value;
        DirectSeen[Key / 64] |= uint64_t(1) << (Key % 64);
      }
      // Values stay ascending between rounds. Ascending zero-to-one bits
      // visit later neighbors in the original (I, J) discovery order,
      // retaining every greedy cover tie without sorting neighbor indices.
      for (size_t I = 0; I < Current.size(); ++I) {
        const auto P = Current[I];
        const auto Key = (P.Care << NumVars) | P.Value;
        for (uint32_t Rest = P.Care; Rest; Rest &= Rest - 1) {
          const uint32_t Bit = Rest & -Rest;
          const auto Neighbor = Key ^ Bit;
          if (!(DirectSeen[Neighbor / 64] & (uint64_t(1) << (Neighbor % 64))))
            continue;
          // Each endpoint independently finds the other, including a term
          // with only earlier neighbors. Emit only from the smaller value.
          Merged[I] = 1;
          if (!(P.Value & Bit))
            grow(P, Bit);
        }
      }
    } else if (IndexNeighbors) {
      auto key = [](uint32_t Value, uint32_t Care) {
        return (uint64_t(Care) << 32) | Value;
      };
      if (!IndexedPositions)
        IndexedPositions.emplace();
      else
        IndexedPositions->clear();
      auto &Positions = *IndexedPositions;
      Positions.reserve(Current.size());
      for (size_t I = 0; I < Current.size(); ++I)
        Positions.try_emplace(key(Current[I].Value, Current[I].Care), I);
      llvm::SmallVector<size_t, 8> Neighbors;
      for (size_t I = 0; I < Current.size(); ++I) {
        Neighbors.clear();
        // Terms stay ordered by value: the initial minterms are ascending,
        // and each round emits the smaller value of a merge in (I, J) order.
        // Only a zero-to-one flip can reach a later term. The reverse lookup
        // would discover the same pair again and immediately discard it.
        for (uint32_t Rest = Current[I].Care & ~Current[I].Value; Rest;
             Rest &= Rest - 1) {
          const uint32_t Bit = Rest & -Rest;
          const auto It =
              Positions.find(key(Current[I].Value ^ Bit, Current[I].Care));
          if (It != Positions.end() && It->second > I)
            Neighbors.push_back(It->second);
        }
        // Preserve the old (I, J) discovery order: greedy cover ties must not
        // change merely because the lookup table uses a different traversal.
        std::sort(Neighbors.begin(), Neighbors.end());
        for (size_t J : Neighbors) {
          Merged[I] = Merged[J] = 1;
          grow(Current[I], Current[I].Value ^ Current[J].Value);
        }
      }
    } else {
      for (size_t I = 0; I < Current.size(); ++I) {
        for (size_t J = I + 1; J < Current.size(); ++J) {
          if (Current[I].Care != Current[J].Care)
            continue;
          const uint32_t Diff =
              (Current[I].Value ^ Current[J].Value) & Current[I].Care;
          if (Diff == 0 || (Diff & (Diff - 1)) != 0)
            continue;
          Merged[I] = Merged[J] = 1;
          grow(Current[I], Diff);
        }
      }
    }
    for (size_t I = 0; I < Current.size(); ++I)
      if (!Merged[I])
        Primes.push_back(Current[I]);
    Active ^= 1;
  }
  return Primes;
}

/// A cover of the function by product terms, and what writing it out would
/// cost.  Costing the cover before any node is built is what lets a caller
/// refuse a sixty-thousand-node form without paying to intern one first.
struct Cover {
  llvm::SmallVector<Implicant, 8> Products;
  size_t Cost = 0;
};

std::optional<Cover> sumOfProductsCover(const TruthTable &Table,
                                        const AtomCosts &Costs,
                                        size_t WorkBudget, size_t CostBudget) {
  const unsigned NumVars = Table.numVars();
  size_t Work = Table.entries();
  if (Work > WorkBudget)
    return std::nullopt;

  // An empty result here is a budget answer as much as a structural one: a
  // non-constant function always has primes, so nothing to cover with means
  // the merge rounds were stopped, and either way there is no cover to offer.
  auto Primes = primeImplicants(Table, NumVars, Work, WorkBudget);
  if (Primes.empty())
    return std::nullopt;

  // One coverage sweep per prime, kept rather than recomputed: the greedy loop
  // below asks each prime what it still covers on every round, and re-deriving
  // that is what turns a cover into a cubic search.
  Work = saturatingAdd(Work, saturatingMul(Primes.size(), Table.entries()));
  if (Work > WorkBudget)
    return std::nullopt;
  std::vector<TruthTable> Covers;
  Covers.reserve(Primes.size());
  for (Implicant P : Primes)
    Covers.push_back(coverage(P, NumVars));

  TruthTable Uncovered = Table;
  Cover Out;
  size_t Running = 0;
  llvm::SmallVector<size_t, 8> FactorCosts;
  while (!Uncovered.isZero()) {
    // Greedy: take whichever prime accounts for the most that is still
    // uncovered.  An exact cover would need a set-cover search, and the
    // difference is a term or two.
    size_t Best = Primes.size();
    size_t BestGain = 0;
    for (size_t I = 0; I < Primes.size(); ++I) {
      const size_t Gain = (Covers[I] & Uncovered).count();
      if (Gain > BestGain) {
        BestGain = Gain;
        Best = I;
      }
    }
    // The primes of a function cover every minterm of it, so failing to find
    // one that helps means the table and the cover have drifted apart.
    if (Best == Primes.size())
      return std::nullopt;

    Work = saturatingAdd(Work, Primes.size());
    if (Work > WorkBudget)
      return std::nullopt;

    const Implicant P = Primes[Best];
    Uncovered &= ~Covers[Best];
    Primes.erase(Primes.begin() + Best);
    Covers.erase(Covers.begin() + Best);

    FactorCosts.clear();
    for (unsigned J = 0; J < NumVars; ++J) {
      if (!(P.Care & (1u << J)))
        continue;
      FactorCosts.push_back((P.Value & (1u << J)) ? Costs.Plain[J]
                                                  : Costs.Complemented[J]);
    }
    // A product constraining nothing is a literal all-ones word.
    Running =
        saturatingAdd(Running, FactorCosts.empty() ? 1 : joinCost(FactorCosts));
    Out.Products.push_back(P);
    // Abandoning a cover that has already outgrown what it may replace is the
    // point of costing as it is built rather than after.
    if (Running > CostBudget)
      return std::nullopt;
  }

  Out.Cost = Out.Products.empty()
                 ? Running
                 : saturatingAdd(Running, Out.Products.size() - 1);
  if (Out.Cost > CostBudget)
    return std::nullopt;
  return Out;
}

SymRef buildCover(SymContext &Ctx, const Cover &C, llvm::ArrayRef<SymRef> Atoms,
                  uint32_t Width) {
  const auto NumVars = static_cast<unsigned>(Atoms.size());
  llvm::SmallVector<SymRef, 8> Products;
  for (Implicant P : C.Products) {
    llvm::SmallVector<SymRef, 8> Factors;
    for (unsigned J = 0; J < NumVars; ++J) {
      if (!(P.Care & (1u << J)))
        continue;
      Factors.push_back((P.Value & (1u << J)) ? Atoms[J] : Ctx.mkNot(Atoms[J]));
    }
    Products.push_back(Factors.empty() ? Ctx.mkOnes(Width)
                                       : Ctx.mkAnd(Factors));
  }
  if (Products.empty())
    return Ctx.mkZero(Width);
  return Ctx.mkOr(Products);
}

//===----------------------------------------------------------------------===//
// Exclusive-or normal form
//===----------------------------------------------------------------------===//

/// The conjunctions whose exclusive-or is \p Table, each named by the set of
/// inputs it conjoins.
///
/// Every boolean function is one such exclusive-or and only one, and the
/// coefficients are the table inverted over the subset lattice in the
/// two-element field — the same inversion the linear reading performs over the
/// integers to find its conjunction coefficients.  Subtracting one dimension
/// at a time is what makes it cost t * 2^t rather than the 3^t a direct walk
/// of submasks would.
///
/// The empty conjunction stands for the all-ones word.
llvm::SmallVector<uint32_t, 16> exclusiveOrTerms(const TruthTable &Table) {
  const unsigned NumVars = Table.numVars();
  const size_t Entries = Table.entries();
  if (Entries <= std::numeric_limits<uint64_t>::digits) {
    // Bit K is the coefficient of monomial K. Each subset-inversion step
    // XORs the lower half of every block into its upper half. Execute all
    // disjoint blocks of a machine word together, preserving their exact
    // coefficient order and the caller's existing work admission.
    uint64_t Coefficients = Table.packed();
    for (unsigned J = 0; J < NumVars; ++J)
      Coefficients ^= (Coefficients << (1u << J)) & WordColumns[J];
    Coefficients &= ~uint64_t(0) >> (64 - Entries);
    llvm::SmallVector<uint32_t, 16> Terms;
    while (Coefficients) {
      Terms.push_back(std::countr_zero(Coefficients));
      Coefficients &= Coefficients - 1;
    }
    return Terms;
  }
  TruthTable Coefficients = Table;
  for (unsigned J = 0; J < NumVars; ++J) {
    const size_t Bit = size_t(1) << J;
    for (size_t K = 0; K < Entries; ++K)
      if (K & Bit)
        Coefficients.setValue(K, Coefficients.at(K) ^ Coefficients.at(K ^ Bit));
  }

  llvm::SmallVector<uint32_t, 16> Terms;
  for (size_t K = 0; K < Entries; ++K)
    if (Coefficients.at(K))
      Terms.push_back(static_cast<uint32_t>(K));
  return Terms;
}

size_t exclusiveOrCost(llvm::ArrayRef<uint32_t> Terms, const AtomCosts &Costs,
                       unsigned NumVars, size_t Budget) {
  size_t Running = 0;
  size_t Nonconstant = 0;
  bool Complement = false;
  llvm::SmallVector<size_t, 8> FactorCosts;
  for (uint32_t Term : Terms) {
    if (!Term) {
      // mkXor consumes all-ones as a complement of the remaining expression.
      // It contributes one unary operation, rather than a literal and a join.
      Complement = true;
      continue;
    }
    ++Nonconstant;
    FactorCosts.clear();
    for (unsigned J = 0; J < NumVars; ++J)
      if (Term & (1u << J))
        FactorCosts.push_back(Costs.Plain[J]);
    Running = saturatingAdd(Running, joinCost(FactorCosts));
    if (Running > Budget)
      return kCostCeiling;
  }
  if (!Nonconstant)
    return 1; // Both zero and all-ones are literal leaves.
  return saturatingAdd(Running, Nonconstant - 1 + (Complement ? 1 : 0));
}

SymRef buildExclusiveOr(SymContext &Ctx, llvm::ArrayRef<uint32_t> Terms,
                        llvm::ArrayRef<SymRef> Atoms, uint32_t Width) {
  const auto NumVars = static_cast<unsigned>(Atoms.size());
  llvm::SmallVector<SymRef, 16> Parts;
  for (uint32_t Term : Terms) {
    llvm::SmallVector<SymRef, 8> Factors;
    for (unsigned J = 0; J < NumVars; ++J)
      if (Term & (1u << J))
        Factors.push_back(Atoms[J]);
    Parts.push_back(Factors.empty() ? Ctx.mkOnes(Width) : Ctx.mkAnd(Factors));
  }
  if (Parts.empty())
    return Ctx.mkZero(Width);
  return Ctx.mkXor(Parts);
}

/// Cost a cached small recipe before interning it. This upper bound keeps the
/// binary recipe's joins even when the builders would cancel them.
size_t recipeCost(const SynthTable &Table, uint32_t Packed,
                  llvm::ArrayRef<size_t> Atoms,
                  llvm::DenseMap<uint32_t, size_t> &Memo) {
  auto It = Memo.find(Packed);
  if (It != Memo.end())
    return It->second;
  const Recipe &R = Table.recipe(Packed);
  size_t Cost;
  switch (R.K) {
  case Recipe::Zero:
    Cost = 1;
    break;
  case Recipe::Ones:
    Cost = 1;
    break;
  case Recipe::Atom:
    Cost = Atoms[R.A];
    break;
  case Recipe::Not:
    Cost = saturatingAdd(1, recipeCost(Table, R.A, Atoms, Memo));
    break;
  case Recipe::And:
  case Recipe::Or:
  case Recipe::Xor:
    Cost = saturatingAdd(1, saturatingAdd(recipeCost(Table, R.A, Atoms, Memo),
                                          recipeCost(Table, R.B, Atoms, Memo)));
    break;
  case Recipe::Unreached:
    llvm_unreachable("every function of this arity is reachable");
  }
  Memo[Packed] = Cost;
  return Cost;
}

struct ParityKernel {
  llvm::SmallVector<unsigned, 3> Inputs;
  uint32_t Peeled = 0;
  uint32_t Packed = 0;
};

/// A variable appearing only as a singleton ANF term is an independent XOR
/// arm. Removing all such arms can leave a small function for which the exact
/// recipe is already available. Never enlarge the exhaustive search for this
/// candidate, even when a caller explicitly permits a larger table elsewhere.
std::optional<ParityKernel> parityKernel(llvm::ArrayRef<uint32_t> Terms,
                                         const AtomCosts &Costs,
                                         unsigned NumVars, size_t ANFWork,
                                         size_t BestCost,
                                         const BitwiseSynthesisLimits &Limits) {
  const unsigned Ceiling = std::min(Limits.MaxOptimalAtoms, 3u);
  if (Ceiling < 2 || ANFWork > Limits.MaxWork ||
      Terms.size() > Limits.MaxWork - ANFWork)
    return std::nullopt;
  size_t Work = ANFWork + Terms.size();
  auto charge = [&](size_t Amount) {
    if (Amount > Limits.MaxWork - Work)
      return false;
    Work += Amount;
    return true;
  };
  uint32_t Nonlinear = 0, Singletons = 0;
  for (uint32_t Term : Terms) {
    if (std::has_single_bit(Term)) {
      Singletons |= Term;
    } else {
      Nonlinear |= Term;
      if (std::popcount(Nonlinear) > Ceiling)
        return std::nullopt;
    }
  }
  ParityKernel Out;
  Out.Peeled = Singletons & ~Nonlinear;
  if (!Out.Peeled || !Nonlinear || !charge(NumVars))
    return std::nullopt;

  // Keep this optional construction within the estimated cost of the existing
  // candidates. With compound or related inputs this is a conservative search
  // gate, not a lower bound on every expression after substitution.
  const size_t Limit = std::min(BestCost, Limits.MaxCost);
  if (joinCost(Costs.Plain) > Limit)
    return std::nullopt;
  llvm::SmallVector<size_t, 3> KernelCosts;
  size_t PeeledCost = 0;
  for (unsigned I = 0; I < NumVars; ++I) {
    if (Nonlinear & (1u << I)) {
      Out.Inputs.push_back(I);
      KernelCosts.push_back(Costs.Plain[I]);
    } else if (Out.Peeled & (1u << I)) {
      PeeledCost = saturatingAdd(PeeledCost, Costs.Plain[I]);
    }
  }
  const auto Size = static_cast<unsigned>(Out.Inputs.size());
  const unsigned Entries = 1u << Size;
  // The ANF scan and tiny projection share the original construction's work
  // allowance. In particular, the kernel does not get a fresh optimal budget.
  if (!charge(saturatingMul(Entries, saturatingAdd(Terms.size(), Size))) ||
      !charge(optimalTableWork(Size)))
    return std::nullopt;
  for (unsigned K = 0; K < Entries; ++K) {
    uint32_t Original = 0;
    for (unsigned I = 0; I < Size; ++I)
      if (K & (1u << I))
        Original |= 1u << Out.Inputs[I];
    bool Value = false;
    for (uint32_t Term : Terms)
      if ((Original & Term) == Term)
        Value = !Value;
    if (Value)
      Out.Packed |= 1u << K;
  }
  // There are at most 256 recipes. Bound their cost memo and construction
  // together; recursion follows only these fixed small recipes, never a DAG
  // supplied by the caller.
  if (!charge(2 * (size_t(1) << Entries)))
    return std::nullopt;
  llvm::DenseMap<uint32_t, size_t> Memo;
  const size_t Cost = saturatingAdd(
      std::popcount(Out.Peeled),
      saturatingAdd(PeeledCost, recipeCost(synthTable(Size), Out.Packed,
                                           KernelCosts, Memo)));
  if (Cost > Limits.MaxCost || Cost > BestCost)
    return std::nullopt;
  return Out;
}

SymRef buildParityKernel(SymContext &Ctx, const ParityKernel &Kernel,
                         llvm::ArrayRef<SymRef> Atoms, uint32_t Width) {
  llvm::SmallVector<SymRef, 3> Core;
  for (unsigned I : Kernel.Inputs)
    Core.push_back(Atoms[I]);
  RecipeMemo Memo;
  llvm::SmallVector<SymRef, 8> Parts;
  Parts.push_back(buildRecipe(Ctx, synthTable(Core.size()).recipes(),
                              Kernel.Packed, Core, Width, Memo));
  for (unsigned I = 0; I < Atoms.size(); ++I)
    if (Kernel.Peeled & (1u << I))
      Parts.push_back(Atoms[I]);
  return Ctx.mkXor(Parts);
}

//===----------------------------------------------------------------------===//
// Dropping the inputs the function ignores
//===----------------------------------------------------------------------===//

/// Restrict \p Table to the inputs listed in \p Kept, renumbering them densely.
/// Sound because the caller has already established that the dropped inputs
/// cannot change the result.
TruthTable projectTruthTable(const TruthTable &Table,
                             llvm::ArrayRef<unsigned> Kept) {
  const auto NumKept = static_cast<unsigned>(Kept.size());
  if (NumKept == Table.numVars())
    return Table;

  TruthTable Out = TruthTable::zero(NumKept);
  for (size_t P = 0, E = Out.entries(); P < E; ++P) {
    size_t Original = 0;
    for (unsigned I = 0; I < NumKept; ++I)
      if (P & (size_t(1) << I))
        Original |= size_t(1) << Kept[I];
    if (Table.at(Original))
      Out.set(P);
  }
  return Out;
}

} // namespace

TruthTable atomTruthTable(unsigned Index, unsigned NumVars) {
  const auto Entries = TruthTable::entryCount(NumVars);
  if (Index >= NumVars)
    return TruthTable(llvm::APInt::getZero(Entries));
  // The first six input columns repeat within each 64-bit storage word.
  // Higher columns alternate whole runs of words. Construct those exact
  // patterns without visiting and setting every individual truth-table bit.
  constexpr unsigned WordBits = std::numeric_limits<uint64_t>::digits;
  if (Index < WordColumns.size()) {
    if (Entries <= WordBits)
      return TruthTable(llvm::APInt(Entries, WordColumns[Index],
                                    /*isSigned=*/false,
                                    /*implicitTrunc=*/true));
    return TruthTable(llvm::APInt::getSplat(
        Entries, llvm::APInt(WordBits, WordColumns[Index])));
  }
  auto Bits = llvm::APInt::getZero(Entries);
  const unsigned Run = 1u << Index;
  for (unsigned Start = Run; Start < Entries; Start += 2 * Run)
    Bits.setBits(Start, Start + Run);
  return TruthTable(std::move(Bits));
}

uint32_t truthTableSupport(const TruthTable &Table) {
  const unsigned NumVars = Table.numVars();
  const size_t Entries = Table.entries();
  uint32_t Support = 0;
  if (Entries <= std::numeric_limits<uint64_t>::digits) {
    const auto Bits = Table.packed();
    const auto Mask = ~uint64_t(0) >> (64 - Entries);
    for (unsigned J = 0; J < NumVars; ++J)
      if ((Bits ^ (Bits >> (1u << J))) & ~WordColumns[J] & Mask)
        Support |= 1u << J;
    return Support;
  }
  for (unsigned J = 0; J < NumVars; ++J) {
    const size_t Bit = size_t(1) << J;
    for (size_t K = 0; K < Entries; ++K) {
      if (K & Bit)
        continue;
      if (Table.at(K) != Table.at(K | Bit)) {
        Support |= static_cast<uint32_t>(Bit);
        break;
      }
    }
  }
  return Support;
}

bool detail::BooleanColumns::read(const SymContext &Ctx, SymRef Shared,
                                  llvm::ArrayRef<SymRef> Values,
                                  llvm::MutableArrayRef<uint64_t> Columns,
                                  llvm::SmallVectorImpl<SymRef> &Inputs,
                                  const MBAOptions &Opts, WorkBudget &Budget) {
  assert(Values.size() == Columns.size() && Values.size() >= 2);
  assert(Bindings.empty() && !active());
  const auto Limits = resolveLimits(Opts);
  const unsigned Max =
      std::min<unsigned>(Limits.MaxSynthesisAtoms, WordColumns.size());
  // The containing row already accounts for Bindings.
  if (Opts.MaxTableBytes < sizeof(WordMemo) + sizeof(XorPrefix))
    return false;
  WorkBudget Work(std::min(Budget.available(), Limits.SynthesisWork));
  auto &Atoms = Bindings;
  size_t Prefix = 0;
  WordMemo Seen;
  XorPrefix LastXor;
  for (auto [I, V] : llvm::enumerate(Values)) {
    auto Bits = readWord(Ctx, V, Atoms, Max, Work, Seen, &LastXor);
    if (!Bits) {
      Budget.consume(Work.used());
      return false;
    }
    Columns[I] = *Bits;
    // Remember a five- or six-input pair before any alternate
    // spelling introduces extra bindings. Only dense pairs also
    // cache columns for the larger plan. The masks are complements.
    if (I != 1 || Atoms.size() <= 4)
      continue;
    const auto Body =
        Ctx.op(Shared) == SymOp::Not ? Ctx.operand(Shared, 0) : Shared;
    Prefix = Atoms.size();
    if (Ctx.numOperands(Body) <= Prefix)
      continue;
    A = Values[0];
    X = Columns[0];
    const auto First = Ctx.operand(A, 0);
    if (Ctx.operand(Values[1], 0) == First) {
      B = Values[1];
      Y = Columns[1];
    }
    // A leading source is a prefix. If its truth depends on the last
    // binding, no column can have been appended by the selector.
    if (First == Shared) {
      const auto J = Prefix - 1;
      S = Seen.find(Shared.index())->second;
      if ((S ^ (S >> (1u << J))) & ~WordColumns[J])
        Source = Shared;
    }
  }
  Inputs.assign(Atoms.begin(), Atoms.end());
  Bindings.resize(Prefix);
  Budget.consume(Work.used());
  return true;
}

SymRef detail::foldBooleanWord(SymContext &Ctx, SymRef E,
                               const MBAOptions &Opts, WorkBudget &Budget,
                               unsigned *NumAtoms) {
  return WordBoundary(Ctx).fold(E, Opts, Budget, NumAtoms);
}

SymRef detail::WordBoundary::fold(SymRef E, const MBAOptions &Opts,
                                  WorkBudget &Budget, unsigned *NumAtoms) {
  const auto Limits = resolveLimits(Opts);
  const unsigned Max =
      std::min<unsigned>(Limits.MaxSynthesisAtoms, WordColumns.size());
  const size_t Limbs = llvm::APInt::getNumWords(Ctx.width(E));
  constexpr size_t Scratch = sizeof(WordAtoms) + sizeof(WordMemo) +
                             sizeof(WordPlan) + sizeof(RecipeMemo) +
                             sizeof(WordBoundary);
  if (Max < 4 || Limits.MaxOptimalSynthesisAtoms < 3 ||
      Opts.MaxTableBytes < Scratch + 4 * Limbs * sizeof(uint64_t))
    return E;
  WorkBudget Work(std::min(Budget.available(), Limits.SynthesisWork));
  const size_t ExtraBlocks = (Limbs - 1) / limits::kSynthesisMaskBlockLimbs;
  // Prefer a local rewrite for a tight root. A four-input
  // candidate can need three wide joins and a complement. When a
  // local proof would not even fit, keep the ordinary table route.
  if (NumAtoms) {
    // A tree score counts every occurrence of a signed literal.
    // The column reader visits a shared literal only once. If one
    // read and a direct split fit, let the DAG cost decide.
    const size_t Read = readingCost(Ctx, E);
    const size_t Plan = WordPlan::planningWork(Max, true) +
                        (1u << (Max - 3)) * optimalTableWork(3);
    bool Tight =
        !Work.canConsume(3 * optimalTableWork(3)) ||
        (Read > Work.available() / 3 &&
         (Read > Work.available() / 2 || !Work.canConsume(Read + Plan)));
    if (Tight || !Work.canConsume(3 * optimalTableWork(3) + 4 * ExtraBlocks)) {
      auto Result =
          pairWordProducts(Ctx, E, Max, Work, NumAtoms, Tight && !Proof);
      if (Tight || Result != E) {
        Budget.consume(Work.used());
        return Result;
      }
    }
  }
  auto Finish = [&](SymRef Out) {
    Budget.consume(Work.used());
    return Out;
  };
  if (!Work.canConsume(WordPlan::planningWork(4) + optimalTableWork(3)))
    return Finish(E);
  WordAtoms Atoms;
  WordMemo Memo;
  std::optional<uint64_t> F;
  if (Proof && (E == Proof->A || E == Proof->B || E == Proof->Source)) {
    const auto Price = Proof->Bindings.size() + 1;
    if (Proof->Bindings.size() > Max || !Work.canConsume(Price))
      return Finish(E);
    Work.consume(Price);
    Atoms = Proof->Bindings;
    F = E == Proof->Source ? Proof->S : E == Proof->A ? Proof->X : Proof->Y;
  } else
    F = readWord(Ctx, E, Atoms, Max, Work, Memo);
  const unsigned N = Atoms.size();
  if (!F || !*F || *F == ~uint64_t{0} || N < 4 ||
      !Work.canConsume(WordPlan::planningWork(N, true) + optimalTableWork(3)))
    return Finish(E);
  size_t Storage = Opts.MaxTableBytes - Scratch - 4 * Limbs * sizeof(uint64_t);
  for (auto &T : Atoms)
    if (!Ctx.isVar(T)) {
      // Only the exact, already validated view may share its
      // projection. The emitted word still gets a fresh proof below.
      if (T == From) {
        if (!Work.canConsume(1))
          return Finish(E);
        Work.consume();
        T = To;
        continue;
      }
      const auto View = T;
      T = refineWordInput(Ctx, T, Work, Storage);
      if (!T || Ctx.isConst(T) || Work.exhausted())
        return Finish(E);
      From = View;
      To = T;
    }
  // Reserve width-dependent work for the output before spending the
  // third subtree. Each leaf uses a ternary recipe, each join at most
  // four operations (Shannon), and the root may be complemented.
  constexpr unsigned LeafOps = [] {
    unsigned Ops = 0;
    for (auto Cost : TernaryReadings)
      Ops = std::max(Ops, Cost % WordLeaf);
    return Ops;
  }();
  const unsigned Leaves = 1u << (N - 3);
  const unsigned MaxOps = Leaves * LeafOps + 4 * (Leaves - 1) + 1;
  // The table allowance already includes single-limb emission.
  // Protect both the ordinary plan and a full pass over wide gates
  // without charging the same emission twice. Only the chosen plan
  // spends actual work.
  const auto Reserve =
      std::max(Leaves * (optimalTableWork(3) + 4 * ExtraBlocks),
               MaxOps * (ExtraBlocks + 1));
  const auto Full = WordPlan::planningWork(N);
  bool Direct = N > 4 && !Work.canConsume(Full + Reserve);
  // A small word in an already reduced row need not reserve a
  // worst-case tree. Allow a full split with space for two leaves
  // and one input-sized rebuild; still price the actual output below.
  if (Direct && Proof && !Proof->active()) {
    const auto Size = readingCost(Ctx, E);
    if (Size <= optimalTableWork(3))
      Direct = !Work.canConsume(Full + 2 * optimalTableWork(3) +
                                Size * (6 + ExtraBlocks));
  }
  // For five inputs the high half that Direct omits consists
  // of two ternary columns. If their difference needs no more
  // than two literals and two gates, consider the extra split
  // with just the joining tree reserved. Emission and the proof
  // below still have to fit their actual costs.
  if (Direct && N == 5 &&
      Work.canConsume(Full + std::max(Leaves * optimalTableWork(3) +
                                          4 * (Leaves - 1) * ExtraBlocks,
                                      MaxOps * ExtraBlocks + 2 * N - 1))) {
    const unsigned Diff = ((*F >> 16) ^ (*F >> 24)) & 255;
    // Odd weight requires all three inputs. Skip the recipe read
    // when even a two-input expression cannot cover the column.
    if (!(std::popcount(Diff) & 1)) {
      Work.consume();
      Direct = TernaryReadings[Diff] > 2 * WordLeaf + 2 * WordOp;
    }
  }
  const auto Price = WordPlan::planningWork(N, Direct);
  if (!Work.canConsume(Price))
    return Finish(E);
  WordPlan Plan;
  Work.consume(Plan.plan(*F, N, 0, Direct));
  // All four choices for the last variable lead straight into
  // the exact ternary table. Swap the two assignment axes by moving
  // only bits where their input values differ.
  unsigned Pivot = N - 1, Inv = 0;
  auto Pick = [&]() {
    return unsigned(Plan.Steps[1].Cost + WordOp < Plan.Steps[0].Cost);
  };
  auto Score = [&](unsigned Sign) {
    return Plan.Steps[Sign].Cost + Sign * WordOp;
  };
  Inv = Pick();
  const unsigned Retry =
      3 * (WordPlan::planningWork(4) + 6) + WordPlan::planningWork(4);
  auto Emit = [&](unsigned Sign) {
    return Plan.Steps[Sign].Work + Sign +
           (Score(Sign) % WordLeaf) * ExtraBlocks;
  };
  auto Affordable = [&](unsigned Sign) {
    return Work.canConsume(Retry +
                           std::max(Emit(Sign), 2 * optimalTableWork(3)) +
                           6 * (Score(Sign) / WordLeaf));
  };
  if (N == 4 && Affordable(Inv)) {
    unsigned Used = 0, Cost = Score(Inv);
    uint64_t Winner = *F;
    for (unsigned I = 0; I != 3; ++I) {
      const unsigned Shift = 8 - (1u << I);
      const uint64_t Flip =
          (*F ^ (*F >> Shift)) & WordColumns[I] & ~WordColumns[3];
      const uint64_t G = *F ^ Flip ^ (Flip << Shift);
      Used += 6 + Plan.plan(G, N);
      auto Sign = Pick();
      if (Score(Sign) < Cost && Affordable(Sign)) {
        Cost = Score(Sign);
        Inv = Sign;
        Pivot = I;
        Winner = G;
      }
    }
    Work.consume(Used + Plan.plan(Winner, N));
  }
  size_t Emitted = Emit(Inv);
  const auto Nodes = Score(Inv) / WordLeaf;
  const auto Gates = Score(Inv) % WordLeaf;
  const auto &Winner = Plan.Steps[Inv];
  // The columns are over distinct variables. Nonconstant leaves
  // and a fresh selector at each split keep intermediate gates
  // nonconstant. In particular XOR cannot cancel a selector from
  // the other branch. The bitwise builders can leave their neutral
  // mask implicit. No such assumption is made about projected views.
  const bool NoMask = Proof && !From && Winner.NoMask;
  const size_t Native = (NoMask ? Gates : Winner.Interns) * ExtraBlocks;
  // Only distinct bare variables can take the direct gate prices.
  // Projected views can change shape; keep their full price.
  const auto Checks = 4 * Nodes;
  const bool Top = NumAtoms && Direct && !Proof && !From && N == Max;
  const bool Tight = Top || (Proof && !From && ExtraBlocks &&
                             !Work.canConsume(Emitted + Checks) &&
                             Work.canConsume(Emitted - Native + Checks));
  if (Tight)
    Emitted -= Native;
  // Price the output read before materializing an expensive plan.
  // At a saturated root, also allow for extending the score. A
  // memoized wide plan can share its leaves, so reserve only the
  // gate scores there. These are estimates, not proof charges.
  const auto ReserveCheck =
      Top ? Emitted + 2 * Nodes + (ExtraBlocks ? Gates : Nodes)
          : Emit(Inv) + 2 * Nodes;
  if (Direct && (!NumAtoms || Top) && Storage >= Scratch &&
      !Work.canConsume(ReserveCheck)) {
    auto Local = pairWordProducts(Ctx, E, Max, Work, NumAtoms, Top);
    if (Local != E)
      return Finish(Local);
  }
  if (!Work.canConsume(Emitted))
    return Finish(E);
  // The low three inputs are identical in every leaf. Keep the
  // incoming edge charged on a memo hit, but omit the skipped
  // subtree's node, its internal edges and its wide builders.
  RecipeMemo Recipes;
  auto Reuse = [&](unsigned T) {
    const auto Cost = TernaryReadings[T];
    const auto Saved =
        2 * (Cost / WordLeaf) - 1 +
        (Cost % WordLeaf -
         (Tight ? (NoMask ? Cost % WordLeaf : TerminalPrices[T].Interns) : 0)) *
            ExtraBlocks;
    assert(Saved <= Emitted);
    Emitted -= Saved;
  };
  std::swap(Atoms.back(), Atoms[Pivot]);
  // A wide direct plan has no spare branch to choose. Share its
  // entries if there is not enough margin for checking the output
  // and a further pair of ternary leaves.
  llvm::function_ref<void(unsigned)> OnHit = nullptr;
  if (Direct && ExtraBlocks &&
      !Work.canConsume(Emit(Inv) + 2 * (Score(Inv) / WordLeaf) +
                       2 * optimalTableWork(3)))
    OnHit = Reuse;
  auto Out = Plan.build(Ctx, Atoms, Ctx.width(E), Inv, Recipes, OnHit);
  Work.consume(Emitted);
  std::swap(Atoms.back(), Atoms[Pivot]);
  if (Inv)
    Out = Ctx.mkNot(Out);
  if (NumAtoms)
    *NumAtoms = N;
  // Start from the actual rebuilt DAG, with a fresh memo and frozen bindings.
  Memo.clear();
  if (Out == E || Ctx.width(Out) != Ctx.width(E) ||
      readWord(Ctx, Out, Atoms, N, Work, Memo) != F)
    return Finish(E);
  if (!chargeWordScore(Ctx, Work))
    return Finish(E);
  return Finish(readingScore(Ctx, Out) < readingScore(Ctx, E) ? Out : E);
}

size_t detail::bitwiseSynthesisWork(unsigned NumVars) {
  return optimalTableWork(NumVars);
}

std::optional<SymRef> synthesizeBitwise(SymContext &Ctx,
                                        const TruthTable &Table,
                                        llvm::ArrayRef<SymRef> Atoms,
                                        const BitwiseSynthesisLimits &Limits) {
  assert(!Atoms.empty() && "synthesis needs at least one atom for its width");
  assert(Atoms.size() == Table.numVars() &&
         "the table's arity has to be the number of atoms it is written over");

  const uint32_t Width = Ctx.width(Atoms[0]);
  if (Limits.MaxCost < 1)
    return std::nullopt;
  if (Table.isZero())
    return Ctx.mkZero(Width);
  if (Table.isOnes())
    return Ctx.mkOnes(Width);

  // Neither constant, so at least one input matters.
  const uint32_t Support = truthTableSupport(Table);
  llvm::SmallVector<unsigned, 8> Kept;
  llvm::SmallVector<SymRef, 8> KeptAtoms;
  for (unsigned J = 0, E = Table.numVars(); J < E; ++J) {
    if (!(Support & (1u << J)))
      continue;
    Kept.push_back(J);
    KeptAtoms.push_back(Atoms[J]);
  }

  const TruthTable Projected = projectTruthTable(Table, Kept);
  const auto NumVars = static_cast<unsigned>(Kept.size());
  const unsigned OptimalCeiling = std::min(
      Limits.MaxOptimalAtoms,
      ::neverd::symbolic::detail::limits::kSymBitwiseMaxTabulatedAtoms);
  // A small function can fit the ordinary cover or ANF construction even
  // when the complete optimal recipe table would exceed this call's budget.
  // In particular, do not discard a recovered product's simple XOR relation
  // merely because its surrounding consumers have a small work allowance.
  if (NumVars <= OptimalCeiling &&
      optimalTableWork(NumVars) <= Limits.MaxWork) {
    if (minimumRecipeCost(Ctx, KeptAtoms) > Limits.MaxCost)
      return std::nullopt;

    const SynthTable &Table = synthTable(NumVars);
    const auto Packed = static_cast<uint32_t>(Projected.packed());
    RecipeMemo Memo;
    SymRef Result =
        buildRecipe(Ctx, Table.recipes(), Packed, KeptAtoms, Width, Memo);
    if (Ctx.readabilityCost(Result) > Limits.MaxCost)
      return std::nullopt;
    return Result;
  }

  const AtomCosts Costs(Ctx, KeptAtoms);

  // Both constructions are exact, so this ranks two spellings of one function
  // rather than choosing what the answer means.  A tie goes to the cover,
  // which is the form a reader is more likely to recognise.
  std::optional<Cover> Sum =
      sumOfProductsCover(Projected, Costs, Limits.MaxWork, Limits.MaxCost);

  size_t ExclusiveCost = kCostCeiling;
  llvm::SmallVector<uint32_t, 16> Terms;
  if (saturatingMul(Projected.entries(), NumVars) <= Limits.MaxWork) {
    Terms = exclusiveOrTerms(Projected);
    ExclusiveCost = exclusiveOrCost(Terms, Costs, NumVars, Limits.MaxCost);
  }

  const size_t SumCost = Sum ? Sum->Cost : kCostCeiling;
  std::optional<ParityKernel> Kernel;
  if (!Terms.empty())
    Kernel = parityKernel(Terms, Costs, NumVars,
                          saturatingMul(Projected.entries(), NumVars),
                          std::min(SumCost, ExclusiveCost), Limits);
  SymRef Best;
  auto consider = [&](SymRef Candidate) {
    const SymReadability Score = Ctx.readability(Candidate);
    if (Score.Nodes > Limits.MaxCost)
      return;
    if (!Best.isValid() || Score < Ctx.readability(Best))
      Best = Candidate;
  };
  // Keep the existing estimate-based construction bound. Only a node-count
  // tie needs both forms to resolve their actual operation counts.
  if (SumCost <= ExclusiveCost && SumCost != kCostCeiling)
    consider(buildCover(Ctx, *Sum, KeptAtoms, Width));
  if (ExclusiveCost <= SumCost && ExclusiveCost != kCostCeiling &&
      ExclusiveCost <= Limits.MaxCost)
    consider(buildExclusiveOr(Ctx, Terms, KeptAtoms, Width));
  if (Kernel)
    consider(buildParityKernel(Ctx, *Kernel, KeptAtoms, Width));
  return Best.isValid() ? std::optional<SymRef>(Best) : std::nullopt;
}

} // namespace neverd::symbolic
