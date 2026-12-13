//===- SymMBAProductSlices.cpp - Reassemble partial products -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// Write H(X,i) for X with its lowest i bits cleared. A field in its
/// original bit position is H(X,i) - H(X,j). This basis makes adjacent
/// slices telescope even when the other factors use different boundaries.
/// H(X,i) is divisible by 2^i, so omitted high cross terms vanish exactly.
///
//===----------------------------------------------------------------------===//

#include "Limits.h"
#include "SymMBADetail.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstddef>
#include <map>
#include <utility>

namespace neverd::symbolic::detail {
namespace {

struct Slice {
  SymRef Word;
  unsigned Begin, End, Right;
  bool Signed;
};

// A shifted mask may already be aligned. Only extraction and right shifts
// need compensation from the coefficient of the complete product.
Slice readSlice(const SymContext &Ctx, SymRef R, WorkBudget &Budget) {
  Slice F{R, 0, Ctx.width(R), 0, false};
  if (Ctx.op(R) == SymOp::And && Ctx.numOperands(R) == 2 &&
      Ctx.isConst(Ctx.operand(R, 0))) {
    if (!Budget.consume(llvm::APInt::getNumWords(Ctx.width(R))))
      return {};
    const auto Bits = Ctx.constValue(Ctx.operand(R, 0));
    if (!Bits.isShiftedMask())
      return F;
    F.Begin = Bits.countr_zero();
    F.End = Bits.getActiveBits();
    F.Word = Ctx.operand(R, 1);
  } else if (Ctx.op(R) == SymOp::ZExt || Ctx.op(R) == SymOp::SExt) {
    F.Signed = Ctx.op(R) == SymOp::SExt;
    F.Word = Ctx.operand(R, 0);
    F.End = Ctx.width(F.Word);
  }
  if (Ctx.op(F.Word) == SymOp::Extract) {
    F.Right = Ctx.node(F.Word).Aux;
    F.Begin += F.Right;
    F.End += F.Right;
    F.Word = Ctx.operand(F.Word, 0);
  }
  const auto Op = Ctx.op(F.Word);
  if ((Op == SymOp::LShr || Op == SymOp::AShr) &&
      Ctx.isConst(Ctx.operand(F.Word, 1))) {
    const unsigned W = Ctx.width(F.Word);
    if (!Budget.consume())
      return {};
    // Constant shift nodes carry the in-range amount normalized by the builder.
    const unsigned N = Ctx.constWords(Ctx.operand(F.Word, 1)).front();
    if (F.Begin >= W - N)
      return F;
    if (F.End > W - N) {
      // A clipped run of sign fill is not a sign extension. Nor may a
      // surrounding sign extension turn zero fill into copies of the sign.
      if (Op == SymOp::AShr && F.Word != R)
        return F;
      F.Signed = Op == SymOp::AShr;
      F.End = W - N;
    }
    F.Word = Ctx.operand(F.Word, 0);
    F.Begin += N;
    F.End += N;
    F.Right += N;
  }
  // Masking may precede the shift instead of following it. Intersect in
  // source coordinates. If the sign bit was cleared the field is unsigned.
  if (Ctx.op(F.Word) == SymOp::And && Ctx.numOperands(F.Word) == 2 &&
      Ctx.isConst(Ctx.operand(F.Word, 0))) {
    if (!Budget.consume(llvm::APInt::getNumWords(Ctx.width(F.Word))))
      return {};
    const auto Mask = Ctx.constValue(Ctx.operand(F.Word, 0));
    const auto Start = std::max(F.Begin, Mask.countr_zero());
    const auto End = std::min(F.End, Mask.getActiveBits());
    if (Start < End && Mask.isShiftedMask()) {
      F.Signed &= End == F.End;
      F.Begin = Start;
      F.End = End;
      F.Word = Ctx.operand(F.Word, 1);
    }
  }
  return F;
}

using Suffix = std::pair<SymRef, unsigned>;
using Product = llvm::SmallVector<Suffix, 4>;

// A source coefficient usually consists of a small signed multiplier
// and a large alignment shift. Retain that shift until two contributions
// disagree on their alignment or the signed accumulator overflows.
struct Weight {
  llvm::APInt Units;
  unsigned Shift;

  llvm::APInt value(unsigned Width) const {
    return Units.sextOrTrunc(Width).shl(Shift);
  }

  bool accumulate(const llvm::APInt &K, unsigned Power, bool Negative,
                  unsigned Width, WorkBudget &Budget) {
    if (Units.isZero()) {
      Units = llvm::APInt(K.getBitWidth(), 0);
      Shift = Power;
    }
    const unsigned Base = std::min(Shift, Power);
    const unsigned Bits = Units.getBitWidth();
    if (Bits == K.getBitWidth() &&
        (Shift == Power || (Shift - Base <= Bits - Units.getSignificantBits() &&
                            Power - Base <= Bits - K.getSignificantBits()))) {
      auto A = Units.shl(Shift - Base);
      auto B = K.shl(Power - Base);
      bool Overflow;
      auto Next = Negative ? A.ssub_ov(B, Overflow) : A.sadd_ov(B, Overflow);
      if (!Overflow || Bits >= Width - Base) {
        Units = std::move(Next);
        Shift = Base;
        return true;
      }
    }
    if (!Budget.consume(llvm::APInt::getNumWords(Width)))
      return false;
    auto Delta = K.sextOrTrunc(Width).shl(Power);
    Units = value(Width) + (Negative ? -Delta : Delta);
    Shift = 0;
    return true;
  }
};

// Budget a pass for indexing factors, one for partitioning the sum and
// one for rebuilding the quotients. Use the same estimate to decide if
// a second visit to a result can fit, before committing to that visit.
constexpr size_t kFactorPasses = 3;

bool scaledAtom(const SymContext &Ctx, SymRef T) {
  return Ctx.op(T) == SymOp::Mul && Ctx.numOperands(T) == 2 &&
         Ctx.isConst(Ctx.operand(T, 0));
}

bool simpleWord(const SymContext &Ctx, SymRef V) {
  return (isBitwise(Ctx.op(V)) || Ctx.op(V) == SymOp::Add) &&
         Ctx.numOperands(V) <= limits::kMaxSliceProductFactors &&
         llvm::all_of(Ctx.operands(V),
                      [&](SymRef X) { return Ctx.isConst(X) || Ctx.isVar(X); });
}

struct SliceSum {
  SymContext &Ctx;
  WorkBudget &Budget;
  size_t Bytes;
  unsigned Width;
  size_t Words;
  std::map<Product, Weight> Coefficients;
  Product Key;
  llvm::DenseMap<uint32_t, SymRef> Widened{0};
  llvm::DenseMap<uint32_t, Slice> Views{0};
  unsigned Products = 0;
  bool Split = false, Coupled = false;

  // Each misplaced term T contributes 2^d*T to the aligned sum and
  // (1-2^d)*T at its original precision. Keep the sparse expansion of
  // a single unscaled product when it can absorb a coefficient later.
  struct Part {
    Weight *Target;
    unsigned Shift;
    bool Negative;
  };
  struct Correction {
    SymRef Term;
    unsigned Gap;
    unsigned Right = 0, Zeros = 0;
    size_t Begin = 0, End = 0;
  };
  llvm::SmallVector<Correction, 2> Corrections;
  llvm::SmallVector<Part, 4> Parts;
  bool Track = false; // Record a single product, not a sum inside a wrap.

  bool align(SymRef Term, unsigned Distance) {
    if (Bytes < sizeof(Correction))
      return false;
    Bytes -= sizeof(Correction);
    Corrections.push_back({Term, Distance});
    return true;
  }

  // Share a repeated factor without distributing additions inside
  // a digit. Each descent removes all common copies of one factor.
  // Wrapped products can also have a common outer coefficient.
  SymRef factor(SymRef E, unsigned Depth = 0, bool IncludeScales = false) {
    if (Ctx.op(E) != SymOp::Add || Depth == limits::kMaxSliceProductFactors ||
        Ctx.numOperands(E) > limits::kStructuralFactorMaxTerms)
      return E;
    const auto Terms = Ctx.operands(E);
    using Run = std::pair<SymRef, unsigned>;
    llvm::SmallVector<Run, limits::kStructuralFactorMaxEdges> Keys;
    unsigned ProductCount = 0;
    for (auto T : Terms) {
      if (Ctx.op(T) != SymOp::Mul)
        continue;
      ++ProductCount;
      auto Factors = Ctx.operands(T);
      if (Factors.size() > 1 + limits::kMaxSliceProductFactors ||
          Keys.size() + Factors.size() > limits::kStructuralFactorMaxEdges)
        return E;
      if (!IncludeScales && Ctx.isConst(Factors.front()))
        Factors = Factors.drop_front();
      // Nonconstant factors are sorted. The optional coefficient occurs once.
      while (!Factors.empty()) {
        auto V = Factors.front();
        unsigned Copies =
            Factors.take_while([V](SymRef X) { return X == V; }).size();
        Keys.emplace_back(V, Copies);
        Factors = Factors.drop_front(Copies);
      }
    }
    if (ProductCount < 2)
      return E;
    const size_t Edges = Keys.size() + Terms.size();
    const size_t Storage =
        Keys.size() * sizeof(Run) + 2 * Edges * sizeof(SymRef);
    if (!Budget.canConsume(kFactorPasses * Edges) || Bytes < Storage)
      return E;
    Budget.consume(kFactorPasses * Edges);
    Bytes -= Storage;
    // Equal factors sort by their run length. The first run gives the
    // largest exponent that can be taken from every selected product.
    llvm::sort(Keys);
    llvm::SmallVector<Run, 1 + limits::kMaxSliceProductFactors> Divisor;
    SymRef Best;
    size_t Max = 1;
    unsigned Common = 1;
    for (size_t I = 0, J; I < Keys.size(); I = J) {
      auto [V, Copies] = Keys[I];
      J = I + 1;
      while (J < Keys.size() && Keys[J].first == V)
        ++J;
      if (J - I == ProductCount)
        Divisor.emplace_back(V, Copies);
      if (J - I > Max || (J - I == Max && Best &&
                          readingCost(Ctx, V) > readingCost(Ctx, Best))) {
        Max = J - I;
        Best = V;
        Common = Copies;
      }
    }
    if (!Best)
      return E;
    // When every product shares more than one factor, remove the
    // full common divisor in this pass instead of revisiting the sum.
    if (Divisor.empty())
      Divisor.emplace_back(Best, Common);
    llvm::SmallVector<SymRef, 8> Rest, Quotients;
    for (auto T : llvm::to_vector(Terms)) {
      auto F =
          Ctx.op(T) == SymOp::Mul ? Ctx.operands(T) : llvm::ArrayRef<SymRef>();
      if (!llvm::is_contained(F, Best)) {
        Rest.push_back(T);
        continue;
      }
      auto Q = llvm::to_vector(F);
      for (auto [V, N] : Divisor) {
        auto It = llvm::find(Q, V);
        Q.erase(It, It + N);
      }
      Quotients.push_back(Q.empty() ? Ctx.mkOne(Ctx.width(E)) : Ctx.mkMul(Q));
    }
    if (Rest.size() > 1) {
      auto Other = factor(Ctx.mkAdd(Rest), Depth + 1, IncludeScales);
      Rest.assign(1, Other);
    }
    llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Factors;
    for (auto [V, N] : Divisor)
      Factors.append(N, V);
    Factors.push_back(factor(Ctx.mkAdd(Quotients), Depth + 1));
    Rest.push_back(Ctx.mkMul(Factors));
    auto R = Ctx.mkAdd(Rest);
    return readingScore(Ctx, R) < readingScore(Ctx, E) ? R : E;
  }

  // Read a shifted window from the original source, but never cross
  // the boundary into padding or replicated sign bits. An inner power
  // of two is removable only if the window also misses its low zeros.
  SymRef projectDigit(SymRef E) {
    if (Ctx.op(E) != SymOp::Extract)
      return E;
    const auto S = Ctx.operand(E, 0);
    if ((Ctx.op(S) != SymOp::LShr && Ctx.op(S) != SymOp::AShr) ||
        !Ctx.isConst(Ctx.operand(S, 1)))
      return E;
    const unsigned W = Ctx.width(S), Len = Ctx.width(E);
    const unsigned N = Ctx.constWords(Ctx.operand(S, 1)).front();
    unsigned Low = Ctx.node(E).Aux;
    if (N > W - Low - Len)
      return E;
    Low += N;
    auto Word = Ctx.operand(S, 0);
    if (Ctx.op(Word) == SymOp::Mul && Ctx.numOperands(Word) == 2 &&
        Ctx.isConst(Ctx.operand(Word, 0))) {
      auto Units = llvm::APInt::getNumWords(W);
      if (!Budget.canConsume(Units))
        return E;
      Budget.consume(Units);
      const auto K = Ctx.constValue(Ctx.operand(Word, 0));
      if (K.isPowerOf2() && K.countr_zero() <= Low) {
        Low -= K.countr_zero();
        Word = Ctx.operand(Word, 1);
      }
    }
    return Ctx.mkExtract(Word, Low, Len);
  }

  SymRef projectWrapped(SymRef Ext) {
    if (Ctx.op(Ext) != SymOp::SExt && Ctx.op(Ext) != SymOp::ZExt)
      return Ext;
    auto Body = Ctx.operand(Ext, 0);
    const unsigned N = Ctx.numOperands(Body);
    if (Ctx.op(Body) != SymOp::Mul || N > limits::kMaxSliceProductFactors ||
        !Budget.canConsume(N) || Bytes < N * sizeof(SymRef))
      return Ext;
    llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Values;
    for (unsigned I = 0; I < N; ++I) {
      auto F = Ctx.operand(Body, I);
      auto D = projectDigit(F);
      if (D == F)
        continue;
      if (Values.empty()) {
        if (!Budget.canConsume(N))
          return Ext;
        Budget.consume(N);
        Bytes -= N * sizeof(SymRef);
        auto Ops = Ctx.operands(Body);
        Values.assign(Ops.begin(), Ops.end());
      }
      Values[I] = D;
    }
    if (Values.empty())
      return Ext;
    // Only an odd companion A can contribute to the top column of
    // A*(A^B). In that column the XOR therefore reads as ~B.
    const size_t Cost = llvm::APInt::getNumWords(Ctx.width(Body)) + N * N;
    if (Ctx.isConst(Values.front()) && N > 2 && Budget.canConsume(Cost)) {
      Budget.consume(Cost);
      if (Ctx.constValue(Values.front()).isSignMask()) {
        auto Rest = llvm::MutableArrayRef(Values).drop_front();
        for (auto &X : Rest) {
          if (Ctx.op(X) != SymOp::Xor || Ctx.numOperands(X) != 2)
            continue;
          auto A = Ctx.operand(X, 0), B = Ctx.operand(X, 1);
          if (llvm::is_contained(Rest, A))
            X = Ctx.mkNot(B);
          else if (llvm::is_contained(Rest, B))
            X = Ctx.mkNot(A);
        }
      }
    }
    return Ctx.rebuild(Ext, {Ctx.mkMul(Values)});
  }

  // Keep the wrap, even when its product cannot be aligned. Read the
  // independent digits once rather than opening all their descendants.
  SymRef projectTerms(SymRef E, llvm::SmallVectorImpl<SymRef> &Terms) {
    bool Changed = false;
    for (auto &T : Terms) {
      const bool Scaled = scaledAtom(Ctx, T);
      auto V = Scaled ? Ctx.operand(T, 1) : T;
      const auto Projected = projectWrapped(V);
      if (Projected != V) {
        T = Scaled ? Ctx.mkMul(Ctx.operand(T, 0), Projected) : Projected;
        Changed = true;
      }
    }
    return Changed ? factor(Ctx.mkAdd(Terms), 0, true) : E;
  }

  // In the two low bits X*X equals the low bit of X. This also
  // covers the one-bit projection, where the extra mask is redundant.
  SymRef reducePowers(SymRef T, unsigned Live) {
    const auto Args = Ctx.operands(T);
    if (std::adjacent_find(Args.begin(), Args.end()) == Args.end())
      return T;
    // Interning a digit can move the context's operand storage.
    auto Ops = llvm::to_vector(Args);
    llvm::SmallVector<SymRef, 8> F;
    for (auto R = llvm::ArrayRef(Ops); !R.empty();) {
      auto V = R.front();
      auto Copies = R.take_while([V](SymRef X) { return V == X; }).size();
      R = R.drop_front(Copies);
      if (Live == 1 || Copies == 1) {
        F.push_back(V);
        continue;
      }
      if (Copies & 1)
        F.push_back(V);
      F.push_back(Ctx.mkZExt(Ctx.mkExtract(V, 0, 1), Ctx.width(T)));
    }
    auto M = Ctx.mkMul(F);
    return readingScore(Ctx, M) < readingScore(Ctx, T) ? M : T;
  }

  // A scaled power may expose just one or two low bits. Reject
  // ordinary coefficients by looking at the first limb alone.
  SymRef factorOriginal(llvm::SmallVectorImpl<SymRef> &Terms) {
    for (auto &T : Terms) {
      if (Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) < 3 ||
          Ctx.numOperands(T) > 1 + limits::kMaxSliceProductFactors)
        continue;
      const auto Scale = Ctx.operand(T, 0);
      if (!Ctx.isConst(Scale))
        continue;
      const unsigned LowZeros = std::countr_zero(Ctx.constWords(Scale).front());
      if (LowZeros < 64 && LowZeros + 2 < Width)
        continue;
      if (Budget.canConsume(Words + Ctx.numOperands(T))) {
        Budget.consume(Words + Ctx.numOperands(T));
        auto Live = Width - Ctx.constValue(Scale).countr_zero();
        if (Live <= 2)
          T = reducePowers(T, Live);
      }
    }
    return factor(Ctx.mkAdd(Terms));
  }

  // The residual still observes the original wrap. Read a contiguous
  // digit directly when the shift contributes neither padding nor
  // sign fill, without revisiting the surrounding product solver.
  SymRef compactProduct(SymRef Term) {
    llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Values;
    const auto N = Ctx.numOperands(Term);
    for (unsigned I = 0; I < N; ++I) {
      const auto V = Ctx.operand(Term, I);
      const auto Op = Ctx.op(V);
      if (Op != SymOp::Extract && Op != SymOp::AShr && Op != SymOp::LShr)
        continue;
      const auto F = Views.lookup(V.index());
      if (!F.Word ||
          (!Ctx.isVar(F.Word) && !(Coupled && simpleWord(Ctx, F.Word))) ||
          F.Signed || !F.Right || F.Begin != F.Right ||
          Ctx.operand(V, 0) == F.Word)
        continue;
      if (Values.empty()) {
        if (!Budget.consume(N))
          return {};
        auto Ops = Ctx.operands(Term);
        Values.assign(Ops.begin(), Ops.end());
      }
      auto Part = Ctx.mkExtract(F.Word, F.Begin, F.End - F.Begin);
      Values[I] = Ctx.mkZExtOrTrunc(Part, Ctx.width(V));
    }
    auto Out = Values.empty() ? Term : Ctx.mkMul(Values);
    return Ctx.width(Out) <= 2 && Ctx.op(Out) == SymOp::Mul
               ? reducePowers(Out, Ctx.width(Out))
               : Out;
  }

  // The expansion describes the product before its outer coefficient.
  // If rebuilding a window exposed a new literal, the transfer must use
  // the original spelling rather than divide by that extra factor.
  SymRef outerScale(SymRef T) const {
    if (Ctx.op(T) == SymOp::Mul && Ctx.isConst(Ctx.operand(T, 0)))
      return Ctx.operand(T, 0);
    return {};
  }

  SymRef compact(SymRef Term) {
    const bool Bare =
        Ctx.op(Term) == SymOp::ZExt || Ctx.op(Term) == SymOp::SExt;
    if (!Bare && !scaledAtom(Ctx, Term))
      return compactProduct(Term);
    auto Ext = Bare ? Term : Ctx.operand(Term, 1);
    if (Ctx.op(Ext) != SymOp::ZExt && Ctx.op(Ext) != SymOp::SExt)
      return Term;
    auto Body = Ctx.operand(Ext, 0);
    SymRef Result;
    if (Ctx.op(Body) == SymOp::Mul)
      Result = compactProduct(Body);
    else {
      auto Terms = llvm::to_vector(Ctx.operands(Body));
      for (auto &T : Terms) {
        T = compactProduct(T);
        if (!T)
          return {};
      }
      Result = factor(Ctx.mkAdd(Terms));
    }
    if (!Result)
      return {};
    if (Result == Body)
      return Term;
    auto R = Ctx.rebuild(Ext, {Result});
    return Bare ? R : Ctx.mkMul(Ctx.operand(Term, 0), R);
  }

  // Like terms may have been collected *before* alignment. Move an
  // outstanding leading coefficient D back onto its original digit
  // product P by subtracting D times the complete expansion of 2^r*P.
  // Secondary terms (including sign fill) must move with it.
  SymRef residual(Correction C, bool Merge) {
    auto T = C.Term;
    if (!Budget.consume(Words + Ctx.numOperands(T)))
      return {};
    auto Delta =
        llvm::APInt(Width, 1) - llvm::APInt::getOneBitSet(Width, C.Gap);
    if (!Merge || C.Begin == C.End || Parts[C.Begin].Target->Units.isZero())
      return Ctx.mkMul(Ctx.mkConst(Delta), T);
    if (!Budget.consume(Words * (3 + C.End - C.Begin)))
      return {};
    const auto D = Parts[C.Begin].Target->value(Width);
    for (auto [A, Shift, Negative] :
         llvm::ArrayRef(Parts).slice(C.Begin, C.End - C.Begin))
      if (!A->accumulate(D, Shift, !Negative, Width, Budget))
        return {};
    // A bare wrap is itself the entire unscaled product.
    if (Ctx.op(T) != SymOp::Mul)
      return Ctx.mkMul(Ctx.mkConst(Delta + D.shl(C.Right)), T);
    auto Args = Ctx.operands(T);
    if (Ctx.isConst(Args.front())) {
      auto K = Ctx.constValue(Args.front());
      Delta = K - K.shl(C.Gap);
      Args = Args.drop_front();
    }
    Delta += D.shl(C.Right);
    auto Values = llvm::to_vector(Args);
    Values.push_back(Ctx.mkConst(Delta));
    return Ctx.mkMul(Values);
  }

  bool expand(llvm::ArrayRef<Slice> Fields, const llvm::APInt &Scale,
              unsigned Power, unsigned Zeros, bool Negative) {
    if (Zeros >= Width)
      return true;
    if (!Budget.consume())
      return false;
    if (Fields.empty()) {
      if (!Budget.consume(Key.size() + Scale.getNumWords()))
        return false;
      Product Sorted = Key;
      llvm::sort(Sorted);
      auto It = Coefficients.lower_bound(Sorted);
      if (It == Coefficients.end() || It->first != Sorted) {
        const size_t Cost = sizeof(decltype(Coefficients)::value_type) +
                            4 * sizeof(void *) + Key.size() * sizeof(Suffix) +
                            Words * sizeof(uint64_t);
        if (Cost > Bytes)
          return false;
        Bytes -= Cost;
        It = Coefficients.emplace_hint(It, std::move(Sorted),
                                       Weight{llvm::APInt(1, 0), 0});
      }
      if (Track) {
        if (Bytes < sizeof(Part))
          return false;
        Bytes -= sizeof(Part);
        Parts.push_back({&It->second, Power, Negative});
      }
      return It->second.accumulate(Scale, Power, Negative, Width, Budget);
    }
    const auto &F = Fields.front();
    auto Rest = Fields.drop_front();
    Key.emplace_back(F.Word, F.Begin);
    if (!expand(Rest, Scale, Power, Zeros, Negative))
      return false;
    const unsigned Size = F.End - F.Begin;
    if (Size < Width - Zeros) {
      // Signed [i,j) is H(i) + H(j) - 2 H(j-1). The last two
      // contributions both have j guaranteed zero low bits.
      if (F.End < Ctx.width(F.Word)) {
        Key.back().second = F.End;
        if (!expand(Rest, Scale, Power, Zeros + Size,
                    F.Signed ? Negative : !Negative))
          return false;
      }
      if (F.Signed) {
        Key.back().second = F.End - 1;
        if (!expand(Rest, Scale, Power + 1, Zeros + Size, !Negative))
          return false;
      }
    }
    Key.pop_back();
    return true;
  }

  bool add(SymRef Term, unsigned Outer = 0,
           const llvm::APInt *Multiplier = nullptr, bool SingleCell = false) {
    // A shift of an already truncated product can leave a redundant
    // high mask around the entire term.
    if (Ctx.op(Term) == SymOp::And) {
      auto Product = Ctx.operand(Term, 1);
      if (!Budget.consume(2 * Words) ||
          Ctx.constValue(Ctx.operand(Term, 0)).countl_one() <
              Width - Ctx.constValue(Ctx.operand(Product, 0)).countr_zero())
        return false;
      Term = Product;
    }
    // A bare extension is a singleton group with unit outer weight.
    auto Factors = Ctx.op(Term) == SymOp::Mul ? Ctx.operands(Term)
                                              : llvm::ArrayRef<SymRef>(Term);
    llvm::APInt Scale(std::min(Width, 64u), 1);
    if (Ctx.isConst(Factors.front())) {
      if (!Budget.consume(Words))
        return false;
      Scale = Ctx.constValue(Factors.front());
      Factors = Factors.drop_front();
    }
    if (!Outer && Factors.size() == 1) {
      unsigned Shift = Scale.countr_zero();
      if (!Shift && Ctx.op(Factors.front()) != SymOp::SExt &&
          Ctx.op(Factors.front()) != SymOp::ZExt)
        return false;
      // A scaled group can also carry an odd multiplier. Separate it
      // from the shift, which alone determines the observed precision.
      Scale.ashrInPlace(Shift);
      const auto *Odd = Scale.isOne() ? nullptr : &Scale;
      auto Body = Factors.front();
      unsigned Precision = Width;
      if (Ctx.op(Body) == SymOp::ZExt || Ctx.op(Body) == SymOp::SExt) {
        Body = Ctx.operand(Body, 0);
        Precision = Ctx.width(Body);
      } else if (Ctx.op(Body) == SymOp::And) {
        if (!Budget.consume(Words))
          return false;
        Precision = Ctx.constValue(Ctx.operand(Body, 0)).countr_one();
        Body = Ctx.operand(Body, 1);
      }
      // Never lift a narrow wrap through a live carry. Raise the shift
      // only on the aligned part; keep the actual wrap in the residual.
      if (Precision < Width - Shift) {
        if (!Precision || !align(Term, Width - Shift - Precision))
          return false;
        SingleCell =
            Ctx.op(Body) == SymOp::Mul && !Ctx.isConst(Ctx.operand(Body, 0));
        Shift = Width - Precision;
      }
      if (Ctx.op(Body) == SymOp::Mul)
        return add(Body, Shift, Odd, SingleCell);
      if (Ctx.op(Body) != SymOp::Add)
        return false;
      const auto Children = Ctx.operands(Body);
      if (Children.size() > limits::kMaxPolynomialCofactorTerms)
        return false;
      for (auto Child : llvm::to_vector(Children))
        if (Ctx.op(Child) != SymOp::Mul || !add(Child, Shift, Odd))
          return false;
      return true;
    }
    if (Factors.size() < 2 ||
        Factors.size() > limits::kMaxSliceProductFactors ||
        ++Products > limits::kMaxPolynomialCofactorTerms ||
        !Budget.consume(Factors.size() + 1))
      return false;
    if (Multiplier) {
      if (Scale.isOne()) {
        if (!Budget.consume(Words))
          return false;
        Scale = *Multiplier;
      } else {
        if (!Budget.consume(Words * Words))
          return false;
        Scale = Scale.sextOrTrunc(Width) * *Multiplier;
      }
    }
    const unsigned Trailing = Scale.countr_zero();
    if (Trailing >= Width - Outer)
      return true;
    unsigned Zeros = Trailing + Outer;
    llvm::SmallVector<Slice, limits::kMaxSliceProductFactors> Fields;
    unsigned Right = 0;
    for (auto V : Factors) {
      auto F = Views.lookup(V.index());
      if (!F.Word) {
        constexpr size_t EntryBytes = 2 * (sizeof(uint32_t) + sizeof(Slice));
        if (Bytes < EntryBytes)
          return false;
        Bytes -= EntryBytes;
        F = readSlice(Ctx, V, Budget);
        if (!F.Word)
          return false;
        Views.try_emplace(V.index(), F);
      }
      if (F.Right >= Width - Right)
        return false;
      Right += F.Right;
      Split |= F.Begin != 0;
      Fields.push_back(F);
    }
    if (Right > Zeros) {
      if (Outer ||
          llvm::any_of(
              Fields,
              [&](const Slice &F) { return Ctx.op(F.Word) == SymOp::Mul; }) ||
          !align(Term, Right - Zeros))
        return false;
      SingleCell = true;
      Zeros = Right;
    }
    // Divide once, not once per occurrence of a shared field. The quotient
    // only matters modulo 2^(Width-Right), even for negative coefficients.
    Scale.ashrInPlace(Trailing);
    if (Width > 64 && Scale.isSignedIntN(64))
      Scale = Scale.sextOrTrunc(64);
    Zeros -= Right;
    const unsigned Power = Zeros;
    for (auto &F : Fields) {
      if (F.Begin >= Width - Zeros)
        return true;
      Zeros += F.Begin;
    }
    // Extracting the low bits of a sum, product or bitwise operation
    // can distribute the truncation among its inputs. Restore one common
    // coordinate; keep the interval itself at the original precision.
    for (auto &F : Fields) {
      const auto Op = Ctx.op(F.Word);
      if (Ctx.width(F.Word) < Width &&
          (Op == SymOp::Add || Op == SymOp::Mul || isBitwise(Op))) {
        F.Word = widenCoordinate(Ctx, F.Word, Width, Widened, Budget, Bytes);
        if (!F.Word)
          return false;
      }
    }
    // No inner coefficient or spare power may be hidden in the
    // transfer matrix. In this case its first column has unit weight.
    Track = SingleCell && !Power;
    const auto Start = Parts.size();
    if (!expand(Fields, Scale, Power, Zeros, false))
      return false;
    if (Track) {
      auto &C = Corrections.back();
      C.Right = Right;
      C.Zeros = Zeros;
      C.Begin = Start;
      C.End = Parts.size();
    }
    return true;
  }
};

// A clipped column has a high digit spanning the remaining precision.
// For isolated binary products leave more complex operands to the normal
// walk; a coupled product can include other word-sized coordinates.
bool hasHighDigit(const SymContext &Ctx, SymRef Body, unsigned Width,
                  bool RequireExtracts) {
  if (Ctx.op(Body) != SymOp::Mul ||
      Ctx.numOperands(Body) > limits::kMaxSliceProductFactors ||
      Ctx.isConst(Ctx.operand(Body, 0)))
    return false;
  const auto Start = Width - Ctx.width(Body);
  bool High = false;
  for (auto D : Ctx.operands(Body)) {
    if (Ctx.op(D) != SymOp::Extract) {
      if (RequireExtracts)
        return false;
      continue;
    }
    auto R = Ctx.operand(D, 0);
    unsigned Offset = Ctx.node(D).Aux;
    if (Ctx.op(R) == SymOp::AShr || Ctx.op(R) == SymOp::LShr) {
      if (!Ctx.isConst(Ctx.operand(R, 1))) {
        if (RequireExtracts)
          return false;
        continue;
      }
      Offset += Ctx.constWords(Ctx.operand(R, 1)).front();
    }
    High |= Offset == Start;
  }
  return High;
}

bool mayHaveSlices(const SymContext &Ctx, SymRef Term) {
  if (Ctx.op(Term) == SymOp::And && Ctx.numOperands(Term) == 2 &&
      Ctx.isConst(Ctx.operand(Term, 0))) {
    Term = Ctx.operand(Term, 1);
    if (Ctx.op(Term) != SymOp::Mul || !Ctx.isConst(Ctx.operand(Term, 0)))
      return false;
  }
  if (Ctx.op(Term) != SymOp::Mul)
    return false;
  auto Ops = Ctx.operands(Term);
  if (Ctx.isConst(Ops.front()))
    Ops = Ops.drop_front();
  if (Ops.size() == 1) {
    const auto Low = Ctx.constWords(Ctx.operand(Term, 0)).front();
    if (Low & 1)
      return false;
    auto Body = Ops.front();
    // A short grouped sum can still contribute with a correction.
    const unsigned Live = Low ? Ctx.width(Term) - std::countr_zero(Low) : 0;
    if (Ctx.op(Body) == SymOp::ZExt || Ctx.op(Body) == SymOp::SExt) {
      Body = Ctx.operand(Body, 0);
      if (Ctx.width(Body) < Live && Ctx.op(Body) != SymOp::Add)
        return hasHighDigit(Ctx, Body, Ctx.width(Term), true);
    } else if (Ctx.op(Body) == SymOp::And && Ctx.numOperands(Body) == 2 &&
               Ctx.isConst(Ctx.operand(Body, 0))) {
      const auto Mask = Ctx.constWords(Ctx.operand(Body, 0)).front();
      Body = Ctx.operand(Body, 1);
      if (static_cast<unsigned>(std::countr_one(Mask)) < std::min(64u, Live) &&
          Ctx.op(Body) != SymOp::Add)
        return false;
    } else if (Low && !std::has_single_bit(Low))
      return false;
    if (Ctx.op(Body) == SymOp::Add)
      Body = Ctx.operand(Body, 0);
    return Ctx.op(Body) == SymOp::Mul &&
           (Ctx.numOperands(Body) > 2 || !Ctx.isConst(Ctx.operand(Body, 0)));
  }
  return Ops.size() <= limits::kMaxSliceProductFactors &&
         llvm::any_of(Ops, [&](SymRef V) {
           const auto Op = Ctx.op(V);
           if (Op == SymOp::LShr || Op == SymOp::AShr)
             return Ctx.isConst(Ctx.operand(V, 1));
           return (Op == SymOp::And && Ctx.isConst(Ctx.operand(V, 0))) ||
                  Op == SymOp::ZExt || Op == SymOp::SExt ||
                  Op == SymOp::Extract;
         });
}
// An outer scale makes a low extract and its extension redundant if
// every discarded bit is shifted out. Reuse the original coefficient
// and the other factors directly; no polynomial is needed for one term.
SymRef stripProductExtensions(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                              size_t Bytes) {
  auto Ops = Ctx.operands(Root);
  if (Ops.size() > 1 + limits::kMaxSliceProductFactors ||
      Ops.size() * sizeof(SymRef) > Bytes)
    return Root;
  const auto Width = Ctx.width(Root);
  llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Args;
  const auto Limb = Ctx.constWords(Ops.front()).front();
  if (Limb & 1)
    return Root;
  unsigned Live = Limb ? Width - std::countr_zero(Limb) : 0;
  for (unsigned I = 1; I < Ops.size(); ++I) {
    auto V = Ops[I];
    if (Ctx.op(V) != SymOp::SExt && Ctx.op(V) != SymOp::ZExt)
      continue;
    auto Low = Ctx.operand(V, 0);
    if (Ctx.op(Low) != SymOp::Extract || Ctx.node(Low).Aux)
      continue;
    auto Word = Ctx.operand(Low, 0);
    if (Ctx.width(Word) != Width)
      continue;
    if (!Live) {
      if (!Budget.consume(llvm::APInt::getNumWords(Width)))
        return Root;
      Live = Width - Ctx.constValue(Ops.front()).countr_zero();
    }
    if (Ctx.width(Low) < Live)
      continue;
    if (Args.empty()) {
      if (!Budget.consume(Ops.size()))
        return Root;
      Args.assign(Ops.begin(), Ops.end());
    }
    Args[I] = Word;
  }
  return Args.empty() ? Root : Ctx.mkMul(Args);
}

bool directProduct(const SymContext &Ctx, SymRef R, bool Digits = false) {
  auto Simple = [&](SymRef V) { return Ctx.isConst(V) || Ctx.isVar(V); };
  auto Word = [&](SymRef V) {
    if (Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt) {
      auto Low = Ctx.operand(V, 0);
      auto Digit = [&](SymRef F) {
        if (Digits && Ctx.op(F) == SymOp::ZExt)
          F = Ctx.operand(F, 0);
        return Ctx.op(F) == SymOp::Extract && Simple(Ctx.operand(F, 0));
      };
      auto Product = [&](SymRef M) {
        return Ctx.op(M) == SymOp::Mul &&
               Ctx.numOperands(M) <= limits::kMaxSliceProductFactors &&
               llvm::all_of(Ctx.operands(M), Digit);
      };
      return Product(Low) ||
             (Digits &&
              (Digit(Low) ||
               (Ctx.op(Low) == SymOp::Add &&
                Ctx.numOperands(Low) <= limits::kMaxPolynomialCofactorTerms &&
                llvm::all_of(Ctx.operands(Low), Product))));
    }
    return Simple(V) || simpleWord(Ctx, V);
  };
  return Ctx.op(R) == SymOp::Mul
             ? Ctx.numOperands(R) <= 1 + limits::kMaxSliceProductFactors &&
                   llvm::all_of(Ctx.operands(R), Word)
             : Word(R);
}

// An interior signed digit exposing several sign bits needs an extra
// suffix and a correction column. Check only when close to the limit.
bool hasLiveSignFill(const SymContext &Ctx, llvm::ArrayRef<SymRef> Terms,
                     unsigned Width) {
  for (auto T : Terms) {
    if (Ctx.op(T) != SymOp::Mul ||
        Ctx.numOperands(T) > limits::kMaxSliceProductFactors + 1)
      continue;
    auto Ops = Ctx.operands(T);
    unsigned Zeros = 0;
    if (Ctx.isConst(Ops.front()))
      Zeros = std::countr_zero(Ctx.constWords(Ops.front()).front());
    for (auto V : Ops) {
      if (Ctx.op(V) != SymOp::SExt)
        continue;
      auto F = Ctx.operand(V, 0);
      if (Ctx.op(F) == SymOp::Extract &&
          Ctx.node(F).Aux + Ctx.width(F) < Width &&
          Ctx.width(F) + Zeros + 1 < Width)
        return true;
    }
  }
  return false;
}

// Under pressure, preserve independent coordinates verbatim rather than
// opening their descendants during the search for a common product.
bool hasOpaqueCoordinate(const SymContext &Ctx, SymRef T) {
  if (Ctx.op(T) != SymOp::Mul ||
      Ctx.numOperands(T) > 1 + limits::kMaxSliceProductFactors)
    return false;
  return llvm::any_of(Ctx.operands(T), [&](SymRef V) {
    if (Ctx.op(V) == SymOp::LShr || Ctx.op(V) == SymOp::AShr)
      return !Ctx.isConst(Ctx.operand(V, 1));
    return (Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt) &&
           isBitwise(Ctx.op(Ctx.operand(V, 0)));
  });
}
} // namespace

SymRef foldProductSlices(SymContext &Ctx, SymRef Root, const MBAOptions &Opts,
                         WorkBudget &Budget, bool &Complete) {
  if (Ctx.op(Root) == SymOp::Mul) {
    auto Candidate =
        stripProductExtensions(Ctx, Root, Budget, Opts.MaxTableBytes);
    if (Candidate == Root ||
        readingScore(Ctx, Candidate) >= readingScore(Ctx, Root))
      return Root;
    Complete = !Budget.unlimited() && directProduct(Ctx, Candidate);
    return Candidate;
  }
  const auto Terms = Ctx.operands(Root);
  if (Terms.size() > limits::kMaxPolynomialCofactorTerms)
    return Root;
  // One masked residue mixed into unrelated arithmetic cannot telescope.
  std::bitset<limits::kMaxPolynomialCofactorTerms> Partial;
  SymRef SharedScale;
  bool ProjectOnly = false, HasIsolated = false;
  bool Wrapped = false, Coupled = false;
  for (auto [I, T] : llvm::enumerate(Terms)) {
    const bool Scaled = scaledAtom(Ctx, T);
    auto V = Scaled ? Ctx.operand(T, 1) : T;
    const bool IsWrap =
        (Ctx.op(V) == SymOp::SExt || Ctx.op(V) == SymOp::ZExt) &&
        Ctx.op(Ctx.operand(V, 0)) == SymOp::Mul;
    if (mayHaveSlices(Ctx, T)) {
      Partial.set(I);
      Wrapped |= IsWrap;
      continue;
    }
    if (!IsWrap)
      continue;
    // A higher-degree wrapped column can join the other products
    // without an outer shift. The correction preserves the full wrap.
    auto Body = Ctx.operand(V, 0);
    if (Ctx.numOperands(Body) >= 3 &&
        hasHighDigit(Ctx, Body, Ctx.width(V), false)) {
      Partial.set(I);
      Wrapped = true;
      Coupled = true;
      continue;
    }
    // Products with unrelated scales can be projected independently,
    // but cannot share a coefficient across the sum.
    HasIsolated = true;
    if (!Scaled) {
      ProjectOnly = true;
      continue;
    }
    auto Scale = Ctx.operand(T, 0);
    const auto Limb = Ctx.constWords(Scale).front();
    if (Limb && !std::has_single_bit(Limb)) {
      if (SharedScale && SharedScale != Scale)
        ProjectOnly = true;
      SharedScale = Scale;
    }
  }
  if (SharedScale &&
      (Partial.count() < 2 || !llvm::all_of(Terms, [&](SymRef T) {
         return Ctx.op(T) == SymOp::Mul && Ctx.operand(T, 0) == SharedScale;
       })))
    ProjectOnly = true;
  if ((!ProjectOnly && Partial.count() < 2) ||
      (ProjectOnly && Budget.unlimited()))
    return Root;
  const auto MaxBytes = Opts.MaxTableBytes;
  const size_t Storage = 2 * Terms.size() * sizeof(SymRef);
  if (MaxBytes < Storage)
    return Root;
  const unsigned Width = Ctx.width(Root);
  const auto Words = llvm::APInt::getNumWords(Width);
  SliceSum Sum{Ctx, Budget, MaxBytes - Storage, Width, Words, {}, {}};
  Sum.Coupled = Coupled;
  llvm::SmallVector<SymRef, 8> Result;
  auto Originals = llvm::to_vector(Terms);
  const auto Cost = readingCost(Ctx, Root);
  // A structural pass visits at most one edge per occurrence. A full
  // solve may revisit the sum for each term, up to the edge limit.
  auto CanRevisit = [&] {
    return Budget.available() / kFactorPasses + Originals.size() >= Cost;
  };
  auto CanSolve = [&] {
    const size_t Edges = Budget.available() / kFactorPasses;
    return Edges >= limits::kStructuralFactorMaxEdges ||
           Edges / Originals.size() >= Cost;
  };
  // A wrapped column only needs its aligned contribution and its
  // residual. Keep it intact rather than charging for a third walk.
  auto CanExpand = [&] {
    if (Wrapped)
      return Budget.available() / 2 >= Cost;
    if (Budget.available() / kFactorPasses >= Cost)
      return true;
    return CanRevisit() && !hasLiveSignFill(Ctx, Originals, Width);
  };
  auto Better = [&](SymRef F, SymRef V) {
    return readingScore(Ctx, F) < readingScore(Ctx, V);
  };
  auto Finish = [&](SymRef Candidate) {
    if (!Better(Candidate, Root))
      return Root;
    Complete = true;
    return Candidate;
  };
  const bool Local = !CanSolve();
  if (ProjectOnly || (HasIsolated && Local) || !CanExpand())
    return Finish(Wrapped || HasIsolated ? Sum.projectTerms(Root, Originals)
                                         : Sum.factorOriginal(Originals));
  bool Tightened = false;
  for (auto [I, T] : llvm::enumerate(Originals)) {
    if (!Partial[I] || (Local && hasOpaqueCoordinate(Ctx, T))) {
      Result.push_back(T);
      continue;
    }
    const auto Count = Sum.Corrections.size();
    if (!Sum.add(T))
      return !CanSolve() ? Finish(Sum.factorOriginal(Originals)) : Root;
    if (Sum.Corrections.size() != Count) {
      auto &Fix = Sum.Corrections.back();
      auto Compact = Sum.compact(Fix.Term);
      if (!Compact)
        return Root;
      if (Compact != Fix.Term) {
        if (Fix.Begin == Fix.End ||
            Sum.outerScale(Fix.Term) == Sum.outerScale(Compact))
          Fix.Term = Compact;
        T = Compact;
        Tightened = true;
      }
    }
  }
  if (!Sum.Split)
    return Root;
  const bool HasCorrections = !Sum.Corrections.empty();
  const bool Several = Sum.Corrections.size() > 1;
  const bool Direct =
      HasCorrections && !Budget.unlimited() &&
      llvm::all_of(Result, [&](SymRef V) { return directProduct(Ctx, V); }) &&
      llvm::all_of(Sum.Views, [&](const auto &Entry) {
        auto W = Entry.second.Word;
        if (auto Wide = Sum.Widened.lookup(W.index()))
          W = Wide;
        return Ctx.op(W) != SymOp::Mul && directProduct(Ctx, W);
      });
  // Transfer low columns first: a secondary term can affect the
  // leading coefficient of a later, higher digit.
  if (Several) {
    if (!Budget.consume(Sum.Corrections.size()))
      return Root;
    llvm::sort(Sum.Corrections,
               [](const auto &A, const auto &B) { return A.Zeros < B.Zeros; });
    for (auto C : Sum.Corrections) {
      auto R = Sum.residual(C, true);
      if (!R)
        return Root;
      Result.push_back(R);
    }
  }
  // A suffix brings known zeroes to the product. Ignore coefficients
  // that vanish modulo its remaining precision. A genuine imbalance
  // survives as a masked correction, never as a guessed cancellation.
  unsigned Kept = 0;
  for (auto &[Key, Scale] : Sum.Coefficients) {
    if (!Budget.consume(Scale.Units.getNumWords() + Key.size()))
      return Root;
    if (Scale.Units.isZero())
      continue;
    unsigned Live = Width;
    for (const auto &F : Key)
      Live -= F.second;
    if (Scale.Shift + Scale.Units.countr_zero() >= Live)
      Scale.Units.clearAllBits();
    else if (++Kept > Sum.Products)
      return Direct || (!Budget.unlimited() && !HasCorrections)
                 ? Finish(Sum.factorOriginal(Originals))
                 : Root;
  }
  if (HasCorrections && !Several) {
    auto R = Sum.residual(Sum.Corrections.front(), false);
    if (!R)
      return Root;
    Result.push_back(R);
  }
  for (const auto &[Key, Scale] : Sum.Coefficients) {
    if (Scale.Units.isZero())
      continue;
    llvm::SmallVector<SymRef, 4> Factors;
    if (Scale.Shift || !Scale.Units.isOne()) {
      if (!Budget.consume(Words))
        return Root;
      Factors.push_back(Ctx.mkConst(Scale.value(Width)));
    }
    for (auto [Word, Start] : Key) {
      if (Ctx.width(Word) < Width)
        Word = Ctx.mkZExt(Word, Width);
      else if (Ctx.width(Word) > Width)
        Word = Ctx.mkExtract(Word, 0, Width);
      if (Start) {
        if (!Budget.consume(Words))
          return Root;
        const auto Mask = llvm::APInt::getHighBitsSet(Width, Width - Start);
        Word = Ctx.mkAnd(Word, Ctx.mkConst(Mask));
      }
      Factors.push_back(Word);
    }
    Result.push_back(Ctx.mkMul(Factors));
  }
  auto Candidate = Result.empty() ? Ctx.mkZero(Width) : Ctx.mkAdd(Result);
  // Reopening all residuals would distribute the same masked words
  // again. Share literal factors without crossing a field boundary.
  if (Coupled && !Budget.unlimited()) {
    auto Other = Sum.factor(Ctx.mkAdd(Originals), 0, true);
    Candidate = Sum.factor(Candidate, 0, true);
    if (Better(Other, Candidate))
      Candidate = Other;
    return Finish(Candidate);
  }
  // When alignment does not reduce the term count, try sharing
  // factors on the original digits too. Even without enough work for
  // that pass, the compacted digits are an available alternative.
  if (Direct && Several) {
    Candidate = Sum.factor(Candidate);
    if (Kept + Sum.Corrections.size() >= Originals.size() ||
        readingCost(Ctx, Candidate) >= Cost) {
      auto Other = CanRevisit() || (!Tightened && !Better(Candidate, Root))
                       ? Sum.factorOriginal(Originals)
                       : Ctx.mkAdd(Originals);
      if (Better(Other, Candidate))
        Candidate = Other;
    }
    return Finish(Candidate);
  }
  if (Tightened) {
    const auto Compact = Ctx.mkAdd(Originals);
    if (Better(Compact, Candidate)) {
      Candidate = Compact;
      Result.assign(Originals.begin(), Originals.end());
    }
  }
  if (!Better(Candidate, Root)) {
    if (HasIsolated && !Budget.unlimited())
      return Finish(Sum.projectTerms(Root, Originals));
    if (!CanSolve())
      return Finish(Sum.factorOriginal(Originals));
    return Root;
  }
  Complete = !Budget.unlimited() && llvm::all_of(Result, [&](SymRef R) {
    return directProduct(Ctx, R, HasCorrections);
  });
  if (!Complete && !CanSolve()) {
    Candidate = Sum.factor(Candidate);
    if (Several && Kept + Sum.Corrections.size() >= Sum.Products &&
        CanRevisit()) {
      auto Other = Sum.factorOriginal(Originals);
      if (Better(Other, Candidate))
        Candidate = Other;
    }
    return Finish(Candidate);
  }
  if (Complete && HasCorrections)
    return Sum.factor(Candidate);
  if (Complete && Width <= 64 && Ctx.op(Candidate) == SymOp::Add) {
    if (!CanSolve() ||
        Budget.available() / kFactorPasses / Ctx.numOperands(Candidate) <
            readingCost(Ctx, Candidate))
      return Sum.factor(Candidate);
    SolveReport Rep;
    auto Factored = solveArithmetic(Ctx, Candidate, Opts, Budget, Rep);
    if (Rep.Evidence == MBAEvidence::Derivation &&
        readingScore(Ctx, Factored) < readingScore(Ctx, Candidate))
      return Factored;
  }
  return Candidate;
}
} // namespace neverd::symbolic::detail
