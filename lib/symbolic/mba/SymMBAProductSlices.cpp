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
#include <iterator>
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
    if (!Budget.consume(llvm::APInt::getNumWords(W)))
      return {};
    const unsigned N =
        Ctx.constValue(Ctx.operand(F.Word, 1)).getLimitedValue(W);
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
  bool Split = false;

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
  // a digit. Each descent removes one factor of every selected term.
  SymRef factor(SymRef E, unsigned Depth = 0) {
    if (Ctx.op(E) != SymOp::Add || Depth == limits::kMaxSliceProductFactors ||
        Ctx.numOperands(E) > limits::kStructuralFactorMaxTerms)
      return E;
    const auto Terms = Ctx.operands(E);
    llvm::SmallVector<SymRef, limits::kStructuralFactorMaxEdges> Keys;
    for (auto T : Terms) {
      if (Ctx.op(T) != SymOp::Mul)
        continue;
      auto Factors = Ctx.operands(T);
      if (Factors.size() > 1 + limits::kMaxSliceProductFactors ||
          Keys.size() + Factors.size() > limits::kStructuralFactorMaxEdges)
        return E;
      if (Ctx.isConst(Factors.front()))
        Factors = Factors.drop_front();
      std::unique_copy(Factors.begin(), Factors.end(),
                       std::back_inserter(Keys));
    }
    const size_t Edges = Keys.size() + Terms.size();
    if (!Budget.canConsume(3 * Edges) || Bytes < 3 * Edges * sizeof(SymRef))
      return E;
    Budget.consume(3 * Edges);
    Bytes -= 3 * Edges * sizeof(SymRef);
    llvm::sort(Keys);
    SymRef Best, Prev;
    unsigned Max = 1, Count = 0;
    for (auto V : Keys) {
      Count = V == Prev ? Count + 1 : 1;
      Prev = V;
      if (Count > Max || (Count == Max && Best &&
                          readingCost(Ctx, V) > readingCost(Ctx, Best))) {
        Best = V;
        Max = Count;
      }
    }
    if (!Best)
      return E;
    llvm::SmallVector<SymRef, 8> Rest, Quotients;
    for (auto T : llvm::to_vector(Terms)) {
      auto F =
          Ctx.op(T) == SymOp::Mul ? Ctx.operands(T) : llvm::ArrayRef<SymRef>();
      auto It = llvm::find(F, Best);
      if (It == F.end()) {
        Rest.push_back(T);
        continue;
      }
      auto Q = llvm::to_vector(F);
      Q.erase(Q.begin() + (It - F.begin()));
      Quotients.push_back(Ctx.mkMul(Q));
    }
    if (Rest.size() > 1) {
      auto Other = factor(Ctx.mkAdd(Rest), Depth + 1);
      Rest.assign(1, Other);
    }
    Rest.push_back(Ctx.mkMul(Best, factor(Ctx.mkAdd(Quotients), Depth + 1)));
    auto R = Ctx.mkAdd(Rest);
    return readingScore(Ctx, R) < readingScore(Ctx, E) ? R : E;
  }

  // Only parity is observable at the top bit of a scaled product.
  // A closed digit square need not be expanded into its suffixes.
  SymRef factorOriginal(llvm::SmallVectorImpl<SymRef> &Terms) {
    for (auto &T : Terms) {
      if (Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) < 3 ||
          Ctx.numOperands(T) > 1 + limits::kMaxSliceProductFactors)
        continue;
      const auto Scale = Ctx.operand(T, 0);
      if (Ctx.isConst(Scale) && Budget.canConsume(Words + Ctx.numOperands(T))) {
        Budget.consume(Words + Ctx.numOperands(T));
        if (Ctx.constValue(Scale).isSignMask()) {
          auto V = llvm::to_vector(Ctx.operands(T));
          V.erase(std::unique(V.begin(), V.end()), V.end());
          T = Ctx.mkMul(V);
        }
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
      if (!F.Word || !Ctx.isVar(F.Word) || F.Signed || !F.Right ||
          F.Begin != F.Right || Ctx.operand(V, 0) == F.Word)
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
    return Values.empty() ? Term : Ctx.mkMul(Values);
  }

  SymRef compact(SymRef Term) {
    if (Ctx.numOperands(Term) != 2 || !Ctx.isConst(Ctx.operand(Term, 0)))
      return compactProduct(Term);
    auto Ext = Ctx.operand(Term, 1);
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
    return Ctx.mkMul(Ctx.operand(Term, 0), Ctx.rebuild(Ext, {Result}));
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
    auto Factors = Ctx.operands(Term);
    llvm::APInt Scale(std::min(Width, 64u), 1);
    if (Ctx.isConst(Factors.front())) {
      if (!Budget.consume(Words))
        return false;
      Scale = Ctx.constValue(Factors.front());
      Factors = Factors.drop_front();
    }
    if (!Outer && Factors.size() == 1) {
      unsigned Shift = Scale.countr_zero();
      if (!Shift)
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
      if (Ctx.width(Body) < Live && Ctx.op(Body) != SymOp::Add) {
        // For an isolated short product, require a complete high digit
        // and no nested coefficient. Otherwise leave the narrow domain
        // to the ordinary walk.
        if (Ctx.op(Body) != SymOp::Mul ||
            Ctx.numOperands(Body) > limits::kMaxSliceProductFactors)
          return false;
        const auto Start = Ctx.width(Term) - Ctx.width(Body);
        bool High = false;
        for (auto F : Ctx.operands(Body)) {
          if (Ctx.op(F) != SymOp::Extract)
            return false;
          auto Src = Ctx.operand(F, 0);
          if (Ctx.op(Src) == SymOp::AShr || Ctx.op(Src) == SymOp::LShr) {
            if (!Ctx.isConst(Ctx.operand(Src, 1)))
              return false;
            High |= Ctx.constWords(Ctx.operand(Src, 1)).front() == Start;
          } else
            High |= Ctx.node(F).Aux == Start;
        }
        if (!High)
          return false;
      }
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
    return Simple(V) ||
           ((isBitwise(Ctx.op(V)) || Ctx.op(V) == SymOp::Add) &&
            Ctx.numOperands(V) <= limits::kMaxSliceProductFactors &&
            llvm::all_of(Ctx.operands(V), Simple));
  };
  return Ctx.op(R) == SymOp::Mul
             ? Ctx.numOperands(R) <= 1 + limits::kMaxSliceProductFactors &&
                   llvm::all_of(Ctx.operands(R), Word)
             : Word(R);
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
  for (auto [I, V] : llvm::enumerate(Terms)) {
    auto T = V;
    if (mayHaveSlices(Ctx, T)) {
      Partial.set(I);
      continue;
    }
    // An isolated narrow product with a nontrivial coefficient needs
    // its own walk. A pure shift can stay outside the recovered terms;
    // a coefficient common to the entire sum can still be factored.
    SymRef Scale;
    if (Ctx.op(T) == SymOp::Mul && Ctx.numOperands(T) == 2 &&
        Ctx.isConst(Ctx.operand(T, 0))) {
      Scale = Ctx.operand(T, 0);
      T = Ctx.operand(T, 1);
    }
    if ((Ctx.op(T) == SymOp::ZExt || Ctx.op(T) == SymOp::SExt) &&
        Ctx.op(Ctx.operand(T, 0)) == SymOp::Mul) {
      if (!Scale)
        return Root;
      const auto Limb = Ctx.constWords(Scale).front();
      if (Limb && !std::has_single_bit(Limb)) {
        if (SharedScale && SharedScale != Scale)
          return Root;
        SharedScale = Scale;
      }
    }
  }
  if (Partial.count() < 2 ||
      (SharedScale && !llvm::all_of(Terms, [&](SymRef T) {
         return Ctx.op(T) == SymOp::Mul && Ctx.operand(T, 0) == SharedScale;
       })))
    return Root;
  const auto MaxBytes = Opts.MaxTableBytes;
  const size_t Storage = 2 * Terms.size() * sizeof(SymRef);
  if (MaxBytes < Storage)
    return Root;
  const unsigned Width = Ctx.width(Root);
  const auto Words = llvm::APInt::getNumWords(Width);
  SliceSum Sum{Ctx, Budget, MaxBytes - Storage, Width, Words, {}, {}};
  llvm::SmallVector<SymRef, 8> Result;
  auto Originals = llvm::to_vector(Terms);
  bool Tightened = false;
  for (auto [I, T] : llvm::enumerate(Originals)) {
    if (!Partial[I]) {
      Result.push_back(T);
      continue;
    }
    const auto Count = Sum.Corrections.size();
    if (!Sum.add(T))
      return Root;
    if (Sum.Corrections.size() != Count) {
      auto &Fix = Sum.Corrections.back();
      auto Compact = Sum.compact(Fix.Term);
      if (!Compact)
        return Root;
      if (Compact != Fix.Term) {
        T = Fix.Term = Compact;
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
  auto Better = [&](SymRef F, SymRef V) {
    return readingScore(Ctx, F) < readingScore(Ctx, V);
  };
  auto Finish = [&](SymRef Candidate) {
    if (!Better(Candidate, Root))
      return Root;
    Complete = true;
    return Candidate;
  };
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
      return Direct ? Finish(Sum.factorOriginal(Originals)) : Root;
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
  if (Direct && Several) {
    Candidate = Sum.factor(Candidate);
    if (Kept + Sum.Corrections.size() >= Originals.size() ||
        !Better(Candidate, Root)) {
      auto Other = Sum.factorOriginal(Originals);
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
  if (!Better(Candidate, Root))
    return Root;
  Complete = !Budget.unlimited() && llvm::all_of(Result, [&](SymRef R) {
    return directProduct(Ctx, R, HasCorrections);
  });
  if (Complete && HasCorrections)
    return Sum.factor(Candidate);
  if (Complete && Width <= 64 && Ctx.op(Candidate) == SymOp::Add) {
    SolveReport Rep;
    auto Factored = solveArithmetic(Ctx, Candidate, Opts, Budget, Rep);
    if (Rep.Evidence == MBAEvidence::Derivation &&
        readingScore(Ctx, Factored) < readingScore(Ctx, Candidate))
      return Factored;
  }
  return Candidate;
}
} // namespace neverd::symbolic::detail
