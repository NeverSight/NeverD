//===- SymMBAPartitionPowers.cpp - Powers of masked words ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover homogeneous polynomials in A and B as powers of A+B, without
/// enumerating bits or assignments. Only complementary selectors permit
/// replacing A+B by their shared input or ignoring unobservable carries.
///
//===----------------------------------------------------------------------===//

#include "Limits.h"
#include "SymMBADetail.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace neverd::symbolic::detail {
namespace {

constexpr size_t MaxDegree = limits::kMaxSliceProductFactors;
static_assert(MaxDegree <= 8,
              "recheck coefficient bounds before raising the degree");

// A row coefficient can have long runs of one repeated pair of bits.
// Keep all changes and the carry settling after each one. This applies
// only to the linear combinations below.
//
// For span n write each newly exposed scale as a vector of integer
// weights on the original cells. Selecting either endpoint only relabels
// the new unit vector e[i]. A skipped layer contributes zero:
//   v[i] = e[i] - sum(j<i, choose(n-2j,i-j) v[j]).
// For n<=8 there are at most three optional earlier layers. Taking
// either v[j] or 0 gives maximum absolute weight sums of 1, 9, 29,
// 80, 111 at levels 0..4 respectively. A difference of endpoints
// cancels their common prediction. Checking a linear factor needs at
// most 1+choose(8,4)=71. Comparing with a unit can add one.
//
// Let p be the last change before a gap. For each column the low
// part through k repeated pairs is x + 2^p c (4^k-1)/3. The bit
// at p+1 repeats p-1, so x/2^p and c/3 share their first fractional
// bit and differ by at most 1/2. Start at p>=1 for an implicit unit.
// For the corresponding weighted sums X,C the carry after k pairs is
//   floor(C/3 + (X/2^p-C/3)/4^k).
// After four pairs the error has fixed sign and magnitude at most
// 112/(2*256)<1/3. The carry is stable, so the fifth pair repeats.
// Delete only whole pairs after it and keep the top degree+1 bits
// for tests that exploit disjointness.
struct PowerWindows {
  static constexpr unsigned Guard = 10;
  static constexpr size_t Block = limits::kWideMaskBlockLimbs;
  struct Window {
    unsigned Begin, End;
  };
  llvm::SmallVector<Window, 64 / Guard + 1> Spans;
  unsigned Bits = 0;

  bool include(unsigned Start, unsigned End) {
    if (!Spans.empty() && Start <= Spans.back().End) {
      if (End <= Spans.back().End)
        return true;
      Bits += End - Spans.back().End;
      Spans.back().End = End;
    } else {
      if (!Spans.empty())
        Start -= ((Start - Spans.back().End) & 1);
      Bits += End - Start;
      Spans.push_back({Start, End});
    }
    return Bits <= 64;
  }

  bool collect(unsigned Width,
               llvm::ArrayRef<llvm::ArrayRef<uint64_t>> Columns) {
    assert(Width > 64);
    include(0, Guard + 1); // also allow an implicit 1
    const unsigned Tail = Width - MaxDegree - 1;
    if (Columns.empty())
      return include(Tail, Width);
    const size_t Limbs = llvm::APInt::getNumWords(Width);
    // Visit the columns together. Keep just their two incoming
    // bits so a dense word can stop at the first overflowing window.
    std::array<uint64_t, MaxDegree + 1> Incoming{};
    for (size_t I = 0; I < Limbs; ++I) {
      uint64_t Change = 0;
      for (auto [J, Data] : llvm::enumerate(Columns)) {
        const uint64_t V = Data[I];
        Change |= V ^ ((V << 2) | Incoming[J]);
        Incoming[J] = V >> 62;
      }
      const unsigned Start = unsigned(I * 64);
      while (Change) {
        const unsigned P = Start + std::countr_zero(Change);
        if (P >= Tail)
          return include(Tail, Width);
        if (!include(P, P + std::min(Guard, Width - P)))
          return false;
        Change &= Change - 1;
      }
    }
    return include(Tail, Width);
  }

  uint64_t pack(llvm::ArrayRef<uint64_t> Data) const {
    uint64_t K = 0;
    unsigned Used = 0;
    for (auto [L, H] : Spans) {
      const unsigned N = H - L, Shift = L % 64;
      auto Value = Data[L / 64] >> Shift;
      if (Shift + N > 64)
        Value |= Data[L / 64 + 1] << (64 - Shift);
      K |= (Value & llvm::maskTrailingOnes<uint64_t>(N)) << Used;
      Used += N;
    }
    return K;
  }

  // Write one active word per window. Between windows contiguous
  // full limbs are copies of a repeated byte, never APInt arithmetic.
  void unpack(uint64_t K, llvm::MutableArrayRef<uint64_t> Words) const {
    unsigned At = 0, Used = 0;
    auto Write = [&](uint64_t V, unsigned N) {
      assert(N && N <= 64);
      const auto J = At / 64, Shift = At % 64;
      V &= llvm::maskTrailingOnes<uint64_t>(N);
      if (!Shift)
        Words[J] = V;
      else {
        Words[J] |= V << Shift;
        if (Shift + N > 64)
          Words[J + 1] = V >> (64 - Shift);
      }
      At += N;
    };
    for (auto [L, H] : Spans) {
      if (At < L) {
        const auto Pair = (K >> (Used - 2)) & 3;
        const uint64_t Fill = Pair * (UINT64_MAX / 3);
        Write(Fill, std::min(64 - At % 64, L - At));
        if (At < L) {
          const unsigned End = L / 64;
          const uint64_t Pattern = std::rotr(Fill, int((L - At) & 1));
          std::memset(Words.data() + At / 64, int(Pattern & 255),
                      (End - At / 64) * sizeof(uint64_t));
          At = End * 64;
          if (At < L)
            Write(Pattern, L - At);
        }
      }
      Write(K >> Used, H - L);
      Used += H - L;
    }
  }
};

// The factors of A and B are interned before the row is read. Keep
// those identities for the nested search even if A or B is rewritten.
struct MaskPair {
  SymRef Source, First, Second;

  bool find(const SymContext &Ctx, SymRef A, SymRef B) {
    for (unsigned I = 0; I != 2; ++I)
      for (unsigned J = 0; J != 2; ++J)
        if (Ctx.operand(A, I) == Ctx.operand(B, J)) {
          Source = Ctx.operand(A, I);
          First = Ctx.operand(A, 1 - I);
          Second = Ctx.operand(B, 1 - J);
          return true;
        }
    return false;
  }
};

// Only finish a bounded search on shallow words. A nested product,
// a variable displacement or an unvisited operand needs a normal walk.
bool simpleInput(const SymContext &Ctx, SymRef V) {
  size_t Slots = 2 * MaxDegree;
  auto Simple = [&](auto &Self, SymRef Child) -> bool {
    if (!Slots)
      return false;
    --Slots;
    if (Ctx.isVar(Child) || Ctx.isConst(Child))
      return true;
    const auto Op = Ctx.op(Child);
    // A left shift by a literal also appears as a scale on a variable.
    if (Op == SymOp::Mul && Ctx.numOperands(Child) == 2)
      return Ctx.isConst(Ctx.operand(Child, 0)) &&
             Ctx.isVar(Ctx.operand(Child, 1));
    if (Op == SymOp::AShr || Op == SymOp::LShr || Op == SymOp::Shl)
      return Ctx.isConst(Ctx.operand(Child, 1)) &&
             Self(Self, Ctx.operand(Child, 0));
    if (!isBitwise(Op) && Op != SymOp::Not && Op != SymOp::Extract &&
        Op != SymOp::ZExt && Op != SymOp::SExt &&
        !(Op == SymOp::Add && Ctx.numOperands(Child) == 2))
      return false;
    return llvm::all_of(Ctx.operands(Child),
                        [&](SymRef X) { return Self(Self, X); });
  };
  return Simple(Simple, V);
}

// Coefficients of A^(d-i) B^i, indexed by i. The structural probe
// examines at most d+1 products and never opens a masked operand.
struct PartitionPowers {
  SymRef A, B, Mask, OtherInput, Remainder;
  bool Left = true;
  MaskPair Inputs;
  size_t Degree = 0, Edges = 0;
  std::array<SymRef, MaxDegree + 1> Terms{};
  size_t First = MaxDegree, Last = 0;

  bool collect(const SymContext &Ctx, SymRef E) {
    const size_t N = Ctx.numOperands(E);
    // A row represents C[i] A^(d-i) B^i. Reject other factors before
    // constructing a coefficient table. Missing entries are zeros.
    for (auto Term : Ctx.operands(E)) {
      if (Ctx.op(Term) != SymOp::Mul || Ctx.numOperands(Term) < 3)
        return false;
      auto Factors = Ctx.operands(Term);
      if (Ctx.isConst(Factors.front()))
        Factors = Factors.drop_front();
      if (!Degree) {
        Degree = Factors.size();
        if (Degree < 3 || Degree > MaxDegree || N > Degree + 1)
          return false;
        A = Factors.front();
        if (Ctx.op(A) != SymOp::And || Ctx.numOperands(A) != 2 ||
            Ctx.isConst(Ctx.operand(A, 0)))
          return false;
      } else if (Factors.size() != Degree)
        return false;
      // In a canonical product, equality at both ends of a run
      // proves equality throughout. Check that no third factor
      // lies between the two runs, even if both endpoints match.
      const SymRef X = Factors.front(), Y = Factors.back();
      Edges += 2;
      if (!B && (X != A || Y != A)) {
        B = X != A ? X : Y;
        if (Ctx.op(B) != SymOp::And || Ctx.numOperands(B) != 2 ||
            Ctx.isConst(Ctx.operand(B, 0)))
          return false;
      }
      bool Exact = (X == A || X == B) && (Y == A || Y == B);
      size_t K = X == A ? 0 : Degree;
      if (Exact && X != Y) {
        size_t Lo = 0, Count = Degree - 1;
        while (Lo + 1 < Count) {
          ++Edges;
          const size_t Mid = (Lo + Count) / 2;
          if (Factors[Mid] == X)
            Lo = Mid;
          else if (Factors[Mid] == Y)
            Count = Mid;
          else {
            Exact = false;
            break;
          }
        }
        K = X == A ? Degree - Count : Count;
      }
      if (!Exact) {
        if (Remainder)
          return false;
        Remainder = Term;
        continue;
      }
      if (Terms[K])
        return false;
      Terms[K] = Term;
      First = std::min(First, K);
      Last = std::max(Last, K);
    }
    if (!B || First >= Last || !Inputs.find(Ctx, A, B))
      return false;
    if (!isDirectComplement(Ctx, Inputs.First, Inputs.Second))
      return !Remainder && N > 2;
    if (Ctx.op(Inputs.Source) == SymOp::Mul)
      return false;
    Left = Ctx.op(Inputs.First) != SymOp::Not;
    Mask = Left ? Inputs.First : Inputs.Second;
    return true;
  }

  // Test the original words and every extra factor, not just the
  // positive selector. Overlapping masks also retain their other input.
  bool complete(const SymContext &Ctx) const {
    if (!simpleInput(Ctx, Inputs.Source) || !simpleInput(Ctx, Inputs.First) ||
        (!Mask && !simpleInput(Ctx, Inputs.Second)))
      return false;
    if (Remainder) {
      SymRef Previous;
      for (SymRef T : Ctx.operands(Remainder)) {
        if (T != A && T != B && T != Previous && !simpleInput(Ctx, T))
          return false;
        Previous = T;
      }
    }
    return true;
  }

  // Condition (X^M)&M and (X^M)&~M once. Keep the original operands
  // when the builders would flatten another, unbounded mask.
  void condition(SymContext &Ctx) {
    SymRef S = Inputs.Source;
    if (!Mask || Ctx.op(S) != SymOp::Xor || Ctx.numOperands(S) != 2 ||
        !llvm::is_contained(Ctx.operands(S), Mask))
      return;
    SymRef X =
        Ctx.operand(S, 0) == Mask ? Ctx.operand(S, 1) : Ctx.operand(S, 0);
    if (!Ctx.isVar(X) || !Ctx.isVar(Mask))
      return;
    auto Pos = Ctx.mkAnd(Ctx.mkNot(X), Mask);
    auto Neg = Ctx.mkAnd(X, Ctx.mkNot(Mask));
    A = Left ? Pos : Neg;
    B = Left ? Neg : Pos;
    OtherInput = X;
  }

  SymRef literal(const SymContext &Ctx, size_t K) const {
    if (!Terms[K])
      return {};
    auto V = Ctx.operand(Terms[K], 0);
    return Ctx.isConst(V) ? V : SymRef{};
  }

  // Re-express a linear or quadratic segment in A and S=A+B.
  // In particular aA^2+bAB+cB^2 = cS^2+A((b-2c)S+(a-b+c)A).
  SymRef local(SymContext &Ctx, SymRef X, SymRef S, size_t I, size_t J) const {
    const auto Width = Ctx.width(A);
    const bool Pair = I + 1 == J || J + 1 == I;
    auto Scale = [&](size_t N, SymRef Val) {
      auto K = literal(Ctx, N);
      return K ? Ctx.mkMul(K, Val) : Val;
    };
    if (Pair && literal(Ctx, I) == literal(Ctx, J))
      return Scale(J, S);
    auto K = [&](size_t N) {
      auto V = literal(Ctx, N);
      return V ? Ctx.constValue(V) : llvm::APInt(Width, 1);
    };
    const auto U = K(I), V = K(J);
    if (Pair) {
      auto Head = Scale(J, S);
      auto Tail = Ctx.mkMul(Ctx.mkConst(U - V), X);
      return Ctx.mkAdd(Head, Tail);
    }
    auto Q = K((I + J) / 2) - V;
    auto Head = Scale(J, Ctx.mkMul(S, S));
    auto L = Ctx.mkMul(Ctx.mkConst(Q - V), S);
    auto R = Ctx.mkMul(Ctx.mkConst(U - Q), X);
    return Ctx.mkAdd(Head, Ctx.mkMul(X, Ctx.mkAdd(L, R)));
  }

  // Split at the median nonzero power. Where the median is ambiguous,
  // use the larger gap. Each internal interval contributes each gap
  // once and its split gap a second time.
  SymRef group(SymContext &Ctx, SymRef E, SymRef Best,
               WorkBudget &Budget) const {
    const size_t N = Ctx.numOperands(E);
    const size_t Depth = std::bit_width(N - 1);
    const size_t Dense = N * (Depth + 1) - (size_t(1) << Depth);
    const auto S = Inputs.Source;
    const bool Reverse = Mask && readingCost(Ctx, A) > readingCost(Ctx, B);
    const SymRef X = Reverse ? B : A, Y = Reverse ? A : B;
    const auto Cost = std::min(readingCost(Ctx, X), readingCost(Ctx, Y));
    // Only try an optional regrouping if a balanced tree of the
    // cheaper operand could compete. This never affects equivalence.
    if (E != Best &&
        llvm::SaturatingMultiply(Dense, llvm::SaturatingAdd(Cost, size_t(1))) >
            readingCost(Ctx, Best))
      return E;
    std::array<size_t, MaxDegree + 1> Index;
    auto Column = [&](size_t I) { return Reverse ? Degree - I : I; };
    const size_t Words = llvm::APInt::getNumWords(Ctx.width(E));
    size_t Scans = 0, Count = 0;
    for (size_t I = 0; I <= Degree; ++I) {
      const auto J = Column(I);
      if (!Terms[J])
        continue;
      Index[Count++] = I;
      auto V = literal(Ctx, J);
      if (V && Ctx.constWords(V).front() <= 1)
        ++Scans;
    }
    assert(Count == N && "each monomial must have its own column");
    // Plan the intervals bottom up. Charge the actual number of
    // copies, including holes. Try a second basis for a complete tree
    // only; traversal order must not spend its allowance on one side.
    struct Step {
      size_t I, K, J;
      bool Local;
    };
    llvm::SmallVector<Step, MaxDegree> Steps;
    const size_t Blocks = llvm::divideCeil(Words, PowerWindows::Block);
    size_t Work = N - 1 + Scans * Blocks + Degree - Index[N - 1] + Index[0];
    size_t Extra = 0;
    auto Plan = [&](auto &Self, size_t I, size_t J) -> void {
      if (I == J)
        return;
      size_t K = (I + J) / 2;
      if (K > I && (J - I) % 2 == 0 &&
          Index[K] - Index[K - 1] > Index[K + 1] - Index[K])
        --K;
      Self(Self, I, K);
      Self(Self, K + 1, J);
      Work += Index[J] - Index[K] + Index[K + 1] - Index[I];
      const bool Local = J - I <= 2 && Index[J] - Index[I] == J - I;
      if (Local) {
        // A retained leading scale may still need a zero/unit test
        // when applied to S. New scales need a full-width difference
        // and a literal lookup as well.
        auto Scale = literal(Ctx, Column(Index[J]));
        if (Scale && Ctx.constWords(Scale).front() <= 1)
          Extra += Blocks;
        if (J - I == 2)
          Extra += 3 * (Words + Blocks);
        else if (literal(Ctx, Column(Index[I])) != Scale)
          Extra += Words + Blocks;
      }
      Steps.push_back({I, K, J, Local});
    };
    Plan(Plan, 0, N - 1);
    if (!Budget.canConsume(Work))
      return E;
    Budget.consume(Work);
    // Multiplication by a single logical shift may project to
    // a fresh full-width mask rather than reuse the scale.
    const bool Change = Mask && Ctx.op(S) != SymOp::LShr &&
                        readingCost(Ctx, S) < Cost &&
                        (Ctx.op(S) != SymOp::Add || Ctx.numOperands(S) == 2) &&
                        Budget.canConsume(Extra);
    if (Change)
      Budget.consume(Extra);
    auto Times = [&](SymRef V, SymRef Factor, size_t Copies) {
      for (size_t I = 0; I < Copies; ++I)
        V = V ? Ctx.mkMul(V, Factor) : Factor;
      return V;
    };
    std::array<SymRef, MaxDegree + 1> Values;
    for (size_t I = 0; I < N; ++I)
      Values[I] = literal(Ctx, Column(Index[I]));
    for (auto [I, K, J, Local] : Steps) {
      auto L = Times(Values[I], X, Index[J] - Index[K]);
      auto R = Times(Values[K + 1], Y, Index[K + 1] - Index[I]);
      auto V = Ctx.mkAdd(L, R);
      if (Change && Local) {
        auto T = local(Ctx, X, S, Column(Index[I]), Column(Index[J]));
        if (readingScore(Ctx, T) < readingScore(Ctx, V))
          V = T;
      }
      Values[I] = V;
    }
    return Times(Times(Values[0], X, Degree - Index[N - 1]), Y, Index[0]);
  }

  // If A and B are both present on separate pure powers, it
  // can be cheaper to reduce each power before joining them.
  SymRef parity(SymContext &Ctx, SymRef E, WorkBudget &Budget) const {
    const unsigned W = Ctx.width(E);
    if (First || Last != Degree || Ctx.numOperands(E) != 2 || W > Degree ||
        (Degree & 1) || W > 6 || !Budget.canConsume(2 * Degree))
      return E;
    Budget.consume(2 * Degree);
    // Even words vanish. For odd X, X^2-1 is divisible by eight,
    // so all terms of degree >=2 in (1+(X^2-1))^n vanish here.
    auto Power = [&](SymRef X, size_t J) {
      auto K = Ctx.operand(Terms[J], 0);
      const uint64_t C = Ctx.isConst(K) ? Ctx.constWords(K).front() : 1;
      const auto N = Degree / 2;
      auto Y = Ctx.mkMul({Ctx.mkConst(W, C * N), X, X});
      return Ctx.mkMul(Ctx.mkAnd(X, Ctx.mkOne(W)),
                       Ctx.mkAdd(Y, Ctx.mkConst(W, C * (1 - N))));
    };
    auto L = Power(A, 0);
    auto R = Power(B, Degree);
    return Ctx.mkAdd(L, R);
  }

  // Repeated copies cost more than a single shared edge in a printed
  // expression. Pull all common copies out of the two products at once.
  static SymRef join(SymContext &Ctx, SymRef L, SymRef R, SymRef Factor) {
    if (!L || !R)
      return L ? L : R;
    auto Count = [&](SymRef V) -> size_t {
      return Ctx.op(V) == SymOp::Mul ? llvm::count(Ctx.operands(V), Factor) : 0;
    };
    const size_t Copies = std::min(Count(L), Count(R));
    if (!Copies)
      return Ctx.mkAdd(L, R);
    auto Drop = [&](SymRef V) {
      llvm::SmallVector<SymRef, MaxDegree + 1> P;
      size_t Left = Copies;
      for (auto X : Ctx.operands(V)) {
        if (X == Factor && Left)
          --Left;
        else
          P.push_back(X);
      }
      return P.empty() ? Ctx.mkOne(Ctx.width(V)) : Ctx.mkMul(P);
    };
    auto X = Drop(L);
    auto Y = Drop(R);
    llvm::SmallVector<SymRef, MaxDegree + 1> P(Copies, Factor);
    P.push_back(Ctx.mkAdd(X, Y));
    return Ctx.mkMul(P);
  }

  // Try a factorization by consecutive nonzero powers. Adjacent powers
  // become a linear form in A,B or in S and one mask. Disjointness can
  // make the interior of a wide triangle sparse even for small degrees.
  SymRef split(SymContext &Ctx, SymRef E, SymRef S, const MBAOptions &Opts,
               WorkBudget &Budget) const {
    const auto W = Ctx.width(E);
    if (W > 64 || !Budget.canConsume(Degree + 1) ||
        (Ctx.op(S) == SymOp::Add && Ctx.numOperands(S) > 2))
      return E;
    struct Table {
      size_t At[MaxDegree + 1];
      uint64_t Weight[MaxDegree + 1];
      SymRef Best[MaxDegree + 1][MaxDegree + 1];
    };
    if (Opts.MaxTableBytes < sizeof(Table) + sizeof(*this))
      return E;
    Table T{};
    size_t N = 0;
    Budget.consume(Degree + 1);
    auto Scale = [&](uint64_t K, size_t I) {
      const size_t Z = std::min(I, Degree - I);
      if (Z >= W)
        return uint64_t(0);
      const uint64_t M = llvm::maskTrailingOnes<uint64_t>(W - Z);
      if ((K & M) <= 1)
        return K & M;
      return (K & M) == M ? ~uint64_t(0) : K;
    };
    for (size_t I = First; I <= Last; ++I) {
      if (!Terms[I])
        continue;
      auto X = Ctx.operand(Terms[I], 0);
      auto K = Scale(Ctx.isConst(X) ? Ctx.constWords(X).front() : 1, I);
      if (!K)
        continue;
      T.At[N] = I;
      T.Weight[N++] = K;
    }
    if (!N)
      return Ctx.mkZero(W);
    const size_t Splits = N * (N - 1) * (N + 1) / 6;
    size_t Work = N + Splits;
    for (size_t I = 1; I < N; ++I)
      if (T.At[I] == T.At[I - 1] + 1) {
        auto Sum = T.Weight[I] + T.Weight[I - 1];
        Work += 2 + bool(OtherInput) + !Scale(Sum, T.At[I]) +
                !Scale(Sum, T.At[I - 1]);
      }
    // Factoring the carrier also needs a split into two intervals
    // of at least two terms each.
    if (N >= 4)
      Work += 2 * (N - 1) * (N - 2) * (N - 3) / 6;
    if (!Budget.canConsume(Work))
      return E;
    Budget.consume(Work);
    auto Times = [&](SymRef V, SymRef Factor, size_t Copies) {
      if (!Copies)
        return V;
      llvm::SmallVector<SymRef, MaxDegree + 1> P(Copies, Factor);
      P.push_back(V);
      return Ctx.mkMul(P);
    };
    for (size_t I = 0; I < N; ++I)
      T.Best[I][I] = Ctx.mkConst(W, T.Weight[I]);
    for (size_t Len = 1; Len < N; ++Len)
      for (size_t I = 0; I + Len < N; ++I) {
        const size_t J = I + Len;
        auto &Out = T.Best[I][J];
        auto Offer = [&](SymRef V) {
          if (!Out || readingScore(Ctx, V) < readingScore(Ctx, Out))
            Out = V;
        };
        for (size_t K = I; K < J; ++K) {
          auto Left = Times(T.Best[I][K], A, T.At[J] - T.At[K]);
          auto Right = Times(T.Best[K + 1][J], B, T.At[K + 1] - T.At[I]);
          Offer(I < K && K + 1 < J ? join(Ctx, Left, Right, S)
                                   : Ctx.mkAdd(Left, Right));
        }
        if (T.At[J] - T.At[I] == 1) {
          auto Form = [&](size_t X, size_t Y, SymRef V) {
            auto K = Scale(T.Weight[Y] - T.Weight[X], T.At[Y]);
            return Ctx.mkAdd(Ctx.mkMul(T.Best[X][X], S),
                             Ctx.mkMul(Ctx.mkConst(W, K), V));
          };
          Offer(Form(I, J, B));
          Offer(Form(J, I, A));
          // 2*(S&G)-S = G-(S^G).
          const auto Sum = T.Weight[J] + T.Weight[I];
          if (Ctx.numOperands(S) <= MaxDegree &&
              Ctx.numOperands(Mask) <= MaxDegree &&
              (!Scale(Sum, T.At[J]) || !Scale(Sum, T.At[I]))) {
            auto Other = Ctx.mkXor(S, Mask);
            auto U = Left ? Mask : Other, V = Left ? Other : Mask;
            if (!Scale(Sum, T.At[J]))
              Offer(Ctx.mkMul(T.Best[I][I], Ctx.mkSub(U, V)));
            if (!Scale(Sum, T.At[I]))
              Offer(Ctx.mkMul(T.Best[J][J], Ctx.mkSub(V, U)));
          }
          if (OtherInput) {
            auto U = Left ? Mask : OtherInput, V = Left ? OtherInput : Mask;
            auto Both = Ctx.mkAnd(U, V);
            Offer(Ctx.mkAdd({Ctx.mkMul(T.Best[I][I], U),
                             Ctx.mkMul(T.Best[J][J], V),
                             Ctx.mkMul(Ctx.mkConst(W, -Sum), Both)}));
          }
        }
      }
    return Times(Times(T.Best[0][N - 1], A, Degree - T.At[N - 1]), B, T.At[0]);
  }
};

struct PackedRow {
  PowerWindows Layout;
  std::array<uint64_t, MaxDegree + 1> Values{};
  bool build(const SymContext &Ctx, unsigned Width, const PartitionPowers &P,
             WorkBudget &Budget, size_t Steps, size_t Words) {
    llvm::SmallVector<llvm::ArrayRef<uint64_t>, MaxDegree + 1> Data;
    llvm::SmallVector<SymRef, MaxDegree + 1> Seen;
    std::array<unsigned, MaxDegree + 1> Slot{};
    for (size_t I = P.First; I <= P.Last; ++I) {
      if (!P.Terms[I])
        continue;
      auto V = Ctx.operand(P.Terms[I], 0);
      if (!Ctx.isConst(V)) {
        Values[I] = 1;
        continue;
      }
      auto Id = llvm::find(Seen, V);
      Slot[I] = unsigned(Id - Seen.begin()) + 1;
      if (Id == Seen.end()) {
        Seen.push_back(V);
        Data.push_back(Ctx.constWords(V));
      }
    }
    const size_t Blocks = llvm::divideCeil(Words, PowerWindows::Block);
    const size_t Probe = Data.empty() ? 1 : Data.size() * (1 + Blocks);
    if (Steps + Probe >= Words * Steps || !Budget.canConsume(Steps + Probe))
      return false;
    Budget.consume(Probe);
    if (!Layout.collect(Width, Data))
      return false;
    std::array<uint64_t, MaxDegree + 1> Packed;
    for (size_t I = 0; I < Data.size(); ++I)
      Packed[I] = Layout.pack(Data[I]);
    for (size_t I = P.First; I <= P.Last; ++I)
      if (Slot[I])
        Values[I] = Packed[Slot[I] - 1];
    return true;
  }
};

// Contributions are stored before any new full-width literal is
// constructed. L and H specify the exponents of B covered by a term;
// for L==H there is no power of the shared word.
struct Contribution {
  llvm::APInt Scale;
  size_t L, H, Level;
};

struct PowerExpansion {
  SymContext &Ctx;
  const PartitionPowers &Row;
  WorkBudget &Budget;
  const unsigned Width;
  const size_t Span = Row.Last - Row.First;
  const size_t Pairs = Span / 2;
  const size_t FullWords = llvm::APInt::getNumWords(Width);
  unsigned W = Width;
  size_t Words = FullWords;
  PackedRow Packed{};
  llvm::SmallVector<Contribution, MaxDegree + 1> Parts{};
  llvm::SmallVector<llvm::APInt, MaxDegree / 2 + 1> Layers{};
  std::array<uint64_t, MaxDegree / 2 + 1> Choose{};
  bool Different = false;

  // Full precision may be needed when a packed probe fails. Also cover
  // the coefficient scratch used by the structural fallback.
  static size_t storage(unsigned Width) {
    const size_t Words = llvm::APInt::getNumWords(Width);
    return sizeof(PartitionPowers) + sizeof(PowerExpansion) +
           (MaxDegree + 1 + MaxDegree / 2 + 6) * sizeof(uint64_t) * Words;
  }

  // An omitted monomial contributes zero; an omitted scale contributes
  // one. Equal interned literals allow both sides to share the arithmetic.
  bool same(size_t I, size_t J) const {
    if (bool(Row.Terms[I]) == bool(Row.Terms[J]) &&
        Row.literal(Ctx, I) == Row.literal(Ctx, J))
      return true;
    if (!Row.Mask || Width > 64)
      return false;
    const size_t Zeros = std::min(I, Row.Degree - J);
    if (Zeros >= Width)
      return true;
    auto Value = [&](size_t K) -> uint64_t {
      if (auto X = Row.literal(Ctx, K))
        return Ctx.constWords(X).front();
      return Row.Terms[K] ? 1 : 0;
    };
    return Zeros && !((Value(I) ^ Value(J)) &
                      llvm::maskTrailingOnes<uint64_t>(Width - Zeros));
  }

  llvm::APInt read(size_t I) const {
    if (W != Width)
      return llvm::APInt(W, Packed.Values[I]);
    auto C = Row.literal(Ctx, I);
    return C ? Ctx.constValue(C) : llvm::APInt(W, Row.Terms[I] ? 1 : 0);
  }

  // Each live inner layer may subtract one product at each later
  // level. Reserve their work before trying optional orientation probes.
  bool prepare(size_t Spare) {
    Different = !same(Row.First, Row.Last);
    if (Different && Span == 1)
      return false;
    size_t Asymmetric = 0;
    for (size_t I = 1; I <= Pairs; ++I)
      if (!same(Row.First + I, Row.Last - I))
        ++Asymmetric;
    // Disagreement in every inner pair can force many separate
    // monomials. Prefer the structural split before scanning wide
    // coefficients unless the endpoints suggest a linear factor.
    if (Width > 64 && !Different && Asymmetric > 1 &&
        Asymmetric == (Span - 1) / 2)
      return false;
    const size_t Steps = 1 + 2 * Pairs + (Different ? 4 : 0) + Asymmetric;
    constexpr size_t Scratch =
        (MaxDegree + 1) * sizeof(uint64_t) +
        2 * (MaxDegree + 1) *
            (sizeof(uint64_t) + sizeof(llvm::ArrayRef<uint64_t>));
    if (Width > 64 && Spare >= Scratch &&
        Packed.build(Ctx, Width, Row, Budget, Steps, Words)) {
      W = Packed.Layout.Bits;
      Words = 1;
    }
    if (linear())
      return true;
    const size_t Extra = Pairs ? Pairs * (Pairs - 1) : 0;
    if (!Budget.canConsume((Steps + Extra) * Words))
      return false;
    Budget.consume(Steps * Words);
    peel();
    return true;
  }

  void emit(const llvm::APInt &Scale, size_t L, size_t H) {
    // Disjoint halves cannot both be odd. Shared but overlapping masks
    // have no such guarantee and retain all bits of every coefficient.
    const size_t Min = Row.Mask ? std::min(L, Row.Degree - H) : 0;
    if (size_t(Scale.countr_zero()) + Min >= W)
      return;
    auto Effective = Scale;
    if (W <= 64 && Min) {
      if (size_t((Scale - 1).countr_zero()) + Min >= W)
        Effective = 1;
      else if (size_t((Scale + 1).countr_zero()) + Min >= W)
        Effective = llvm::APInt::getAllOnes(W);
    }
    Parts.push_back({std::move(Effective), L, H, Layers.size()});
  }

  // An unequal inner pair may still share a layer if the following
  // pair has exactly its expected scale. Both residuals are retained
  // explicitly if this lookahead would starve the main recurrence.
  bool align(size_t I, llvm::APInt &Low, const llvm::APInt &High) {
    const auto L = Row.First + I, H = Row.Last - I;
    const size_t Future = Pairs * (Pairs - 1) - I * (I - 1);
    const size_t Probe = 2 * I + 4;
    if (L + 1 >= H || !same(L + 1, H - 1) || High.isZero() || Low.isZero() ||
        !Budget.canConsume((Future + Probe) * Words))
      return false;
    Budget.consume(Probe * Words);
    auto Next = read(L + 1);
    for (size_t J = 0; J < I; ++J) {
      const uint64_t C = Choose[J] * (Span - I - J) / (I + 1 - J);
      if (C)
        Next -= Layers[J] * C;
    }
    auto Fits = [&](const llvm::APInt &V) {
      return size_t((Next - V * (H - L)).countr_zero()) +
                 (Row.Mask ? std::min(L + 1, Row.Degree - H + 1) : 0) >=
             W;
    };
    if (Fits(Low)) {
      emit(High - Low, H, H);
      return true;
    }
    if (!Fits(High))
      return false;
    emit(Low - High, L, L);
    Low = High;
    return true;
  }

  // A different scale at each endpoint may be a single linear
  // factor times the remaining power. Check every interior column.
  bool linear() {
    if (!Different || Span < 3 || same(Row.First + 1, Row.Last - 1) ||
        !Budget.canConsume((2 + 3 * (Span - 1)) * Words))
      return false;
    Budget.consume(2 * Words);
    auto A = read(Row.First), B = read(Row.Last);
    uint64_t Prev = 1;
    for (size_t I = 1; I < Span; ++I) {
      Budget.consume(3 * Words);
      auto C = Prev * (Span - I) / I;
      if (read(Row.First + I) != A * C + B * Prev)
        return false;
      Prev = C;
    }
    emit(A, Row.First, Row.Last - 1);
    emit(B, Row.First + 1, Row.Last);
    return true;
  }

  // With a second symmetric layer, the adjacent cell no longer tells
  // us which endpoint carries the correction. Subtract its contribution
  // from the next cell before choosing a side.
  bool preferLast(const llvm::APInt &A, const llvm::APInt &B) {
    const auto First = Row.First, Last = Row.Last;
    if (!Row.Terms[First + 1] && !Row.Terms[Last - 1] && B.isOne())
      return true;
    auto Low = read(First + 1);
    if (Low == B * Span && (!A.isOne() || read(Last - 1) != A * Span))
      return true;
    if (Span < 4 || !same(First + 1, Last - 1) || !same(First + 2, Last - 2) ||
        !Budget.canConsume((4 + Pairs * (Pairs - 1)) * Words))
      return false;
    Budget.consume(4 * Words);
    auto Target = Low * (Span - 2) - read(First + 2);
    const uint64_t Delta = Span * (Span - 3) / 2;
    return Target == B * Delta && Target != A * Delta;
  }

  // Peel one symmetric row at a time. With the common powers of A
  // and B outside, layer j is
  //
  //   K[j] (A B)^j (A+B)^(Span-2j).
  //
  // It contributes K[j] choose(Span-2j, i-j) to both cells of pair i.
  // Later layers cannot reach this pair. Keep an asymmetric remainder
  // as separate monomials instead of guessing a common coefficient.
  void peel() {
    const size_t First = Row.First, Last = Row.Last;
    auto Base = read(First);
    if (Different) {
      auto Other = read(Last);
      if (preferLast(Base, Other)) {
        emit(Base - Other, First, First);
        Base = std::move(Other);
      } else
        emit(Other - Base, Last, Last);
    }
    emit(Base, First, Last);
    Layers.push_back(std::move(Base));
    // Exact integer recurrence before multiplication in the word ring.
    Choose[0] = 1;
    for (size_t I = 1; I <= Pairs; ++I) {
      Choose[0] = Choose[0] * (Span - I + 1) / I;
      auto Expected = Layers.front() * Choose[0];
      for (size_t J = 1; J < I; ++J) {
        if (Layers[J].isZero())
          continue;
        Budget.consume(2 * Words);
        Choose[J] = Choose[J] * (Span - I - J + 1) / (I - J);
        Expected += Layers[J] * Choose[J];
      }
      auto L = First + I, H = Last - I;
      auto Low = read(L) - Expected;
      if (!same(L, H)) {
        auto High = read(H) - Expected;
        if (!align(I, Low, High)) {
          emit(Low, L, L);
          emit(High, H, H);
          Layers.emplace_back(W, 0);
          continue;
        }
      }
      emit(Low, L, H);
      Layers.push_back(std::move(Low));
      Choose[I] = 1;
    }
  }

  // The packed image of a value is unique on the window family.
  // Reuse existing literals first, then charge and expand each new
  // value once. A unit coefficient on a product needs no literal.
  using Scales = std::array<SymRef, MaxDegree + 1>;
  bool expand(Scales &Values) {
    // Reuse one buffer. Charge each window plus contiguous blocks
    // for writing the gaps and interning the assembled word.
    const size_t Fill = Packed.Layout.Spans.size() +
                        2 * llvm::divideCeil(FullWords, PowerWindows::Block);
    llvm::SmallVector<std::pair<uint64_t, SymRef>, MaxDegree + 1> New;
    std::array<size_t, MaxDegree + 1> Slot{};
    for (auto [N, Part] : llvm::enumerate(Parts)) {
      auto &[Scale, L, H, Level] = Part;
      if (Scale.isOne() &&
          (H > L || L != Row.First + Level || H != Row.Last - Level))
        continue;
      const uint64_t Bits = Scale.getZExtValue();
      for (size_t I = Row.First; I <= Row.Last; ++I)
        if (Packed.Values[I] == Bits && (Values[N] = Row.literal(Ctx, I)))
          break;
      if (Values[N])
        continue;
      auto It =
          llvm::find_if(New, [&](const auto &P) { return P.first == Bits; });
      Slot[N] = size_t(It - New.begin()) + 1;
      if (It == New.end())
        New.push_back({Bits, {}});
    }
    if (!Budget.canConsume(New.size() * Fill))
      return false;
    Budget.consume(New.size() * Fill);
    if (New.empty())
      return true;
    llvm::SmallVector<uint64_t, 8> Buffer;
    Buffer.resize_for_overwrite(FullWords);
    for (auto &[Bits, V] : New) {
      Packed.Layout.unpack(Bits, Buffer);
      V = Ctx.mkConst(llvm::APInt(Width, Buffer));
    }
    for (size_t I = 0; I < Parts.size(); ++I)
      if (Slot[I])
        Values[I] = New[Slot[I] - 1].second;
    return true;
  }

  SymRef term(const Contribution &Part, SymRef S, SymRef K) const {
    const auto &[Scale, L, H, At] = Part;
    const size_t Degree = Row.Degree, First = Row.First, Last = Row.Last;
    const auto A = Row.A, B = Row.B, Mask = Row.Mask;
    const size_t Min = Mask ? std::min(L, Degree - H) : 0;
    llvm::SmallVector<SymRef, MaxDegree + 1> Factors;
    if (Mask && Scale.isMinSignedValue()) {
      // Only parity survives. A*S is A modulo two, B*S is B.
      // An exterior factor will already supply that bit.
      if (!First && Last == Degree)
        Factors.push_back(H < Degree ? A : L ? B : S);
    } else {
      Factors.append(Last - H - At, A);
      Factors.append(L - First - At, B);
      size_t Copies = H - L;
      // For even S both A and B are even. For odd S only the
      // low W-ctz(K)-Min bits of S^Copies can survive.
      const size_t Live = W - Scale.countr_zero();
      if (Mask && Live <= Degree) {
        const size_t Odd = Live - Min;
        const size_t Period = Odd == 1 ? 1u : Odd <= 3 ? 2u : 1u << (Odd - 2);
        Copies -= std::min(Copies, Degree - Live) / Period * Period;
      }
      Factors.append(Copies, S);
    }
    if (Factors.empty() || !Scale.isOne()) {
      assert((K || W == Width) && "packed scales must be expanded first");
      Factors.push_back(K ? K : Ctx.mkConst(Scale));
    }
    return Factors.size() == 1 ? Factors.front() : Ctx.mkMul(Factors);
  }

  SymRef reconstruct(SymRef S) {
    const auto A = Row.A, B = Row.B;
    Scales Values{};
    if (W != Width && !expand(Values))
      return {};
    std::array<SymRef, MaxDegree / 2 + 1> Columns{};
    SymRef Correction, CommonMask;
    for (auto [I, Part] : llvm::enumerate(Parts)) {
      auto T = term(Part, S, Values[I]);
      if (Different && !Part.Level && Part.L == Part.H) {
        Correction = T;
        CommonMask = Part.L == Row.First ? A : B;
        continue;
      }
      auto &C = Columns[Part.Level];
      C = PartitionPowers::join(Ctx, C, T, S);
    }
    // Each inner layer shares one extra copy of AB. Nest from
    // the centre outward, including the asymmetric remainders.
    SymRef Answer;
    for (size_t I = Pairs + 1; I; --I) {
      if (Answer)
        Answer = Ctx.mkMul({A, B, Answer});
      if (I == 1 && Correction) {
        // The interior can share a factor either with the correction
        // or with the low layer. Compare both associations.
        auto T = PartitionPowers::join(Ctx, Correction, Answer, CommonMask);
        auto V = PartitionPowers::join(Ctx, Columns[0], T, S);
        if (Answer && Ctx.op(Answer) == SymOp::Mul &&
            llvm::is_contained(Ctx.operands(Answer), S)) {
          auto U = PartitionPowers::join(Ctx, Columns[0], Answer, S);
          auto Other = Ctx.mkAdd(Correction, U);
          if (readingScore(Ctx, Other) < readingScore(Ctx, V))
            V = Other;
        }
        Answer = V;
      } else
        Answer = PartitionPowers::join(Ctx, Columns[I - 1], Answer, S);
    }
    if (!Answer)
      Answer = Ctx.mkZero(Width);
    else if (Row.First || Row.Last != Row.Degree) {
      llvm::SmallVector<SymRef, MaxDegree + 1> Common;
      Common.append(Row.Degree - Row.Last, A);
      Common.append(Row.First, B);
      Common.push_back(Answer);
      Answer = Ctx.mkMul(Common);
    }
    return Answer;
  }
};

// Sharing an existing scale between two separated powers can be
// cheaper than spelling every correction, even when the row is sparse.
SymRef shareScale(SymContext &Ctx, const PartitionPowers &Row, SymRef E,
                  WorkBudget &Budget) {
  const size_t Span = Row.Last - Row.First;
  if (Ctx.numOperands(E) != 2 || Span < 2)
    return {};
  auto K = Row.literal(Ctx, Row.First);
  if (!K || K != Row.literal(Ctx, Row.Last))
    return {};
  const size_t Work = llvm::divideCeil(llvm::APInt::getNumWords(Ctx.width(E)),
                                       limits::kSynthesisMaskBlockLimbs);
  if (!Budget.canConsume(Work))
    return {};
  Budget.consume(Work);
  auto L = Ctx.mkMul(llvm::SmallVector<SymRef, MaxDegree>(Span, Row.A));
  auto R = Ctx.mkMul(llvm::SmallVector<SymRef, MaxDegree>(Span, Row.B));
  llvm::SmallVector<SymRef, MaxDegree + 1> P{K, Ctx.mkAdd(L, R)};
  P.append(Row.Degree - Row.Last, Row.A);
  P.append(Row.First, Row.B);
  return Ctx.mkMul(P);
}

SymRef recover(SymContext &Ctx, const PartitionPowers &Row, SymRef E, SymRef S,
               const MBAOptions &Opts, WorkBudget &Budget) {
  SymRef Out = E;
  auto Offer = [&](SymRef T) {
    if (T && readingScore(Ctx, T) < readingScore(Ctx, Out))
      Out = T;
  };
  const auto Width = Ctx.width(E);
  {
    PowerExpansion P{Ctx, Row, Budget, Width};
    if (P.prepare(Opts.MaxTableBytes - P.storage(Width))) {
      Offer(P.reconstruct(S));
    }
  }
  Offer(shareScale(Ctx, Row, E, Budget));
  // On small words, factoring intervals of nonzero powers can beat
  // the symmetric form. Do not reopen a lone product without residuals.
  if (Row.Mask && Width <= 64) {
    if (Out == E || Ctx.op(Out) == SymOp::Add ||
        (Ctx.op(Out) == SymOp::Mul &&
         llvm::any_of(Ctx.operands(Out), [&](SymRef X) {
           return X != S && Ctx.op(X) == SymOp::Add;
         })))
      Offer(Row.split(Ctx, E, S, Opts, Budget));
    if (Out == E)
      Offer(Row.parity(Ctx, E, Budget));
  } else if ((Out == E || Ctx.op(Out) == SymOp::Add) &&
             (Ctx.numOperands(E) > 2 || Row.First || Row.Last != Row.Degree))
    Offer(Row.group(Ctx, E, Out, Budget));
  return Out;
}

} // namespace

SymRef foldPartitionPowers(SymContext &Ctx, SymRef E, const MBAOptions &Opts,
                           WorkBudget &Budget, ProductFold &Status) {
  const auto N = Ctx.numOperands(E);
  if (N < 2 || N > MaxDegree + 1 || !Budget.canConsume(2 * N) ||
      Opts.MaxTableBytes < PowerExpansion::storage(Ctx.width(E)))
    return E;
  PartitionPowers Row;
  if (!Row.collect(Ctx, E) || !Budget.canConsume(Row.Edges + 1))
    return E;
  // Charge the row once, regardless of which alternative wins.
  Budget.consume(Row.Edges);
  const bool Complete = !Budget.unlimited() && Row.complete(Ctx);
  Row.condition(Ctx);
  const auto S = Row.Mask ? Row.Inputs.Source : Ctx.mkAdd(Row.A, Row.B);
  auto Original = E;
  if (Row.Remainder) {
    llvm::SmallVector<SymRef, MaxDegree + 1> Terms;
    for (auto T : Row.Terms)
      if (T)
        Terms.push_back(T);
    E = Ctx.mkAdd(Terms);
  }
  auto Out = recover(Ctx, Row, E, S, Opts, Budget);
  if (Out == E)
    return Original;
  if (Row.Remainder) {
    Out = Ctx.mkAdd(Out, Row.Remainder);
    if (readingScore(Ctx, Out) >= readingScore(Ctx, Original))
      return Original;
  }
  if (Complete)
    Status = ProductFold::Complete;
  return Out;
}

} // namespace neverd::symbolic::detail
