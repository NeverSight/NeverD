//===- SymMBAPartitionPowers.cpp - Powers of masked words ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover homogeneous polynomials in A and B as powers of A+B, using
/// whole-word arithmetic. Only complementary selectors permit replacing
/// A+B by their shared input or ignoring unobservable carries. Small Boolean
/// tables can establish a common spelling for equivalent input words.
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
#include <limits>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::symbolic::detail {
namespace {

constexpr size_t MaxDegree = limits::kMaxSliceProductFactors;
// Up to two full spellings of a row can overlap. Only the proved
// exponent slots, not the number of products read, bound the solver.
constexpr size_t MaxProducts = 2 * (MaxDegree + 1);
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
// most 1+choose(8,4)=71. For the quadratic check below substitute
// the first residual back into the comparison at i. With p=choose(n-2,i-1)
// the weights on columns 0,1,n,i are
//   choose(n-1,i)-(n-1)p, p, choose(n-1,i-1)-p, -1.
// For 2<=i<n the maximum absolute sums for n=3..8 are 4,7,15,31,66,141.
// Comparing with a unit can add one.
//
// Let p be the last change before a gap. For each column the low
// part through k repeated pairs is x + 2^p c (4^k-1)/3. The bit
// at p+1 repeats p-1, so x/2^p and c/3 share their first fractional
// bit and differ by at most 1/2. Start at p>=1 for an implicit unit.
// For the corresponding weighted sums X,C the carry after k pairs is
//   floor(C/3 + (X/2^p-C/3)/4^k).
// After four pairs the error has fixed sign and magnitude at most
// 142/(2*256)<1/3. The carry is stable, so the fifth pair repeats.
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
    if (Op == SymOp::AShr || Op == SymOp::LShr || Op == SymOp::Shl) {
      // Stacked right shifts may still project to a shorter view,
      // including a constant when the counts add up to the width.
      auto Input = Ctx.operand(Child, 0);
      auto Inner = Ctx.op(Input);
      if (Op != SymOp::Shl && (Inner == SymOp::AShr || Inner == SymOp::LShr))
        return false;
      return Ctx.isConst(Ctx.operand(Child, 1)) && Self(Self, Input);
    }
    if (!isBitwise(Op) && Op != SymOp::Not && Op != SymOp::Extract &&
        Op != SymOp::ZExt && Op != SymOp::SExt &&
        !(Op == SymOp::Add && Ctx.numOperands(Child) == 2))
      return false;
    return llvm::all_of(Ctx.operands(Child),
                        [&](SymRef X) { return Self(Self, X); });
  };
  return Simple(Simple, V);
}

// Products are sorted. Count the leading factor in a product
// with at most two runs, or return zero on a third factor. Equal
// endpoints prove a whole interval; count only the interior probes.
size_t leadingRun(llvm::ArrayRef<SymRef> Factors, size_t &Edges) {
  const auto X = Factors.front(), Y = Factors.back();
  if (X == Y)
    return Factors.size();
  size_t Lo = 0, Hi = Factors.size() - 1;
  while (Lo + 1 < Hi) {
    ++Edges;
    const size_t Mid = (Lo + Hi) / 2;
    if (Factors[Mid] == X)
      Lo = Mid;
    else if (Factors[Mid] == Y)
      Hi = Mid;
    else
      return 0;
  }
  return Hi;
}

// Coefficients of A^(d-i) B^i, indexed by i. The structural probe
// examines at most d+1 products and never opens a masked operand.
struct PartitionPowers {
  SymRef A, B, Mask, OtherInput, Remainder, Proven;
  bool Left = true, Independent = false;
  MaskPair Inputs;
  BooleanColumns Verified;
  size_t Degree = 0, Edges = 0, Entries = 0;
  std::array<SymRef, MaxDegree + 1> Weights{};
  size_t First = MaxDegree, Last = 0;

  // Keep only the leading factor. A missing entry has weight zero,
  // a nonliteral has weight one. Combined coefficients need no product.
  bool record(size_t K, SymRef Leading) {
    if (Weights[K])
      return false;
    ++Entries;
    Weights[K] = Leading;
    First = std::min(First, K);
    Last = std::max(Last, K);
    return true;
  }

  bool collect(const SymContext &Ctx, llvm::ArrayRef<SymRef> Terms,
               size_t MinDegree = 3) {
    const size_t N = Terms.size();
    // A row represents C[i] A^(d-i) B^i. Reject other factors before
    // constructing a coefficient table. Missing entries are zeros.
    for (auto Term : Terms) {
      if (Ctx.op(Term) != SymOp::Mul || Ctx.numOperands(Term) < MinDegree)
        return false;
      auto Factors = Ctx.operands(Term);
      if (Ctx.isConst(Factors.front()))
        Factors = Factors.drop_front();
      if (!Degree) {
        Degree = Factors.size();
        if (Degree < MinDegree || Degree > MaxDegree || N > Degree + 1)
          return false;
      } else if (Factors.size() != Degree)
        return false;
      // The product holding an independent inner sum can sort before
      // either pure endpoint. It cannot nominate a masked axis.
      if (!B && (Ctx.op(Factors.front()) == SymOp::Add ||
                 Ctx.op(Factors.back()) == SymOp::Add)) {
        if (Remainder)
          return false;
        Remainder = Term;
        Edges += 2;
        continue;
      }
      if (!A) {
        A = Factors.front();
        if (Ctx.op(A) != SymOp::And || Ctx.numOperands(A) != 2 ||
            Ctx.isConst(Ctx.operand(A, 0)))
          return false;
      }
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
        const auto Count = leadingRun(Factors, Edges);
        Exact = Count != 0;
        K = X == A ? Degree - Count : Count;
      }
      if (!Exact) {
        if (Remainder)
          return false;
        Remainder = Term;
        continue;
      }
      if (!record(K, Ctx.operand(Term, 0)))
        return false;
    }
    if (!B || First >= Last || !Inputs.find(Ctx, A, B))
      return false;
    if (!isDirectComplement(Ctx, Inputs.First, Inputs.Second))
      return !Remainder && N > 2;
    return bindMask(Ctx);
  }

  bool bindMask(const SymContext &Ctx) {
    if (Ctx.op(Inputs.Source) == SymOp::Mul)
      return false;
    Left = Ctx.op(Inputs.First) != SymOp::Not;
    Mask = Left ? Inputs.First : Inputs.Second;
    return true;
  }

  // Even a shallow word can contain an entire parity of products.
  bool hasParityProducts(const SymContext &Ctx) const {
    auto V = Inputs.Source;
    if (Ctx.op(V) == SymOp::Not)
      V = Ctx.operand(V, 0);
    return Ctx.op(V) == SymOp::Xor &&
           llvm::count_if(Ctx.operands(V), [&](SymRef X) {
             return Ctx.op(X) == SymOp::And;
           }) >= 2;
  }

  // Test the original words and every extra factor, not just the
  // positive selector. Overlapping masks also retain their other input.
  bool complete(const SymContext &Ctx, SymRef Shared = {}) const {
    if ((Inputs.Source != Shared && !simpleInput(Ctx, Inputs.Source)) ||
        !simpleInput(Ctx, Inputs.First) ||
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
    auto V = Weights[K];
    return V && Ctx.isConst(V) ? V : SymRef{};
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
    // Accumulate the coefficient differences together. A missing
    // literal is one. Two 32-bit digits leave room for signed carries
    // without double-width arithmetic. Drop only the final carry.
    const unsigned Words = llvm::APInt::getNumWords(Width);
    auto K = [&](size_t N) {
      auto V = literal(Ctx, N);
      return V ? Ctx.constWords(V) : llvm::ArrayRef<uint64_t>();
    };
    auto U = K(I), V = K(J), Mid = K((I + J) / 2);
    llvm::SmallVector<uint64_t, 8> Linear, Square;
    if (!Pair)
      Linear.resize_for_overwrite(Words);
    Square.resize_for_overwrite(Words);
    int64_t D = 0, F = 0;
    for (unsigned At = 0; At < Words; ++At) {
      uint64_t L = 0, H = 0;
      for (unsigned Shift : {0u, 32u}) {
        auto Digit = [&](llvm::ArrayRef<uint64_t> Data) -> int64_t {
          if (Data.empty())
            return !At && !Shift;
          return uint32_t(Data[At] >> Shift);
        };
        auto A = Digit(U), B = Digit(V);
        if (Pair)
          F += A - B;
        else {
          auto C = Digit(Mid);
          D += C - 2 * B;
          F += A + B - C;
          L |= uint64_t(uint32_t(D)) << Shift;
          D >>= 32;
        }
        H |= uint64_t(uint32_t(F)) << Shift;
        F >>= 32;
      }
      if (!Pair)
        Linear[At] = L;
      Square[At] = H;
    }
    auto R = Ctx.mkMul(Ctx.mkConst(llvm::APInt(Width, Square)), X);
    if (Pair)
      return Ctx.mkAdd(Scale(J, S), R);
    auto Head = Scale(J, Ctx.mkMul(S, S));
    auto L = Ctx.mkMul(Ctx.mkConst(llvm::APInt(Width, Linear)), S);
    return Ctx.mkAdd(Head, Ctx.mkMul(X, Ctx.mkAdd(L, R)));
  }

  // Split at the median nonzero power. Where the median is ambiguous,
  // use the larger gap. Each internal interval contributes each gap
  // once and its split gap a second time.
  SymRef group(SymContext &Ctx, SymRef E, SymRef Best,
               WorkBudget &Budget) const {
    const size_t N = Entries;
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
      if (!Weights[J])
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
          Extra += 7 * Blocks;
        else if (literal(Ctx, Column(Index[I])) != Scale)
          Extra += 4 * Blocks;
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
    if (First || Last != Degree || Entries != 2 || W > Degree || (Degree & 1) ||
        W > 6 || !Budget.canConsume(2 * Degree))
      return E;
    Budget.consume(2 * Degree);
    // Even words vanish. For odd X, X^2-1 is divisible by eight,
    // so all terms of degree >=2 in (1+(X^2-1))^n vanish here.
    auto Power = [&](SymRef X, size_t J) {
      auto K = Weights[J];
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
  static SymRef join(SymContext &Ctx, SymRef L, SymRef R, SymRef Factor,
                     bool NoCarry = false) {
    if (!L || !R)
      return L ? L : R;
    // A reduced power may be a single n-ary sum S. Treat this as
    // one copy of the factor too: S + S*P should never flatten S.
    const bool Sum = (L == Factor || R == Factor) &&
                     Ctx.op(Factor) == SymOp::Add &&
                     Ctx.numOperands(Factor) > 2;
    auto Count = [&](SymRef V) -> size_t {
      return Ctx.op(V) == SymOp::Mul ? llvm::count(Ctx.operands(V), Factor)
                                     : Sum && V == Factor;
    };
    const size_t Copies = std::min(Count(L), Count(R));
    if (!Copies) {
      if (!Sum)
        return Ctx.mkAdd(L, R);
      // Negation keeps both operands opaque when a carry can survive.
      if (NoCarry)
        return Ctx.mkXor(L, R);
      return Ctx.mkNeg(Ctx.mkAdd(Ctx.mkNeg(L), Ctx.mkNeg(R)));
    }
    auto Drop = [&](SymRef V) {
      if (V == Factor)
        return Ctx.mkOne(Ctx.width(V));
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
        (Ctx.op(S) == SymOp::LShr && !simpleInput(Ctx, S)) ||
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
      if (!Weights[I])
        continue;
      auto X = Weights[I];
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

// Creating a correction can relocate the operand pool. Reacquire
// the product range by root, not a saved view. Grouped is a complete
// structural fallback, including any leading literal.
struct PowerSum {
  SymRef Root;
  bool Offset;
  SymRef Grouped{};
  llvm::ArrayRef<SymRef> terms(const SymContext &Ctx) const {
    return Ctx.operands(Root).drop_front(Offset);
  }
};

// Two products sharing an axis still admit exact factoring
// when the remaining masks cannot be proved equal. Keep the two
// largest observed multiplicities and the terms sharing at least
// floor(degree/2) copies. No new column is inferred.
struct CommonPower {
  SymRef Axis, Left, Right;
  size_t Largest = 0, Shared = 0;
  unsigned Members = 0;
  void add(SymRef V, SymRef Term, size_t Count, size_t Middle, unsigned I) {
    if (Count >= Middle)
      Members |= 1u << I;
    if (Count <= Shared)
      return;
    Axis = V;
    if (Count > Largest) {
      std::swap(Largest, Count);
      std::swap(Left, Term);
    }
    Shared = Count;
    Right = Term;
  }
  SymRef tail(SymContext &Ctx, SymRef Term, size_t Copies) const {
    llvm::SmallVector<SymRef, MaxDegree + 1> Factors;
    // Equal factors are consecutive. Copy just the two tails
    // around the shared run, including any literal coefficient.
    auto Args = Ctx.operands(Term);
    auto First = llvm::find(Args, Axis);
    assert(First != Args.end() && size_t(Args.end() - First) >= Copies);
    Factors.append(Args.begin(), First);
    Factors.append(First + Copies, Args.end());
    assert(!Factors.empty());
    if (Factors.size() != 1)
      return Ctx.mkMul(Factors);
    auto T = Factors.front();
    // The addition builder may collect every edge of a variadic
    // masked addend. Do not open such a mask in this fallback.
    return Ctx.isConst(Ctx.operand(T, 0)) ? SymRef{} : T;
  }
  SymRef product(SymContext &Ctx) const {
    auto X = tail(Ctx, Left, Shared), Y = tail(Ctx, Right, Shared);
    if (!X || !Y)
      return {};
    llvm::SmallVector<SymRef, MaxDegree + 1> Factors(Shared, Axis);
    Factors.push_back(Ctx.mkAdd(X, Y));
    return Ctx.mkMul(Factors);
  }
  // Unlike a pair, several terms need not share their entire
  // run. Extract exactly the copies proved on every member.
  SymRef bundle(SymContext &Ctx, SymRef E, size_t Copies, size_t Count,
                const CommonPower *Peer) const {
    llvm::SmallVector<SymRef, MaxDegree + 1> Inner;
    llvm::SmallVector<SymRef, MaxProducts> Sum;
    if (Peer) {
      if (auto Product = Peer->product(Ctx))
        Sum.push_back(Product);
      else
        Peer = nullptr;
    }
    for (size_t I = 0; I < Ctx.numOperands(E); ++I) {
      auto T = Ctx.operand(E, I);
      if (Peer && Peer->uses(T))
        continue;
      if ((Members & (1u << I)) && Inner.size() < Count)
        Inner.push_back(tail(Ctx, T, Copies));
      else
        Sum.push_back(T);
    }
    assert(Inner.size() == Count);
    llvm::SmallVector<SymRef, MaxDegree + 1> Factors(Copies, Axis);
    Factors.push_back(Ctx.mkAdd(Inner));
    Sum.push_back(Ctx.mkMul(Factors));
    auto Out = Ctx.mkAdd(Sum);
    return readingScore(Ctx, Out) < readingScore(Ctx, E) ? Out : E;
  }
  bool uses(SymRef T) const { return Left == T || Right == T; }
  SymRef group(SymContext &Ctx, SymRef E, const CommonPower *Other) const {
    // A masked tail can rule out one side without ruling out the
    // other. Remove only terms whose replacement was built.
    auto A = product(Ctx);
    auto B = Other ? Other->product(Ctx) : SymRef{};
    if (!A && !B)
      return E;
    llvm::SmallVector<SymRef, MaxProducts> Sum;
    if (A)
      Sum.push_back(A);
    if (B)
      Sum.push_back(B);
    for (auto T : Ctx.operands(E))
      if (!(A && uses(T)) && !(B && Other->uses(T)))
        Sum.push_back(T);
    auto Out = Ctx.mkAdd(Sum);
    return readingScore(Ctx, Out) < readingScore(Ctx, E) ? Out : E;
  }
};

// A correction is an arithmetic identity, not a guess about
// nearby masks. Keep one unscaled difference pending so two
// endpoints may share it without cancelling either coefficient.
struct PowerCorrection {
  SymContext &Ctx;
  PartitionPowers &Row;
  llvm::ArrayRef<SymRef> Inputs;
  const MBAOptions &Limits;
  unsigned Width;
  size_t Blocks;
  SymRef Pending{};
  // A correction can expose the exact additive inverse needed by a
  // later collision. Also reuse symmetric cancellations. Keys are
  // interned literals, never truncated coefficients or column numbers.
  using Pair = std::pair<SymRef, SymRef>;
  llvm::SmallVector<Pair, MaxProducts / 2> Inverses{};

  void remember(SymRef A, SymRef B) {
    if (Blocks > 1 && Inverses.size() < MaxProducts / 2 && Ctx.isConst(A) &&
        Ctx.isConst(B))
      Inverses.emplace_back(std::minmax(A, B));
  }

  bool cancels(SymRef A, SymRef B) const {
    return !Inverses.empty() &&
           llvm::is_contained(Inverses, Pair(std::minmax(A, B)));
  }

  bool record(size_t Count, SymRef T, WorkBudget &Budget, size_t Expand) {
    if (Row.Weights[Count]) {
      // Distinct products can have the same proved exponent. Add,
      // never overwrite, their coefficients at the original width.
      auto U = Ctx.operand(T, 0), V = Row.Weights[Count];
      const bool KnownZero = cancels(U, V);
      const size_t Cost = KnownZero ? 1 : 3 * Blocks;
      if (!Budget.canConsume(Cost + Expand))
        return false;
      Budget.consume(Cost);
      SymRef Sum;
      if (!KnownZero) {
        auto Coeff = [&](SymRef K) {
          return Ctx.isConst(K) ? K : Ctx.mkOne(Width);
        };
        Sum = Ctx.mkAdd(Coeff(U), Coeff(V));
      }
      if (KnownZero || Ctx.isConstZero(Sum)) {
        if (!KnownZero)
          remember(U, V);
        // A later spelling can reopen this column. Any correction
        // to a nominated factor is independent of its weight here.
        Row.Weights[Count] = {};
        --Row.Entries;
      } else {
        auto Digits = Ctx.constWords(Sum);
        const bool Unit =
            Digits.front() == 1 &&
            llvm::all_of(Digits.drop_front(), [](uint64_t X) { return !X; });
        Row.Weights[Count] = Unit ? Row.A : Sum;
      }
    } else if (!Row.record(Count, Ctx.operand(T, 0)))
      return false;
    return true;
  }

  void trim() {
    if (!Row.Entries)
      return;
    while (!Row.Weights[Row.First])
      ++Row.First;
    while (!Row.Weights[Row.Last])
      --Row.Last;
  }

  // Bit i of the discrepant assignment selects the polarity of
  // input i in the same order used to build the truth columns.
  SymRef minterm(uint64_t Column, WorkBudget &Proof) const {
    const auto N = Inputs.size();
    Column &= llvm::maskTrailingOnes<uint64_t>(1u << N);
    const size_t Space = 4 * sizeof(uint64_t) * llvm::APInt::getNumWords(Width);
    if (!std::has_single_bit(Column) || Limits.MaxTableBytes < Space ||
        !Proof.canConsume(2 * N + (N + 1) * Blocks))
      return {};
    Proof.consume(2 * N + (N + 1) * Blocks);
    size_t Storage = Limits.MaxTableBytes - Space;
    llvm::SmallVector<SymRef, MaxDegree> Literals(Inputs);
    const unsigned Assignment = std::countr_zero(Column);
    for (auto [J, V] : llvm::enumerate(Literals)) {
      if (!Ctx.isVar(V)) {
        V = refineWordInput(Ctx, V, Proof, Storage);
        if (!V || Ctx.isConst(V))
          return {};
      }
      if (!(Assignment & (1u << J)))
        V = Ctx.mkNot(V);
    }
    auto T = Ctx.mkAnd(Literals);
    return Ctx.isConst(T) ? SymRef{} : T;
  }

  SymRef difference(SymRef Other, SymRef End, uint64_t Z, uint64_t P,
                    WorkBudget &Proof) const {
    if (auto T = minterm(Z ^ P, Proof)) {
      Row.Proven = T;
      return T;
    }
    if (!Z || !P)
      return Z ? Other : End;
    auto Expr = Ctx.mkXor(Other, End);
    auto Out = foldBooleanWord(Ctx, Expr, Limits, Proof);
    if (Out != Expr)
      Row.Proven = Out;
    return Out;
  }

  // Correct a product containing one foreign factor or its square.
  // Z²-P²=(Z-P)(Z+P) in the original word ring, even at width one.
  bool add(SymRef T, unsigned Count, unsigned Copies, SymRef Other, SymRef End,
           uint64_t Z, uint64_t P, uint64_t Factors, WorkBudget &Work) {
    llvm::SmallVector<SymRef, MaxDegree + 1> Tail;
    if (auto K = Ctx.operand(T, 0); Ctx.isConst(K)) {
      // At the sign scale only bit zero of the entire product
      // survives. Positive powers are idempotent there, and the
      // signed difference of the two powers is just their XOR.
      auto Digits = Ctx.constWords(K);
      if (!Row.Remainder && (Digits.size() == 1 || !Digits.front()) &&
          Digits.back() == (uint64_t(1) << ((Width - 1) % 64)) &&
          Work.canConsume(Blocks)) {
        Work.consume(Blocks);
        if (llvm::all_of(Digits.drop_back(), [](uint64_t X) { return !X; })) {
          remember(K, K);
          const auto Discrepancy = (Z ^ P) & Factors;
          if (!Discrepancy)
            return true;
          if (auto Bit = minterm(Discrepancy, Work)) {
            Row.Proven = Bit;
            Row.Remainder = Ctx.mkMul(K, Bit);
            return true;
          }
        }
      }
      Tail.push_back(K);
    }
    Tail.append(Row.Degree - Copies - Count, Row.A);
    Tail.append(Count, Row.B);
    bool Negative = false;
    if (((Z & P) == Z || (Z & P) == P) && Work.canConsume(4 * Blocks)) {
      // If one word is contained in the other, the signed
      // difference is a single Boolean word.
      Work.consume(4 * Blocks);
      Tail.push_back(difference(Other, End, Z, P, Work));
      Negative = (Z & P) == Z;
      if (Negative) {
        if (Ctx.isConst(Tail.front())) {
          auto Old = Tail.front();
          Tail.front() = Ctx.mkConst(-Ctx.constValue(Old));
          remember(Old, Tail.front());
        } else
          Tail.insert(Tail.begin(),
                      Ctx.mkConst(llvm::APInt::getAllOnes(Width)));
      }
    } else
      Tail.push_back(Ctx.mkSub(Other, End));
    const auto Diff = Tail.back();
    if (Copies == 2) {
      const auto ZWord = Diff == Row.Proven ? (Negative ? Ctx.mkSub(End, Diff)
                                                        : Ctx.mkAdd(End, Diff))
                                            : Other;
      Tail.push_back(Ctx.mkAdd(End, ZWord));
    }
    if (Row.Remainder) {
      if (Diff != Pending || Diff != Row.Proven)
        return false;
      Tail.pop_back();
      Row.Remainder =
          Ctx.mkMul(Diff, Ctx.mkAdd(Row.Remainder, Ctx.mkMul(Tail)));
      Pending = {};
    } else {
      Pending = Copies == 1 ? Diff : SymRef{};
      if (Pending)
        Tail.pop_back();
      Row.Remainder = Ctx.mkMul(Tail);
    }

    return true;
  }
};

// A gated parity can differ from its source only outside the selected
// arm: (S ^ (U & ~M)) & M == S & M. Check the whole sorted parity,
// not just the extra literal, before reusing either axis.
SymRef guardedAxis(const SymContext &Ctx, const MaskPair &Pair, SymRef A,
                   SymRef B, SymRef F, WorkBudget &Budget) {
  if (Ctx.op(Pair.Source) != SymOp::Xor || Ctx.numOperands(F) != 2)
    return {};
  auto M = Ctx.operand(F, 0), X = Ctx.operand(F, 1);
  if (M != Pair.First && M != Pair.Second)
    std::swap(M, X);
  const bool Left = M == Pair.First;
  auto Terms = Ctx.operands(Pair.Source);
  if ((!Left && M != Pair.Second) || Ctx.op(X) != SymOp::Xor ||
      Ctx.numOperands(X) != Terms.size() + 1)
    return {};
  auto Extra = Ctx.operands(X);
  // Sorted parities with different last operands can only differ at
  // the end. Check the entire prefix, charging both arrays by blocks.
  // A middle insertion instead needs an ordered element-wise walk.
  const bool Appended = Terms.back() != Extra.back();
  constexpr size_t Block =
      limits::kSynthesisMaskBlockLimbs * sizeof(uint64_t) / sizeof(SymRef);
  const size_t Scan =
      Appended ? 1 + llvm::divideCeil(Terms.size(), Block) : Terms.size();
  // Include both roots, the extra operand, the axis and its guard.
  if (!Budget.canConsume(2 * Scan + 9))
    return {};
  Budget.consume(2 * Scan + 9);
  SymRef Guard;
  if (Appended) {
    if (std::memcmp(Terms.data(), Extra.data(), Terms.size() * sizeof(SymRef)))
      return {};
    Guard = Extra.back();
  } else {
    for (auto V : Extra) {
      if (!Terms.empty() && V == Terms.front())
        Terms = Terms.drop_front();
      else if (!Guard)
        Guard = V;
      else
        return {};
    }
    assert(Guard && Terms.empty());
  }
  if (Ctx.op(Guard) != SymOp::And || Ctx.numOperands(Guard) != 2 ||
      !llvm::is_contained(Ctx.operands(Guard), Left ? Pair.Second : Pair.First))
    return {};
  return Left ? A : B;
}

// When the full truth columns do not fit, two nominated axes and a
// single guarded spelling suffice. Retain the price of the endpoint
// fallback until every product has been classified.
bool collectGuardedRow(SymContext &Ctx, const PowerSum &Input,
                       PartitionPowers &Row, const MBAOptions &Opts,
                       WorkBudget &Budget, size_t Keep, size_t Expand,
                       size_t Blocks) {
  const size_t N = Input.terms(Ctx).size(), D = Row.Degree;
  if (!Row.Inputs.find(Ctx, Row.A, Row.B) ||
      !isDirectComplement(Ctx, Row.Inputs.First, Row.Inputs.Second) ||
      Ctx.op(Row.Inputs.Source) != SymOp::Xor || !Row.bindMask(Ctx))
    return false;
  std::array<unsigned char, MaxProducts> Counts{};
  unsigned Occupied = 0;
  SymRef Foreign, Axis;
  for (auto [I, T] : llvm::enumerate(Input.terms(Ctx))) {
    auto Factors = Ctx.operands(T).take_back(D);
    auto Visit = [&](SymRef X, size_t Run) {
      if (X == Row.A)
        return true;
      if (X != Row.B) {
        if (!Foreign) {
          if (Ctx.op(X) != SymOp::And)
            return false;
          WorkBudget Proof(Budget.available() - Keep);
          Axis = guardedAxis(Ctx, Row.Inputs, Row.A, Row.B, X, Proof);
          Budget.consume(Proof.used());
          if (!Axis)
            return false;
          Foreign = X;
        }
        if (X != Foreign)
          return false;
        if (Axis == Row.A)
          return true;
      }
      Counts[I] += Run;
      return true;
    };
    // Endpoints and their neighbours were paid for by nomination. Boundaries
    // inside unequal neighbours cost one new factor per split. Equal endpoints
    // certify the entire interval, since a product is sorted.
    auto Inside = [&](auto &Self, size_t L, size_t H) -> bool {
      if (Factors[L] == Factors[H])
        return Visit(Factors[L], H - L);
      if (H == L + 1)
        return Visit(Factors[L], 1);
      if (!Budget.canConsume(Keep + 1))
        return false;
      Budget.consume(1);
      const size_t Mid = (L + H) / 2;
      return Self(Self, L, Mid) && Self(Self, Mid, H);
    };
    if (Factors.front() == Factors.back()) {
      if (!Visit(Factors.front(), D))
        return false;
    } else if (!Visit(Factors.front(), 1) || !Inside(Inside, 1, D - 2) ||
               !Visit(Factors[D - 2], 1) || !Visit(Factors.back(), 1))
      return false;
    Occupied |= 1u << Counts[I];
  }
  // Each occupied exponent can take its first weight for free.
  // No builder is called before all rows and charges are known.
  const size_t Duplicates = N - std::popcount(Occupied);
  if (!Foreign || !Budget.canConsume(N + Expand + 3 * Blocks * Duplicates))
    return false;
  Budget.consume(N);
  PowerCorrection Correction{Ctx, Row, {}, Opts, Ctx.width(Input.Root), Blocks};
  for (size_t I = 0; I < N; ++I)
    if (!Correction.record(Counts[I], Input.terms(Ctx)[I], Budget, Expand))
      return false;
  Correction.trim();
  return true;
}

// Different Boolean spellings can hide a row even when both axes
// already occur in it. Use multiplicities only to nominate the axes.
// Every substituted operand has to agree on all joint Boolean columns.
bool collectAliases(SymContext &Ctx, const PowerSum &Input,
                    const MBAOptions &Opts, WorkBudget &Budget,
                    PartitionPowers &Row, SymRef *Partial) {
  const auto E = Input.Root;
  const size_t N = Input.terms(Ctx).size();
  auto First = Input.terms(Ctx).front();
  if (N < 3 || Ctx.op(First) != SymOp::Mul)
    return false;
  const size_t D = Ctx.numOperands(First) - Ctx.isConst(Ctx.operand(First, 0));
  const size_t Scan = N * (D + 1);
  if (D < 3 || D > MaxDegree || N > 2 * (D + 1))
    return false;
  const size_t Blocks = llvm::divideCeil(llvm::APInt::getNumWords(Ctx.width(E)),
                                         PowerWindows::Block);
  llvm::SmallVector<SymRef, MaxDegree + 1> All;
  // A short scan tags the owner of a near-pure endpoint. The
  // complete scan uses the same slots for leading run lengths.
  std::array<unsigned char, MaxProducts> Runs{};
  using OwnerTable = std::array<unsigned char, MaxDegree + 1>;
  // During nomination count endpoints per axis. During grouping
  // reuse the same slots to store the most recent unmatched term.
  OwnerTable Owners{};
  unsigned PendingAxes = 0;
  size_t Skipped = 0;
  CommonPower Low, High;
  constexpr auto CommonBytes =
      sizeof(Row) + sizeof(OwnerTable) + sizeof(Runs) + 3 * sizeof(All) +
      sizeof(llvm::SmallVector<SymRef, MaxProducts + 1>) +
      2 * sizeof(CommonPower);
  // Two tails (D - Shared each), the common run, untouched
  // addends and fixed builder/width work. Keep one factor per
  // tail so an unscaled term can never become an empty product.
  auto Price = [&](size_t Shared) { return 2 * D - Shared + 6 + 4 * Blocks; };
  const auto Pairs = D / 2;
  const auto Expand = 1 + Pairs * (Pairs + 1) + 4 + (D - 1) / 2;
  // Reserve the cheapest exact grouping (d-1 shared factors)
  // before checking any alternate pair. If the scan won't fit,
  // four endpoint reads still suffice to establish a common run.
  const bool Overlap = N > D + 1;
  const auto Axes = std::min(N, MaxDegree + 1);
  const size_t MorePairs = Axes * (Axes - 1) / 2 - 1;
  const size_t PairCost = N + Price(D - 1);
  // On an overlapped row at least one coefficient merge
  // and three distinct mask columns are unavoidable.
  // A full double row can have more than two disjoint pairs.
  // On a tight allowance, prefer the endpoint scan when the
  // average product alone is larger than the remaining column
  // search. The estimate only selects a path: actual endpoints
  // and all tail builders must still fit and agree by identity.
  const auto Groups = (N / 2) * Price(D - 1);
  const bool Ends =
      Partial && Overlap &&
      (!Budget.canConsume(Scan + MorePairs +
                          std::max(PairCost, N + Expand + 3 * Blocks + 9)) ||
       (N == 2 * (D + 1) &&
        !Budget.canConsume(Scan + MorePairs + Expand + N + Groups) &&
        Budget.canConsume(N * 5 + 2 * Price(D - 1)) &&
        readingCost(Ctx, E) / N > Budget.available() - Scan - PairCost));
  // An endpoint probe reads the first and last two factors. Even
  // an unprobed addend needs one shape check before we can copy it.
  // Reserve the final sum and a pair, then probe as many terms as fit.
  constexpr size_t EndsRead = 2 * 2;
  constexpr size_t ExtraReads = EndsRead - 1;
  const size_t Fixed = N + PairCost;
  if (!Budget.canConsume(Ends ? Fixed + 2 * ExtraReads : Scan) ||
      Opts.MaxTableBytes < CommonBytes)
    return false;
  const size_t Inspect = Ends ? (Budget.available() - Fixed) / ExtraReads : N;
  SymRef A, B;
  for (auto [I, T] : llvm::enumerate(Input.terms(Ctx))) {
    if (Ends) {
      if (I == Inspect && !PendingAxes)
        return false;
      Budget.consume(I < Inspect ? EndsRead : 1);
    }
    if (Ctx.op(T) != SymOp::Mul)
      return false;
    auto Factors = Ctx.operands(T);
    if (Ctx.isConst(Factors.front()))
      Factors = Factors.drop_front();
    if (Factors.size() != D)
      return false;
    if (I >= Inspect)
      continue;
    // Decode runs during nomination only when one coefficient
    // merge costs more than visiting every factor. Otherwise a
    // streaming scan is cheaper than planning the boundaries.
    if (!Ends && Overlap && 3 * Blocks > D + 1) {
      size_t Checks = 2;
      auto K = leadingRun(Factors, Checks);
      if (!K)
        continue;
      Runs[I] = static_cast<unsigned char>(K);
      Skipped += D - Checks;
      if (K > 1 && K < D - 1)
        continue;
    } else if (Factors.front() != Factors[D - 2] &&
               Factors.back() != Factors[1])
      continue;
    auto V = Factors[1];
    if (Ctx.op(V) != SymOp::And || Ctx.numOperands(V) != 2)
      continue;
    if (Ends) {
      if (Ctx.op(Factors.front()) != SymOp::And ||
          Ctx.op(Factors.back()) != SymOp::And)
        continue;
      // Without a scalar the remaining factor goes straight into the
      // sum. Do not reserve an endpoint that product() cannot open.
      if (Ctx.numOperands(T) == D) {
        auto Tail = Factors.front() == V ? Factors.back() : Factors.front();
        if (Ctx.isConst(Ctx.operand(Tail, 0)))
          continue;
      }
    }
    const size_t Slot = llvm::find(All, V) - All.begin();
    if (Slot == All.size()) {
      if (All.size() == MaxDegree + 1) {
        // An untracked endpoint stays in the sum. It cannot
        // invalidate a pair already found on a different axis.
        if (Ends)
          continue;
        return false;
      }
      All.push_back(V);
    } else if (Ends)
      PendingAxes |= 1u << Slot;
    if (Ends) {
      ++Owners[Slot];
      Runs[I] = static_cast<unsigned char>(Slot + 1);
    }
  }
  if (Ends) {
    if (!PendingAxes)
      return false;
    // With two nominees, check for an exact guarded column before
    // falling back to one or two partial pairs.
    if (Inspect >= N && All.size() == 2 && D >= EndsRead &&
        Opts.MaxTableBytes >=
            CommonBytes + sizeof(PowerCorrection) + MaxProducts) {
      Row.A = All[0];
      Row.B = All[1];
      Row.Degree = D;
      const size_t Cost = Price(D - 1);
      // One axis may already provide several disjoint pairs.
      // Do not displace any of them with an inconclusive guard.
      const auto Keep = N + Cost * (Owners[0] / 2 + Owners[1] / 2);
      if (Budget.canConsume(Keep) &&
          collectGuardedRow(Ctx, Input, Row, Opts, Budget, Keep,
                            Expand * Blocks, Blocks))
        return true;
    }
    // A run longer than half the degree is unique. Store one live
    // addend per axis and remove it from consideration after a match.
    // Share the read and final sum across all disjoint pairs.
    // Reserve one match per axis before reopening any of them.
    Owners.fill(0);
    const auto Cost = Price(D - 1);
    Budget.consume(N);
    llvm::SmallVector<SymRef, MaxProducts + 1> Sum;
    if (Input.Offset)
      Sum.push_back(Ctx.operand(E, 0));
    for (size_t I = 0; I < N; ++I) {
      // Each product builder can relocate the original operands.
      auto T = Ctx.operand(E, I + Input.Offset);
      if (Runs[I] && Budget.canConsume(Cost)) {
        auto Slot = Runs[I] - 1;
        auto &Last = Owners[Slot];
        const auto Bit = 1u << Slot;
        if (Last &&
            ((PendingAxes & Bit) ||
             Budget.canConsume((1 + std::popcount(PendingAxes)) * Cost))) {
          PendingAxes &= ~Bit;
          Budget.consume(Cost);
          auto &Left = Sum[Last - 1];
          Last = 0;
          auto Out = CommonPower{All[Slot], Left, T, D - 1, D - 1}.product(Ctx);
          if (Out) {
            Left = Out;
            continue;
          }
        } else if (!Last)
          Last = static_cast<unsigned char>(Sum.size() + 1);
      }
      Sum.push_back(T);
    }
    if (Sum.size() < Ctx.numOperands(E)) {
      auto Out = Ctx.mkAdd(Sum);
      if (readingScore(Ctx, Out) < readingScore(Ctx, E))
        *Partial = Out;
    }
    return false;
  }
  auto Fallback = [&](size_t Keep) {
    if (Keep && Budget.canConsume(Keep)) {
      Budget.consume(Keep);
      const auto &Pairing = Low.Shared >= High.Shared ? Low : High;
      const auto &Peer = Low.Shared >= High.Shared ? High : Low;
      // A factor from the opposite axis can be extracted in the same
      // sum if neither monomial is already claimed by the first pair.
      const bool Both = Peer.Shared && !Pairing.uses(Peer.Left) &&
                        !Pairing.uses(Peer.Right) &&
                        Budget.canConsume(Price(Peer.Shared));
      if (Both)
        Budget.consume(Price(Peer.Shared));
      // A shorter common run over several terms can remove more
      // factors than the longest pair. Never displace a second pair:
      // if their exponents sum above D they cannot share any term.
      // At least two unscaled factors remain on each distinct tail,
      // so recollection cannot expose a shift or a literal mask.
      const auto Half = D / 2;
      if (!Overlap && D >= 4 && Pairing.Shared >= Half &&
          (!Both || Half + Peer.Shared > D)) {
        const auto Fixed = Pairing.Shared - Half;
        const auto ExtraTail = D - Half + 1 + 2 * Blocks;
        const auto Available = Budget.available();
        if (Available >= Fixed + ExtraTail) {
          const auto Count =
              std::min<size_t>(std::popcount(Pairing.Members),
                               2 + (Available - Fixed) / ExtraTail);
          if (Count >= 3 && (Count - 1) * Half > Pairing.Shared) {
            Budget.consume(Fixed + (Count - 2) * ExtraTail);
            *Partial =
                Pairing.bundle(Ctx, E, Half, Count, Both ? &Peer : nullptr);
            return false;
          }
        }
      }
      *Partial = Pairing.group(Ctx, E, Both ? &Peer : nullptr);
    }
    return false;
  };
  // Two complete spellings can nominate four different pure powers.
  // A structural pair only suggests a basis. All other nominees still
  // have to agree on their joint columns, or carry a signed correction.
  if (All.size() < 2)
    return false;
  MaskPair Pair;
  for (size_t I = 1; I < All.size() && !B; ++I) {
    for (size_t J = 0; J < I; ++J) {
      if (I > 1 && !Budget.consume())
        return false;
      if (Pair.find(Ctx, All[J], All[I]) &&
          isDirectComplement(Ctx, Pair.First, Pair.Second) &&
          !Ctx.isVar(Pair.Source)) {
        A = All[J];
        B = All[I];
        break;
      }
    }
  }
  if (!B || !Budget.canConsume(Scan))
    return false;
  All.clear();
  llvm::SmallVector<SymRef, MaxDegree> Inputs;
  std::array<uint64_t, MaxDegree + 1> Data{};
  // Count the known axes while collecting the columns. Store only
  // foreign column numbers, including multiplicities. A mixed product
  // may contain several spellings of either axis.
  struct Run {
    unsigned char Column, Multiplicity;
  };
  struct Monomial {
    unsigned Power = 0, Used = 0;
    std::array<Run, MaxDegree> Other;
  };
  std::array<Monomial, MaxProducts> Cells;
  constexpr auto Extra = CommonBytes + sizeof(PowerCorrection) + sizeof(Cells) +
                         sizeof(Data) + sizeof(Pair) + 2 * sizeof(Inputs);
  if (Opts.MaxTableBytes < Extra)
    return false;
  auto Limits = Opts;
  Limits.MaxTableBytes -= Extra;
  // Without overlap the nomination read only the endpoints. If a
  // full scan leaves too little for even the cheapest pair, pause
  // while we can still extract a single shared factor. A pair in
  // that prefix rules out the full path: it must reserve at least
  // PairCost. With no pair, finish the scan for the column proof.
  const size_t MoreReads = D + 1 - EndsRead;
  size_t Prefix = N;
  if (Partial && !Overlap && MoreReads && !Budget.canConsume(Scan + PairCost)) {
    const size_t Reserve = EndsRead * N + N + Price(1);
    if (Budget.canConsume(Reserve + 2 * MoreReads))
      Prefix = (Budget.available() - Reserve) / MoreReads;
  }
  const size_t Deferred = (N - Prefix) * MoreReads;
  Budget.consume(Scan - Skipped - Deferred);
  All.push_back(A);
  All.push_back(B);
  size_t Resolve = N;
  for (auto [I, T] : llvm::enumerate(Input.terms(Ctx))) {
    if (I == Prefix) {
      if (auto Shared = std::max(Low.Shared, High.Shared))
        return Fallback(N + Price(Shared));
      Budget.consume(Deferred);
    }
    auto Factors = Ctx.operands(T);
    if (Ctx.isConst(Factors.front()))
      Factors = Factors.drop_front();
    auto &Cell = Cells[I];
    unsigned Left = 0;
    // A third spelling in the middle defeats the shortcut.
    // Keep the full scan in that case, never discard a factor.
    for (size_t J = 0; J < D;) {
      auto F = Factors[J];
      const auto Copies = Runs[I] ? (J ? D - J : size_t(Runs[I])) : 1;
      J += Copies;
      if (F == A) {
        Left += Copies;
        continue;
      }
      if (F == B) {
        Cell.Power += Copies;
        continue;
      }
      if (Ctx.op(F) != SymOp::And)
        return false;
      if (Overlap && Cell.Used && All[Cell.Other[Cell.Used - 1].Column] == F) {
        Cell.Other[Cell.Used - 1].Multiplicity += Copies;
        continue;
      }
      const auto At = llvm::find(All, F) - All.begin();
      if (size_t(At) == All.size()) {
        if (All.size() == MaxDegree + 1)
          return false;
        All.push_back(F);
      }
      Cell.Other[Cell.Used++] = {static_cast<unsigned char>(At),
                                 static_cast<unsigned char>(Copies)};
      ++Resolve;
    }
    Low.add(A, T, std::min<size_t>(D - 1, Left), D / 2, I + Input.Offset);
    High.add(B, T, std::min<size_t>(D - 1, Cell.Power), D / 2,
             I + Input.Offset);
  }
  if (All.size() < 3)
    return false;
  const auto &Pairing = Low.Shared >= High.Shared ? Low : High;
  const size_t Keep = Partial && Pairing.Shared && !Budget.unlimited()
                          ? N + Price(Pairing.Shared)
                          : 0;
  if (!Budget.canConsume(Keep))
    return false;
  // A column proof is useful only if we can also classify every
  // monomial and run the expansion. Reserve that work before reading
  // the first word. The structural fallback can reuse the reservation.
  const size_t Reserve = std::max(Keep, Resolve + Expand);
  // Each distinct factor is an AND: at least one node and two edges.
  if (!Budget.canConsume(Reserve + 3 * All.size()))
    return Fallback(Keep);
  WorkBudget Columns(Budget.available() - Reserve);
  // With just one foreign spelling every recorded alternative names it.
  // Prefer the local proof if reading both complete axes is expensive.
  SymRef Direct;
  if (Overlap && All.size() == 3 && !Budget.unlimited() &&
      readingCost(Ctx, A) > Columns.available() / 2)
    Direct = guardedAxis(Ctx, Pair, A, B, All.back(), Columns);
  bool Known = Direct || Row.Verified.read(
                             Ctx, Pair.Source, All,
                             llvm::MutableArrayRef(Data).take_front(All.size()),
                             Inputs, Limits, Columns);
  Budget.consume(Columns.used());
  if (!Known)
    return Fallback(Keep);
  const auto X = Data[0], Y = Data[1];
  if (!Direct && X == Y)
    return false;
  // If a single correction no longer fits, check the foreign
  // columns before spending the fallback's second structural pair.
  const size_t Compare = All.size() - 2;
  if (!Overlap && Keep &&
      !Budget.canConsume(Resolve + Expand + D + 4 * Blocks) &&
      Budget.canConsume(Resolve + Expand + Compare)) {
    Budget.consume(Compare);
    for (size_t J = 2; J < All.size(); ++J)
      if (Data[J] != X && Data[J] != Y)
        return Fallback(Keep);
  }
  Budget.consume(Resolve);
  Row.A = A;
  Row.B = B;
  Row.Inputs = Pair;
  Row.Degree = D;
  const auto Width = Ctx.width(E);
  const auto Active = llvm::maskTrailingOnes<uint64_t>(1u << Inputs.size());
  PowerCorrection Correction{Ctx, Row, Inputs, Limits, Width, Blocks};
  // Building the correction can move the operand pool.
  for (size_t I = 0; I < N; ++I) {
    const auto T = Input.terms(Ctx)[I];
    auto &Cell = Cells[I];
    unsigned Count = Cell.Power;
    unsigned Unmatched = 0, Copies = 0;
    for (auto [J, Length] : llvm::ArrayRef(Cell.Other).take_front(Cell.Used)) {
      if (Direct) {
        if (Direct == B)
          Count += Length;
      } else if (Data[J] == Y)
        Count += Length;
      else if (Data[J] != X) {
        Copies += Length;
        if (!Partial || Copies > 2 || (Unmatched && Data[Unmatched] != Data[J]))
          return false;
        Unmatched = J;
      }
    }
    if (Unmatched) {
      if (Row.Remainder && (!Correction.Pending || Copies != 1))
        return false;
      // Fill the missing column and retain the *exact* error.
      // For a mixed cell require a unique axis one assignment away.
      const auto Z = Data[Unmatched];
      bool UseB = Count != 0;
      if (Count && Count + Copies != D) {
        bool NearA = std::has_single_bit((Z ^ X) & Active);
        bool NearB = std::has_single_bit((Z ^ Y) & Active);
        if (NearA == NearB)
          return false;
        UseB = NearB;
      }
      auto End = UseB ? B : A;
      const auto P = UseB ? Y : X;
      const auto Charge =
          D + (4 + (Copies == 2 ? 3 : 0) + (Row.Remainder ? 2 : 0)) * Blocks;
      if (!Budget.canConsume(Charge + Expand))
        return Fallback(Keep);
      Budget.consume(Charge);
      // A failed view refinement may use the entire allowance.
      // Its fallback shares that budget, not the row reservation.
      WorkBudget Proof(Budget.unlimited() ? Budget.available()
                                          : Budget.available() - Expand);
      // The tail is nonempty. Its low bit is that of its
      // only axis, or zero when both disjoint axes are present.
      const uint64_t Factors = Count ? (Count + Copies == D ? Y : 0) : X;
      bool Ok = Correction.add(T, Count, Copies, All[Unmatched], End, Z, P,
                               Factors, Proof);
      Budget.consume(Proof.used());
      if (!Ok)
        return false;
      if (UseB)
        Count += Copies;
    }
    if (!Correction.record(Count, T, Budget, Expand))
      return Fallback(Keep);
  }
  if (Correction.Pending)
    Row.Remainder = Ctx.mkMul(Row.Remainder, Correction.Pending);
  Correction.trim();
  if (!Row.bindMask(Ctx))
    return false;
  // A fresh selector just flips one bit of the assignment index.
  if (Row.Verified.widePair() && Ctx.isVar(Row.Mask)) {
    // When the selector is the last input, the direct plan already
    // starts with a zero cofactor. Otherwise try the narrower source
    // for a root with fewer operands than free inputs. Wide gates can
    // benefit in either order. All-ones sources collapse to the mask.
    if (!Row.Verified.active()) {
      const auto S = Pair.Source;
      const auto Body = Ctx.op(S) == SymOp::Not ? Ctx.operand(S, 0) : S;
      if ((X | Y) == ~uint64_t{0} ||
          (Blocks == 1 &&
           !Row.Verified.preferSource(Row.Mask, Ctx.numOperands(Body))))
        return true;
    }
    auto I = llvm::find(Inputs, Row.Mask);
    if (I != Inputs.end()) {
      auto Distance = 1u << (I - Inputs.begin());
      Row.Independent = Row.Left ? (X >> Distance) == Y : (Y >> Distance) == X;
    }
  }
  return true;
}

struct PackedRow {
  PowerWindows Layout;
  std::array<uint64_t, MaxDegree + 1> Values{};
  bool build(const SymContext &Ctx, unsigned Width, const PartitionPowers &P,
             WorkBudget &Budget, size_t Steps, size_t Words) {
    llvm::SmallVector<llvm::ArrayRef<uint64_t>, MaxDegree + 1> Data;
    llvm::SmallVector<SymRef, MaxDegree + 1> Seen;
    std::array<unsigned, MaxDegree + 1> Slot{};
    for (size_t I = P.First; I <= P.Last; ++I) {
      if (!P.Weights[I])
        continue;
      auto V = P.Weights[I];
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
  const SymRef Sum;
  const size_t Span = Row.Last - Row.First;
  const size_t Pairs = Span / 2;
  const size_t FullWords = llvm::APInt::getNumWords(Width);
  unsigned W = Width;
  SymRef Factored;
  // Dense predictions use one contiguous limb pass per source.
  // Compressed and native coefficients use one scalar operation.
  size_t Units = llvm::divideCeil(FullWords, PowerWindows::Block);
  PackedRow Packed{};
  llvm::SmallVector<Contribution, MaxDegree + 1> Parts{};
  llvm::SmallVector<llvm::APInt, MaxDegree / 2 + 1> Layers{};
  std::array<uint64_t, MaxDegree / 2 + 1> Choose{};
  bool Different = false;
  bool OddProduct = false;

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
    if (bool(Row.Weights[I]) == bool(Row.Weights[J]) &&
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
      return Row.Weights[K] ? 1 : 0;
    };
    return Zeros && !((Value(I) ^ Value(J)) &
                      llvm::maskTrailingOnes<uint64_t>(Width - Zeros));
  }

  llvm::APInt read(size_t I) const {
    if (W != Width)
      return llvm::APInt(W, Packed.Values[I]);
    auto C = Row.literal(Ctx, I);
    return C ? Ctx.constValue(C) : llvm::APInt(W, Row.Weights[I] ? 1 : 0);
  }

  // All binomial weights fit one limb. Accumulate the whole
  // prediction in place, instead of making and adding a full APInt
  // temporary for each product. Overflow past the last limb vanishes
  // modulo 2^W, including a partial last limb.
  template <typename Terms> llvm::APInt predict(Terms Visit) const {
    if (W <= 64) {
      uint64_t V = 0;
      Visit(
          [&](const llvm::APInt &A, uint64_t K) { V += A.getZExtValue() * K; });
      return llvm::APInt(W, V, /*isSigned=*/false, /*implicitTrunc=*/true);
    }
    llvm::SmallVector<uint64_t, 8> Data;
    Data.resize_for_overwrite(FullWords);
    bool Add = false;
    Visit([&](const llvm::APInt &A, uint64_t K) {
      llvm::APInt::tcMultiplyPart(Data.data(), A.getRawData(), K, 0, FullWords,
                                  FullWords, Add);
      Add = true;
    });
    assert(Add && "a prediction needs at least one cell");
    return llvm::APInt(W, Data);
  }

  // Each live inner layer may subtract one product at each later
  // level. Reserve their work before trying optional orientation probes.
  bool prepare(size_t Spare) {
    Different = !same(Row.First, Row.Last);
    if (Different && Span == 1)
      return false;
    // An unequal pair leaves a zero layer unless align() pays for
    // its probe and all remaining cross products. Only equal pairs
    // can impose unconditional work on subsequent layers.
    size_t Asymmetric = 0, Cross = 0;
    for (size_t I = 1; I <= Pairs; ++I)
      if (!same(Row.First + I, Row.Last - I))
        ++Asymmetric;
      else
        Cross += 2 * (Pairs - I);
    // Disagreement in every inner pair can force many separate
    // monomials. Prefer the structural split before scanning wide
    // coefficients unless the endpoints suggest a linear factor.
    if (Width > 64 && !Different && Asymmetric > 1 &&
        Asymmetric == (Span - 1) / 2)
      return false;
    // With overlap a copy of the sum still costs both masks. If
    // both end-adjacent remainders are nonzero and cannot reach a
    // shared centre, a structural split avoids carrying that sum
    // through the whole row. A low limb can only reject a layer.
    if (Width > 64 && !Row.Mask && !Different && Asymmetric && Span <= 4) {
      auto Low = [&](size_t I) -> uint64_t {
        auto K = Row.literal(Ctx, I);
        return K ? Ctx.constWords(K).front() : uint64_t(bool(Row.Weights[I]));
      };
      auto Base = Low(Row.First);
      auto X = Low(Row.First + 1) - Span * Base;
      auto Y = Low(Row.Last - 1) - Span * Base;
      if (X && Y) {
        if (Span == 3)
          return false;
        auto Centre = Low(Row.First + 2) - 6 * Base;
        if (Centre != 2 * X && Centre != 2 * Y)
          return false;
      }
    }
    const size_t Steps = 1 + 2 * Pairs + (Different ? 4 : 0) + Asymmetric;
    constexpr size_t Scratch =
        (MaxDegree + 1) * sizeof(uint64_t) +
        2 * (MaxDegree + 1) *
            (sizeof(uint64_t) + sizeof(llvm::ArrayRef<uint64_t>));
    if (Units > 1 && Spare >= Scratch &&
        Packed.build(Ctx, Width, Row, Budget, Steps, FullWords)) {
      W = Packed.Layout.Bits;
      Units = 1;
    }
    const size_t Peel = (Steps + Cross) * Units;
    if (linear(Peel))
      return true;
    if (!Budget.canConsume(Peel))
      return false;
    if (repairEndpoint(Peel))
      return true;
    Budget.consume(Steps * Units);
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
    if (Min) {
      const auto Low = Scale.getRawData()[0];
      if ((W - Min < 64 || Low == 1) &&
          size_t((Scale - 1).countr_zero()) + Min >= W)
        Effective = 1;
      else if ((W - Min < 64 || Low == UINT64_MAX) &&
               size_t((Scale + 1).countr_zero()) + Min >= W)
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
        !Budget.canConsume((Future + Probe) * Units))
      return false;
    Budget.consume(Probe * Units);
    auto Next = read(L + 1) - predict([&](auto Add) {
                  for (size_t J = 0; J < I; ++J)
                    Add(Layers[J], Choose[J] * (Span - I - J) / (I + 1 - J));
                });
    auto Fits = [&](const llvm::APInt &V) {
      auto Value = predict([&](auto Add) { Add(V, H - L); });
      return size_t((Next - Value).countr_zero()) +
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

  // Do not displace the ordinary peeling search for a single
  // saved summand. Two endpoint scales, an optional cross term
  // and the correction should replace at least two more cells.
  bool allowParity(size_t Scales) const {
    return !Row.Mask && W == Width && Row.Entries >= Scales + 1 + 2;
  }

  // Every interior monomial has both A and B as factors.
  // At the sign bit, A^i B^j for i,j > 0 contributes exactly
  // the low bit of A & B. Charge a comparison before accepting
  // a disagreement and retain the parity across the whole row.
  bool matches(const llvm::APInt &Cell, const llvm::APInt &Expected, bool &Odd,
               bool Allow, size_t After) {
    if (Cell == Expected)
      return true;
    if (!Allow ||
        ((Cell.getRawData()[0] ^ Expected.getRawData()[0]) &
         llvm::maskTrailingOnes<uint64_t>(std::min(W - 1, 64u))) ||
        !Budget.canConsume(After + Units))
      return false;
    Budget.consume(Units);
    if (!(Cell ^ Expected).isSignMask())
      return false;
    Odd = !Odd;
    return true;
  }
  bool keepParity(bool Odd) {
    if (!Odd)
      return true;
    // Three factors, two summands and the full-width sign constant.
    const auto Price = 5 + 2 * Units;
    if (!Budget.canConsume(Price))
      return false;
    Budget.consume(Price);
    OddProduct = true;
    return true;
  }

  // Try two integer linear factors for U*A^2 + C*A*B + V*B^2.
  // With signed 30-bit U,V,T, C = U + V + T has magnitude below 2^31
  // and both C^2 and 4*U*V together fit a signed native word.
  bool split(const llvm::APInt &U, const llvm::APInt &V, const llvm::APInt &T) {
    constexpr unsigned Bits = (std::numeric_limits<int64_t>::digits - 3) / 2;
    const auto S = Row.Inputs.Source;
    // The explicit sum and both of its edges are part of the
    // overlapping result. Reuse the caller's node for this sum.
    const size_t Build = 4 * Units + Row.Degree + 8 + (Row.Mask ? 0 : 3);
    // Preserve the mask's own pending optimization: the two factors each
    // contain the selected arm, so refining the selector can save more.
    if (OddProduct || Row.Remainder || W != Width || Budget.unlimited() ||
        Ctx.op(S) == SymOp::Add || Ctx.op(S) == SymOp::LShr ||
        !Budget.canConsume(3 * Units + 8 + Build) ||
        (Row.Mask ? !simpleInput(Ctx, Row.Mask)
                  : (!simpleInput(Ctx, Row.Inputs.First) ||
                     !simpleInput(Ctx, Row.Inputs.Second))))
      return false;
    // Let word synthesis go first when all three forms fit. Previously
    // read columns still incur the cost of emitting wide ternary gates.
    const size_t Wide = Row.Verified.active()
                            ? (FullWords - 1) / limits::kSynthesisMaskBlockLimbs
                            : 0;
    const auto Free = Budget.available();
    // For overlapping selectors keep A and B separate, including
    // the copies in A+B. The overlap has no reusable truth columns.
    const size_t Size = Row.Mask ? readingCost(Ctx, S)
                                 : llvm::SaturatingAdd(readingCost(Ctx, Row.A),
                                                       readingCost(Ctx, Row.B));
    // Until a column has been proved, read the source itself
    // as well as the three forms which may reach word synthesis.
    // A shallow parity can be rewritten directly in each arm. The
    // selectors were checked above. Allow a read, plan, build and
    // check per arm instead of opening the source a third time.
    const auto Passes = Row.Mask ? 3 + unsigned(!Row.Verified.active())
                        : simpleInput(Ctx, S) && Row.hasParityProducts(Ctx)
                            ? 4u
                            : 6u;
    if (Size <=
        (Free - std::min(Free, Wide * bitwiseSynthesisWork(3))) / Passes)
      return false;
    Budget.consume(3 * Units);
    if (!U.isSignedIntN(Bits) || !V.isSignedIntN(Bits) || !T.isSignedIntN(Bits))
      return false;
    Budget.consume(8);
    const int64_t A = U.getSExtValue(), B = V.getSExtValue();
    const int64_t C = A + B + T.getSExtValue();
    int64_t X, Y, K, Z;
    auto Integer = [&] {
      const int64_t D = C * C - 4 * A * B;
      if (D < 0)
        return false;
      const int64_t R = llvm::APInt(64, D).sqrt().getZExtValue();
      const int64_t H = (C + R) / 2;
      if (R * R != D || !H)
        return false;
      K = std::gcd(A, H);
      X = A / K;
      Y = H / K;
      Z = B / Y;
      return X * Z + Y * K == C && Y * Z == B;
    };
    if (!Integer()) {
      // On a narrow word the signed representatives may already
      // have wrapped. Try a unit coefficient: (X*a+b)(K*a+B*b).
      // K=C-X*B fixes the cross term. Check the remaining endpoint
      // at the actual width and never spend more than one source read.
      if (Width >= Bits)
        return false;
      const int64_t Mask = llvm::maskTrailingOnes<uint64_t>(Width);
      size_t Probe = std::min(Size, Budget.available() - Build);
      const int64_t Sign = (Mask + 1) / 2;
      Y = 1;
      Z = B;
      for (X = 1;; X += 1 + (A & 1)) {
        if (X > Mask || Probe < 3)
          return false;
        Probe -= 3;
        Budget.consume(3);
        K = (C - X * B) & Mask;
        const auto Error = (X * K - A) & Mask;
        if (Error & (Sign - 1))
          continue;
        if (!Error)
          break;
        // A sign-only miss can sometimes be repaired by flipping one
        // bit of X. The product changes by d*(K-X*B)-d*d*B. Choose
        // |d| to toggle the sign and require d*d to vanish at Width.
        if (Probe < 5)
          continue;
        Probe -= 2;
        Budget.consume(2);
        const unsigned Low = std::countr_zero(uint64_t(K - X * B));
        if (2 * (Low + 1) > Width)
          continue;
        Probe -= 3;
        Budget.consume(3);
        const auto Next = X ^ (Sign >> Low);
        const auto Other = (C - Next * B) & Mask;
        if (!((Next * Other - A) & Mask)) {
          X = Next;
          K = Other;
          break;
        }
      }
    }
    Budget.consume(Build);
    const bool Left = readingCost(Ctx, Row.A) <= readingCost(Ctx, Row.B);
    auto Scale = [&](int64_t Value, SymRef Word) {
      if (Value == 1)
        return Word;
      return Ctx.mkMul(Ctx.mkConst(llvm::APInt(Width, Value, true, true)),
                       Word);
    };
    auto Pair = [&](int64_t P, int64_t Q) {
      if (!Row.Mask)
        return Ctx.mkAdd(Scale(P, Row.A), Scale(Q, Row.B));
      if (!Left)
        std::swap(P, Q);
      return Ctx.mkAdd(Scale(Q, S), Scale(P - Q, Left ? Row.A : Row.B));
    };
    llvm::SmallVector<SymRef, MaxDegree> Terms(Span - 2, Sum);
    Terms.append(Row.Degree - Row.Last, Row.A);
    Terms.append(Row.First, Row.B);
    Terms.push_back(Pair(X, Y));
    Terms.push_back(Pair(K, Z));
    Factored = Ctx.mkMul(Terms);
    return true;
  }

  // For S=A+B, unequal endpoints U,V also admit the quadratic
  // S^(n-2) * (S*(U*A+V*B) + T*A*B). The first interior cell fixes T.
  // Check all other cells before emitting anything, including holes.
  bool mixed(const llvm::APInt &U, const llvm::APInt &V,
             const llvm::APInt &Cell, const llvm::APInt &Expected,
             size_t Peel) {
    const auto F = Row.First, L = Row.Last;
    // A rejection still needs the peeling budget. Only a successful
    // probe may subtract its two scales and expand new literals.
    const size_t Fill =
        W == Width ? 0
                   : 3 * (Packed.Layout.Spans.size() +
                          2 * llvm::divideCeil(FullWords, PowerWindows::Block));
    const size_t Test = (1 + 4 * (Span - 2)) * Units;
    if (!Budget.canConsume(Test + std::max(Peel, Units + Fill)))
      return false;
    Budget.consume(Units);
    auto T = Cell - Expected;
    bool Odd = false;
    uint64_t Prev = Span - 1, Inner = 1;
    for (size_t I = 2; I < Span; ++I) {
      Budget.consume(4 * Units);
      const auto C = Prev * (Span - I) / I;
      Inner = Inner * (Span - I) / (I - 1);
      if (!matches(read(F + I), predict([&](auto Add) {
                     Add(U, C);
                     Add(V, Prev);
                     Add(T, Inner);
                   }),
                   Odd, allowParity(3), 4 * Units * (Span - I - 1)))
        return false;
      Prev = C;
    }
    if (!keepParity(Odd))
      return false;

    if (split(U, V, T))
      return true;
    // Prefer V*S + (U-V)*A or its mirror when S is the original
    // word. Do not open a sum or expose an isolated scaled shift.
    const auto S = Row.Inputs.Source;
    if (!Row.Mask || Ctx.op(S) == SymOp::Add || Ctx.op(S) == SymOp::LShr) {
      emit(U, F, L - 1);
      emit(V, F + 1, L);
    } else {
      Budget.consume(Units);
      const bool Left = readingCost(Ctx, Row.A) <= readingCost(Ctx, Row.B);
      emit(Left ? V : U, F, L);
      emit(Left ? U - V : V - U, F + !Left, L - Left);
    }
    emit(T, F + 1, L - 1);
    return true;
  }

  // A different scale at each endpoint may be a single linear
  // factor times the remaining power. Check every interior column.
  bool linear(size_t Peel) {
    if (!Different || Span < 3 ||
        (Width > 64 && same(Row.First + 1, Row.Last - 1)) ||
        !Budget.canConsume((2 + 3 * (Span - 1)) * Units))
      return false;
    // An end correction shared by all interior columns must agree
    // when read from the other end. Compare raw low limbs before
    // exploiting any high bits hidden by disjoint factors. A match
    // only permits the full check below, never a substitution.
    auto Low = [&](size_t I) -> uint64_t {
      if (W != Width)
        return Packed.Values[I];
      const auto K = Row.literal(Ctx, I);
      return K ? Ctx.constWords(K).front() : uint64_t(bool(Row.Weights[I]));
    };
    const auto F = Row.First, L = Row.Last;
    const auto X = Low(F + 1) - (Span - 1) * Low(F) - Low(L);
    const auto Y = Low(L - 1) - (Span - 1) * Low(L) - Low(F);
    const auto Live = llvm::maskTrailingOnes<uint64_t>(std::min(W, 64u));
    if ((X ^ Y) & Live) {
      // A nonzero residual below the sign bit needs the cross
      // term too. Do not start a fit that cannot afford that form.
      const auto Lower = llvm::maskTrailingOnes<uint64_t>(std::min(W - 1, 64u));
      if (((X ^ Y) & Lower) || !allowParity((X & Lower) ? 3 : 2))
        return false;
    }
    bool Odd = false;
    Budget.consume(2 * Units);
    auto A = read(Row.First), B = read(Row.Last);
    uint64_t Prev = 1;
    for (size_t I = 1; I < Span; ++I) {
      Budget.consume(3 * Units);
      auto C = Prev * (Span - I) / I;
      auto Cell = read(Row.First + I);
      auto Expected = predict([&](auto Add) {
        Add(A, C);
        Add(B, Prev);
      });
      if (!matches(Cell, Expected, Odd, allowParity(2),
                   3 * Units * (Span - I - 1)))
        return I == 1 && mixed(A, B, Cell, Expected, Peel);
      Prev = C;
    }
    if (!keepParity(Odd))
      return false;
    emit(A, Row.First, Row.Last - 1);
    emit(B, Row.First + 1, Row.Last);
    return true;
  }

  // S^(n-2) * (S*(U*A + V*B) + T*A*B) may have an extra B^n.
  // With U=c0 these two columns determine V and T without division:
  //   c1 = (n-1)*U + V + T
  //   c2 = choose(n-1,2)*U + (n-1)*V + (n-2)*T.
  // Only try dense rows at the original width. The packed carry
  // bounds cover the ordinary layers, not this elimination.
  bool repairEndpoint(size_t Keep) {
    const auto F = Row.First, L = Row.Last;
    if (!Different || Span < 4 || !Row.Mask || Row.Entries < 5 || W != Width ||
        same(F + 1, L - 1))
      return false;
    auto S = Row.Inputs.Source;
    if (Ctx.op(S) == SymOp::Add || Ctx.op(S) == SymOp::LShr)
      return false;
    const uint64_t C = (Span - 1) * (Span - 2) / 2;
    const auto Mask = llvm::maskTrailingOnes<uint64_t>(std::min(W, 64u));
    const bool Left = readingCost(Ctx, Row.A) < readingCost(Ctx, Row.B);
    // A column is one carry chain reading four digits per half limb.
    // Only a match needs four full reads and nine scale operations.
    const size_t Scan = llvm::divideCeil(8 * FullWords, PowerWindows::Block);
    const size_t Build = 13 * Units;
    for (bool Reverse : {Left, !Left}) {
      if (!Budget.canConsume(Keep + Build + (Span - 3) * Scan))
        return false;
      auto Pos = [&](size_t I) { return Reverse ? L - I : F + I; };
      const uint64_t Implicit[] = {0, 1};
      auto Words = [&](size_t I) -> llvm::ArrayRef<uint64_t> {
        auto J = Pos(I);
        if (auto K = Row.literal(Ctx, J))
          return Ctx.constWords(K);
        return {Implicit + bool(Row.Weights[J]), 1};
      };
      // Check the far pair in the low limb before opening a wide row.
      auto P = Words(0), Q = Words(1), R = Words(2);
      const auto A = P.front(), X = Q.front(), Z = Words(Span - 1).front();
      const auto B = R.front() + C * A - (Span - 2) * X;
      if (((Z - X - (Span - 2) * (B - A)) & Mask) ||
          ((Words(Span - 2).front() + C * B - (Span - 2) * Z - A) & Mask))
        continue;

      // Eliminate V and T: each remaining interior cell must equal
      // a*c0 + b*c2 - d*c1. Through degree eight the absolute weight
      // sum including the observed cell is at most 462.
      auto Matches = [&](size_t I, int64_t A, int64_t B, int64_t D) {
        Budget.consume(Scan);
        auto Y = Words(I);
        int64_t Carry = 0;
        for (size_t Bit = 0; Bit < W; Bit += 32) {
          auto Digit = [&](llvm::ArrayRef<uint64_t> V) -> int64_t {
            if (Bit / 64 >= V.size())
              return 0;
            return uint32_t(V[Bit / 64] >> (Bit % 64));
          };
          Carry += A * Digit(P) + B * Digit(R) - D * Digit(Q) - Digit(Y);
          if (uint32_t(Carry) &
              llvm::maskTrailingOnes<uint32_t>(std::min<size_t>(32, W - Bit)))
            return false;
          Carry >>= 32;
        }
        return true;
      };
      uint64_t Prev = C, Inner = Span - 2;
      size_t I = 3;
      for (; I < Span; ++I) {
        const auto H = Prev * (Span - I) / I;
        Inner = Inner * (Span - I) / (I - 1);
        const auto K = Prev - Inner;
        if (!Matches(I, H + C * K - (Span - 1) * Inner, K,
                     (Span - 2) * K - Inner))
          break;
        Prev = H;
      }
      if (I != Span)
        continue;
      Budget.consume(Build);
      auto U = read(Pos(0)), First = read(Pos(1));
      auto V = read(Pos(2)) + U * C - First * (Span - 2);
      auto T = First - U * (Span - 1) - V;
      emit(U, F, L);
      emit(V - U, F + !Reverse, L - Reverse);
      emit(T, F + 1, L - 1);
      emit(read(Pos(Span)) - V, Pos(Span), Pos(Span));
      return true;
    }
    return false;
  }

  // With a second symmetric layer, the adjacent cell no longer tells
  // us which endpoint carries the correction. Subtract its contribution
  // from the next cell before choosing a side.
  bool preferLast(const llvm::APInt &A, const llvm::APInt &B) {
    const auto First = Row.First, Last = Row.Last;
    if (!Row.Weights[First + 1] && !Row.Weights[Last - 1] && B.isOne())
      return true;
    auto Low = read(First + 1);
    auto Times = [&](const llvm::APInt &X, uint64_t K) {
      return predict([&](auto Add) { Add(X, K); });
    };
    if (Low == Times(B, Span) &&
        (!A.isOne() || read(Last - 1) != Times(A, Span)))
      return true;
    if (Span < 4 || !same(First + 1, Last - 1) || !same(First + 2, Last - 2) ||
        !Budget.canConsume((4 + Pairs * (Pairs - 1)) * Units))
      return false;
    Budget.consume(4 * Units);
    auto Target = Times(Low, Span - 2) - read(First + 2);
    const uint64_t Delta = Span * (Span - 3) / 2;
    return Target == Times(B, Delta) && Target != Times(A, Delta);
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
      auto Expected = predict([&](auto Add) {
        Add(Layers.front(), Choose[0]);
        for (size_t J = 1; J < I; ++J) {
          if (Layers[J].isZero())
            continue;
          Budget.consume(2 * Units);
          Choose[J] = Choose[J] * (Span - I - J + 1) / (I - J);
          Add(Layers[J], Choose[J]);
        }
      });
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

  SymRef term(const Contribution &Part, SymRef S, SymRef K, bool Paired) const {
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
    // A parity or short-period projection can have the same effect.
    // Restore the original power instead of exposing that single shift.
    if (!Paired && H > L + 1 && Factors.size() == 1 && Factors.front() == S &&
        ((!Scale.isOne() && Ctx.op(S) == SymOp::LShr) ||
         (Width == 1 && Row.Remainder && Ctx.op(S) == SymOp::Add &&
          Ctx.numOperands(S) > 2)))
      Factors.append(H - L - 1, S);
    if (Paired) {
      Factors.push_back(A);
      Factors.push_back(B);
    }
    if (Factors.empty() || !Scale.isOne()) {
      assert((K || W == Width) && "packed scales must be expanded first");
      Factors.push_back(K ? K : Ctx.mkConst(Scale));
    }
    return Factors.size() == 1 ? Factors.front() : Ctx.mkMul(Factors);
  }

  SymRef reconstruct() {
    const auto S = Sum;
    if (Factored)
      return Factored;
    if (Span == 1 && Row.Mask && Ctx.op(S) == SymOp::LShr) {
      // prepare() has established equal observable end scales.
      // Include the common powers before multiplying the shift:
      // K*(X >> log2(K)) alone can copy all the operands of X.
      llvm::SmallVector<SymRef, MaxDegree + 1> Factors;
      if (auto K = Row.literal(Ctx, Row.First))
        Factors.push_back(K);
      Factors.append(Row.Degree - Row.Last, Row.A);
      Factors.append(Row.First, Row.B);
      Factors.push_back(S);
      return Ctx.mkMul(Factors);
    }
    const auto A = Row.A, B = Row.B;
    Scales Values{};
    if (W != Width && !expand(Values))
      return {};
    std::array<SymRef, MaxDegree / 2 + 1> Columns{};
    SymRef Correction, CommonMask;
    bool Paired = false;
    for (auto [I, Part] : llvm::enumerate(Parts)) {
      // A last symmetric pair has no deeper column or correction.
      // Supply AB before applying a scale, so K*(X >> log2(K)) need
      // not build an intermediate mask over the entirety of X.
      Paired = I + 1 == Parts.size() && Part.Level && Part.Level == Pairs &&
               Part.H == Part.L + 1;
      auto T = term(Part, S, Values[I], Paired);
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
      if (Answer && !(Paired && I == Pairs))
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
      } else {
        // The exterior product contributes at least M low zeros.
        // Answer contains AB, so the carry 2*(S&Answer) has two more.
        const size_t M = std::min(Row.First, Row.Degree - Row.Last) + I - 1;
        Answer = PartitionPowers::join(Ctx, Columns[I - 1], Answer, S,
                                       Row.Mask && Width <= M + 2);
      }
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
    if (OddProduct)
      Answer = Ctx.mkAdd(
          Answer,
          Ctx.mkMul({Ctx.mkConst(llvm::APInt::getSignMask(Width)), A, B}));
    return Answer;
  }
};

// Sharing an existing scale between two separated powers can be
// cheaper than spelling every correction, even when the row is sparse.
SymRef shareScale(SymContext &Ctx, const PartitionPowers &Row, SymRef E,
                  WorkBudget &Budget) {
  const size_t Span = Row.Last - Row.First;
  if (Row.Entries != 2 || Span < 2)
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
  // The last two spellings may cancel, leaving just the
  // correction or a single monomial, not a row to expand.
  if (!Row.Entries)
    return Ctx.mkZero(Ctx.width(E));
  if (Row.Entries == 1) {
    if (!Budget.canConsume(Row.Degree + 1))
      return E;
    Budget.consume(Row.Degree + 1);
    llvm::SmallVector<SymRef, MaxDegree + 1> Product;
    if (auto Scale = Row.literal(Ctx, Row.First))
      Product.push_back(Scale);
    Product.append(Row.Degree - Row.First, Row.A);
    Product.append(Row.First, Row.B);
    return Ctx.mkMul(Product);
  }
  SymRef Out = E;
  auto Offer = [&](SymRef T) {
    if (T && readingScore(Ctx, T) < readingScore(Ctx, Out))
      Out = T;
  };
  const auto Width = Ctx.width(E);
  {
    PowerExpansion P{Ctx, Row, Budget, Width, S};
    if (P.prepare(Opts.MaxTableBytes - P.storage(Width))) {
      Offer(P.reconstruct());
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
         }))) {
      // Once the arithmetic has a shorter spelling, do not let a
      // speculative interval split consume even the cost of reading
      // the common word and checking a replacement.
      size_t Reserve = 0;
      if (Out != E && !Budget.unlimited() && !simpleInput(Ctx, S))
        Reserve = 2 * std::min({readingCost(Ctx, S), bitwiseSynthesisWork(3),
                                Budget.available() / 2});
      // A speculative interval split should leave space for the
      // source word if a read and a replacement would otherwise fit.
      if (Reserve && Row.Verified.active() &&
          readingCost(Ctx, S) <= Budget.available() / 2)
        Reserve = std::min(Budget.available(),
                           llvm::SaturatingAdd(2 * readingCost(Ctx, S),
                                               2 * bitwiseSynthesisWork(3)));
      WorkBudget Split(Budget.available() - Reserve);
      Offer(Row.split(Ctx, E, S, Opts, Split));
      Budget.consume(Split.used());
    }
    if (Out == E)
      Offer(Row.parity(Ctx, E, Budget));
  } else if ((Out == E || Ctx.op(Out) == SymOp::Add ||
              (Row.Mask && Row.Last - Row.First == 2 && Row.Entries == 3 &&
               Row.literal(Ctx, Row.First) != Row.literal(Ctx, Row.Last))) &&
             (Row.Entries > 2 || Row.First || Row.Last != Row.Degree))
    Offer(Row.group(Ctx, E, Out, Budget));
  return Out;
}

// A common coefficient can remain inside both the recovered row
// and its signed correction. Strip one copy along every summand,
// or keep the original. Compare small multiples at full width: even
// scales are valid and never require division by a non-unit.
SymRef shareResidualScale(SymContext &Ctx, const PartitionPowers &Row, SymRef E,
                          WorkBudget &Budget) {
  const auto K = Row.literal(Ctx, Row.First);
  if (!K || K != Row.literal(Ctx, Row.Last) || Ctx.op(E) != SymOp::Add)
    return E;
  const auto W = Ctx.width(E);
  const size_t Blocks =
      llvm::divideCeil(llvm::APInt::getNumWords(W), PowerWindows::Block);
  if (!Budget.canConsume(4 * Blocks))
    return E;
  Budget.consume(4 * Blocks);
  if (Ctx.isConstOnes(K))
    return E;
  const auto Scale = Ctx.constValue(K);
  auto Divide = [&](SymRef X) -> SymRef {
    if (!Budget.canConsume(2 * Blocks))
      return {};
    Budget.consume(2 * Blocks);
    auto Value = Ctx.constValue(X);
    if (Value == -Scale)
      return Ctx.mkConst(llvm::APInt::getAllOnes(W));
    auto Multiple = Scale;
    for (size_t I = 2; I <= Row.Degree; ++I) {
      if (!Budget.canConsume(2 * Blocks))
        return {};
      Budget.consume(2 * Blocks);
      Multiple += Scale;
      if (Multiple == Value)
        return Ctx.mkConst(llvm::APInt(W, I, false, true));
    }
    return {};
  };
  auto Pull = [&](auto &Self, SymRef V, unsigned Depth) -> SymRef {
    const auto Op = Ctx.op(V);
    if ((Op != SymOp::Add && Op != SymOp::Mul) || !Depth)
      return {};
    llvm::SmallVector<SymRef, MaxDegree + 1> Terms;
    auto N = Ctx.numOperands(V);
    if (N > MaxDegree + 1 || !Budget.canConsume(2 * N + Blocks))
      return {};
    Budget.consume(2 * N + Blocks);
    Terms.append(Ctx.operands(V).begin(), Ctx.operands(V).end());
    if (Op == SymOp::Add) {
      for (auto &T : Terms) {
        T = Self(Self, T, Depth - 1);
        if (!T)
          return {};
      }
      return Ctx.mkAdd(Terms);
    }
    if (Ctx.isConst(Terms.front())) {
      if (Terms.front() == K)
        return Terms.size() == 2
                   ? Terms[1]
                   : Ctx.mkMul(llvm::ArrayRef(Terms).drop_front());
      Terms.front() = Divide(Terms.front());
      return Terms.front() ? Ctx.mkMul(Terms) : SymRef{};
    }
    for (auto &T : Terms)
      if (Ctx.op(T) == SymOp::Add) {
        T = Self(Self, T, Depth - 1);
        return T ? Ctx.mkMul(Terms) : SymRef{};
      }
    return {};
  };
  // Outer sum, products, and at most one inner coefficient layer.
  if (auto V = Pull(Pull, E, 4)) {
    auto Out = Ctx.mkMul(K, V);
    if (readingScore(Ctx, Out) < readingScore(Ctx, E))
      return Out;
  }
  return E;
}

// One remaining monomial can itself carry a second power row. Give
// that row the same bounded algebraic search before a general walk
// descends into either mask. Never follow a second residue from here.
SymRef refineRemainder(SymContext &Ctx, SymRef Term, const MBAOptions &Opts,
                       WorkBudget &Budget, SymRef Source, bool &Closed) {
  SymRef Child;
  for (auto F : Ctx.operands(Term)) {
    if (Ctx.op(F) != SymOp::Add)
      continue;
    if (Child)
      return Term;
    Child = F;
  }
  if (!Child)
    return Term;
  const auto N = Ctx.numOperands(Child);
  const size_t Arity = Ctx.numOperands(Term);
  auto Limits = Opts;
  Limits.MaxTableBytes -= sizeof(PartitionPowers);
  if (N < 2 || N > MaxDegree + 1 || !Budget.canConsume(Arity + 2 * N) ||
      Limits.MaxTableBytes < PowerExpansion::storage(Ctx.width(Child)))
    return Term;
  PartitionPowers Inner;
  if (!Inner.collect(Ctx, Ctx.operands(Child)) || Inner.Remainder ||
      !Budget.canConsume(Arity + Inner.Edges + 1))
    return Term;
  Budget.consume(Arity + Inner.Edges);
  Closed = Inner.complete(Ctx, Source);
  Inner.condition(Ctx);
  auto S = Inner.Mask ? Inner.Inputs.Source : Ctx.mkAdd(Inner.A, Inner.B);
  auto New = recover(Ctx, Inner, Child, S, Limits, Budget);
  if (New == Child)
    return Term;

  // Folding a product into a product can expose a second literal.
  // Count its flattened factors and charge any wide multiplication.
  const bool Product = Ctx.op(New) == SymOp::Mul;
  size_t Extra = Product ? Ctx.numOperands(New) : 1;
  if (Ctx.isConst(Ctx.operand(Term, 0)) &&
      Ctx.isConst(Product ? Ctx.operand(New, 0) : New)) {
    const size_t Words = llvm::APInt::getNumWords(Ctx.width(Term));
    if (Words > Budget.available() / Words)
      return Term;
    Extra += Words * Words;
  }
  if (!Budget.canConsume(Extra))
    return Term;
  Budget.consume(Extra);
  llvm::SmallVector<SymRef, MaxDegree + 1> Factors(Ctx.operands(Term));
  *llvm::find(Factors, Child) = New;
  auto Out = Ctx.mkMul(Factors);
  return readingScore(Ctx, Out) < readingScore(Ctx, Term) ? Out : Term;
}

bool shorterParity(const SymContext &Ctx, SymRef E, SymRef Out,
                   WorkBudget &Budget) {
  auto Pay = [&](size_t N) {
    return Budget.canConsume(N) && Budget.consume(N);
  };
  const auto First = Ctx.numCachedReadabilityNodes();
  if (!Pay(2 + Ctx.numNodes() - First))
    return false;
  for (size_t I = First; I < Ctx.numNodes(); ++I)
    if (!Pay(Ctx.numOperands(SymRef(I))))
      return false;
  return readingScore(Ctx, Out) < readingScore(Ctx, E);
}

// On an odd number of literals their product T forces their parity P.
// Thus P & ~T = P ^ T. For a second such pair R,U under a literal G,
// P ^ (G & R) is P & ~G if R=P, and P | G if R=~P. Prove the relation
// by matching the entire multiset of unsigned inputs and counting signs.
SymRef foldParityWord(SymContext &Ctx, SymRef E, WorkBudget &Budget,
                      size_t Bytes, bool &Complete, bool RootOnly) {
  Complete = false;
  if (Ctx.op(E) != SymOp::Xor)
    return E;
  struct Arm {
    SymRef Parity, Product, Gate;
    std::array<SymRef, MaxDegree> Base{};
    unsigned Negations = 0;
  };
  struct Tail {
    SymRef Term, Gate, Body;
  };
  struct Frame {
    Arm Plain, Gated, Item;
    std::array<Tail, MaxDegree> Rest;
    std::array<SymRef, MaxDegree + 1> Args;
  };
  const size_t Limbs = llvm::APInt::getNumWords(Ctx.width(E));
  const size_t Temp = 4 * Limbs * sizeof(uint64_t);
  if (Bytes < Temp + sizeof(Frame))
    return E;
  const size_t Blocks = llvm::divideCeil(Limbs, PowerWindows::Block);
  auto Pay = [&](size_t N) {
    return Budget.canConsume(N) && Budget.consume(N);
  };
  // Match each ordered pair in the same sweep as the sign read.
  // Never follow a complement through an arbitrary expression.
  auto Inspect = [&](SymRef T, Arm &A) {
    const auto M = Ctx.numOperands(T);
    if (Ctx.op(T) != SymOp::And || (M != 2 && M != 3) || !Pay(M))
      return false;
    for (auto V : Ctx.operands(T)) {
      const bool Neg = Ctx.op(V) == SymOp::Not;
      auto U = Neg ? Ctx.operand(V, 0) : V;
      if (Ctx.isVar(U))
        A.Gate = V;
      else if (Neg && Ctx.op(U) == SymOp::And)
        A.Product = U;
      else if (!Neg && Ctx.op(U) == SymOp::Xor)
        A.Parity = U;
      else
        return false;
    }
    if (!A.Parity)
      return false;
    if (!A.Product)
      return M == 2 && A.Gate;
    if ((M == 3) != bool(A.Gate))
      return false;
    const size_t K = Ctx.numOperands(A.Parity);
    if (!(K & 1) || K > A.Base.size() || K != Ctx.numOperands(A.Product) ||
        !Pay(1 + K))
      return false;
    for (size_t I = 0; I < K; ++I) {
      auto V = Ctx.operand(A.Parity, I);
      if (V != Ctx.operand(A.Product, I))
        return false;
      if (Ctx.op(V) == SymOp::Not) {
        ++A.Negations;
        V = Ctx.operand(V, 0);
      }
      if (!Ctx.isVar(V))
        return false;
      A.Base[I] = V;
    }
    std::sort(A.Base.begin(), A.Base.begin() + K);
    return true;
  };
  auto Visit = [&](auto &Self, SymRef V, size_t Space, size_t Depth,
                   bool &Done) -> SymRef {
    Done = false;
    const size_t N = Ctx.numOperands(V);
    if (!Depth || Space < sizeof(Frame) || N > MaxDegree || !Pay(N + 1))
      return V;
    Frame F;
    auto &L = F.Plain, &R = F.Gated;
    SymRef Plain;
    bool All = true;
    size_t Count = 0;
    // Snapshot the terms before any call that can extend the operand pool.
    for (auto T : Ctx.operands(V)) {
      auto &A = F.Item;
      A = {};
      if (!(RootOnly && L.Parity && R.Parity) && Inspect(T, A)) {
        if (!A.Product) {
          F.Rest[Count++] = {T, A.Gate, A.Parity};
          continue;
        }
        auto &Slot = A.Gate ? R : L;
        if (!Slot.Parity) {
          Slot = A;
          if (!A.Gate)
            Plain = T;
          if (RootOnly && Plain && !R.Parity) {
            // A gated arm with K literals costs 3+1+K to read.
            // Allow for the three gates, then the new nodes, their
            // edges and both score queries before opening that arm.
            const size_t K = Ctx.numOperands(L.Parity);
            const size_t Score = 3 + 2 + (K + 1) + (N + 1) + 2;
            if (!Budget.canConsume(4 + K + 3 * Blocks + Score))
              break;
          }
          continue;
        }
      }
      All = false;
      F.Rest[Count++] = {T, {}, {}};
    }
    if (!Plain)
      return V;
    if (!R.Parity || L.Base != R.Base) {
      // Even without a matching gated arm, P ^ T removes one
      // complement. Keep every other product opaque and bounded.
      if (!RootOnly || !Budget.canConsume(Blocks))
        return V;
      size_t Used = 0;
      for (auto X : Ctx.operands(V)) {
        if (Ctx.op(X) != SymOp::And || Ctx.numOperands(X) > 3 ||
            Ctx.isConst(Ctx.operand(X, 0)))
          return V;
        F.Args[Used++] = X == Plain ? L.Parity : X;
      }
      F.Args[Used++] = L.Product;
      Budget.consume(Blocks);
      return Ctx.mkXor(llvm::ArrayRef<SymRef>(F.Args).take_front(Used));
    }
    const bool Same = !((L.Negations ^ R.Negations) & 1);
    const auto G = R.Gate;
    const bool Negate = Same && Ctx.isVar(G);
    if (!Pay((3 + size_t(Negate)) * Blocks))
      return V;
    // Equal parities are interchangeable; keep the cheaper spelling.
    // A complemented selector already carries its positive literal.
    if (Same) {
      const auto P = L.Negations <= R.Negations ? L.Parity : R.Parity;
      F.Args[0] = Ctx.mkAnd(P, Negate ? Ctx.mkNot(G) : Ctx.operand(G, 0));
    } else
      F.Args[0] = Ctx.mkOr(L.Parity, G);
    F.Args[1] = L.Product;
    F.Args[2] = Ctx.mkAnd(G, R.Product);
    for (size_t I = 0; I < Count; ++I) {
      auto [Term, Gate, Body] = F.Rest[I];
      if (Body) {
        bool ChildDone;
        auto X = Self(Self, Body, Space - sizeof(Frame), Depth - 1, ChildDone);
        if (X != Body && Pay(Blocks))
          Term = Ctx.mkAnd(Gate, X);
        else
          ChildDone = false;
        All &= ChildDone;
      }
      F.Args[3 + I] = Term;
    }
    Done = All;
    return Ctx.mkXor(llvm::ArrayRef<SymRef>(F.Args).take_front(Count + 3));
  };
  bool Done;
  auto Out = Visit(Visit, E, Bytes - Temp, RootOnly ? 1 : MaxDegree, Done);
  if (Out == E)
    return E;
  if (!shorterParity(Ctx, E, Out, Budget))
    return E;
  Complete = Done;
  return Out;
}

// A selector with its own Boolean gates can absorb a second copy
// of the source during joint synthesis. Price its common spelling once
// for both complementary arms.
bool compositeSelector(const SymContext &Ctx, SymRef M) {
  if (!M || Ctx.op(M) != SymOp::Xor ||
      Ctx.numOperands(M) > limits::kMaxBooleanBoundaryNodes)
    return false;
  bool Gate = false;
  for (auto V : Ctx.operands(M)) {
    if (!simpleInput(Ctx, V))
      return false;
    Gate |= Ctx.op(V) == SymOp::And || Ctx.op(V) == SymOp::Or;
  }
  return Gate;
}

// Do not reopen an already usable power row for one stray factor.
// Repeated foreign masks may supply a different spelling of both axes.
bool mayContainAliases(const SymContext &Ctx, const PartitionPowers &Row) {
  if (!Row.Remainder || Ctx.isVar(Row.Inputs.Source))
    return false;
  unsigned Foreign = 0;
  for (auto T : Ctx.operands(Row.Remainder)) {
    if (Ctx.isConst(T) || T == Row.A || T == Row.B)
      continue;
    if (Ctx.op(T) != SymOp::And)
      return false;
    ++Foreign;
  }
  return Foreign >= 2;
}

// Factor a three-way carry or a two-way mux into a parity and
// a gated parity. Keep the remaining XOR terms independent.
struct ParityCover {
  SymRef Node, Select, A, B;

  bool match(const SymContext &Ctx, SymRef X, WorkBudget &Budget) {
    auto Pay = [&](size_t N) {
      return Budget.canConsume(N) && Budget.consume(N);
    };
    if (Ctx.op(X) != SymOp::Xor || Ctx.numOperands(X) > MaxDegree ||
        !Pay(1 + Ctx.numOperands(X)))
      return false;
    auto Literal = [&](SymRef V) {
      return Ctx.isVar(Ctx.op(V) == SymOp::Not ? Ctx.operand(V, 0) : V);
    };
    auto Pair = [&](SymRef T) {
      return Ctx.numOperands(T) == 2 && Pay(2) &&
             llvm::all_of(Ctx.operands(T), Literal);
    };
    for (auto V : Ctx.operands(X)) {
      if (Ctx.op(V) == SymOp::Or && Ctx.numOperands(V) <= 3 &&
          Ctx.op(Ctx.operand(V, 0)) == SymOp::And && Pay(Ctx.numOperands(V)) &&
          llvm::all_of(Ctx.operands(V), [&](SymRef T) {
            return Ctx.op(T) == SymOp::And && Pair(T);
          })) {
        if (Node)
          return false;
        Node = V;
      } else if (!Literal(V) &&
                 !((Ctx.op(V) == SymOp::And || Ctx.op(V) == SymOp::Or) &&
                   Pair(V)))
        return false;
    }
    if (!Node)
      return false;
    auto Terms = Ctx.operands(Node);
    if (Terms.size() == 2) {
      // (S & A) | (~S & B) = B ^ (S & (A ^ B)).
      for (auto T : Terms)
        for (unsigned I = 0; I < 2; ++I) {
          auto S = Ctx.operand(T, I);
          if (!Ctx.isVar(S))
            continue;
          const auto U = T == Terms.front() ? Terms.back() : Terms.front();
          for (unsigned J = 0; J < 2; ++J)
            if (isDirectComplement(Ctx, S, Ctx.operand(U, J))) {
              Select = S;
              A = Ctx.operand(T, 1 - I);
              B = Ctx.operand(U, 1 - J);
              return true;
            }
        }
      return false;
    }
    if (Terms.size() != 3)
      return false;
    // AB | AC | BC = AB ^ (C & (A ^ B)).
    // Pick two literals with equal polarity, then A ^ B needs no NOTs.
    for (unsigned I = 0; I != 3; ++I) {
      MaskPair P;
      const auto Side = Terms[I];
      if (P.find(Ctx, Terms[(I + 1) % 3], Terms[(I + 2) % 3]) &&
          P.First != P.Second && Ctx.op(P.First) == Ctx.op(P.Second) &&
          llvm::is_contained(Ctx.operands(Side), P.First) &&
          llvm::is_contained(Ctx.operands(Side), P.Second)) {
        Select = P.Source;
        A = P.First;
        B = P.Second;
        return true;
      }
    }
    return false;
  }
};

// Two five-input words can each need four terminal recipes.
bool preferCovers(const SymContext &Ctx, const PartitionPowers &Row,
                  const WorkBudget &Budget) {
  auto Candidate = [&](SymRef X) {
    return Ctx.op(X) == SymOp::Xor && Ctx.numOperands(X) <= MaxDegree &&
           llvm::any_of(Ctx.operands(X), [&](SymRef T) {
             return Ctx.op(T) == SymOp::Or && Ctx.numOperands(T) <= 3 &&
                    Ctx.op(Ctx.operand(T, 0)) == SymOp::And;
           });
  };
  const auto S = Row.Inputs.Source;
  if (!Row.Mask || Row.OtherInput || Row.Verified.active() ||
      Budget.unlimited() || !Budget.canConsume(2 * bitwiseSynthesisWork(3)) ||
      !Candidate(S) || !Candidate(Row.Mask))
    return false;
  const auto Cost =
      llvm::SaturatingAdd(readingCost(Ctx, S), readingCost(Ctx, Row.Mask));
  const size_t Leaves = 2 * 4 * bitwiseSynthesisWork(3);
  return !Budget.canConsume(Leaves) || Cost > (Budget.available() - Leaves) / 6;
}

SymRef foldCover(SymContext &Ctx, SymRef V, size_t Bytes, WorkBudget &Budget) {
  const size_t N = Ctx.numOperands(V);
  const size_t Limbs = llvm::APInt::getNumWords(Ctx.width(V));
  const size_t Blocks =
      llvm::divideCeil(Limbs, limits::kSynthesisMaskBlockLimbs);
  llvm::SmallVector<SymRef, MaxDegree + 1> Terms;
  // Even the smallest cover has two pair products. Leave room for its
  // joins and their scores before reading the rest of the word.
  const size_t Read = N + 1 + 2 * 3;
  constexpr size_t Live =
      sizeof(Terms) + sizeof(ParityCover) + sizeof(MaskPair);
  if (Bytes < Live + 4 * Limbs * sizeof(uint64_t) ||
      !Budget.canConsume(Read + 2 * Blocks + N + 2 + 2 * 3))
    return V;
  ParityCover P;
  if (!P.match(Ctx, V, Budget))
    return V;
  auto Neg = [&](SymRef T) { return Ctx.op(T) == SymOp::Not; };
  auto Base = [&](SymRef T) { return Neg(T) ? Ctx.operand(T, 0) : T; };
  const auto A = Base(P.A), B = Base(P.B), S = Base(P.Select);
  if (A == B || S == A || S == B)
    return V;
  const bool Carry = Ctx.numOperands(P.Node) == 3;
  // SymContext interns each distinct variable pair without building
  // width-sized masks. Charge both compound gates at full width and
  // reserve a visit per node and edge; shorterParity bills the real DAG.
  const size_t Score = 2 + 3 * (2 + size_t(Carry)) + N + 2;
  const size_t Emit = 1 + size_t(Carry) + 2 * Blocks;
  if (!Budget.canConsume(Emit + Score))
    return V;
  Budget.consume(Emit);
  Terms.append(Ctx.operands(V).begin(), Ctx.operands(V).end());
  const auto Index = llvm::find(Terms, P.Node) - Terms.begin();
  auto D = Ctx.mkXor(A, B);
  // Complementing the unmatched carry input swaps AB and A|B.
  // For a mux, B ^ (S & ~(A^B)) = A ^ (S | (A^B)).
  bool Flip = Neg(P.B);
  if (Carry) {
    Terms[Index] = Flip != Neg(P.Select) ? Ctx.mkOr(A, B) : Ctx.mkAnd(A, B);
    Terms.push_back(Ctx.mkAnd(S, D));
  } else {
    const bool Different = Flip != Neg(P.A);
    Terms[Index] = Different ? A : B;
    Terms.push_back(Different ? Ctx.mkOr(S, D) : Ctx.mkAnd(S, D));
  }
  // XOR carries one parity of complements. De Morgan removes two
  // negations at once, or moves an odd complement to a mixed pair.
  auto Mixed = Terms.end();
  auto Dual = [&](SymRef T) {
    const auto X = Ctx.operand(T, 0), Y = Ctx.operand(T, 1);
    auto L = Ctx.mkNot(X), R = Ctx.mkNot(Y);
    return Ctx.op(T) == SymOp::Or ? Ctx.mkAnd(L, R) : Ctx.mkOr(L, R);
  };
  for (auto I = Terms.begin(); I != Terms.end() - 1; ++I) {
    if (I == Terms.begin() + Index)
      continue;
    if (Ctx.isVar(Base(*I))) {
      Flip ^= Neg(*I);
      *I = Base(*I);
      // The compound gate cannot cancel against a literal or a pair.
      // If an even parity reduces to two terms, S ^ (S & D) can
      // introduce another AND. Losing the exposed mux literal can
      // also open the two-OR mask path. Leave such overlaps alone.
      if (!(Terms.size() & 1) && (*I == S || *I == Terms[Index]))
        return V;
      continue;
    }
    const bool L = Neg(Ctx.operand(*I, 0)), R = Neg(Ctx.operand(*I, 1));
    if (L && R && Budget.canConsume(Score + 4 + 3)) {
      Budget.consume();
      *I = Dual(*I);
      Flip = !Flip;
    } else if (L != R)
      Mixed = I;
  }
  if (Flip && Mixed != Terms.end() &&
      Budget.canConsume(Score + Blocks + 1 + 5)) {
    Budget.consume(Blocks + 1);
    *Mixed = Dual(*Mixed);
    Flip = false;
  }
  auto Out = Ctx.mkXor(Terms);
  if (Flip) {
    // A NOT on an XOR is interned directly. If the builder collapsed
    // the XOR to some other operator, allow for a full-width fold.
    const auto Price = Ctx.op(Out) == SymOp::Xor ? 1 : Blocks;
    if (!Budget.canConsume(Price))
      return V;
    Budget.consume(Price);
    Out = Ctx.mkNot(Out);
  }
  return shorterParity(Ctx, V, Out, Budget) ? Out : V;
}

// A compact product can still spell a large selector many times.
// Search each surviving, nontrivial word once. Only a complete traversal
// of the remaining arithmetic and successful word proofs may finish it.
SymRef refineWords(SymContext &Ctx, const PartitionPowers &Row, SymRef E,
                   const MBAOptions &Opts, WorkBudget &Budget, bool &Complete,
                   bool Covers) {
  struct Word {
    SymRef From, To;
  };
  llvm::SmallVector<Word, 3> Words;
  const auto &In = Row.Inputs;
  size_t Cost = 0;
  for (auto V : {In.Source, Row.Mask ? Row.Mask : In.First,
                 Row.Mask ? SymRef{} : In.Second}) {
    if (V && !simpleInput(Ctx, V)) {
      Words.push_back({V, {}});
      Cost = llvm::SaturatingAdd(Cost, readingCost(Ctx, V));
    }
  }
  // When the full selector does not fit, a parity and a gated
  // parity at its root can still be joined. Keep descendants opaque
  // and leave the partial result open to the regular search.
  const bool RootOnly = Covers || Cost > Budget.available();
  const auto ExtraBlocks = (llvm::APInt::getNumWords(Ctx.width(E)) - 1) /
                           limits::kSynthesisMaskBlockLimbs;
  // A lone correction no longer shares the source with a power.
  // Prefer its direct masked form unless both the source and the
  // reattached arm can afford two ternary leaves and a wide join.
  const bool ReuseWord =
      Row.Independent && !Row.Verified.active() &&
      (Row.Entries ||
       Budget.canConsume(2 * (2 * bitwiseSynthesisWork(3) + 4 * ExtraBlocks)));
  // A correction controlled by an independent literal can keep
  // its outer gate. When a mask per source node is unaffordable,
  // try the source alone before splitting both polarities. Hold
  // room for two ternary leaves and a full-width join per arm.
  const bool Single =
      Row.Independent && !Row.Entries &&
      Cost > Budget.available() / (ExtraBlocks + 1) &&
      Budget.canConsume(2 * (2 * bitwiseSynthesisWork(3) + ExtraBlocks));
  // A simple switch need not be synthesized a second time in both
  // polarities when there is only room to read one copy of its source.
  auto FitsBoth = [&] {
    const size_t Leaf = bitwiseSynthesisWork(3);
    if (!Budget.canConsume(Leaf))
      return false;
    // Reserve a read and a check of each of S, A and B. With
    // overlapping selectors the gates themselves must also fit.
    const auto Available = (Budget.available() - Leaf) / 2;
    if (Cost > Available / 3)
      return false;
    return Row.Mask ||
           llvm::SaturatingAdd(readingCost(Ctx, Row.A),
                               readingCost(Ctx, Row.B)) <= Available - Cost;
  };
  const bool Shared = Words.size() == 1 && Words.front().From == In.Source &&
                      (Single || ReuseWord || !FitsBoth());
  const bool Local = Cost > Budget.available() / 2;
  // Two parity networks can survive in three forms: S, S & M and
  // S & ~M. If reading, rebuilding and checking those forms separately
  // is too costly, process S and M once each and rebuild both arms.
  const bool Staged =
      !Local && Words.size() == 2 && Words.front().From == In.Source &&
      Ctx.op(In.Source) == SymOp::Xor &&
      Ctx.op(Words.back().From) == SymOp::Xor &&
      Ctx.numOperands(Words.back().From) <= MaxDegree &&
      llvm::any_of(Ctx.operands(Words.back().From),
                   [&](SymRef V) { return Ctx.op(V) == SymOp::And; }) &&
      llvm::SaturatingAdd(
          llvm::SaturatingAdd(readingCost(Ctx, Row.A), readingCost(Ctx, Row.B)),
          Row.Mask ? readingCost(Ctx, In.Source) : size_t(0)) >
          Budget.available() / 3;
  // Even a small selector can have a removable parity arm when
  // the source itself is too large to open.
  const bool Separate = Covers || ((!Local || (RootOnly && Shared)) &&
                                   compositeSelector(Ctx, Row.Mask));
  const bool Joint = !Local && !Shared && !Staged && !Separate;
  if (Separate) {
    Words.clear();
    for (auto V : {In.Source, Row.Mask})
      Words.push_back({V, {}});
  } else if (Joint) {
    Words.clear();
    for (auto V : {Row.A, Row.B, In.Source})
      Words.push_back({V, {}});
  }
  if (RootOnly && !llvm::any_of(Words, [&](const Word &Item) {
        return Ctx.op(Item.From) == SymOp::Xor;
      }))
    return {};
  bool ShortParity = false;
  bool Covered = true;
  std::array<SymRef, limits::kMaxBooleanBoundaryNodes> Edges;
  WordBoundary Boundary(Ctx, &Row.Verified);
  constexpr size_t Live = sizeof(Row) + sizeof(Words) + sizeof(Edges);
  if (Opts.MaxTableBytes < Live + sizeof(Boundary))
    return {};
  auto Limits = Opts;
  Limits.MaxTableBytes -= Live;
  SymRef A, B, Sum, RebuiltSum;
  // Rewriting a descendant is useful only if the result can be
  // propagated back through its parents. Do not spend their rebuild
  // allowance on another split or on a lower-priority sibling.
  size_t Next = 0, Pending = 0, SourceWork = 0;
  const size_t Blocks = llvm::divideCeil(llvm::APInt::getNumWords(Ctx.width(E)),
                                         PowerWindows::Block);
  // Keep one read for the other network before choosing between a
  // table and a local parity proof. A table must also accommodate two
  // wide ternary joins. Limit an early table to leave the next word
  // room to read and rebuild; only work actually done is charged.
  auto TableAllowance = [&](SymRef V, size_t Free) -> size_t {
    if (Covers || !Staged)
      return Free;
    const auto &Other = V == In.Source ? Words.back() : Words.front();
    const auto Peer = Other.To ? 0 : readingCost(Ctx, Other.From);
    const auto Reserve =
        llvm::SaturatingAdd(Peer, 2 * ExtraBlocks * bitwiseSynthesisWork(3));
    // Two reads, selection, build and score.
    if (Reserve > Free || readingCost(Ctx, V) > (Free - Reserve) / 5)
      return 0;
    return Free - std::min(Free / 2, llvm::SaturatingAdd(Peer, Peer));
  };
  auto Visit = [&](auto &Self, SymRef V) -> SymRef {
    for (auto &W : Words) {
      if (W.From != V)
        continue;
      if (!W.To) {
        // A shorter source reaches both arms. Give its remaining
        // copies priority over a selector on just one side.
        if (RootOnly && !Covers && Words.front().From == In.Source &&
            Words.front().To && Words.front().To != In.Source) {
          Covered = false;
          return V;
        }
        const auto Free = Budget.available() - Pending;
        const auto Allowance = TableAllowance(V, Free);
        // If the source was already shortened, a simple selector can
        // reuse that proof. A conditioned arm no longer has the original
        // operands and cannot take this shortcut.
        SymRef Gate;
        if (SourceWork && !Row.OtherInput)
          Gate = V == Row.A ? In.First : In.Second;
        const bool Reuse = Gate && simpleInput(Ctx, Gate);
        // An independent selector needs only an AND. The negative
        // arm may still save a NOT with ~(M | ~S); reopen it only
        // with room for both halves and a check, priced at the
        // measured source work. For other masks allow a cheaper
        // split that drops up to two ternary leaves.
        const bool TryInverse = Reuse && Row.Independent &&
                                Ctx.op(Gate) == SymOp::Not &&
                                SourceWork <= Free / 3;
        const bool Skip =
            Reuse &&
            ((Row.Independent && !TryInverse) ||
             Free < SourceWork -
                        std::min(SourceWork / 2, 2 * bitwiseSynthesisWork(3)));
        WorkBudget Child(Allowance ? Allowance : Free);
        // A parity paired with the complement of its literal product
        // is already in the local proof language. Do not split a wide
        // network when the remaining work only covers its top arms.
        ShortParity |=
            !Covers && Separate && V == In.Source && Row.Verified.widePair() &&
            Ctx.op(V) == SymOp::Xor && Ctx.numOperands(V) <= MaxDegree &&
            llvm::any_of(
                Ctx.operands(V),
                [&](SymRef T) {
                  if (Ctx.op(T) != SymOp::And || Ctx.numOperands(T) != 2)
                    return false;
                  auto L = Ctx.operand(T, 0), R = Ctx.operand(T, 1);
                  if (Ctx.op(R) == SymOp::Xor)
                    std::swap(L, R);
                  return Ctx.op(L) == SymOp::Xor && Ctx.op(R) == SymOp::Not &&
                         Ctx.op(Ctx.operand(R, 0)) == SymOp::And;
                }) &&
            (Free < llvm::SaturatingAdd(readingCost(Ctx, V),
                                        2 * bitwiseSynthesisWork(3)) ||
             // A literal-free plan can leave its identity masks implicit.
             // Keep the table path if two leaves and the structural
             // reads, builds and checks fit. The plan still has to pay
             // for every actual gate and verify its output.
             (readingCost(Ctx, V) > Free / (2 + ExtraBlocks) &&
              Cost > (Free - 2 * bitwiseSynthesisWork(3)) / 6));
        // A wide parity of products lies outside the small parity
        // walk. Reuse the root's literal pairing with its column check
        // when this source alone would dominate all three views.
        const auto Body = Ctx.op(V) == SymOp::Not ? Ctx.operand(V, 0) : V;
        if (Shared && !Separate && V == In.Source && !Row.Verified.active() &&
            Cost > Free / 3 && Ctx.op(Body) == SymOp::Xor &&
            Ctx.numOperands(Body) > MaxDegree) {
          unsigned Inputs = 0;
          W.To = Boundary.fold(V, Limits, Child, &Inputs);
        } else if (Covers || (ShortParity && V == Row.Mask))
          W.To =
              foldCover(Ctx, V, Limits.MaxTableBytes - sizeof(Boundary), Child);
        else if (Local || ShortParity || (Staged && !Allowance)) {
          bool Done;
          W.To = foldParityWord(Ctx, V, Child,
                                Limits.MaxTableBytes - sizeof(Boundary), Done,
                                RootOnly);
          Covered &= Done;
        } else if (Skip)
          W.To = V;
        else
          W.To = Boundary.fold(V, Limits, Child);
        Budget.consume(Child.used());
        // The source, the selector, NOT and AND form an upper
        // bound even if the larger synthesis succeeded.
        if (Reuse && (W.To == V ||
                      (TryInverse && readingCost(Ctx, W.To) >
                                         llvm::SaturatingAdd(
                                             readingCost(Ctx, Words.back().To),
                                             size_t(3))))) {
          const auto Source = Words.back().To;
          const auto Price =
              5 + Blocks +
              (Ctx.op(Source) == SymOp::And ? Ctx.numOperands(Source) : 0);
          if (Budget.available() - Pending >= Price) {
            Budget.consume(Price);
            auto Candidate = Ctx.mkAnd(Source, Gate);
            if (readingScore(Ctx, Candidate) < readingScore(Ctx, W.To))
              W.To = Candidate;
          }
        }
        if (Joint && V == In.Source && W.To != V)
          SourceWork = Child.used();
        Covered &= W.To != V || (Separate && simpleInput(Ctx, V));
      }
      return W.To;
    }
    if (V == Row.Proven)
      return V;
    if (V == Row.A && A)
      return A;
    if (V == Row.B && B)
      return B;
    if (V == Sum)
      return RebuiltSum;
    if (!(Separate &&
          (V == Row.A || V == Row.B || V == In.First || V == In.Second)) &&
        simpleInput(Ctx, V))
      return V;
    const auto Op = Ctx.op(V);
    if (Op != SymOp::Add && Op != SymOp::Mul && Op != SymOp::And &&
        Op != SymOp::Not)
      return {};
    const size_t N = Ctx.numOperands(V);
    const size_t Rebuild = N + Blocks;
    if (N > Edges.size() - Next ||
        !Budget.canConsume(Pending + Rebuild + 1 + (RootOnly ? 1 : N))) {
      Covered = false;
      return V;
    }
    Pending += Rebuild;
    Budget.consume(RootOnly ? 1 : 1 + N);
    auto Args = llvm::MutableArrayRef(Edges).slice(Next, N);
    Next += N;
    bool Changed = false;
    for (size_t I = 0; I < N; ++I) {
      // A partial pass need not open every sibling. Charge visits as
      // they occur, reserving the full arity for copying and rebuilding.
      if (RootOnly) {
        if (Budget.available() == Pending) {
          if (Changed)
            llvm::copy(Ctx.operands(V).drop_front(I), Args.begin() + I);
          Covered = false;
          break;
        }
        Budget.consume();
      }
      auto X = Ctx.operand(V, I);
      auto Y = Self(Self, X);
      if (!Y)
        return {};
      Changed |= Y != X;
      Args[I] = Y;
      // Equal factors are contiguous. One proof covers the run.
      if (RootOnly && Op == SymOp::Mul)
        while (I + 1 < N && Ctx.operand(V, I + 1) == X)
          Args[++I] = Y;
    }
    Pending -= Rebuild;
    if (!Changed)
      return V;
    Budget.consume(Rebuild);
    auto Result = Ctx.rebuild(V, Args);
    if (V == Row.A)
      A = Result;
    if (V == Row.B)
      B = Result;
    // A raised overlapping partition repeats the sum itself.
    if (!Row.Mask && Op == SymOp::Add && N == 2 &&
        ((Ctx.operand(V, 0) == Row.A && Ctx.operand(V, 1) == Row.B) ||
         (Ctx.operand(V, 0) == Row.B && Ctx.operand(V, 1) == Row.A))) {
      Sum = V;
      RebuiltSum = Result;
    }
    return Result;
  };
  auto Out = Visit(Visit, E);
  if (!Out || Out == E || readingScore(Ctx, Out) >= readingScore(Ctx, E))
    return {};
  Complete = Covered;
  return Out;
}

// Keep a lower-degree monomial out of the coefficient row. The two
// masked words are disjoint, so their *integer sum* is the source.
// At degree two a correction on AB has already merged into column 1.
SymRef mixedPower(SymContext &Ctx, SymRef E, PartitionPowers &Row,
                  WorkBudget &Budget, ProductFold &Status) {
  auto Terms = Ctx.operands(E);
  const size_t N = Terms.size();
  const unsigned W = Ctx.width(E);
  if (N > MaxDegree + 2 || W < 2)
    return {};
  auto Degree = [&](SymRef T) -> size_t {
    if (Ctx.op(T) != SymOp::Mul || Ctx.op(Ctx.operands(T).back()) != SymOp::And)
      return 0;
    return Ctx.numOperands(T) - Ctx.isConst(Ctx.operand(T, 0));
  };
  // At most one product is short; a pair always contains a row member.
  const auto D = std::max(Degree(Terms[0]), Degree(Terms[1]));
  if (D < 2 || D > MaxDegree || N > D + 2 || (D == 2 && W > 64))
    return {};
  llvm::SmallVector<SymRef, MaxDegree + 1> High;
  SymRef Low;
  for (auto T : Terms) {
    auto Size = Degree(T);
    if (Size == D) {
      if (High.size() == D + 1)
        return {};
      High.push_back(T);
    } else if (!Low && Size >= 2 && Size < D)
      Low = T;
    else
      return {};
  }
  if (D > 2 && !Low)
    return {};
  Row = {};
  if (!Row.collect(Ctx, High, D) || !Row.Mask || Row.Remainder || Row.First ||
      Row.Last != D || Row.literal(Ctx, 0) || Row.literal(Ctx, D))
    return {};
  const auto A = Row.A, B = Row.B;
  const auto Blocks =
      llvm::divideCeil(llvm::APInt::getNumWords(W), PowerWindows::Block);
  SymRef Extra;
  if (Low) {
    auto Tail = Ctx.operands(Low);
    const auto K = Ctx.isConst(Tail.front()) ? Tail.front() : SymRef{};
    Tail = Tail.drop_front(bool(K));
    if (!llvm::all_of(Tail, [&](SymRef T) { return T == A || T == B; }))
      return {};
    // AB is even: the low bit cannot belong to both halves.
    if (K && Tail.front() != Tail.back()) {
      if (W <= 64) {
        if (Ctx.constWords(K).front() == (uint64_t{1} << (W - 1)))
          Low = {};
      } else if (!Ctx.constWords(K).front()) {
        if (!Budget.canConsume(Blocks))
          return {};
        Budget.consume(Blocks);
        if (Ctx.constValue(K).isSignMask())
          Low = {};
      }
    }
  }
  const size_t Work = 2 * N + Row.Edges + 3 * D + 6 + (D - 1) * Blocks;
  if (!Budget.canConsume(Work))
    return {};
  Budget.consume(Work);
  const auto Mask = llvm::maskTrailingOnes<uint64_t>(std::min(64u, W));
  if (D == 2) {
    const auto K = Row.literal(Ctx, 1);
    const uint64_t Mid = K ? Ctx.constWords(K).front() : bool(Row.Weights[1]);
    // AB ignores the sign bit of its scale. Prefer a bare product
    // or a subtraction whenever that bit is the only difference.
    const auto Diff = (Mid - 2) & (Mask >> 1);
    if (Diff) {
      Low = Ctx.mkMul(A, B);
      if (Diff != 1)
        Low = Ctx.mkMul(Ctx.mkConst(W, Diff == (Mask >> 1) ? Mask : Diff), Low);
    }
  } else {
    // Absent entries are zero, unscaled products one. Compare at
    // width W: e.g. the outer mixed terms of (A+B)^4 vanish at i2.
    uint64_t Choose = 1;
    for (size_t I = 1; I < D; ++I) {
      Choose = Choose * (D + 1 - I) / I;
      const auto Expected = Choose & Mask;
      auto K = Row.literal(Ctx, I);
      if (K) {
        auto Digits = Ctx.constWords(K);
        if (Digits.front() == Expected &&
            llvm::all_of(Digits.drop_front(),
                         [](uint64_t V) { return V == 0; }))
          continue;
      } else if (Expected == bool(Row.Weights[I]))
        continue;
      // A^(D-I)*B^I contains at least min(I,D-I) factors AB.
      // Only those top bits of its coefficient are unobservable.
      const auto Lost = static_cast<unsigned>(std::min(I, D - I));
      if (Lost >= W)
        continue;
      const auto Price = 3 * Blocks + D + 2;
      if (!Budget.canConsume(Price))
        return {};
      Budget.consume(Price);
      auto Delta = K ? Ctx.constValue(K) : llvm::APInt(W, bool(Row.Weights[I]));
      Delta -= Expected;
      Delta.clearHighBits(Lost);
      if (Delta.isZero())
        continue;
      if (Extra)
        return {};
      if (!Delta.isOne() && Delta.isMask(W - Lost))
        Delta.setAllBits();
      llvm::SmallVector<SymRef, MaxDegree + 1> Correction;
      if (!Delta.isOne())
        Correction.push_back(Ctx.mkConst(Delta));
      Correction.append(D - I, A);
      Correction.append(I, B);
      Extra = Ctx.mkMul(Correction);
    }
  }
  llvm::SmallVector<SymRef, MaxDegree> Factors(D, Row.Inputs.Source);
  auto Result = Ctx.mkMul(Factors);
  if (Low)
    Result = Ctx.mkAdd(Result, Low);
  if (Extra)
    Result = Ctx.mkAdd(Result, Extra);
  if (readingScore(Ctx, Result) >= readingScore(Ctx, E))
    return {};
  // Do not expand a freshly introduced cross term back into its
  // original two squares. A residual on both axes can reopen the
  // factor search for every use; leave it for a larger request.
  const auto Reach = Budget.available() / limits::kStructuralFactorMaxEdges;
  if (!Budget.unlimited() &&
      (N == 2 || Reach < 2 ||
       ((Low || Extra) && Reach < readingCost(Ctx, Result))))
    Status = ProductFold::Local;
  return Result;
}

SymRef foldPowerTerms(SymContext &Ctx, PowerSum &Input, const MBAOptions &Opts,
                      WorkBudget &Budget, ProductFold &Status) {
  auto E = Input.Root;
  const auto N = Input.terms(Ctx).size();
  PartitionPowers Row;
  bool Aliases = !Row.collect(Ctx, Input.terms(Ctx));
  if (Aliases) {
    if (!Input.Offset)
      if (auto Mixed = mixedPower(Ctx, E, Row, Budget, Status))
        return Mixed;
    Row = {};
    if (!collectAliases(Ctx, Input, Opts, Budget, Row, &Input.Grouped))
      return Input.Grouped ? Input.Grouped : E;
  } else if (Budget.canConsume(2 * (N * (Row.Degree + 1) + Row.Edges + 1)) &&
             mayContainAliases(Ctx, Row)) {
    // A single exceptional product can be an alias too. Keep the
    // ordinary residual when no complete assignment proof is found.
    PartitionPowers Candidate;
    auto Limits = Opts;
    Limits.MaxTableBytes -= sizeof(Candidate);
    WorkBudget Spare(Budget.unlimited() ? Budget.available()
                                        : Budget.available() / 2);
    bool Ok = collectAliases(Ctx, Input, Limits, Spare, Candidate, nullptr);
    Budget.consume(Spare.used());
    if (Ok) {
      Row = Candidate;
      Aliases = true;
    }
  }
  if (!Budget.canConsume(Row.Edges + 1))
    return E;
  // Charge the row once, regardless of which alternative wins.
  Budget.consume(Row.Edges);
  const bool Complete = !Budget.unlimited() && Row.complete(Ctx);
  Row.condition(Ctx);
  const auto S = Row.Mask ? Row.Inputs.Source : Ctx.mkAdd(Row.A, Row.B);
  auto Original = E;
  // An alias row already counts its corrected endpoint in the
  // original product. Only a separate summand reduces the row arity.
  if (Row.Remainder && !Aliases) {
    llvm::SmallVector<SymRef, MaxDegree + 1> Terms;
    for (auto T : Input.terms(Ctx))
      if (T != Row.Remainder)
        Terms.push_back(T);
    E = Ctx.mkAdd(Terms);
  }
  const bool Covers = preferCovers(Ctx, Row, Budget);
  auto Out = recover(Ctx, Row, E, S, Opts, Budget);
  if (Out == E)
    return Original;
  bool Open = false;
  // A shorter common word reaches every residual factor. Only defer
  // the scale search when the unscaled spelling already wins.
  bool Defer = false;
  if (Aliases && Row.Proven) {
    Out = Ctx.mkAdd(Out, Row.Remainder);
    Defer = Covers && readingScore(Ctx, Out) < readingScore(Ctx, Original);
    if (!Defer)
      Out = shareResidualScale(Ctx, Row, Out, Budget);
  } else if (Row.Remainder) {
    bool Closed = false;
    auto Rest = refineRemainder(Ctx, Row.Remainder, Opts, Budget,
                                Row.Inputs.Source, Closed);
    // Only the original switches, or a fresh gate over the same
    // source with a trivial selector, are covered by the outer pass.
    for (auto T : Ctx.operands(Row.Remainder)) {
      if (T == Row.A || T == Row.B || T == Row.Proven || simpleInput(Ctx, T))
        continue;
      if (Ctx.op(T) == SymOp::And && Ctx.numOperands(T) == 2 &&
          ((Ctx.operand(T, 0) == Row.Inputs.Source &&
            simpleInput(Ctx, Ctx.operand(T, 1))) ||
           (Ctx.operand(T, 1) == Row.Inputs.Source &&
            simpleInput(Ctx, Ctx.operand(T, 0)))))
        continue;
      if (Ctx.op(T) == SymOp::Add && Closed && Rest != Row.Remainder)
        continue;
      Open = true;
    }
    Out = Ctx.mkAdd(Out, Rest);
  }
  if ((Row.Remainder || Aliases) &&
      readingScore(Ctx, Out) >= readingScore(Ctx, Original))
    return Original;
  if (Ctx.isConst(Out) ||
      (!Row.Entries && Row.Proven && Ctx.op(Out) == SymOp::Mul &&
       Ctx.numOperands(Out) == 2 && Ctx.isConst(Ctx.operand(Out, 0)) &&
       Ctx.operand(Out, 1) == Row.Proven)) {
    Status = ProductFold::Complete;
    return Out;
  }
  const bool Polynomial = Complete && Row.hasParityProducts(Ctx);
  if ((Covers || !Complete || Polynomial ||
       (Aliases && compositeSelector(Ctx, Row.Mask))) &&
      !Budget.unlimited()) {
    bool Closed = false;
    if (auto T = refineWords(Ctx, Row, Out, Opts, Budget, Closed, Covers)) {
      if (Closed && !Open)
        Status = ProductFold::Complete;
      return Defer ? shareResidualScale(Ctx, Row, T, Budget) : T;
    }
    if (Defer)
      Out = shareResidualScale(Ctx, Row, Out, Budget);
  }
  if (Complete && !Open)
    Status = ProductFold::Complete;
  return Out;
}

// Recover each homogeneous factor before opening its descendants.
// Multiplying two expanded rows first would form their Cartesian
// product and spend the allowance on unrelated word leaves.
SymRef foldPowerFactors(SymContext &Ctx, SymRef E, const MBAOptions &Opts,
                        WorkBudget &Budget, ProductFold &Status) {
  const size_t N = Ctx.numOperands(E);
  const unsigned Width = Ctx.width(E);
  llvm::SmallVector<SymRef, MaxDegree> Factors;
  // A join can expose all factors and a leading scale in each row.
  if (N > MaxDegree)
    return E;
  const size_t Live = sizeof(Factors) + N * (MaxDegree + 1) * sizeof(SymRef);
  if (Opts.MaxTableBytes < Live + PowerExpansion::storage(Width))
    return E;
  for (auto T : Ctx.operands(E))
    if (Ctx.op(T) != SymOp::Add || Ctx.numOperands(T) < 3 ||
        Ctx.numOperands(T) > MaxDegree + 1 ||
        Ctx.op(Ctx.operand(T, 0)) != SymOp::Mul)
      return E;

  // Reserve the final product. The next row cannot spend the
  // allowance to flatten or rescale a previous successful row.
  const size_t Words = llvm::APInt::getNumWords(Width);
  size_t Reserve = N + llvm::divideCeil(Words, PowerWindows::Block);
  if (!Budget.canConsume(Reserve + N))
    return E;
  Budget.consume(N);
  bool Scaled = false, Changed = false, Closed = !Budget.unlimited();
  SymRef Previous, Reduced;
  for (size_t I = 0; I < N; ++I) {
    const auto T = Ctx.operand(E, I);
    if (T != Previous) {
      Previous = T;
      Reduced = T;
      PartitionPowers Row;
      const size_t Terms = Ctx.numOperands(T);
      // A square is itself a product of two operands. Only here
      // does it not compete with the ordinary root quadratic pass.
      if (Budget.canConsume(Reserve + Terms * (1 + MaxDegree))) {
        const bool Match = Row.collect(Ctx, Ctx.operands(T), 2);
        Budget.consume(Terms + Row.Edges);
        if (Match && Row.Mask && !Row.Remainder) {
          WorkBudget Free(Budget.unlimited() ? Budget.available()
                                             : Budget.available() - Reserve);
          PowerExpansion P{Ctx, Row, Free, Width, Row.Inputs.Source};
          if (P.prepare(Opts.MaxTableBytes - Live - P.storage(Width))) {
            auto Out = P.reconstruct();
            if (Out && readingScore(Ctx, Out) < readingScore(Ctx, T))
              Reduced = Out;
          }
          Budget.consume(Free.used());
        }
      }
      // Only products of bare variables and scales are final. A
      // collapsed word can still contain a reducible displacement.
      auto Simple = [&](SymRef V) { return Ctx.isVar(V) || Ctx.isConst(V); };
      Closed =
          Closed && Reduced != T &&
          (Simple(Reduced) || (Ctx.op(Reduced) == SymOp::Mul &&
                               llvm::all_of(Ctx.operands(Reduced), Simple)));
    }
    if (Reduced != T) {
      const bool Product = Ctx.op(Reduced) == SymOp::Mul;
      const bool Scale =
          Ctx.isConst(Product ? Ctx.operand(Reduced, 0) : Reduced);
      size_t Extra = Product ? Ctx.numOperands(Reduced) : 0;
      // The builder joins the scales, including repeated factors.
      // A second wide scale can require a full limb product.
      if (Scale)
        Extra = llvm::SaturatingAdd(
            Extra, Scaled ? llvm::SaturatingMultiply(Words, Words) : Words);
      if (Extra <= Budget.available() - Reserve) {
        Reserve += Extra;
        Scaled |= Scale;
        Changed = true;
        Factors.push_back(Reduced);
        continue;
      }
    }
    Closed = false;
    Factors.push_back(T);
  }
  if (!Changed)
    return E;
  Budget.consume(Reserve);
  auto Out = Ctx.mkMul(Factors);
  // Joining scales can leave just the sign bit even if neither
  // row alone observed parity. Only the full parity pass may fold it.
  if (Closed && Scaled && Ctx.op(Out) == SymOp::Mul) {
    const auto K = Ctx.operand(Out, 0);
    if (Ctx.isConst(K) &&
        Ctx.constWords(K).back() == (uint64_t{1} << ((Width - 1) % 64)) &&
        (Words == 1 || !Ctx.constWords(K).front())) {
      const auto Low = Ctx.constWords(K).drop_back();
      Closed = Budget.canConsume(Low.size());
      if (Closed && Budget.consume(Low.size()) &&
          llvm::all_of(Low, [](uint64_t V) { return !V; })) {
        size_t Storage = Opts.MaxTableBytes - Live;
        const auto T = foldProductParity(Ctx, Out, Budget, Storage);
        Closed = T != Out;
        if (readingScore(Ctx, T) < readingScore(Ctx, Out))
          Out = T;
      }
    }
  }
  if (readingScore(Ctx, Out) >= readingScore(Ctx, E))
    return E;
  if (Closed)
    Status = ProductFold::Complete;
  return Out;
}

// Use one consistent truth-table binding for both sides. The gate proof
// treats even an arithmetic word as an independent input. The polynomial
// reader must instead leave its sums and products open for expansion.
template <bool Opaque, bool LowBit = false> struct ProofColumns {
  const SymContext &Ctx;
  WorkBudget &Proof;
  unsigned Width;
  size_t Words;
  unsigned MaxInputs;

  static constexpr size_t MaxNodes =
      MaxProducts * MaxDegree * limits::kMaxBooleanBoundaryNodes;
  // A uint64_t enumerates all 2^6 Boolean assignments.
  static constexpr unsigned ColumnAtoms = 6;
  llvm::SmallVector<SymRef, ColumnAtoms> Names;
  struct Entry {
    SymRef Key;
    uint64_t Column;
  };
  std::array<Entry, limits::kMaxBooleanBoundaryNodes> Memo;
  size_t Remaining = MaxNodes;

  // Charge actual visits, not the size of the printed tree. A direct
  // hit is valid only within this proof, whose binding order never changes.
  bool visit() {
    if (!Remaining || !Proof.consume())
      return false;
    --Remaining;
    return true;
  }

  // A shift count can switch between a logical shift followed by
  // a low mask and a zero-extended field during child simplification.
  // Match the exact window, not merely the count's possible range.
  bool sameCount(SymRef Masked, SymRef Extended) {
    if (Ctx.op(Masked) == SymOp::ZExt)
      std::swap(Masked, Extended);
    if (Ctx.op(Extended) != SymOp::ZExt || Ctx.op(Masked) != SymOp::And ||
        Ctx.numOperands(Masked) != 2 || Ctx.width(Masked) != Width ||
        Ctx.width(Extended) != Width)
      return false;
    auto Field = Ctx.operand(Extended, 0);
    auto Mask = Ctx.operand(Masked, 0);
    auto Shift = Ctx.operand(Masked, 1);
    if (Ctx.op(Field) != SymOp::Extract || !Ctx.isConst(Mask) ||
        Ctx.op(Shift) != SymOp::LShr ||
        Ctx.operand(Shift, 0) != Ctx.operand(Field, 0))
      return false;
    auto Offset = Ctx.operand(Shift, 1);
    return Ctx.isConst(Offset) && Proof.consume(4 * Words) &&
           Ctx.constValue(Offset) == Ctx.node(Field).Aux &&
           Ctx.constValue(Mask).isMask(Ctx.width(Field));
  }

  // Match C*X + X*Y (+ Z) against X*(C+Y) (+ Z). Explicit
  // constants are interned by width and full value. Only the
  // implicit coefficient of a bare X needs a literal scan.
  bool factoredField(SymRef L, SymRef R) {
    auto A = Ctx.operands(L);
    if (A.size() != 2 && A.size() != 3)
      return false;
    if (A.size() == 3) {
      if (Ctx.op(R) != SymOp::Add || Ctx.numOperands(R) != 2)
        return false;
    } else if (Ctx.op(R) != SymOp::Mul)
      return false;
    if (!Proof.consume(2 * A.size() * (A.size() - 1)))
      return false;
    for (unsigned I = 0; I < A.size(); ++I) {
      auto M = A[I];
      if (Ctx.op(M) != SymOp::Mul || Ctx.numOperands(M) != 2)
        continue;
      for (unsigned J = 0; J < A.size(); ++J) {
        if (J == I)
          continue;
        auto X = A[J], Product = R;
        if (A.size() == 3) {
          auto Rest = A[A.size() - I - J];
          auto B = Ctx.operands(R);
          if (B[0] != Rest && B[1] != Rest)
            continue;
          Product = B[B[0] == Rest ? 1 : 0];
        }
        if (Ctx.op(Product) != SymOp::Mul || Ctx.numOperands(Product) != 2)
          continue;
        SymRef Coefficient;
        if (Ctx.op(X) == SymOp::Mul && Ctx.numOperands(X) == 2 &&
            Ctx.isConst(Ctx.operand(X, 0))) {
          if (!visit())
            return false;
          Coefficient = Ctx.operand(X, 0);
          X = Ctx.operand(X, 1);
        }
        auto F = Ctx.operands(M), G = Ctx.operands(Product);
        if ((F[0] != X && F[1] != X) || (G[0] != X && G[1] != X))
          continue;
        auto Y = F[F[0] == X ? 1 : 0], S = G[G[0] == X ? 1 : 0];
        if (Ctx.op(S) != SymOp::Add || Ctx.numOperands(S) != 2 ||
            Ctx.operand(S, 1) != Y || !Ctx.isConst(Ctx.operand(S, 0)))
          continue;
        auto K = Ctx.operand(S, 0);
        if (Coefficient
                ? Coefficient == K
                : Proof.consume(llvm::APInt::getNumWords(Ctx.width(S))) &&
                      Ctx.constValue(K).isOne())
          return true;
      }
    }
    return false;
  }

  // Verify the high window against its actual source. For scaled
  // terms every coefficient bit matters; for a sign fill the precise
  // bit and the original variable matter, including nested extracts.
  bool projectedField(SymRef Slice, SymRef Out) {
    auto Source = Ctx.operand(Slice, 0);
    if (Ctx.width(Source) > Width || !Proof.consume(8))
      return false;
    const auto Shift = Ctx.node(Slice).Aux;
    auto Scaled = [&](SymRef P, SymRef X) {
      if (Ctx.op(P) != SymOp::Mul || Ctx.numOperands(P) != 2)
        return false;
      auto K = Ctx.operand(P, 0), E = Ctx.operand(P, 1);
      if (!Ctx.isConst(K) || Ctx.op(E) != Ctx.op(X) ||
          (Ctx.op(E) != SymOp::ZExt && Ctx.op(E) != SymOp::SExt) ||
          Ctx.width(Ctx.operand(X, 0)) > Ctx.width(Slice))
        return false;
      // For 2^N with N below Shift the slice drops Shift-N low bits.
      // The retained suffix must reach the original sign bit. Derive
      // the drop from the widths, then check both offsets independently.
      auto Input = Ctx.operand(E, 0), Part = Ctx.operand(X, 0);
      auto Exponent = Shift;
      if (Part != Input) {
        if (Ctx.op(Part) != SymOp::Extract ||
            Ctx.width(Part) >= Ctx.width(Input) || !visit())
          return false;
        const auto Skip = Ctx.width(Input) - Ctx.width(Part);
        if (Skip > Shift)
          return false;
        Exponent -= Skip;
        uint64_t Offset = Skip;
        if (Ctx.op(Input) == SymOp::Extract && Ctx.operand(Part, 0) != Input) {
          Offset += Ctx.node(Input).Aux;
          Input = Ctx.operand(Input, 0);
        }
        if (Ctx.operand(Part, 0) != Input || Ctx.node(Part).Aux != Offset)
          return false;
      }
      if (!Proof.consume(2 * llvm::APInt::getNumWords(Ctx.width(P))))
        return false;
      auto Scale = Ctx.constValue(K);
      return Scale.isPowerOf2() && Scale.countr_zero() == Exponent;
    };
    if (Ctx.op(Source) == SymOp::Mul)
      return Scaled(Source, Out);
    if (Ctx.op(Source) != SymOp::Xor || Ctx.numOperands(Source) != 2)
      return false;
    auto P = Ctx.operand(Source, 0), Fill = Ctx.operand(Source, 1);
    if (Ctx.op(P) != SymOp::Mul)
      std::swap(P, Fill);
    if (Ctx.op(Fill) == SymOp::ZExt)
      return Shift >= Ctx.width(Ctx.operand(Fill, 0)) && Scaled(P, Out);
    auto Result = Ctx.operand(Out, 0);
    if (Ctx.op(Fill) != SymOp::SExt || Ctx.op(Result) != SymOp::Xor ||
        Ctx.numOperands(Result) != 2 || Ctx.width(Slice) != Ctx.width(Result))
      return false;
    auto Y = Ctx.operand(Fill, 0);
    // A window starting on the sign bit already consists of sign copies.
    if (Shift < Ctx.width(Y) - 1)
      return false;
    auto Base = Y;
    uint64_t Top = Ctx.width(Y) - 1;
    if (Ctx.op(Y) == SymOp::Extract) {
      Base = Ctx.operand(Y, 0);
      Top += Ctx.node(Y).Aux;
    }
    auto Parts = Ctx.operands(Result);
    for (unsigned I = 0; I < 2; ++I) {
      if (Ctx.op(Parts[I]) != SymOp::SExt)
        continue;
      auto Sign = Ctx.operand(Parts[I], 0);
      if (Ctx.width(Sign) == 1 && Ctx.op(Sign) == SymOp::Extract &&
          Ctx.operand(Sign, 0) == Base && Ctx.node(Sign).Aux == Top &&
          Scaled(P, Parts[1 - I]))
        return true;
    }
    return false;
  }

  // Check changed fields by congruence, not by trusting the rewriting
  // pass. A new arithmetic input may reuse an old column only after
  // proving equality of the complete words.
  bool sameField(SymRef L, SymRef R, unsigned Depth = MaxDegree) {
    if (L == R)
      return true;
    if (!Depth || Ctx.width(L) != Ctx.width(R) || Ctx.width(L) > Width ||
        !visit())
      return false;
    auto Op = Ctx.op(L);
    if ((Op == SymOp::SExt || Op == SymOp::ZExt) && Ctx.op(R) == Op) {
      auto A = Ctx.operand(L, 0), B = Ctx.operand(R, 0);
      if (Ctx.op(A) == SymOp::Extract && projectedField(A, R))
        return true;
      return sameField(A, B, Depth - 1);
    }
    if (Op == SymOp::Not && Ctx.op(R) == Op)
      return sameField(Ctx.operand(L, 0), Ctx.operand(R, 0), Depth - 1);
    if (Op == SymOp::Add && factoredField(L, R))
      return true;
    if ((Op != SymOp::Add && Op != SymOp::And && Op != SymOp::Or &&
         Op != SymOp::Xor) ||
        Op != Ctx.op(R))
      return false;
    auto A = Ctx.operands(L), B = Ctx.operands(R);
    if (A.size() != B.size() || A.size() > MaxDegree ||
        !Proof.consume(A.size() * A.size()))
      return false;
    static_assert(MaxDegree <= std::numeric_limits<unsigned>::digits);
    unsigned Taken = 0;
    for (auto X : A) {
      unsigned I = 0;
      for (; I < B.size(); ++I)
        if (!(Taken & (1u << I)) && sameField(X, B[I], Depth - 1))
          break;
      if (I == B.size())
        return false;
      Taken |= 1u << I;
    }
    return true;
  }

  bool column(SymRef V, uint64_t &Bits, unsigned Depth = 0,
              llvm::SmallVectorImpl<SymRef> *Shifts = nullptr,
              bool Fields = false) {
    if (Depth >= limits::kMaxBooleanBoundaryNodes || !visit() ||
        Ctx.width(V) != Width)
      return false;
    auto &Cache = Memo[V.index() % Memo.size()];
    if (Cache.Key == V) {
      Bits = Cache.Column;
      return true;
    }
    auto Op = Ctx.op(V);
    if constexpr (LowBit) {
      // There is no carry into the least significant bit.
      if (Op == SymOp::Add)
        Op = SymOp::Xor;
      if (Op == SymOp::Mul)
        Op = SymOp::And;
    }
    // The closed one-bit polynomial reader binds only free inputs.
    // Its shifts have one-bit counts: a set bit clears a logical
    // shift, while an arithmetic right shift only copies the sign.
    if constexpr (LowBit && !Opaque) {
      assert(Width == 1);
      if (Op == SymOp::Const) {
        Bits = Ctx.isConstZero(V) ? 0 : UINT64_MAX;
        return true;
      }
      if (Op == SymOp::Shl || Op == SymOp::LShr || Op == SymOp::AShr) {
        uint64_t Value, Count;
        if (!column(Ctx.operand(V, 0), Value, Depth + 1, Shifts, Fields) ||
            !column(Ctx.operand(V, 1), Count, Depth + 1, Shifts, Fields))
          return false;
        Bits = Op == SymOp::AShr ? Value : Value & ~Count;
        if (Op != SymOp::AShr && Shifts && Shifts->size() < ColumnAtoms &&
            Ctx.isVar(Ctx.operand(V, 0)) && Ctx.isVar(Ctx.operand(V, 1)) &&
            !llvm::is_contained(*Shifts, V))
          Shifts->push_back(V);
        Cache = {V, Bits};
        return true;
      }
      if (Op != SymOp::Var && !isBitwise(Op))
        return false;
    }
    // Treat each distinct view as an independent word. Only
    // identical shifts can share a binding across count spellings.
    if ((Opaque && !isBitwise(Op)) || Op == SymOp::Var || Op == SymOp::AShr ||
        Op == SymOp::LShr || Op == SymOp::Shl || Op == SymOp::Extract ||
        Op == SymOp::SExt || Op == SymOp::ZExt) {
      auto Same = [&](SymRef X) {
        if (X == V)
          return true;
        return !Opaque &&
               (Op == SymOp::Shl || Op == SymOp::LShr || Op == SymOp::AShr) &&
               Ctx.op(X) == Op && Ctx.operand(X, 0) == Ctx.operand(V, 0) &&
               sameCount(Ctx.operand(X, 1), Ctx.operand(V, 1));
      };
      auto Found = llvm::find_if(Names, Same);
      if constexpr (Opaque && !LowBit) {
        if (Fields && Found == Names.end())
          Found =
              llvm::find_if(Names, [&](SymRef X) { return sameField(X, V); });
      }
      const auto I = size_t(Found - Names.begin());
      if (I == Names.size()) {
        if (I >= MaxInputs)
          return false;
        Names.push_back(V);
      }
      // Alternating runs of 2^I bits. All assignments occur together.
      Bits = UINT64_MAX / ((uint64_t(1) << (1u << I)) + 1);
    } else if (Op == SymOp::Not) {
      if (!column(Ctx.operand(V, 0), Bits, Depth + 1, Shifts, Fields))
        return false;
      Bits = ~Bits;
    } else {
      if (Op != SymOp::And && Op != SymOp::Or && Op != SymOp::Xor)
        return false;
      Bits = Op == SymOp::And ? ~uint64_t{0} : 0;
      for (auto X : Ctx.operands(V)) {
        uint64_t B;
        if (!column(X, B, Depth + 1, Shifts, Fields))
          return false;
        if (Op == SymOp::And)
          Bits &= B;
        else if (Op == SymOp::Or)
          Bits |= B;
        else
          Bits ^= B;
      }
    }
    Cache = {V, Bits};
    return true;
  }
};

// A column covers all assignments in a machine word. With four live
// inputs each assignment occupies exactly four lanes.
constexpr int QuartetCell = std::numeric_limits<uint64_t>::digits / (1 << 4);

// Two supplied logical shifts can serve as a pair of three-node gates.
// A slot can be overwritten by another node in the same expression.
// In that case read the shift and its two variable children again.
SymRef combineShiftColumns(SymContext &Ctx, ProofColumns<false, true> &Row,
                           WorkBudget &Budget, SymRef X, SymRef Y,
                           uint64_t Bits, size_t Target) {
  assert(Row.Names.size() == 4 && Target > 7);
  if (!Budget.canConsume(4))
    return {};
  auto ShiftColumn = [&](SymRef V, uint64_t &Value) {
    const auto &Entry = Row.Memo[V.index() % Row.Memo.size()];
    if (Entry.Key == V) {
      Value = Entry.Column;
      return true;
    }
    return Row.Remaining >= 3 && Budget.canConsume(3 + 4) &&
           Row.column(V, Value);
  };
  uint64_t A, B;
  if (!ShiftColumn(X, A) || !ShiftColumn(Y, B))
    return {};
  const uint64_t Both = A & B, Either = A | B, Odd = A ^ B;
  // Each directed difference on distinct variables selects one of
  // four combinations. A single common cell therefore certifies
  // four independent inputs. No separate live-axis pass is needed.
  if (std::popcount(Both) != QuartetCell)
    return {};
  // Charge both bindings plus the operations emitted.
  if (Bits == Both || Bits == Either || Bits == Odd) {
    Budget.consume(3);
    if (Bits == Both)
      return Ctx.mkAnd(X, Y);
    if (Bits == Either)
      return Ctx.mkOr(X, Y);
    return Ctx.mkXor(X, Y);
  }
  if (Target <= 8)
    return {};
  if (Bits == ~Odd || Bits == (A & ~B) || Bits == (B & ~A)) {
    Budget.consume(4);
    if (Bits == ~Odd)
      return Ctx.mkNot(Ctx.mkXor(X, Y));
    if (Bits == (B & ~A))
      std::swap(X, Y);
    return Ctx.mkAnd(X, Ctx.mkNot(Y));
  }

  // Independent directed differences intersect on one cell. If one
  // other cell disagrees with the proposed XOR or OR, *keep* that cell.
  // The intersection itself would have matched the opposite gate above.
  const bool Exclusive = std::popcount(Bits ^ Odd) == QuartetCell;
  const uint64_t Error = Bits ^ (Exclusive ? Odd : Either);
  if (std::popcount(Error) != QuartetCell)
    return {};

  // Inside an arm we need at most a shift, another shift and a
  // two-literal condition (12 nodes). Outside we need the whole
  // two-gate expression and one four-literal product (16 nodes).
  // Reserve the construction and a second complete column walk.
  const bool Inside = (Error & Either) != 0;
  const size_t Bound = Inside ? 12 : 16;
  const size_t Reads = Inside ? 2 : 0;
  const size_t Build = 2 + (Inside ? 6 : 12);
  if (Target <= Bound || Row.Remaining < Reads + Bound ||
      !Budget.canConsume(Build + Reads + Bound))
    return {};
  Budget.consume(Build);
  auto Correct = [&]() -> SymRef {
    if (Inside) {
      // Put the exception in X. The other arm Y is U & ~V.
      // Its 10 assignment is the intersection; the three remaining
      // assignments give three different corrections.
      if (Error & B)
        std::swap(X, Y);
      auto U = Ctx.operand(Y, 0), V = Ctx.operand(Y, 1);
      uint64_t H, K;
      if (!Row.column(U, H) || !Row.column(V, K))
        return {};
      if (Error & H) { // 11
        auto UV = Ctx.mkAnd(U, V);
        return Exclusive ? Ctx.mkXor(U, Ctx.mkOr(X, UV))
                         : Ctx.mkXor(Ctx.mkOr(X, U), UV);
      }
      if (!(Error & K)) { // 00
        if (!Exclusive)
          return Ctx.mkOr(Y, Ctx.mkAnd(V, X));
        return Ctx.mkAnd(Ctx.mkOr(U, V), Ctx.mkXor(X, Ctx.mkNot(V)));
      }
      // 01: suppress X only for ~U & V.
      auto Rest = Ctx.mkAnd(X, Ctx.mkOr(U, Ctx.mkNot(V)));
      return Exclusive ? Ctx.mkXor(Y, Rest) : Ctx.mkOr(Y, Rest);
    }
    // This cell is outside both arms. Drop a literal if the whole
    // adjacent face is already true. The current axis is still
    // fixed, so shifting the face cannot cross an assignment group.
    SymRef Clear, Set;
    const unsigned Lane = std::countr_zero(Error);
    uint64_t Face = Error;
    for (auto [I, Name] : llvm::enumerate(Row.Names)) {
      const unsigned Step = 1u << I;
      const uint64_t Adjacent = Lane & Step ? Face >> Step : Face << Step;
      if (!(Adjacent & ~Bits)) {
        Face |= Adjacent;
        continue;
      }
      if (Lane & Step)
        Clear = Clear ? Ctx.mkOr(Clear, Name) : Name;
      else
        Set = Set ? Ctx.mkAnd(Set, Name) : Name;
    }
    if (Clear)
      Set = Set ? Ctx.mkAnd(Set, Ctx.mkNot(Clear)) : Ctx.mkNot(Clear);
    auto Main = Exclusive ? Ctx.mkXor(X, Y) : Ctx.mkOr(X, Y);
    return Ctx.mkOr(Main, Set);
  };
  auto Answer = Correct();
  uint64_t Verify;
  if (Answer && readingCost(Ctx, Answer) <= Bound &&
      Row.column(Answer, Verify) && Verify == Bits)
    return Answer;
  return {};
}

// Four live inputs can fit a ternary recipe if the four cofactors
// of a pair are just two distinct functions of the remaining inputs.
// The class containing 00 denotes zero. A class bit depending on both
// axes is AND, OR, XOR or a directed difference. Use AND NOT for
// the latter: a new variable shift by an i1 could overshift in LLVM.
using BitTriple = std::array<SymRef, 3>;

SymRef foldBitPair(SymContext &Ctx, WorkBudget &Budget,
                   const SolverLimits &Limits, llvm::ArrayRef<SymRef> Names,
                   llvm::ArrayRef<SymRef> Shifts, unsigned All, unsigned Live,
                   uint64_t Bits, SymRef Best) {
  assert(Names.size() == 4 && std::popcount(Live) == 4);
  const auto Work = bitwiseSynthesisWork(3);
  // Reserve one lookup and the three atom bindings, including the gate.
  // Each pair probe compares whole packed columns in a single word.
  const auto Commit = Work + 3;
  // The XOR of two independent singleton products has six true
  // assignments. Reserve four bindings, both possible AND NOTs, an
  // XOR and two operand visits per supplied shift for that case.
  const auto Reserve = std::popcount(Bits) == 6 * QuartetCell
                           ? 4 + 2 * 2 + 1 + 2 * Shifts.size()
                           : Commit;
  if (Limits.SynthesisWork <= Commit || !Budget.canConsume(Reserve + 1))
    return Best;

  unsigned Outer = Live;
  for (unsigned I = 0; I < 3; ++I) {
    const unsigned L = Outer & -Outer;
    Outer ^= L;
    unsigned Inner = Outer;
    for (unsigned J = I + 1; J < 4; ++J) {
      if (!Budget.canConsume(Reserve + 1))
        return Best;
      Budget.consume();
      const unsigned R = Inner & -Inner;
      Inner ^= R;
      // The proof numbering starts at all ones. Line the four
      // cofactors up on those lanes where both axes are set.
      auto Ones = [](unsigned Step) {
        return UINT64_MAX / ((uint64_t{1} << Step) + 1);
      };
      const uint64_t Mask = Ones(L) & Ones(R);
      const uint64_t Zero = (Bits >> (L + R)) & Mask;
      const uint64_t A = (Bits >> R) & Mask, B = (Bits >> L) & Mask;
      const uint64_t Both = Bits & Mask;
      const uint64_t One = Both != Zero ? Both : A != Zero ? A : B;
      if (One == Zero || (A != Zero && A != One) || (B != Zero && B != One))
        continue;

      // If 10 and 01 differ, exactly one is in the 00 class,
      // as must be 11. Otherwise this projection ignores a live axis.
      if (A != B && Both != Zero)
        continue;

      // Complementary columns express the XOR of the class bit and
      // Zero. A singleton Zero is one product on the two remaining
      // inputs. Read both products before resorting to a ternary lookup.
      const bool Direct =
          A != B && (Zero ^ One) == Mask && std::popcount(Zero) == QuartetCell;
      if (!Direct && !Budget.canConsume(Commit))
        continue;
      Budget.consume(Direct ? 4 : Commit);
      BitTriple Atoms{};
      unsigned Next = 0;
      for (unsigned K = 0; K < 4; ++K)
        if (K != I && K != J)
          Atoms[Next++] = Names[K];
      auto X = Names[I], Y = Names[J];
      const unsigned Rest = Live ^ L ^ R;
      if (A != B) {
        if (A == Zero)
          std::swap(X, Y);
        if (Direct) {
          auto P = Atoms[0], Q = Atoms[1];
          const unsigned Clear = std::countr_zero(Zero) & Rest;
          if (Clear == (Rest & -Rest))
            std::swap(P, Q);
          SymRef Left, Right;
          for (auto Shift : Shifts) {
            Budget.consume(2);
            auto V = Ctx.operand(Shift, 0), C = Ctx.operand(Shift, 1);
            if (V == X && C == Y)
              Left = Shift;
            if (Clear && Clear != Rest && V == P && C == Q)
              Right = Shift;
          }
          if (!Left) {
            Budget.consume(2);
            Left = Ctx.mkAnd(X, Ctx.mkNot(Y));
          }
          if (!Right) {
            Budget.consume(Clear ? 2 : 1);
            if (Clear == Rest)
              Right = Ctx.mkNot(Ctx.mkOr(P, Q));
            else
              Right = Clear ? Ctx.mkAnd(P, Ctx.mkNot(Q)) : Ctx.mkAnd(P, Q);
          }
          Budget.consume();
          auto Result = Ctx.mkXor(Left, Right);
          return readingCost(Ctx, Result) < readingCost(Ctx, Best) ? Result
                                                                   : Best;
        }
        // A supplied i1 shift already spells X & ~Y more cheaply.
        // Do not create a shift: LLVM cannot accept a fresh variable
        // count that may equal the width.
        for (auto Shift : Shifts) {
          if (!Budget.canConsume(2))
            break;
          Budget.consume(2);
          if (Ctx.operand(Shift, 0) == X && Ctx.operand(Shift, 1) == Y) {
            Atoms[2] = Shift;
            break;
          }
        }
        if (!Atoms[2])
          Atoms[2] = Ctx.mkAnd(X, Ctx.mkNot(Y));
      } else if (A == Zero)
        Atoms[2] = Ctx.mkAnd(X, Y);
      else if (Both == Zero)
        Atoms[2] = Ctx.mkXor(X, Y);
      else
        Atoms[2] = Ctx.mkOr(X, Y);

      auto Table = TruthTable::zero(3);
      unsigned Pattern = 0;
      for (unsigned K = 0; K < 4; ++K) {
        const unsigned Lane = All ^ L ^ R ^ Pattern;
        Table.setValue(K, (Zero >> Lane) & 1);
        Table.setValue(K + 4, (One >> Lane) & 1);
        Pattern = (Pattern - Rest) & Rest;
      }
      // The grouped atom costs more than a leaf and may be read twice.
      // Compare the actual rebuilt tree, not the unit-cost recipe.
      auto Result = synthesizeBitwise(
          Ctx, Table, Atoms, Limits.synthesis(readingCost(Ctx, Best) - 1));
      return Result.value_or(Best);
    }
  }
  return Best;
}

// At width one the low-bit column is the complete polynomial.
// Read the actual row, including mixed degrees and overlapping gates:
// neither complementary selectors nor binomial weights are required.
SymRef foldBitPolynomial(SymContext &Ctx, SymRef E, const MBAOptions &Opts,
                         WorkBudget &Budget) {
  using Columns = ProofColumns<false, true>;
  llvm::SmallVector<SymRef, Columns::ColumnAtoms> Shifts;
  static_assert(limits::kMaxResidualSynthesisAtoms <= 3,
                "only use the precomputed Boolean recipes");
  const auto Cost = readingCost(Ctx, E);
  if ((Cost == 3 && Ctx.operand(E, 0) != Ctx.operand(E, 1)) ||
      Cost > limits::kMaxBooleanBoundaryNodes ||
      Opts.MaxTableBytes <
          sizeof(Columns) + sizeof(Shifts) + sizeof(TruthTable) ||
      !Budget.canConsume(Ctx.numOperands(E) + 1))
    return E;
  const auto Limits = resolveLimits(Opts);
  const auto Max =
      std::min({limits::kMaxResidualSynthesisAtoms, Limits.MaxSynthesisAtoms,
                Limits.MaxOptimalSynthesisAtoms});
  if (!Max)
    return E;
  const auto Inputs = std::min(Columns::ColumnAtoms, Limits.MaxSynthesisAtoms);
  Columns Row{Ctx, Budget, 1, 1, Inputs, {}, {}};
  Row.Remaining = limits::kMaxBooleanBoundaryNodes;
  uint64_t Bits;
  if (!Row.column(E, Bits, 0, &Shifts))
    return E;
  if (!Bits || Bits == UINT64_MAX) {
    if (!Budget.consume())
      return E;
    return Ctx.mkConst(1, Bits & 1);
  }
  const bool Square = Ctx.op(E) == SymOp::Mul && Ctx.numOperands(E) == 2 &&
                      Ctx.operand(E, 0) == Ctx.operand(E, 1);
  SymRef Best = Square ? Ctx.operand(E, 0) : E;
  const size_t Target = Square ? readingCost(Ctx, Best) : Cost;
  const bool PairSpace =
      Max == 3 && Opts.MaxTableBytes >= sizeof(Columns) + sizeof(Shifts) +
                                            sizeof(TruthTable) +
                                            sizeof(BitTriple);
  auto Match = [&](SymRef V) {
    auto Entry = Row.Memo[V.index() % Row.Memo.size()];
    if (Entry.Key == V && Entry.Column == Bits &&
        readingCost(Ctx, V) < readingCost(Ctx, Best))
      Best = V;
  };
  auto Reuse = [&](size_t Hold) {
    if (!Budget.canConsume(Hold + Ctx.numOperands(E)))
      return false;
    Budget.consume(Ctx.numOperands(E));
    bool Complete = true;
    for (auto Term : Ctx.operands(E)) {
      Match(Term);
      if (Ctx.op(Term) != SymOp::Mul)
        continue;
      if (!Budget.canConsume(Hold + Ctx.numOperands(Term))) {
        Complete = false;
        continue;
      }
      Budget.consume(Ctx.numOperands(Term));
      for (auto X : Ctx.operands(Term))
        Match(X);
    }
    return Complete;
  };
  // With a full quartet the cached shift columns can settle the
  // whole product. Check before compacting Names: any correction
  // uses the original axes for the second column walk.
  if (PairSpace && Row.Names.size() == 4 && Target > 7 && Shifts.size() == 2)
    if (auto Result = combineShiftColumns(Ctx, Row, Budget, Shifts[0],
                                          Shifts[1], Bits, Target)) {
      // A corrected pair can still cost more than a complete factor
      // already present in the input.
      Best = Result;
      if (readingCost(Ctx, Best) > 8)
        Reuse(0);
      return Best;
    }

  // A whole power can be one original variable. No recipe lookup
  // is needed when all the other input columns have cancelled.
  const unsigned Arity = Row.Names.size();
  const unsigned All = (1u << Arity) - 1;
  unsigned Live = 0;
  for (auto [J, V] : llvm::enumerate(Row.Names)) {
    uint64_t Input;
    if (!Row.column(V, Input))
      return E;
    if (Bits == Input)
      return V;
    if (Bits == ~Input)
      return Budget.consume() ? Ctx.mkNot(V) : E;
    // A column is live iff its two cofactors differ in some row.
    // A selector can disappear after adding its two products.
    if ((Bits ^ (Bits >> (1u << J))) & Input)
      Live |= 1u << J;
  }
  if (Live != All) {
    if (!Budget.consume(Arity))
      return E;
    unsigned Kept = 0;
    for (unsigned I = 0; I < Arity; ++I)
      if (Live & (1u << I))
        Row.Names[Kept++] = Row.Names[I];
    Row.Names.resize(Kept);
  }
  // Only use the precomputed small recipes. Enumerate the subsets
  // of Live in order. Proof columns start with every input true;
  // TruthTable starts with every input false.
  const unsigned N = Row.Names.size();
  // A shift of a one-bit word can be shorter than the shortest
  // expression over AND, OR, XOR and NOT. Reuse an existing term
  // or factor with exactly this column, not just the Boolean recipe.
  // A square is identical to its base at width one. Keep that
  // reading even under a tight budget, but still let the complete
  // column expose a constant, a single input or a cheaper recipe.
  const size_t Minimum = 2 * N - 1;
  if (Target <= Minimum)
    return Best;
  // Keep an affordable recipe affordable even if the optional
  // searches for an existing subtree or shared shift find nothing.
  const auto Recipe = N <= Max ? bitwiseSynthesisWork(N) : 0;
  size_t Reserve =
      Recipe <= Limits.SynthesisWork && Budget.canConsume(Recipe) ? Recipe : 0;
  const bool CanPair = N == 4 && PairSpace;
  if (CanPair) {
    const auto Commit = bitwiseSynthesisWork(3) + 3;
    // Keep every affordable pair probe, even if not all six fit.
    if (Commit < Limits.SynthesisWork && Budget.canConsume(Commit + 1))
      Reserve = std::min<size_t>(Commit + 6, Budget.available());
  }
  if (N >= 2 && N <= 4 && Max >= std::min(N, 3u))
    for (auto Shift : Shifts) {
      // Inspect the two shift edges, the other live axes and
      // both possible assignments of a pair of remaining axes.
      const size_t Probe = 2 + N + 2;
      if (!Budget.canConsume(Reserve + Probe))
        break;
      Budget.consume(Probe);
      auto Left = Ctx.operand(Shift, 0), Right = Ctx.operand(Shift, 1);
      auto Key = [&](SymRef R) {
        return Row.Memo[R.index() % Row.Memo.size()];
      };
      auto M = Key(Shift), C = Key(Right);
      if (M.Key != Shift || C.Key != Right)
        continue;
      if (Bits == M.Column)
        return Shift;
      std::array<Columns::Entry, 2> Other{};
      unsigned Count = 0;
      for (auto V : Row.Names) {
        if (V == Left || V == Right)
          continue;
        auto D = Key(V);
        if (D.Key != V || Count == Other.size()) {
          Count = 0;
          break;
        }
        Other[Count++] = D;
      }
      if (!Count || Count + 2 != N)
        continue;
      auto [X, A] = Other[0];
      if (N == 3 && Target > 5) {
        if (Bits == (A & M.Column))
          return Ctx.mkAnd(X, Shift);
        if (Bits == (A | M.Column))
          return Ctx.mkOr(X, Shift);
        if (Bits == (A ^ M.Column))
          return Ctx.mkXor(X, Shift);
        continue;
      }
      if (N != 4)
        continue;
      // The shift is zero whenever the count bit is set. A second
      // product selected by that bit can occupy the other half.
      for (unsigned J = 0; J < 2; ++J) {
        auto P = Other[J], Q = Other[1 - J];
        if (Bits == (M.Column ^ (P.Column & ~Q.Column)) &&
            Budget.canConsume(3) && Target > 8) {
          Budget.consume(3);
          return Ctx.mkXor(Shift, Ctx.mkAnd(P.Key, Ctx.mkNot(Q.Key)));
        }
        if (Target <= 9 ||
            Bits != ((P.Column & C.Column) ^ (Q.Column & M.Column)))
          continue;
        if (Budget.canConsume(3)) {
          Budget.consume(3);
          return Ctx.mkXor(Ctx.mkAnd(P.Key, Right), Ctx.mkAnd(Q.Key, Shift));
        }
      }
    }
  const bool Complete = Reuse(Reserve);
  if (readingCost(Ctx, Best) <= Minimum)
    return Best;
  if (CanPair) {
    auto Out = foldBitPair(Ctx, Budget, Limits, Row.Names, Shifts, All, Live,
                           Bits, Best);
    if (Out != Best)
      return Out;
    // An inseparable row spent only the pair probes. Its unspent
    // synthesis work can still expose a matching input subtree.
    if (!Complete && Reserve)
      Reuse(0);
    return Best;
  }
  if (N > Max)
    return Best;
  const auto Work = bitwiseSynthesisWork(N);
  if (Work > Limits.SynthesisWork || !Budget.canConsume(Work))
    return Best;
  Budget.consume(Work);
  auto Table = TruthTable::zero(N);
  unsigned Pattern = 0;
  for (size_t I = 0; I < Table.entries(); ++I) {
    Table.setValue(I, (Bits >> (All ^ Pattern)) & 1);
    Pattern = (Pattern - Live) & Live;
  }
  auto Result = synthesizeBitwise(Ctx, Table, Row.Names,
                                  Limits.synthesis(readingCost(Ctx, Best) - 1));
  return Result.value_or(Best);
}

// Distributivity can expose very wide products. Check their coordinates
// on the actual input and final answer, not on the factors picked by the
// simplifier. The only multiplication needed is by the same opaque word.
struct GateIdentity : ProofColumns<true> {
  using Summands = llvm::SmallVector<SymRef, MaxDegree>;
  bool Coefficients = false, Parity = false;

  bool equal(SymRef L, SymRef R) {
    uint64_t A, B;
    return L == R || (column(L, A) && column(R, B) && A == B);
  }

  // Strip the exact top-level multiset U + V from S. An arithmetic
  // input inside a gate can have become several summands outside it.
  // The sole unmatched summand, if allowed, must be checked separately.
  bool strip(SymRef S, SymRef U, SymRef V, SymRef &Extra, bool Fields = false) {
    auto List = [&](const SymRef &R) -> llvm::ArrayRef<SymRef> {
      if (!R)
        return {};
      return Ctx.op(R) == SymOp::Add ? Ctx.operands(R) : llvm::ArrayRef(R);
    };
    auto All = List(S), A = List(U), B = List(V);
    const auto N = All.size();
    if (N > MaxDegree || A.size() > N || B.size() > N - A.size() ||
        N - A.size() - B.size() > 1 || !Proof.consume(N * (N + 1)))
      return false;
    Summands Left(All);
    for (auto Side : {A, B})
      for (auto X : Side) {
        auto I = llvm::find(Left, X);
        if (I == Left.end() && Fields)
          I = llvm::find_if(Left, [&](SymRef R) { return sameField(X, R); });
        if (I == Left.end())
          return false;
        *I = Left.back();
        Left.pop_back();
      }
    Extra = Left.empty() ? SymRef{} : Left.front();
    return true;
  }

  bool product(SymRef R, unsigned N) const {
    return Ctx.op(R) == SymOp::Mul && Ctx.numOperands(R) == N;
  }

  // Either orientation of a product can carry the changed word.
  bool sameProduct(SymRef L, SymRef R) {
    if (L == R)
      return true;
    if (!product(L, 2) || !product(R, 2))
      return false;
    auto A = Ctx.operands(L), B = Ctx.operands(R);
    for (unsigned I = 0; I < 2; ++I)
      for (unsigned J = 0; J < 2; ++J)
        if (A[I] == B[J] && equal(A[1 - I], B[1 - J]))
          return true;
    return false;
  }

  bool unscaled(SymRef L, SymRef R, SymRef Out) {
    if (Ctx.op(Out) == SymOp::Add && Ctx.numOperands(Out) == 2) {
      auto A = Ctx.operand(Out, 0), B = Ctx.operand(Out, 1);
      return (sameProduct(L, A) && sameProduct(R, B)) ||
             (sameProduct(L, B) && sameProduct(R, A));
    }
    if (!product(Out, 2))
      return false;
    auto A = Ctx.operands(L), B = Ctx.operands(R), C = Ctx.operands(Out);
    for (unsigned K = 0; K < 2; ++K) {
      if (Ctx.op(C[K]) != SymOp::Add)
        continue;
      for (unsigned I = 0; I < 2; ++I)
        for (unsigned J = 0; J < 2; ++J) {
          SymRef Extra;
          if (strip(C[K], A[I], B[J], Extra) && !Extra &&
              equal(A[1 - I], C[1 - K]) && equal(B[1 - J], C[1 - K]))
            return true;
        }
    }
    return false;
  }

  // Remove an independently checked residual multiple of one gate.
  // Test every coefficient bit, including a partial most-significant word.
  bool weight(SymRef K, SymRef Extra, SymRef Gate, SymRef Factor) {
    if (!Coefficients)
      return false;
    // A coefficient of one is not printed as a product.
    if (!Factor && Extra == Gate)
      return Proof.consume(Words) && Ctx.constValue(K) == 3;
    if ((Extra && !product(Extra, Factor ? 3 : 2)) || !Proof.consume(4 * Words))
      return false;
    auto Delta = Ctx.constValue(K);
    if (Extra) {
      auto T = Ctx.operands(Extra);
      if (!Ctx.isConst(T.front()))
        return false;
      if (Factor) {
        if (!((T[1] == Factor && T[2] == Gate) ||
              (T[1] == Gate && T[2] == Factor)))
          return false;
      } else if (T[1] != Gate)
        return false;
      Delta -= Ctx.constValue(T.front());
    }
    return Factor ? Delta.isAllOnes() : Delta == 2;
  }

  // Check the bias as well as the remaining product. The bare
  // factor is an implicit unit coefficient, not a missing residual.
  bool difference(SymRef K, SymRef H, SymRef L, SymRef R, SymRef Inner) {
    if (!Coefficients || Ctx.op(Inner) != SymOp::Add ||
        Ctx.numOperands(Inner) != 2)
      return false;
    auto T = Ctx.operands(Inner);
    if (!Ctx.isConst(T[0]) || !Proof.consume(6 * Words))
      return false;
    {
      auto Bias = Ctx.constValue(T[0]);
      Bias += Ctx.constValue(H);
      if (!Bias.isZero())
        return false;
    }
    uint64_t X, Y;
    if (!column(L, X) || !column(R, Y) || X != ~Y)
      return false;
    auto Scale = Ctx.constValue(K);
    Scale -= Ctx.constValue(H);
    if (Scale.isOne())
      return T[1] == L;
    if (!product(T[1], 2) || !Ctx.isConst(Ctx.operand(T[1], 0)) ||
        Ctx.constValue(Ctx.operand(T[1], 0)) != Scale)
      return false;
    auto V = Ctx.operand(T[1], 1);
    if (V == L)
      return true;
    if (!Parity || !Scale.isSignMask())
      return false;
    // Bit zero is the only live bit of the product. Its table
    // must not share bindings or memoized columns with a word proof.
    ProofColumns<true, true> Check{Ctx, Proof, Width, Words, MaxInputs, {}, {}};
    return Check.column(V, X) && Check.column(L, Y) && X == Y;
  }

  // Equal scales on L and ~L leave only -K*P. With K=-1
  // the bare common factor may itself have flattened into the sum.
  bool biasOnly(SymRef K, SymRef P, SymRef L, SymRef R, SymRef Tail,
                SymRef Out) {
    uint64_t X, Y;
    if (!column(L, X) || !column(R, Y) || X != ~Y || !Proof.consume(Words))
      return false;
    SymRef Extra;
    if (Ctx.isConstOnes(K))
      return Tail ? (strip(Out, Tail, P, Extra) && !Extra) : Out == P;
    if (!Coefficients)
      return false;
    Extra = Out;
    if (Tail && !strip(Out, Tail, {}, Extra))
      return false;
    if (!Extra || !product(Extra, 2) || Ctx.operand(Extra, 1) != P ||
        !Ctx.isConst(Ctx.operand(Extra, 0)) || !Proof.consume(4 * Words))
      return false;
    auto Sum = Ctx.constValue(Ctx.operand(Extra, 0));
    Sum += Ctx.constValue(K);
    return Sum.isZero();
  }

  // Re-read a unit offset after a surviving product moves its
  // sign to the other field. Verify the actual minus-one coefficient.
  bool sameTail(SymRef Before, SymRef After) {
    if (Ctx.op(Before) == SymOp::Xor && Ctx.op(After) == SymOp::Xor)
      return equal(Before, After);
    if (!Coefficients || !product(Before, 2) || !product(After, 2))
      return false;
    auto A = Ctx.operands(Before), B = Ctx.operands(After);
    for (unsigned I = 0; I < 2; ++I)
      for (unsigned J = 0; J < 2; ++J) {
        auto X = A[I], Y = B[J];
        if (A[1 - I] != B[1 - J] || Ctx.op(X) != SymOp::Add ||
            Ctx.numOperands(Y) != 2)
          continue;
        // For a disjoint union the common word occurs both in
        // the output and, complemented, in the other input term.
        if (Ctx.op(Y) == SymOp::Or && Ctx.numOperands(X) == 2) {
          if (!Proof.consume(8))
            return false;
          for (unsigned K = 0; K < 2; ++K) {
            auto U = Ctx.operand(Y, K), V = Ctx.operand(Y, 1 - K);
            if (!llvm::is_contained(Ctx.operands(X), U))
              continue;
            auto M = Ctx.operand(X, Ctx.operand(X, 0) == U ? 1 : 0);
            if (Ctx.op(M) != SymOp::And || Ctx.numOperands(M) != 2 ||
                !llvm::is_contained(Ctx.operands(M), V))
              continue;
            auto N = Ctx.operand(M, Ctx.operand(M, 0) == V ? 1 : 0);
            if (isDirectComplement(Ctx, U, N))
              return true;
          }
          continue;
        }
        if (Ctx.op(Y) != SymOp::Add || Ctx.numOperands(X) != 3)
          continue;
        auto S = Ctx.operands(X);
        if (!Ctx.isConst(S[0]) || !Proof.consume(3 * Words) ||
            !Ctx.constValue(S[0]).isOne())
          continue;
        for (unsigned K = 0; K < 2; ++K) {
          SymRef M = Ctx.operand(Y, K);
          if (Ctx.operand(Y, 1 - K) == S[1] && product(M, 2) &&
              Ctx.isConstOnes(Ctx.operand(M, 0)) &&
              Ctx.op(Ctx.operand(M, 1)) == SymOp::Not &&
              Ctx.operand(Ctx.operand(M, 1), 0) == S[2])
            return true;
        }
      }
    return false;
  }

  // With two explicit scales, recompute the sum using ordinary APInt
  // arithmetic. The witness must account for the complete product and
  // the correct remaining term; testing a low-word cancellation is not enough.
  bool combined(SymRef A, SymRef B, SymRef Tail, SymRef Out) {
    auto X = Ctx.operands(A), Y = Ctx.operands(B);
    if (!Ctx.isConst(X[0]) || !Ctx.isConst(Y[0]))
      return false;
    if (X[0] == Y[0])
      for (unsigned I = 1; I <= 2; ++I)
        for (unsigned J = 1; J <= 2; ++J)
          if (X[I] == Y[J] &&
              biasOnly(X[0], X[I], X[3 - I], Y[3 - J], Tail, Out))
            return true;
    SymRef Extra = Out;
    if (Tail) {
      if (!strip(Out, Tail, {}, Extra)) {
        if (Ctx.op(Out) != SymOp::Add || Ctx.numOperands(Out) != 2)
          return false;
        auto Terms = Ctx.operands(Out);
        if (sameTail(Tail, Terms[0]))
          Extra = Terms[1];
        else if (sameTail(Tail, Terms[1]))
          Extra = Terms[0];
        else
          return false;
      }
    } else if (Ctx.isConst(Out)) {
      if (!Proof.consume(Words) || !Ctx.isConstZero(Out))
        return false;
      Extra = {};
    }
    for (unsigned I = 1; I <= 2; ++I)
      for (unsigned J = 1; J <= 2; ++J) {
        auto P = X[I], L = X[3 - I], R = Y[3 - J];
        if (P != Y[J])
          continue;
        if (Extra && product(Extra, 2)) {
          auto Pair = Ctx.operands(Extra);
          if (Pair[0] == P || Pair[1] == P) {
            auto Inner = Pair[Pair[0] == P ? 1 : 0];
            if (Ctx.op(Inner) == SymOp::Add && Ctx.numOperands(Inner) == 2) {
              if (difference(X[0], Y[0], L, R, Inner) ||
                  difference(Y[0], X[0], R, L, Inner))
                return true;
              auto Terms = Ctx.operands(Inner);
              auto Scaled = [&](SymRef D, SymRef K, SymRef V) {
                return product(D, 2) && Ctx.operand(D, 0) == K &&
                       Ctx.operand(D, 1) == V;
              };
              for (unsigned T = 0; T < 2; ++T)
                if (Scaled(Terms[T], X[0], L) && Scaled(Terms[1 - T], Y[0], R))
                  return true;
            }
          }
        }
        if (!Coefficients || !equal(L, R) || !Proof.consume(4 * Words))
          continue;
        auto Sum = Ctx.constValue(X[0]);
        Sum += Ctx.constValue(Y[0]);
        if (!Extra)
          return Sum.isZero();
        if (!product(Extra, Sum.isOne() ? 2 : 3))
          continue;
        auto Factors = Ctx.operands(Extra);
        if (!Sum.isOne()) {
          if (!Ctx.isConst(Factors.front()) ||
              Sum != Ctx.constValue(Factors.front()))
            continue;
          Factors = Factors.drop_front();
        }
        if ((Factors[0] == P && Factors[1] == L) ||
            (Factors[1] == P && Factors[0] == L) ||
            (Factors[0] == P && Factors[1] == R) ||
            (Factors[1] == P && Factors[0] == R))
          return true;
      }
    return false;
  }

  bool opposite(SymRef L, SymRef K, SymRef R, SymRef Word) {
    if (!Coefficients)
      return false;
    uint64_t X, Y;
    if (!column(L, X) || !column(R, Y) || X != ~Y)
      return false;
    // L + K*R = ~((1-K)*R), or 1+2*L when K=-1.
    if (Ctx.op(Word) == SymOp::Not) {
      auto Product = Ctx.operand(Word, 0);
      if (!product(Product, 2) || Ctx.operand(Product, 1) != R ||
          !Ctx.isConst(Ctx.operand(Product, 0)) || !Proof.consume(4 * Words))
        return false;
      auto Scale = Ctx.constValue(Ctx.operand(Product, 0));
      Scale += Ctx.constValue(K);
      return Scale.isOne();
    }
    if (Ctx.op(Word) != SymOp::Add || Ctx.numOperands(Word) != 2)
      return false;
    auto Pair = Ctx.operands(Word);
    auto Product = Pair[1];
    return Ctx.isConst(Pair[0]) && product(Product, 2) &&
           Ctx.operand(Product, 1) == L &&
           Ctx.isConst(Ctx.operand(Product, 0)) && Proof.consume(4 * Words) &&
           Ctx.constValue(Pair[0]).isOne() &&
           Ctx.constValue(Ctx.operand(Product, 0)) == 2 && Ctx.isConstOnes(K);
  }

  bool transfer(SymRef P, SymRef L, SymRef K, SymRef R, SymRef Tail,
                SymRef Out) {
    if (!product(Tail, 2) || !product(Out, 2))
      return false;
    for (unsigned I = 0; I < 2; ++I) {
      auto H = Ctx.operand(Tail, I), Rest = Ctx.operand(Tail, 1 - I);
      auto Pair = Ctx.operands(Out);
      if ((Pair[0] != H && Pair[1] != H) || Ctx.op(Rest) != SymOp::Add ||
          Ctx.numOperands(Rest) != 2)
        continue;
      auto A = Pair[Pair[0] == H ? 1 : 0];
      auto Terms = Ctx.operands(Rest);
      if (Terms[0] != A && Terms[1] != A)
        continue;
      auto N = Terms[Terms[0] == A ? 1 : 0];
      if (!product(N, 2) || Ctx.operand(N, 0) != K || Ctx.operand(N, 1) != P ||
          !Proof.consume(Words) || !Ctx.isConstOnes(K))
        continue;
      uint64_t X, Y, Z;
      if (column(L, X) && column(R, Y) && column(H, Z) && (X & Y) == Y &&
          (X ^ Y) == Z)
        return true;
    }
    return false;
  }

  // Compare P*L + K*P*R to the proposed sum. Remove the unaffected
  // summands before checking a cancellation. For a carry, recover both
  // source words and prove the two bit planes on all assignments.
  bool weighted(SymRef P, SymRef L, SymRef K, SymRef R, SymRef U, SymRef V,
                SymRef Out) {
    SymRef Extra = Out;
    if (!U && Ctx.isConst(Out)) {
      if (!Proof.consume(Words) || !Ctx.isConstZero(Out))
        return false;
      Extra = {};
    }
    if (U && !strip(Out, U, V, Extra)) {
      if (!V)
        return transfer(P, L, K, R, U, Out);
      // The two survivors may share a factor in Out. Prove the
      // cancellation at full width before checking their sum.
      return product(U, 2) && product(V, 2) && Proof.consume(Words) &&
             Ctx.isConstOnes(K) && equal(L, R) && unscaled(U, V, Out);
    }
    if (weight(K, Extra, L, P) && equal(L, R))
      return true;
    if (!Extra || !product(Extra, 2))
      return false;
    auto T = Ctx.operands(Extra);
    if (T[0] != P && T[1] != P)
      return false;
    auto Sum = T[T[0] == P ? 1 : 0];
    if (Ctx.op(Sum) == SymOp::Not)
      return opposite(L, K, R, Sum);
    if (Ctx.op(Sum) != SymOp::Add)
      return false;
    // A retained scale is already interned. Compare all three original
    // handles before trying a reconstructed carry; this does not allocate
    // a coefficient, even for a partial top limb.
    if (Ctx.numOperands(Sum) == 2 && Proof.consume(4)) {
      auto Pair = Ctx.operands(Sum);
      auto Scaled = Pair[Pair.front() == L ? 1 : 0];
      if ((Pair.front() == L || Pair.back() == L) && product(Scaled, 2) &&
          Ctx.operand(Scaled, 0) == K && Ctx.operand(Scaled, 1) == R)
        return true;
    }
    if (Ctx.isConst(Ctx.operand(Sum, 0)))
      return opposite(L, K, R, Sum);
    if (U)
      return false;
    for (auto Gate : {L, R}) {
      if (Ctx.numOperands(Gate) != 2)
        continue;
      auto A = Ctx.operand(Gate, 0), B = Ctx.operand(Gate, 1);
      if (!strip(Sum, A, B, Extra) || !weight(K, Extra, R, {}))
        continue;
      uint64_t X, Y, Low, High;
      if (column(A, X) && column(B, Y) && column(L, Low) && column(R, High) &&
          Low == (X ^ Y) && High == (X & Y))
        return true;
    }
    return false;
  }

  // Check the actual products independently of the chosen gate recipe.
  // Remove each repeated occurrence once. The common product may have
  // zero divisors: equality of the remaining sums is sufficient, not
  // necessary, and does not require division in the word ring.
  bool sharedProduct(llvm::ArrayRef<SymRef> Terms, SymRef Out, size_t Bytes) {
    struct Contribution {
      uint64_t Bits;
      SymRef Scale;
      bool Subtract;
    };
    using Pieces = llvm::SmallVector<Contribution, MaxDegree + 2>;
    constexpr auto Storage = sizeof(Pieces) + 2 * sizeof(Summands);
    if (Terms.size() > 3 || Bytes < Storage ||
        Words > (Bytes - Storage) / (3 * sizeof(uint64_t)))
      return false;
    auto Factors = [&](SymRef V, SymRef &K) -> llvm::ArrayRef<SymRef> {
      if (Ctx.op(V) != SymOp::Mul)
        return {};
      auto F = Ctx.operands(V);
      if (Ctx.isConst(F.front())) {
        K = F.front();
        return F.drop_front();
      }
      return F;
    };
    SymRef A, B, Tail;
    for (auto T : Terms) {
      SymRef K;
      const size_t N = Factors(T, K).size();
      if (N >= limits::kMinProductCofactorDegree) {
        if (N > MaxDegree || B)
          return false;
        (A ? B : A) = T;
      } else {
        if (Tail)
          return false;
        Tail = T;
      }
    }
    if (!B)
      return false;
    SymRef K, H;
    auto X = Factors(A, K), Y = Factors(B, H);
    if (X.size() != Y.size() || !Proof.consume(2 * X.size() * (X.size() + 1)))
      return false;
    if (Tail) {
      Coefficients = true;
      auto Matches = [&](SymRef R) { return R == Tail || sameTail(Tail, R); };
      if (Matches(Out))
        Out = {};
      else if (Ctx.op(Out) == SymOp::Add && Ctx.numOperands(Out) == 2) {
        auto Addends = Ctx.operands(Out);
        if (Matches(Addends[0]))
          Out = Addends[1];
        else if (Matches(Addends[1]))
          Out = Addends[0];
        else
          return false;
      } else
        return false;
    } else if (Ctx.isConstZero(Out))
      Out = {};

    SymRef D, Left;
    Summands Rest(Y), Result;
    bool Top = false;
    if (Out) {
      auto F = Factors(Out, D);
      Top = D && Proof.consume(Words) && Ctx.constValue(D).isSignMask();
      if ((!Top && F.size() + 1 < X.size()) || F.size() > X.size())
        return false;
      Result.append(F.begin(), F.end());
    }
    auto Take = [&](Summands &Parts, SymRef R, bool Fields) {
      auto Pos = llvm::find(Parts, R);
      if (Pos == Parts.end() && Fields)
        Pos = llvm::find_if(Parts, [&](SymRef T) { return sameField(R, T); });
      if (Pos == Parts.end())
        return false;
      *Pos = Parts.back();
      Parts.pop_back();
      return true;
    };
    for (auto V : X) {
      if (!Take(Rest, V, /*Fields=*/false)) {
        if (Left)
          return false;
        Left = V;
      } else if (Out && !Take(Result, V, /*Fields=*/true)) {
        if (!Top)
          return false;
        // The result no longer carries this factor. Its low bit must
        // be fixed to one; higher bits vanish under the output scale.
        if (Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt)
          V = Ctx.operand(V, 0);
        if (Ctx.op(V) != SymOp::Or || !Ctx.isConst(Ctx.operand(V, 0)) ||
            !(Ctx.constWords(Ctx.operand(V, 0)).front() & 1))
          return false;
      }
    }
    if (!Left || Rest.size() != 1 || Result.size() > 1)
      return false;
    const auto Right = Rest.front();
    Pieces Row;
    bool ReadFields = false;
    auto Append = [&](SymRef V, SymRef Scale, bool Subtract) {
      uint64_t Bits = UINT64_MAX;
      if (V) {
        if (!column(V, Bits, 0, nullptr, ReadFields))
          return false;
      } else {
        // A bare coefficient K is (-K) times the all-ones word.
        Subtract = !Subtract;
      }
      Row.push_back({Bits, Scale, Subtract});
      return true;
    };
    if (!Append(Left, K, false) || !Append(Right, H, false))
      return false;
    // Source gates bind the opaque words. Only the output can
    // reuse those bindings through a checked field transformation.
    ReadFields = true;
    auto ReadTerm = [&](SymRef V, bool Subtract) {
      if (Ctx.isConst(V))
        return Append({}, V, Subtract);
      if (product(V, 2) && Ctx.isConst(Ctx.operand(V, 0)))
        return Append(Ctx.operand(V, 1), Ctx.operand(V, 0), Subtract);
      return Append(V, {}, Subtract);
    };
    auto ReadResult = [&]() {
      if (!Out)
        return true;
      if (Result.empty())
        return Append({}, D, true);
      auto V = Result.front();
      const bool Inverted = Ctx.op(V) == SymOp::Not;
      auto Sum = Inverted ? Ctx.operand(V, 0) : V;
      // Keep an already bound arithmetic input opaque on both sides.
      if (Ctx.op(Sum) != SymOp::Add ||
          (Inverted && llvm::is_contained(Names, Sum)))
        return Append(V, D, true);
      // Addition can flatten either opaque input. Recover its entire
      // multiset before reading a possible residual summand.
      for (auto G : {Left, Right}) {
        if (!isBitwise(Ctx.op(G)) || Ctx.numOperands(G) != 2)
          continue;
        auto U = Ctx.operand(G, 0), T = Ctx.operand(G, 1);
        SymRef Extra;
        if (!strip(Sum, U, T, Extra, /*Fields=*/true) ||
            (Extra && (D || Inverted)))
          continue;
        // Subtracting D*~(U+T) adds D*U, D*T and the constant D.
        if (Inverted)
          return Append(U, D, false) && Append(T, D, false) &&
                 Append({}, D, false);
        return Append(U, D, true) && Append(T, D, true) &&
               (!Extra || ReadTerm(Extra, true));
      }
      if (Inverted)
        return Append(V, D, true);
      // A minus on the entire residual product reverses every term.
      // No other explicit scale can be distributed without multiplying.
      if (Ctx.numOperands(V) > MaxDegree ||
          (D && (!Proof.consume(Words) || !Ctx.isConstOnes(D))))
        return false;
      return llvm::all_of(Ctx.operands(V),
                          [&](SymRef T) { return ReadTerm(T, !D); });
    };
    if (!ReadResult())
      return false;

    // At each bit the words select one row of the same Boolean table.
    // If the signed sum of weights is zero on every row, summing those
    // zeros times the corresponding powers of two proves full equality.
    uint64_t Pending = UINT64_MAX;
    while (Pending) {
      const uint64_t Bit = std::bit_floor(Pending);
      uint64_t Same = Pending;
      if (!Proof.consume(Row.size() + Words))
        return false;
      llvm::APInt Sum(Width, 0);
      for (auto [Bits, Scale, Subtract] : Row) {
        if (!(Bits & Bit)) {
          Same &= ~Bits;
          continue;
        }
        Same &= Bits;
        if (!Proof.consume(2 * Words))
          return false;
        if (Scale) {
          if (Subtract)
            Sum -= Ctx.constValue(Scale);
          else
            Sum += Ctx.constValue(Scale);
        } else if (Subtract)
          --Sum;
        else
          ++Sum;
      }
      if (!Sum.isZero())
        return false;
      Pending &= ~Same;
    }
    return true;
  }

  bool check(llvm::ArrayRef<SymRef> Terms, SymRef Out, size_t Bytes) {
    if (Terms.size() == 2 && product(Terms[0], 2) && product(Terms[1], 2))
      return unscaled(Terms[0], Terms[1], Out);
    // Only a retained coefficient needs two wide temporaries.
    Coefficients = Words <= Bytes / (2 * sizeof(uint64_t));
    Parity = Coefficients && Bytes - 2 * Words * sizeof(uint64_t) >=
                                 sizeof(ProofColumns<true, true>);
    if (Terms.size() <= 3) {
      SymRef A, B, Tail;
      for (auto V : Terms) {
        if (product(V, 3) && Ctx.isConst(Ctx.operand(V, 0)) && (!A || !B))
          (A ? B : A) = V;
        else
          Tail = V;
      }
      if (A && B && combined(A, B, Tail, Out))
        return true;
    }
    for (auto [LIndex, L] : llvm::enumerate(Terms)) {
      if (!product(L, 2))
        continue;
      for (auto [RIndex, R] : llvm::enumerate(Terms)) {
        if (!product(R, 3) || !Ctx.isConst(Ctx.operand(R, 0)))
          continue;
        auto A = Ctx.operands(L), B = Ctx.operands(R);
        SymRef U, V;
        // At most two untouched summands. Match by position, since
        // duplicate handles still contribute with their multiplicity.
        for (auto [Index, X] : llvm::enumerate(Terms)) {
          if (Index == LIndex || Index == RIndex)
            continue;
          if (!U)
            U = X;
          else
            V = X;
        }
        for (unsigned I = 0; I < 2; ++I)
          for (unsigned J = 1; J <= 2; ++J)
            if (A[I] == B[J] &&
                weighted(A[I], A[1 - I], B[0], B[3 - J], U, V, Out))
              return true;
      }
    }
    return false;
  }
};

// Read both expressions again, independently of the chosen axes, recovered
// coefficients and source spelling. Each truth column is the union of some
// disjoint sets of assignments. The full-width words selecting those sets are
// disjoint too, so their OR is an arithmetic sum. Equality of polynomials over
// those words proves the result at every input, not just sampled assignments.
struct PartitionIdentity : ProofColumns<false> {
  // The two halves of a second split can cross both original
  // halves. No coordinate is needed where every word vanishes.
  static constexpr size_t MaxRegions = 2 * 2;
  // One residual factor can itself be an entire power.
  static constexpr size_t MaxFactors = MaxDegree - 1 + MaxDegree;
  llvm::SmallVector<uint64_t, MaxRegions> Regions;
  struct Factor {
    uint64_t First, Second;
    unsigned weight(uint64_t Region) const {
      return unsigned((First & Region) != 0) + unsigned((Second & Region) != 0);
    }
  };
  struct Term {
    llvm::SmallVector<SymRef, MaxDegree + 1> Scales;
    llvm::SmallVector<Factor, MaxFactors> Factors;
  };
  static constexpr size_t Capacity = 2 * (MaxProducts + 1);
  llvm::SmallVector<Term, Capacity> Terms;

  bool split(uint64_t Bits) {
    auto Append = [&](uint64_t Part) {
      if (Regions.size() == MaxRegions)
        return false;
      Regions.push_back(Part);
      return true;
    };
    const auto N = Regions.size();
    for (size_t I = 0; I < N; ++I) {
      auto Common = Regions[I] & Bits;
      if (!Common)
        continue;
      if (Common != Regions[I] && !Append(Regions[I] ^ Common))
        return false;
      Regions[I] = Common;
      Bits ^= Common;
    }
    return !Bits || Append(Bits);
  }

  // A sum of two words is a linear factor even when they overlap:
  // a region on both sides contributes twice. Keep at most one
  // other sum per product, so expansion branches only at that sum.
  bool add(SymRef E, Term T, size_t Depth = 0) {
    // Strip at most one sum for each level of a factored power.
    if (Depth > MaxDegree || !visit())
      return false;
    SymRef Sum;
    auto Read = [&](SymRef V) {
      if (Ctx.isConst(V)) {
        if (T.Scales.size() == MaxDegree + 1)
          return false;
        T.Scales.push_back(V);
        return true;
      }
      Factor F{};
      if (Ctx.op(V) == SymOp::Add) {
        if (Ctx.numOperands(V) != 2 || !column(Ctx.operand(V, 0), F.First) ||
            !column(Ctx.operand(V, 1), F.Second)) {
          if (Sum)
            return false;
          Sum = V;
          return true;
        }
      } else if (!column(V, F.First))
        return false;
      if (T.Factors.size() == MaxFactors || !split(F.First) || !split(F.Second))
        return false;
      T.Factors.push_back(F);
      return true;
    };
    if (Ctx.op(E) == SymOp::Mul) {
      for (auto V : Ctx.operands(E))
        if (!Read(V))
          return false;
    } else if (!Read(E))
      return false;
    if (Sum) {
      for (auto V : Ctx.operands(Sum))
        if (!add(V, T, Depth + 1))
          return false;
      return true;
    }
    if (Terms.size() == Capacity)
      return false;
    Terms.push_back(std::move(T));
    return true;
  }

  bool read(SymRef V) {
    if (Ctx.op(V) != SymOp::Add)
      return add(V, {});
    for (auto E : Ctx.operands(V))
      if (!add(E, {}))
        return false;
    return true;
  }

  // Sort a homogeneous layer by partial degrees: x+y+z, then
  // x+y, then x. The remaining exponent is implicit. With three
  // regions or fewer the first of those indices is fixed.
  static size_t row(size_t N) { return N * (N + 1) / 2; }
  static size_t plane(size_t N) { return row(N) * (N + 2) / 3; }
  size_t cells(size_t D) const {
    return Regions.size() == MaxRegions ? plane(D + 1) : row(D + 1);
  }

  // Each linear factor contributes at most twice to each region.
  // Even the sum of all multiplicities fits one native word.
  static_assert(MaxRegions == 4 && 3 * MaxFactors < 64);
  struct Cell {
    uint64_t Count;
    std::optional<llvm::APInt> Sum;
  };

  bool accumulate(const Term &T, bool Subtract,
                  llvm::MutableArrayRef<Cell> Layer) {
    const bool Four = Regions.size() == MaxRegions;
    if (!Proof.consume(2 * Layer.size()))
      return false;
    for (auto &C : Layer)
      C.Count = 0;
    Layer[0].Count = 1;
    size_t D = 0;
    for (auto F : T.Factors) {
      if (!Proof.consume(cells(D)))
        return false;
      const auto X = Regions.empty() ? 0 : F.weight(Regions[0]);
      const auto Y = Regions.size() < 2 ? 0 : F.weight(Regions[1]);
      const auto Z = Regions.size() < 3 ? 0 : F.weight(Regions[2]);
      const auto Stay = Four ? F.weight(Regions[3]) : Z;
      // Raise the explicit exponents first. Each such move goes
      // to a later row or plane, so the counts can move in place.
      for (size_t K = D + 1; K; --K) {
        const auto Start = Four ? plane(K - 1) : 0;
        const auto Next = Four ? plane(K) : 0;
        for (size_t J = K; J; --J) {
          const auto First = row(J - 1);
          for (size_t I = First; I < First + J; ++I) {
            auto &N = Layer[Start + I].Count;
            if (!N)
              continue;
            Layer[Next + I + J + 1].Count += N * X;
            Layer[Next + I + J].Count += N * Y;
            if (Four)
              Layer[Next + I].Count += N * Z;
            N *= Stay;
          }
        }
        if (!Four)
          break;
      }
      ++D;
    }
    if (!Proof.consume((1 + size_t(Subtract)) * Words))
      return false;
    auto K = T.Scales.empty() ? llvm::APInt(Width, 1)
                              : Ctx.constValue(T.Scales.front());
    for (size_t I = 1; I < T.Scales.size(); ++I) {
      // Keep a native multiplier on the right, including a small
      // negative literal. Only two wide magnitudes need quadratic work.
      if (!Proof.consume(7 * Words))
        return false;
      auto V = Ctx.constValue(T.Scales[I]);
      if (!V.isIntN(64) && !V.isSignedIntN(64))
        std::swap(V, K);
      if (V.isIntN(64))
        K *= V.getZExtValue();
      else if (V.isSignedIntN(64)) {
        K *= -uint64_t(V.getSExtValue());
        K.negate();
      } else {
        if (Words > Proof.available() / Words || !Proof.consume(Words * Words))
          return false;
        K *= V;
      }
    }
    if (Subtract)
      K.negate();
    for (auto &[Count, Sum] : Layer) {
      if (!Count)
        continue;
      if (!Proof.consume(4 * Words))
        return false;
      auto V = Count == 1 ? K : K * Count;
      if (Sum)
        *Sum += V;
      else
        Sum = std::move(V);
    }
    return true;
  }

  bool equal(size_t Cut, size_t Bytes) {
    size_t Largest = 0;
    for (const auto &T : Terms)
      Largest = std::max(Largest, T.Factors.size());
    // Only one homogeneous layer and its temporary coefficients
    // are live at a time. Reject the whole check if it won't fit.
    const size_t PerWord = Words * sizeof(uint64_t);
    if ((Bytes - 3 * PerWord) / (sizeof(Cell) + PerWord) < cells(Largest) ||
        !Proof.consume(cells(Largest)))
      return false;
    std::vector<Cell> Data(cells(Largest));
    unsigned Parity = 0;
    for (size_t D = 0; D <= Largest; ++D) {
      auto Layer = llvm::MutableArrayRef(Data).take_front(cells(D));
      bool Used = false;
      for (auto [I, T] : llvm::enumerate(Terms))
        if (T.Factors.size() == D) {
          Used = true;
          if (!accumulate(T, I >= Cut, Layer))
            return false;
        }
      if (!Used)
        continue;
      if (!Proof.consume(Layer.size()))
        return false;
      const size_t Last = Layer.size() - 1;
      for (size_t I = 0; I <= Last; ++I) {
        auto &V = Layer[I].Sum;
        if (!V)
          continue;
        if (!Proof.consume(2 * Words))
          return false;
        if (!V->isZero()) {
          if (!D) {
            // A sign offset flips parity on every assignment. Only
            // distribute it if the disjoint regions cover the entire
            // Boolean column, including every all-zero input case.
            if (!V->isSignMask() || !Proof.consume(Regions.size()))
              return false;
            uint64_t Covered = 0;
            for (auto R : Regions)
              Covered |= R;
            if (Covered != UINT64_MAX)
              return false;
            Parity ^= (1u << Regions.size()) - 1;
            V.reset();
            continue;
          }
          // At the sign scale only pure powers affect the result:
          // disjoint words cannot both be odd. More generally a
          // two-word product has at least min(i,j) trailing zeros.
          if (!V->isSignMask() &&
              (Regions.size() != 2 || I < Last - D ||
               Width - V->countr_zero() > std::min(I - (Last - D), Last - I)))
            return false;
          if (I == Last)
            Parity ^= 1;
          if (I == Last - D)
            Parity ^= 2;
          if (I == 0)
            Parity ^= 4;
          if (Regions.size() == MaxRegions && I == plane(D))
            Parity ^= 8;
        }
        V.reset();
      }
    }
    return !Parity;
  }
};

} // namespace

bool proveGateProductIdentity(const SymContext &Ctx, SymRef Before,
                              SymRef After, const MBAOptions &Opts) {
  if (Opts.VerifySamples <= 1 || Ctx.op(Before) != SymOp::Add ||
      Ctx.numOperands(Before) > 4 || Ctx.width(Before) != Ctx.width(After))
    return false;
  auto Terms = Ctx.operands(Before);
  unsigned Ordinary = 0, Scaled = 0, Higher = 0;
  for (auto T : Terms) {
    if (Ctx.op(T) != SymOp::Mul)
      continue;
    Ordinary += Ctx.numOperands(T) == 2;
    if (Ctx.numOperands(T) >= limits::kMinProductCofactorDegree)
      Higher += Ctx.numOperands(T) - Ctx.isConst(Ctx.operand(T, 0)) >=
                limits::kMinProductCofactorDegree;
    Scaled += Ctx.numOperands(T) == 3 && Ctx.isConst(Ctx.operand(T, 0));
  }
  if (!Ordinary && Scaled < 2 && Higher < 2)
    return false;
  const auto Width = Ctx.width(Before);
  const size_t Words = llvm::APInt::getNumWords(Width);
  constexpr auto Scratch =
      sizeof(GateIdentity) + sizeof(GateIdentity::Summands);
  if (Opts.MaxTableBytes < Scratch)
    return false;
  const auto Nodes = std::min(
      GateIdentity::MaxNodes,
      llvm::SaturatingAdd(readingCost(Ctx, Before), readingCost(Ctx, After)));
  const auto Work = llvm::SaturatingMultiply(
      llvm::SaturatingMultiply(Words, Nodes), size_t(Opts.VerifySamples - 1));
  WorkBudget Proof(std::min(Work, MBAOptions::UnlimitedWork - 1));
  const auto Max = std::min(GateIdentity::ColumnAtoms,
                            resolveLimits(Opts).MaxSynthesisAtoms);
  GateIdentity Check{{Ctx, Proof, Width, Words, Max, {}, {}}};
  if (Higher >= 2 && Terms.size() <= 3)
    return Check.sharedProduct(Terms, After, Opts.MaxTableBytes - Scratch);
  return Check.check(Terms, After, Opts.MaxTableBytes - Scratch);
}

bool provePartitionIdentity(const SymContext &Ctx, SymRef Before, SymRef After,
                            const MBAOptions &Opts) {
  const unsigned W = Ctx.width(Before);
  if (W <= 64 || Ctx.width(After) != W || Opts.VerifySamples <= 1 ||
      (Ctx.op(Before) != SymOp::Add && Ctx.op(Before) != SymOp::Mul) ||
      Ctx.numOperands(Before) > MaxProducts + 1)
    return false;
  if (Opts.MaxTableBytes < sizeof(PartitionIdentity))
    return false;
  const size_t Words = llvm::APInt::getNumWords(W);
  // Count comparisons can already materialize wide literals before
  // we know the largest layer. Reserve the coefficient temporaries now.
  const size_t Bytes = Opts.MaxTableBytes - sizeof(PartitionIdentity);
  // Expanding a nested sum keeps its parent terms alive during
  // the read. They have unwound before allocation of the layer.
  constexpr auto Parents = (MaxDegree + 1) * sizeof(PartitionIdentity::Term);
  if (Bytes < Parents + 3 * Words * sizeof(uint64_t))
    return false;
  const size_t Nodes = std::min(
      PartitionIdentity::MaxNodes,
      llvm::SaturatingAdd(readingCost(Ctx, Before), readingCost(Ctx, After)));
  const size_t Work = llvm::SaturatingMultiply(
      llvm::SaturatingMultiply(Words, Nodes), size_t(Opts.VerifySamples - 1));
  WorkBudget Proof(std::min(Work, MBAOptions::UnlimitedWork - 1));
  const auto Max = std::min(PartitionIdentity::ColumnAtoms,
                            resolveLimits(Opts).MaxSynthesisAtoms);
  PartitionIdentity Check{{Ctx, Proof, W, Words, Max, {}, {}}, {}, {}};
  if (!Check.read(Before))
    return false;
  const auto Cut = Check.Terms.size();
  if (!Check.read(After))
    return false;
  return Check.equal(Cut, Bytes);
}

SymRef foldPartitionPowers(SymContext &Ctx, SymRef E, const MBAOptions &Opts,
                           WorkBudget &Budget, ProductFold &Status) {
  const auto N = Ctx.numOperands(E);
  if (N < 2)
    return E;
  if (Ctx.width(E) == 1) {
    auto Out = foldBitPolynomial(Ctx, E, Opts, Budget);
    if (Out != E) {
      Status = ProductFold::Local;
      return Out;
    }
  }
  if (Ctx.op(E) == SymOp::Mul)
    return foldPowerFactors(Ctx, E, Opts, Budget, Status);
  const auto Bias = Ctx.operand(E, 0);
  const bool Offset = Ctx.isConst(Bias);
  const size_t Terms = N - Offset;
  if (Terms < 2 || Terms > MaxProducts || !Budget.canConsume(2 * Terms) ||
      Opts.MaxTableBytes < PowerExpansion::storage(Ctx.width(E)))
    return E;
  PowerSum Input{E, Offset};
  if (!Offset)
    return foldPowerTerms(Ctx, Input, Opts, Budget, Status);

  // A literal is not a degree-zero column. Keep it outside the
  // polynomial and add it back once, even after full cancellation.
  // Skip unrelated biased sums without opening another solver.
  auto First = Ctx.operand(E, 1);
  if (Ctx.op(First) != SymOp::Mul || Ctx.numOperands(First) < 3)
    return E;
  auto Factors = Ctx.operands(First);
  if (Ctx.isConst(Factors.front()))
    Factors = Factors.drop_front();
  if (Factors.size() < 3 || Factors.size() > MaxDegree ||
      Ctx.op(Factors.front()) != SymOp::And ||
      Ctx.op(Factors.back()) != SymOp::And)
    return E;

  // Reserve the literal and one wide addition. A sum may need
  // additional slots when its terms are flattened into the result.
  const auto Blocks = llvm::divideCeil(llvm::APInt::getNumWords(Ctx.width(E)),
                                       PowerWindows::Block);
  const size_t Attach = 2 + 3 * Blocks;
  if (!Budget.canConsume(2 * Terms + Attach))
    return E;
  auto State = ProductFold::Partial;
  WorkBudget Inner(Budget.unlimited() ? Budget.available()
                                      : Budget.available() - Attach);
  auto T = foldPowerTerms(Ctx, Input, Opts, Inner, State);
  Budget.consume(Inner.used());
  if (T == E)
    return E;
  // Grouping emitted the whole sum in one pass, including the
  // literal. Do not flatten that sum again or charge it twice.
  if (Input.Grouped) {
    Budget.consume(Attach);
    return T;
  }
  const size_t Work =
      Attach + (Ctx.op(T) == SymOp::Add ? Ctx.numOperands(T) : 0);
  if (!Budget.canConsume(Work))
    return E;
  Budget.consume(Work);
  // At the sign scale K = -K, so K + K*X = K*~X. Check every
  // limb, reusing K instead of constructing its wide negation.
  // A literal-free gate admits NOT without opening a hidden mask.
  SymRef Result;
  if (Ctx.op(T) == SymOp::Mul && Ctx.numOperands(T) == 2 &&
      Ctx.operand(T, 0) == Bias) {
    auto Digits = Ctx.constWords(Bias);
    const auto X = Ctx.operand(T, 1);
    if (Digits.back() == (uint64_t{1} << ((Ctx.width(E) - 1) % 64)) &&
        llvm::all_of(Digits.drop_back(), [](uint64_t V) { return !V; }) &&
        (Ctx.isVar(X) || (isBitwise(Ctx.op(X)) && Ctx.numOperands(X) >= 2 &&
                          !Ctx.isConst(Ctx.operand(X, 0)))))
      Result = Ctx.mkMul(Bias, Ctx.mkNot(X));
  }
  if (!Result)
    Result = Ctx.mkAdd(Bias, T);
  if (readingScore(Ctx, Result) >= readingScore(Ctx, E))
    return E;
  Status = State;
  return Result;
}

} // namespace neverd::symbolic::detail
