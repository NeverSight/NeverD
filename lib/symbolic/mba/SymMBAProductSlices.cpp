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

#include "../expr/SymExprMask.h"
#include "Limits.h"
#include "SymMBADetail.h"
#include "SymMBAProductDetail.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <utility>

namespace neverd::symbolic::detail {
namespace {

using product::conditionedBit;
using product::MaskWeight;
using product::scaledAtom;
using product::simpleWord;
using product::trimWeight;

struct Slice {
  SymRef Word;
  // Source bits [Begin, End) appear starting at Low in the operand.
  // Keeping both coordinates also represents a net shift to the left.
  unsigned Begin, End, Low;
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
    F.Low = F.Begin = Bits.countr_zero();
    F.End = Bits.getActiveBits();
    F.Word = Ctx.operand(R, 1);
  } else if (Ctx.op(R) == SymOp::ZExt || Ctx.op(R) == SymOp::SExt) {
    F.Signed = Ctx.op(R) == SymOp::SExt;
    F.Word = Ctx.operand(R, 0);
    F.End = Ctx.width(F.Word);
  }
  if (Ctx.op(F.Word) == SymOp::Extract) {
    const auto Offset = Ctx.node(F.Word).Aux;
    F.Begin += Offset;
    F.End += Offset;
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
      F.Low += Start - F.Begin;
      F.Begin = Start;
      F.End = End;
      F.Word = Ctx.operand(F.Word, 1);
    }
  }
  return F;
}

// Reconstruct the bits used by a product independently from the
// interval decoder. Undo the actual operations on a bit mask. Reject
// any live sign padding or disconnected selection.
Slice checkedField(SymContext &Ctx, SymRef V, WorkBudget &Budget) {
  const unsigned Width = Ctx.width(V);
  // An isolated zero-extended digit needs no temporary full-width
  // mask. Read its exact endpoints from the extract. Do not stop here
  // when the source is itself a projected expression.
  const auto Root = Ctx.op(V);
  if (Root == SymOp::ZExt) {
    auto E = Ctx.operand(V, 0);
    if (Ctx.op(E) == SymOp::Extract) {
      auto X = Ctx.operand(E, 0);
      if (Ctx.isVar(X) && Ctx.width(X) == Width)
        return readSlice(Ctx, V, Budget);
    }
  } else if (Root != SymOp::And && Root != SymOp::SExt && Root != SymOp::LShr &&
             Root != SymOp::AShr) {
    return {V, 0, Width, 0, false};
  }
  Slice Whole{V, 0, Width, 0, false};
  llvm::APInt Mask;
  if (Root == SymOp::And && Ctx.numOperands(V) == 2 &&
      Ctx.isConst(Ctx.operand(V, 0))) {
    if (!Budget.consume(llvm::APInt::getNumWords(Width)))
      return {};
    Mask = Ctx.constValue(Ctx.operand(V, 0));
    V = Ctx.operand(V, 1);
  } else
    Mask = llvm::APInt::getAllOnes(Width);
  int64_t Shift = 0, Required = 0;
  // Reverse the operations on the selection itself. Shift is the signed
  // difference between the source and destination coordinates.
  auto Field = [&]() -> Slice {
    unsigned Begin, Length;
    if ((Required && Shift < Required) || !Mask.isShiftedMask(Begin, Length) ||
        !Length)
      return {};
    return {V, Begin, Begin + Length, unsigned(Begin - Shift), false};
  };
  while (true) {
    const auto Op = Ctx.op(V);
    const auto W = Ctx.width(V);
    if (!Budget.consume(llvm::APInt::getNumWords(W)))
      return {};
    if (Op == SymOp::And && Ctx.numOperands(V) == 2 &&
        Ctx.isConst(Ctx.operand(V, 0))) {
      Mask &= Ctx.constValue(Ctx.operand(V, 0));
      V = Ctx.operand(V, 1);
      continue;
    }
    if (Op == SymOp::ZExt || Op == SymOp::SExt) {
      const auto Narrow = Ctx.width(Ctx.operand(V, 0));
      if (Op == SymOp::SExt && Mask.getActiveBits() > Narrow)
        break;
      if (W == Width) {
        if (auto F = Field(); F.Word)
          Whole = F;
      }
      Mask = Mask.trunc(Narrow);
    } else if (Op == SymOp::Extract) {
      const auto Offset = Ctx.node(V).Aux;
      const auto Wide = Ctx.width(Ctx.operand(V, 0));
      if (Wide > Width)
        break;
      Mask = Mask.zext(Wide);
      Mask <<= Offset;
      Shift += Offset;
    } else if (Op == SymOp::Mul && Ctx.isConst(Ctx.operand(V, 0))) {
      const auto K = Ctx.constValue(Ctx.operand(V, 0));
      if (!K.isPowerOf2())
        break;
      const unsigned N = K.countr_zero();
      const auto Factors = Ctx.operands(V).drop_front();
      if (Factors.size() > limits::kMaxSliceProductFactors)
        break;
      Mask.lshrInPlace(N);
      Shift -= N;
      if (Factors.size() > 1) {
        if (!Budget.consume(Factors.size()))
          return {};
        V = Ctx.mkMul(Factors);
        break;
      }
      V = Factors.front();
      continue;
    } else if ((Op == SymOp::LShr || Op == SymOp::AShr) &&
               Ctx.isConst(Ctx.operand(V, 1))) {
      const unsigned N = Ctx.constWords(Ctx.operand(V, 1)).front();
      if (Op == SymOp::AShr && Mask.countl_zero() < N) {
        if (W < Width)
          break;
        Required = std::max(Required, Shift + N);
      }
      Mask <<= N;
      Shift += N;
    } else
      break;
    V = Ctx.operand(V, 0);
  }
  // add() can widen a truncated word after fixing its endpoints.
  if (Ctx.width(V) == Width ||
      ((Ctx.op(V) == SymOp::Mul || Ctx.op(V) == SymOp::Add ||
        isBitwise(Ctx.op(V))) &&
       !Ctx.isConst(Ctx.operand(V, 0)) &&
       Ctx.numOperands(V) <= limits::kMaxSliceProductFactors))
    return Field();
  return Whole;
}

using Suffix = std::pair<SymRef, unsigned>;
using Product = llvm::SmallVector<Suffix, 4>;

// A source coefficient usually consists of a small signed multiplier
// and a large alignment shift. Retain that shift until two contributions
// disagree on their alignment or the signed accumulator overflows.
struct Weight {
  llvm::APInt Units;
  unsigned Shift;
  // On a suffix key only: how many coefficient bits can reach the word.
  // Changing the weight (including correction transfers) keeps this bound.
  unsigned Live = 0;

  llvm::APInt value(unsigned Width) const {
    return Units.sextOrTrunc(Width).shl(Shift);
  }

  // A pair of surviving corners needs no full-width temporaries
  // for native weights or a common shift of two signed limbs.
  bool cancels(const Weight &Other, unsigned Bits, unsigned Width,
               WorkBudget &Budget) const {
    if (Width <= 64) {
      const auto Sum = (Units.getZExtValue() << Shift) +
                       (Other.Units.getZExtValue() << Other.Shift);
      return unsigned(std::countr_zero(Sum)) >= Bits;
    }
    if (Shift == Other.Shift && Units.getBitWidth() == 64 &&
        Other.Units.getBitWidth() == 64) {
      const auto Sum = Units.getZExtValue() + Other.Units.getZExtValue();
      if (uint64_t(Shift) + 64 >= Bits)
        return uint64_t(Shift) + std::countr_zero(Sum) >= Bits;
      // Native wraparound can turn two copies of INT64_MIN into
      // zero even though the carry survives at higher precision.
      return !Sum && Units.isNegative() != Other.Units.isNegative();
    }
    const auto Cost = 2 * llvm::APInt::getNumWords(Width);
    if (!Budget.canConsume(Cost))
      return false;
    Budget.consume(Cost);
    auto Sum = value(Width);
    Sum += Other.value(Width);
    return Sum.countr_zero() >= Bits;
  }

  bool vanishes(const Product &Key, unsigned Width) const {
    for (const auto &F : Key)
      Width -= F.second;
    return uint64_t(Shift) + Units.countr_zero() >= Width;
  }

  bool accumulate(const llvm::APInt &K, unsigned Power, bool Negative,
                  unsigned Width, WorkBudget &Budget) {
    if (Units.isZero()) {
      Units = llvm::APInt(K.getBitWidth(), 0);
      Shift = Power;
    }
    const unsigned Base = std::min(Shift, Power);
    const unsigned Bits = Units.getBitWidth();
    // For two full-width values at the same offset, overflow is
    // discarded anyway. Avoid two shifted copies and a third sum.
    if (Bits == Width && K.getBitWidth() == Width && Shift == Power) {
      if (Negative)
        Units -= K;
      else
        Units += K;
      return true;
    }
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

// Allow for indexing, partitioning and rebuilding before revisiting a
// sum. The run index below lets the actual division skip the partition
// search and charge only the indexed edges and the quotient slots.
constexpr size_t kFactorPasses = 3;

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
  bool HasWrap = false, ProjectScales = false;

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
  bool CheckingBands = false;
  bool ProductAxes = false;
  bool Track = false; // Record a single product, not a sum inside a wrap.

  bool align(SymRef Term, unsigned Distance) {
    if (Bytes < sizeof(Correction))
      return false;
    Bytes -= sizeof(Correction);
    Corrections.push_back({Term, Distance});
    return true;
  }

  // Multiplications store a single leading coefficient followed by
  // sorted nonconstant operands, including repeated factors.
  llvm::ArrayRef<SymRef> unscaled(SymRef T) const {
    auto Ops = Ctx.operands(T);
    return Ctx.isConst(Ops.front()) ? Ops.drop_front() : Ops;
  }

  uint64_t nativeUnits(SymRef T) const {
    auto V = Ctx.operand(T, 0);
    return Ctx.isConst(V) ? Ctx.constWords(V).front() : 1;
  }

  // Each column needs at most two adjacent limbs of a shifted
  // coefficient. The scale of a product with no literal is one;
  // an absent product has coefficient zero.
  struct Literal {
    llvm::ArrayRef<uint64_t> Data;
    uint64_t Unit;
    uint64_t limb(size_t I) const {
      return Data.empty() ? (I == 0 ? Unit : 0) : Data[I];
    }
    uint64_t shifted(size_t I, size_t S) const {
      if (I < S / 64)
        return 0;
      I -= S / 64;
      S %= 64;
      return (limb(I) << S) | (S && I ? limb(I - 1) >> (64 - S) : 0);
    }

    unsigned trailingZeros() const {
      if (Data.empty())
        return std::countr_zero(Unit);
      const auto First = llvm::find_if(Data, [](uint64_t X) { return X != 0; });
      return (First - Data.begin()) * 64 + std::countr_zero(*First);
    }

    // Low bits of the unaligned coefficient. A short prefix proposes
    // a multiplicity; it never decides equality.
    uint32_t lowPart(unsigned Start, unsigned Shift = 0) const {
      if (Start < Shift)
        return Shift - Start >= 32 ? 0 : uint32_t(limb(0)) << (Shift - Start);
      Start -= Shift;
      const unsigned I = Start / 64, S = Start % 64;
      uint64_t V = limb(I) >> S;
      if (S && I + 1 < Data.size())
        V |= limb(I + 1) << (64 - S);
      return uint32_t(V);
    }
  };

  Literal coefficient(SymRef Term) const {
    if (!Term)
      return {{}, 0};
    auto V = Ctx.operand(Term, 0);
    if (Ctx.isConst(V))
      return {Ctx.constWords(V), 0};
    return {{}, 1};
  }

  // Return a contiguous nonempty interval, including a run that crosses
  // a limb boundary. Do not materialize a shifted copy of a wide mask.
  static bool maskInterval(llvm::ArrayRef<uint64_t> Mask, unsigned &Begin,
                           unsigned &End) {
    auto It = llvm::find_if(Mask, [](uint64_t X) { return X != 0; });
    if (It == Mask.end())
      return false;
    Begin = (It - Mask.begin()) * 64 + std::countr_zero(*It);
    // Fill only the low zeros preceding the first set bit. Every bit up
    // to the upper endpoint must now be one.
    uint64_t Last = *It | (*It - 1);
    if (Last == UINT64_MAX) {
      ++It;
      while (It != Mask.end() && *It == UINT64_MAX)
        ++It;
      if (It == Mask.end()) {
        End = Mask.size() * 64;
        return true;
      }
      Last = *It;
    }
    End = (It - Mask.begin()) * 64 + std::countr_one(Last);
    return !(Last & (Last + 1)) &&
           std::all_of(It + 1, Mask.end(), [](uint64_t X) { return X == 0; });
  }

  struct Band {
    static constexpr size_t Degree = limits::kMaxSliceProductFactors;
    using Point = std::array<unsigned, Degree>;
    using Run = std::pair<unsigned, unsigned>;
    using Counts = std::map<Point, int64_t>;

    Point Begin{}, End{};
    uint64_t Position = 0, Padding = 0;
    unsigned Copies = 1;
    bool NeedsAlignment = false;
    bool Compensate = false;
    bool Packed = false;
    SymRef Term;
    // Sorted, with invalid trailing references. Repeated coordinates
    // are significant: x*x*y and x*y*y need separate balances.
    std::array<SymRef, Degree> Axes{};

    // A full coordinate P = x*y can appear as separate factors x and y
    // in a different row. Rejoin only whole, unshifted factors and only
    // when they form an actual coordinate cut by another row.
    bool restoreProduct(SymContext &Ctx, unsigned Width,
                        llvm::ArrayRef<SymRef> Products, size_t &Work) {
      llvm::SmallVector<SymRef, Degree> Whole;
      for (size_t I = 0; I < Degree && Axes[I]; ++I)
        if (!Begin[I] && End[I] == Width)
          Whole.push_back(Axes[I]);
      if (Whole.size() < 2)
        return false;
      const auto It = llvm::find_if(Products, [&](SymRef P) {
        ++Work;
        return Ctx.operands(P).equals(Whole);
      });
      if (It == Products.end())
        return false;
      const auto Ref = *It;
      size_t N = 0;
      for (size_t I = 0; I < Degree && Axes[I]; ++I) {
        if (!Begin[I] && End[I] == Width)
          continue;
        Axes[N] = Axes[I];
        Begin[N] = Begin[I];
        End[N++] = End[I];
      }
      std::fill(Axes.begin() + N, Axes.end(), SymRef{});
      std::fill(Begin.begin() + N, Begin.end(), 0u);
      std::fill(End.begin() + N, End.end(), 0u);
      insertWhole(N, Ref, Width);
      return true;
    }

    // Keep the axis and its endpoints together. An alternative word
    // may have been interned later than the original field.
    void insertWhole(size_t N, SymRef Ref, unsigned Width) {
      while (N && Ref < Axes[N - 1]) {
        Axes[N] = Axes[N - 1];
        Begin[N] = Begin[N - 1];
        End[N] = End[N - 1];
        --N;
      }
      while (N + 1 < Degree && Axes[N + 1] && Axes[N + 1] < Ref) {
        Axes[N] = Axes[N + 1];
        Begin[N] = Begin[N + 1];
        End[N] = End[N + 1];
        ++N;
      }
      Axes[N] = Ref;
      Begin[N] = 0;
      End[N] = Width;
    }

    // For the actual coefficient C and the origin coefficient K, compare
    // C << Padding with K * Copies << (OriginPadding + Position).
    // Cancel the common power of two before reading either literal.
    struct Alignment {
      unsigned Actual, Expected, Bits;
    };
    Alignment alignment(unsigned Width, unsigned OriginPadding) const {
      const unsigned Expected = OriginPadding + unsigned(Position);
      const unsigned Common = std::min(unsigned(Padding), Expected);
      return {unsigned(Padding) - Common, Expected - Common, Width - Common};
    }

    bool matches(Literal K, Literal C, Alignment A,
                 llvm::SmallVectorImpl<uint64_t> &Scaled) const {
      constexpr auto Block = limits::kWideMaskBlockLimbs;
      Literal Scale = K;
      size_t Power = A.Expected;
      if (std::has_single_bit(Copies)) {
        Power += std::countr_zero(Copies);
      } else if (K.Data.empty()) {
        Scale.Unit = Copies;
      } else {
        const auto Words = llvm::APInt::getNumWords(A.Bits);
        Scaled.resize_for_overwrite(Words);
        llvm::APInt::tcMultiplyPart(Scaled.data(), K.Data.data(), Copies, 0,
                                    Words, Words, false);
        Scale.Data = Scaled;
      }
      // After including a power-of-two multiplicity only one side
      // needs a shift. Keep the other as a direct limb read.
      if (Power < A.Actual) {
        std::swap(Scale, C);
        A.Bits -= unsigned(Power);
        Power = A.Actual - Power;
      } else {
        A.Bits -= A.Actual;
        Power -= A.Actual;
      }
      const size_t Words = llvm::APInt::getNumWords(A.Bits);
      const auto Last =
          llvm::maskTrailingOnes<uint64_t>(A.Bits - 64 * (Words - 1));
      for (size_t Base = 0; Base < Words; Base += Block) {
        uint64_t Different = 0;
        for (size_t J = Base; J < std::min(Base + Block, Words); ++J) {
          const auto Expected = Scale.shifted(J, Power);
          Different |=
              (Expected ^ C.limb(J)) & (J + 1 == Words ? Last : UINT64_MAX);
        }
        if (Different)
          return false;
      }
      return true;
    }

    template <typename Visit>
    bool addCorners(llvm::ArrayRef<SymRef> Axes, llvm::ArrayRef<Run> Runs,
                    unsigned Live, WorkBudget &Budget, Visit Emit) const {
      // Replacing a lower endpoint by its upper endpoint negates the
      // contribution. Stop a whole subtree when its lowest bit is dead.
      Point P = Begin;
      auto Add = [&](auto &Self, size_t First, unsigned Start,
                     int64_t Sign) -> bool {
        if (!Budget.consume())
          return false;
        Point Key = P;
        for (auto [A, E] : Runs)
          std::sort(Key.begin() + A, Key.begin() + E);
        if (!Emit(Key, Sign))
          return false;
        for (size_t D = First; D < Axes.size();) {
          size_t Next = D + 1;
          while (Next < Axes.size() && Axes[D] == Axes[Next] &&
                 Begin[D] == Begin[Next] && End[D] == End[Next])
            ++Next;
          // Equal intervals contribute the binomial coefficients of
          // (H(begin) - H(end))^n, not 2^n independent corners.
          const unsigned Span = End[D] - Begin[D];
          unsigned Offset = Start;
          int64_t Count = Sign;
          for (size_t I = D; I < Next && Span < Live - Offset; ++I) {
            Offset += Span;
            P[I] = End[I];
            Count = -Count * int64_t(Next - I) / int64_t(I + 1 - D);
            if (!Self(Self, Next, Offset, Count))
              return false;
          }
          std::fill(P.begin() + D, P.begin() + Next, Begin[D]);
          D = Next;
        }
        return true;
      };
      return Add(Add, 0, unsigned(Position), Copies);
    }
  };

  struct BandIndex {
    size_t Work, Storage, Blocks;
    bool Remapped = false, HighView = false;
    // Store only mask endpoints, not the word or its shift. The same
    // literal can select different fields in successive products. A slot
    // collision means another scan, never a match.
    struct MaskRun {
      SymRef Bits;
      unsigned Begin, End;
    };
    std::array<MaskRun, limits::kStructuralFactorMaxTerms> RunsByMask{};
    struct OperandView {
      SymRef Value;
      Slice Field;
    };
    std::array<OperandView, limits::kStructuralFactorMaxTerms> ViewsByOperand{};
  };

  bool masked(SymRef V) const {
    return Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
           Ctx.isConst(Ctx.operand(V, 0));
  }
  bool shifted(SymRef V) const {
    return (Ctx.op(V) == SymOp::LShr || Ctx.op(V) == SymOp::AShr) &&
           Ctx.isConst(Ctx.operand(V, 1));
  }
  BandIndex::MaskRun readRun(BandIndex &Index, SymRef V) const {
    auto Mask = Ctx.operand(V, 0);
    auto &Run = Index.RunsByMask[Mask.index() % Index.RunsByMask.size()];
    if (Run.Bits != Mask) {
      Index.Work += Index.Blocks;
      unsigned Begin, End;
      if (!Budget.canConsume(Index.Work) ||
          !maskInterval(Ctx.constWords(Mask), Begin, End))
        return {};
      Run = {Mask, Begin, End};
    }
    return Run;
  }

  bool squareAxis(SymRef X) const {
    return Ctx.op(X) == SymOp::Mul && Ctx.numOperands(X) == 2 &&
           Ctx.operand(X, 0) == Ctx.operand(X, 1);
  }

  bool zeroSign(BandIndex &Index, SymRef X) const {
    // A square is 0 or 1 modulo four. After scaling it by 2^(W-2)
    // that known zero is the sign bit, including for odd widths.
    if (Ctx.op(X) != SymOp::Mul || Ctx.numOperands(X) != 3 ||
        Ctx.operand(X, 1) != Ctx.operand(X, 2) ||
        !Ctx.isConst(Ctx.operand(X, 0)))
      return false;
    const auto Scale = readRun(Index, X);
    return Scale.Bits && Scale.End - Scale.Begin == 1 &&
           Scale.End == Ctx.width(X) - 1;
  }

  // A mask with holes can still select one run inside the observed
  // interval. Discard only bits outside it or known zero from the
  // adjacent operation. Sign fill is not zero padding. Never cache
  // this intersection under the literal alone.
  BandIndex::MaskRun clippedRun(BandIndex &Index, SymRef Node, unsigned First,
                                unsigned Last) const {
    const auto X = Ctx.operand(Node, 1);
    const unsigned W = Ctx.width(X);
    if (Ctx.op(X) == SymOp::ZExt)
      Last = std::min(Last, Ctx.width(Ctx.operand(X, 0)));
    else if (shifted(X) &&
             (Ctx.op(X) == SymOp::LShr || zeroSign(Index, Ctx.operand(X, 0)))) {
      const unsigned N = Ctx.constWords(Ctx.operand(X, 1)).front();
      Last = std::min(Last, W - N);
    } else if (Ctx.op(X) == SymOp::Mul && Ctx.isConst(Ctx.operand(X, 0))) {
      const auto Scale = readRun(Index, X);
      if (Scale.Bits && Scale.End - Scale.Begin == 1)
        First = std::max(First, Scale.Begin);
    }
    const bool Square = squareAxis(X);
    if (First >= Last || (!Square && !First && Last == W))
      return {};
    // Count the selected bits between the extreme endpoints directly
    // in the intersecting limbs. No full-width copy or shifted mask.
    const auto Bits = Ctx.operand(Node, 0);
    const auto Data = Ctx.constWords(Bits);
    const unsigned Lo = First / 64, Hi = (Last - 1) / 64;
    Index.Work += llvm::divideCeil(Hi - Lo + 1, limits::kWideMaskBlockLimbs);
    if (!Budget.canConsume(Index.Work))
      return {};
    unsigned Begin = 0, End = 0, Count = 0;
    for (unsigned I = Lo; I <= Hi; ++I) {
      uint64_t M = Data[I];
      if (I == Lo)
        M &= UINT64_MAX << (First % 64);
      if (I == Hi)
        M &= llvm::maskTrailingOnes<uint64_t>(Last - 64 * I);
      if (!I && Square && (M & 5) == 5)
        M |= 2; // A zero in bit one cannot split a square.
      if (!M)
        continue;
      if (!Count)
        Begin = I * 64 + std::countr_zero(M);
      End = I * 64 + std::bit_width(M);
      Count += std::popcount(M);
    }
    if (!Count || Count != End - Begin)
      return {};
    return {Bits, Begin, End};
  }

  // Forming a mask can flatten a conjunction, absorb terms in a
  // disjunction or inspect the low terms of a sum. Keep unbounded
  // operands opaque instead of paying for them at each corner.
  bool maskable(SymRef V) const {
    const auto Op = Ctx.op(V);
    return (Op != SymOp::And && Op != SymOp::Or && Op != SymOp::Add) ||
           Ctx.numOperands(V) <= Band::Degree;
  }

  // Disjoint bits cannot share an interval. They can still lose a
  // shift pair if neither the mask nor the consumer sees any fill.
  Slice sparseShift(BandIndex &Index, SymRef V, unsigned Live) {
    const auto Mask = Ctx.operand(V, 0), Right = Ctx.operand(V, 1);
    const auto Left = Ctx.operand(Right, 0);
    if (Ctx.op(Left) != SymOp::Mul || !Ctx.isConst(Ctx.operand(Left, 0)) ||
        Ctx.numOperands(Left) > 1 + Band::Degree)
      return {};
    const unsigned D = Ctx.constWords(Ctx.operand(Right, 1)).front();
    const auto Scale = readRun(Index, Left);
    if (!Scale.Bits || Scale.Begin != D || Scale.End != D + 1)
      return {};
    Index.Work += Words + Ctx.numOperands(Left);
    if (!Budget.canConsume(Index.Work) ||
        Words * sizeof(uint64_t) > Bytes - Index.Storage)
      return {};
    if (Live > Width - D && Ctx.constValue(Mask).getActiveBits() > Width - D)
      return {};
    const auto Parts = Ctx.operands(Left).drop_front();
    auto Word = Parts.size() == 1 ? Parts.front() : Ctx.mkMul(Parts);
    if (!maskable(Word))
      return {};
    return {Ctx.mkAnd(Word, Mask), 0, Width, 0, false};
  }

  // Walk towards the source, keeping the selected interval in the
  // current word's coordinates and Low in the original operand's.
  Slice readBand(BandIndex &Index, SymRef V, SymRef Term) {
    constexpr size_t Degree = Band::Degree;
    auto &Work = Index.Work;
    const auto Storage = Index.Storage;
    bool Local = false;
    auto &Hit = Index.ViewsByOperand[V.index() % Index.ViewsByOperand.size()];
    if (Hit.Value == V)
      return Hit.Field;
    // The first mask/shift or extend/extract pair is one field read.
    if (!Budget.canConsume(++Work))
      return {};
    Slice F{V, 0, Width, 0, false};
    Slice Whole = F;
    unsigned Depth = 0, Required = 0;
    auto Aligned = [&] {
      return !Required || (F.Begin >= F.Low && F.Begin - F.Low >= Required);
    };
    // An empty intersection is zero unless an earlier shift left
    // pending sign fill. An invalid word instead denotes an opaque field.
    auto Empty = [&]() -> Slice {
      return Required ? Slice{} : Slice{V, 0, 0, 0, false};
    };
    while (true) {
      auto Node = F.Word;
      auto Op = Ctx.op(Node);
      if (masked(Node) ||
          (Op == SymOp::Mul && Ctx.isConst(Ctx.operand(Node, 0)))) {
        // The builder canonicalizes constant left shifts to products.
        // A single set bit, not just one in the low limb, is required.
        auto Run = readRun(Index, Node);
        if (!Run.Bits && Op == SymOp::And && Budget.canConsume(Work)) {
          // The multiplier alone can discard high bits. A view
          // intersected with this particular demand is row-local.
          // Even if every bit in the first limb is zero, 64 is a
          // lower bound on the number of zeros. Never assume more.
          unsigned Limit =
              Width -
              std::min<unsigned>(Width, std::countr_zero(nativeUnits(Term)));
          bool Skipped = false;
          for (auto Y : unscaled(Term)) {
            if (Y == V && !Skipped) {
              Skipped = true;
              continue;
            }
            if (masked(Y)) {
              ++Work;
              const auto Mask = Ctx.constWords(Ctx.operand(Y, 0));
              Limit -=
                  std::min<unsigned>(Limit, std::countr_zero(Mask.front()));
            }
          }
          if (Limit <= F.Low)
            return {};
          if (Limit - F.Low < F.End - F.Begin) {
            Local = true;
            F.End = F.Begin + (Limit - F.Low);
          }
          Run = clippedRun(Index, Node, F.Begin, F.End);
          // If a live hole still removes high bits from an otherwise
          // whole word, its complement can close a full grid directly.
          if (Run.Bits && Node == V && !Run.Begin && Run.End < F.End &&
              Ctx.isVar(Ctx.operand(Node, 1)))
            return {};
          Index.Remapped |= bool(Run.Bits);
        }
        if (!Run.Bits) {
          if (Op == SymOp::And && shifted(Ctx.operand(Node, 1))) {
            Index.Remapped = true;
            if (Node == V)
              return sparseShift(Index, V, F.End);
          }
          if ((Op == SymOp::And && Ctx.width(Node) == Width) ||
              !Budget.canConsume(Work))
            return {};
          break;
        }
        if (Op == SymOp::Mul &&
            (Run.End - Run.Begin != 1 || Ctx.numOperands(Node) > Degree + 1))
          break;
        const unsigned First = std::max(F.Begin, Run.Begin);
        F.Low += First - F.Begin;
        if (Op == SymOp::Mul) {
          if (F.End <= Run.Begin)
            return Empty();
          Index.Remapped = true;
          F.Begin = First - Run.Begin;
          F.End -= Run.Begin;
        } else {
          F.Begin = First;
          F.End = std::min(F.End, Run.End);
        }
      } else if (Op == SymOp::ZExt || Op == SymOp::SExt) {
        const auto W = Ctx.width(Ctx.operand(Node, 0));
        if (Op == SymOp::SExt && F.End > W)
          break;
        if (Ctx.width(Node) == Width && Aligned())
          Whole = F;
        F.End = std::min(F.End, W);
      } else if (Op == SymOp::Extract) {
        if (Ctx.width(Ctx.operand(Node, 0)) > Width)
          break;
        const auto Offset = Ctx.node(Node).Aux;
        F.Begin += Offset;
        F.End += Offset;
      } else if (shifted(Node)) {
        const auto W = Ctx.width(Node);
        const unsigned N = Ctx.constWords(Ctx.operand(Node, 1)).front();
        const bool Sign = Op == SymOp::AShr && F.End > W - N &&
                          !zeroSign(Index, Ctx.operand(Node, 0));
        if (Sign && W < Width)
          break;
        if (F.Begin >= W - N)
          return Sign ? Slice{} : Empty();
        // An inner left shift can cancel the restoring shift, making
        // sign padding live again. The visible fill starts at a
        // positive distance from the top: Low + End - Begin <= Width.
        if (Sign)
          Required = std::max(Required, F.Begin + N - F.Low);
        F.Begin += N;
        F.End = std::min(F.End, W - N) + N;
      } else
        break;
      if (F.Begin >= F.End)
        return Empty();
      if (++Depth > 2 && !Budget.canConsume(++Work))
        return {};
      if (Op == SymOp::Mul && Ctx.numOperands(Node) > 2) {
        // An inner shift of a product shares its coefficient slot.
        // Restore the entire product as one coordinate. Extracting
        // each of its factors separately would lose carries.
        auto Factors = Ctx.operands(Node).drop_front();
        Work += Factors.size();
        if (!Budget.canConsume(Work))
          return {};
        F.Word = Ctx.mkMul(Factors);
        break;
      }
      F.Word = Ctx.operand(Node, Op == SymOp::And || Op == SymOp::Mul ? 1 : 0);
    }
    if (Ctx.width(F.Word) != Width) {
      // A low extraction may have been distributed over a modular
      // word. Its representative is exact only within these endpoints.
      const auto Op = Ctx.op(F.Word);
      if ((Op == SymOp::Add || Op == SymOp::Mul || isBitwise(Op)) &&
          !Ctx.isConst(Ctx.operand(F.Word, 0)) &&
          Ctx.numOperands(F.Word) <= Degree && Aligned() &&
          (Op == SymOp::Mul || Depth > 1 || Index.Remapped ||
           unscaled(Term).size() == 2)) {
        size_t Spare = Bytes - Storage;
        // Leave intact wrapped sums to the signed correction pass.
        Index.Remapped |= F.End < Ctx.width(F.Word);
        F.Word = widenCoordinate(Ctx, F.Word, Width, Widened, Budget, Spare);
        Bytes = Storage + Spare;
        if (!F.Word || !Budget.canConsume(Work))
          return {};
      } else {
        F = Whole;
      }
    } else if (!Aligned()) {
      return {};
    }
    // A top digit encoded by an extract of a shifted word still
    // belongs to the ordinary carry-correction pass. Repositioning
    // inside a clipped narrow word does not.
    Index.Remapped |= Local ||
                      (Depth > 2 && masked(V) && !shifted(Ctx.operand(V, 1))) ||
                      (F.Low && masked(V) && shifted(Ctx.operand(V, 1)));
    Index.HighView |=
        F.Begin && F.End == Width && masked(V) && shifted(Ctx.operand(V, 1));
    F.Signed = Required != 0;
    if (!Local)
      Hit = {V, F};
    return F;
  }

  // When different words are split at unrelated boundaries, every
  // aligned product covers a box of bit positions. With a common scale
  // K, expand its endpoints with signed counts instead of a full-width
  // coefficient at every corner. Neighbouring boxes need not use the
  // same cuts in the other coordinates.
  SymRef joinBands(SymRef Root, llvm::ArrayRef<SymRef> Terms) {
    constexpr size_t Degree = Band::Degree;
    llvm::SmallVector<Band, 4> Bands;
    const size_t Blocks = llvm::divideCeil(Words, limits::kWideMaskBlockLimbs);
    const size_t Storage = Terms.size() * sizeof(Band) + sizeof(BandIndex);
    BandIndex Index{Terms.size() * (1 + Blocks), Storage, Blocks};
    auto &Work = Index.Work;
    if (Bytes < Storage || !Budget.canConsume(Work))
      return {};
    size_t Primary = 0, MaxFields = 0;
    llvm::SmallVector<SymRef, Degree> Products;
    bool HasWholePair = false, SharedPrefix = true;
    bool Sparse = false, Underpaid = false;
    SymRef OriginRow;
    // Read an identical leading run of whole operands as one block.
    // If it differs, classify those operands normally for this row.
    // Keep both lists independent of the operand pool: restoring a
    // product inside Read can intern a previously unseen coordinate.
    llvm::SmallVector<SymRef, Degree> Prefix;
    Bands.reserve(Terms.size());
    for (auto T : Terms) {
      // A scaled, wrapped column contains its own product or sum
      // of products. Let the column pass open it before factoring.
      if (Ctx.op(T) != SymOp::Mul || unscaled(T).size() > Degree ||
          unscaled(T).size() == 1)
        return {};
      llvm::SmallVector<Slice, Degree> Fields;
      llvm::SmallVector<SymRef, Degree> Row(unscaled(T));
      llvm::ArrayRef<SymRef> Factors(Row);
      if (!Prefix.empty() && Factors.take_front(Prefix.size()).equals(Prefix)) {
        ++Work;
        for (auto V : Prefix)
          Fields.push_back({V, 0, Width, 0, false});
        Factors = Factors.drop_front(Prefix.size());
      } else if (!Bands.empty())
        SharedPrefix = false;
      SymRef Previous;
      size_t Partial = 0;
      const uint64_t Trailing = std::countr_zero(nativeUnits(T));
      uint64_t Zeros = Trailing;
      for (auto V : Factors) {
        if (V == Previous) {
          Fields.push_back(Fields.back());
        } else {
          auto F = readBand(Index, V, T);
          if (F.Word && F.Begin == F.End) {
            Zeros = Width;
            break;
          }
          if (!F.Word) {
            if (!Budget.canConsume(Work))
              return {};
            // An opaque field is still a valid full-width coordinate.
            F = {V, 0, Width, 0, false};
            Sparse |= masked(V) && Ctx.isVar(Ctx.operand(V, 1));
          }
          Fields.push_back(F);
          Previous = V;
        }
        const auto &F = Fields.back();
        Partial += F.Word != V;
        // Even an opaque operand (e.g. live AShr padding) still
        // guarantees the low zeros of its outer literal mask.
        Zeros +=
            F.Word == V && masked(V) ? std::countr_zero(nativeUnits(V)) : F.Low;
      }
      if (Zeros >= Width) {
        Index.Remapped = true;
        continue;
      }
      if (Bands.empty()) {
        size_t N = 0;
        while (N < Fields.size() && Fields[N].Word == Factors[N] &&
               !masked(Factors[N]) && Ctx.op(Factors[N]) != SymOp::SExt)
          ++N;
        Prefix.append(Factors.begin(), Factors.begin() + N);
      }
      MaxFields = std::max(Partial, MaxFields);
      // Unsplit factors are full-width intervals. Another cell may
      // partition the very same word, even within a repeated power.
      llvm::sort(Fields, [](const Slice &A, const Slice &B) {
        return A.Word < B.Word;
      });
      auto &B = Bands.emplace_back();
      B.Term = T;
      HasWholePair |= Fields.size() >= Partial + 2;
      for (auto [I, F] : llvm::enumerate(Fields)) {
        if (Ctx.width(F.Word) != Width)
          return {};
        B.Axes[I] = F.Word;
        B.Begin[I] = F.Begin;
        B.End[I] = F.End;
        B.Position += F.Begin;
        B.Padding += F.Low;
        B.NeedsAlignment |= F.Signed;
        if (Ctx.op(F.Word) == SymOp::Mul &&
            !Ctx.isConst(Ctx.operand(F.Word, 0)) &&
            Ctx.numOperands(F.Word) <= Degree) {
          Index.Remapped = true;
          if (Products.size() < Degree && !llvm::is_contained(Products, F.Word))
            Products.push_back(F.Word);
        }
      }
      if (!B.Position && !B.Padding)
        OriginRow = T;
      // A low-origin grid with a displaced high digit may still be
      // cheaper in the original packed basis. Use the low limb only
      // as a sufficient test for covering the displacement.
      B.Packed = Trailing < 64 && B.Position > B.Padding + Trailing;
      Underpaid |= B.Position > B.Padding + Trailing;
      if (B.Axes == Bands.front().Axes) {
        if (Primary + 1 != Bands.size()) {
          ++Work;
          std::swap(Bands[Primary], B);
        }
        ++Primary;
      }
    }
    if (Primary != Bands.size() && HasWholePair && !Products.empty()) {
      for (auto &B : Bands)
        if (B.restoreProduct(Ctx, Width, Products, Work))
          Primary = 0;
      if (!Budget.canConsume(Work))
        return {};
    }
    if (((Index.HighView && (!OriginRow || !Underpaid)) ||
         (Bands.size() == 2 && Bands[0].Position && Bands[1].Position)) &&
        (Primary == Bands.size() || Bands.size() == 2) && !Bands.empty() &&
        llvm::all_of(Bands, [](const Band &B) { return !B.Axes[2]; }))
      Index.Remapped = true;
    if (!MaxFields && !Index.Remapped)
      return {};
    // A table with just one in-place digit per row can be a profile
    // of disjoint masks with different coefficients.
    if (!Index.Remapped && MaxFields == 1 && Primary == Bands.size() &&
        llvm::all_of(Bands,
                     [](const Band &B) { return B.Position == B.Padding; }))
      Index.Remapped = true;
    // Only sort the remainder when independent grids are interleaved.
    // Ordinary mixed products still need the budget for factoring.
    if (Bands.size() != Primary) {
      if (!Index.Remapped) {
        if (Sparse)
          if (auto P =
                  completeMaskedRows(Root, Bands, OriginRow, Storage, Work))
            return P;
        if (Primary == 1 && SharedPrefix && MaxFields == 1)
          return Root;
        return {};
      }
      // Several incomplete tables with holes may preserve almost
      // every row. Reserve a projection and one factor scan. Otherwise
      // factor the original digits before their shared masks are lost.
      if (Sparse) {
        size_t Edges = 0;
        for (auto T : Terms)
          Edges += 1 + Ctx.numOperands(T);
        if (!Budget.canConsume(Work + Edges * (Words + 1)))
          return {};
      }
      auto Others = llvm::MutableArrayRef(Bands).drop_front(Primary);
      // Restoring products often makes the remaining axes identical.
      if (!llvm::all_of(Others, [&](const Band &B) {
            return B.Axes == Others.front().Axes;
          })) {
        Work += Others.size() * llvm::Log2_64_Ceil(Others.size());
        if (!Budget.canConsume(Work))
          return {};
        llvm::sort(Others, [](const Band &A, const Band &B) {
          return A.Axes < B.Axes;
        });
      }
    }
    if (Index.Remapped) {
      if (!Budget.canConsume(Work))
        return {};
      Budget.consume(Work);
      Work = 0;
    }
    auto Joined = foldGroups(Bands, Terms.size(), Storage, Work, Index.Remapped,
                             MaxFields > 1 && OriginRow ? Root : SymRef{});
    if (!Joined && Index.Remapped)
      return Root;
    return Joined;
  }

  // Try the same complete grid with one opaque input in each
  // damaged row replaced by the missing coordinate. This is only a
  // proposal. Prove the complete grid and retain each exact difference
  // (expected - actual) with all its original companion factors.
  SymRef completeMaskedRows(SymRef Root, llvm::MutableArrayRef<Band> Bands,
                            SymRef Origin, size_t Storage, size_t Work) {
    auto Hole = [&](SymRef V) {
      return V && masked(V) && Ctx.isVar(Ctx.operand(V, 1));
    };
    auto Model = llvm::find_if(
        Bands, [&](const Band &B) { return llvm::none_of(B.Axes, Hole); });
    if (Model == Bands.end())
      return {};
    auto Scale = [&](SymRef T) {
      const auto V = Ctx.operand(T, 0);
      return Ctx.isConst(V) ? V : SymRef{};
    };
    const auto K = Origin ? Scale(Origin) : SymRef{};
    struct Repair {
      SymRef Term, Field, Word, Expected;
    };
    llvm::SmallVector<Repair, 2> Repairs;
    Work += Bands.size() + 1 + (Model - Bands.begin());
    const size_t Scratch = (sizeof(Repair) + sizeof(SymRef)) * Bands.size() +
                           4 * Words * sizeof(uint64_t);
    if (!Budget.canConsume(Work) || Scratch > Bytes - Storage)
      return {};
    Storage += Scratch;
    size_t Cost = 0;
    SymRef Proposed;
    for (auto &B : Bands) {
      if (B.Axes == Model->Axes)
        continue;
      auto It = llvm::find_if(B.Axes, Hole);
      if (It == B.Axes.end())
        return {};
      const size_t I = It - B.Axes.begin();
      const auto Field = *It;
      if (B.Begin[I] || B.End[I] != Width ||
          !llvm::is_contained(unscaled(B.Term), Field))
        return {};
      // The sorted multisets must differ by exactly this one field.
      auto J = B.Axes.begin();
      SymRef Word;
      for (auto X : Model->Axes) {
        if (!X)
          break;
        if (J == It)
          ++J;
        if (J != B.Axes.end() && X == *J)
          ++J;
        else if (!Word && Ctx.isVar(X))
          Word = X;
        else
          return {};
      }
      if (!Word)
        return {};
      B.insertWhole(I, Word, Width);
      if (B.Axes != Model->Axes)
        return {};
      Cost += 2 * Words + Ctx.numOperands(B.Term);
      if (!Budget.canConsume(Work + Cost))
        return {};
      auto Actual = Scale(B.Term);
      auto &Fix = Repairs.emplace_back(B.Term, Field, Word, Actual);
      // A displaced high bit in an otherwise in-place column can
      // spoil a common weight. Try the origin unit with the observed
      // power of two, including any repeated copies. No truncation of
      // the actual weight is allowed in the correction.
      if (Origin && K != Actual && B.Position && B.Position == B.Padding) {
        const auto Low = coefficient(Origin).trailingZeros();
        const auto Z = coefficient(B.Term).trailingZeros();
        if (Z >= Low) {
          auto D = K;
          if (Z > Low) {
            auto Base = K ? Ctx.constValue(K) : llvm::APInt(Width, 1);
            Base <<= Z - Low;
            D = Ctx.mkConst(Base);
          }
          Fix.Expected = D;
        }
      }
      // Keep the provisional term in sync with its axes. Even a
      // projection that falls back to the input must return the
      // complete row: its exact residual is subtracted below.
      llvm::SmallVector<SymRef, Band::Degree + 1> Factors(unscaled(B.Term));
      *llvm::find(Factors, Field) = Word;
      if (Fix.Expected)
        Factors.push_back(Fix.Expected);
      Proposed = B.Term = Ctx.mkMul(Factors);
    }
    auto Full = foldGroups(Bands, Bands.size(), Storage, Work + Cost, false);
    if (!Full)
      return {};
    // If every other row vanished, the original damaged row is
    // already its own exact correction.
    if (Repairs.size() == 1 && Full == Proposed)
      return Repairs.front().Term;
    llvm::SmallVector<SymRef, 2> Differences;
    for (auto [Term, Field, Word, D] : Repairs) {
      auto C = Scale(Term);
      llvm::SmallVector<SymRef, Band::Degree + 1> Args(unscaled(Term));
      auto It = llvm::find(Args, Field);
      if (C != D) {
        auto A = C ? Ctx.mkMul(C, Field) : Field;
        auto E = D ? Ctx.mkMul(D, Word) : Word;
        if (Repairs.size() == 1) {
          *It = Ctx.mkSub(A, E);
          return Ctx.mkAdd(Full, Ctx.mkMul(Args));
        }
        *It = Ctx.mkSub(E, A);
      } else {
        if (Word == Ctx.operand(Field, 1)) {
          auto Mask = Ctx.constValue(Ctx.operand(Field, 0));
          Mask.flipAllBits();
          *It = Ctx.mkAnd(Word, Ctx.mkConst(Mask));
        } else
          *It = Ctx.mkSub(Word, Field);
        if (C)
          Args.push_back(C);
      }
      Differences.push_back(Ctx.mkMul(Args));
    }
    if (Differences.size() > 1) {
      Bytes -= Storage;
      auto Adjustment = factor(Ctx.mkAdd(Differences), 0, true);
      // Pull shared whole factors out of the correction before
      // spending the remaining budget on the original table.
      auto Repaired = factor(Ctx.mkSub(Full, Adjustment), 0, true);
      // Several independent adjustments can obscure a factor that
      // was shared across the original rows.
      auto Factored = factor(Root, 0, true);
      Bytes += Storage;
      return readingScore(Ctx, Factored) < readingScore(Ctx, Repaired)
                 ? Factored
                 : Repaired;
    }
    const auto Correction = Differences.front();
    if (Ctx.op(Full) != SymOp::Mul || Ctx.op(Correction) != SymOp::Mul)
      return Ctx.mkSub(Full, Correction);
    // Extract the shared coefficient and any copies of the original
    // word before negation obscures their common scale.
    const auto Word = Repairs.front().Word;
    llvm::SmallVector<SymRef, Band::Degree + 1> Product(Ctx.operands(Full));
    llvm::SmallVector<SymRef, Band::Degree + 1> Args(Ctx.operands(Correction));
    llvm::SmallVector<SymRef, Band::Degree + 1> Common;
    if (Ctx.isConst(Args.front()) && Args.front() == Product.front()) {
      Common.push_back(Args.front());
      Args.erase(Args.begin());
      Product.erase(Product.begin());
    }
    const auto Copies = llvm::count(Args, Word);
    if (Copies && llvm::count(Product, Word) > Copies &&
        size_t(Copies) < Args.size()) {
      Common.append(Copies, Word);
      const auto It = llvm::find(Product, Word);
      Product.erase(It, It + Copies);
      llvm::erase(Args, Word);
    }
    if (Common.empty())
      return Ctx.mkSub(Full, Correction);
    Common.push_back(Ctx.mkSub(Ctx.mkMul(Product), Ctx.mkMul(Args)));
    return Ctx.mkMul(Common);
  }

  size_t cellCost(size_t Degree) const { return Degree + Words * (Degree + 1); }

  size_t expansionCost(size_t Rows, size_t Degree) const {
    // One literal and corner per row, then room to project the
    // original cell and factor its operands if the expansion grows.
    return Rows *
           (1 + Words + Words * (1 + Degree) + kFactorPasses * (2 + Degree));
  }

  // A compound axis can hide cancellations between the ends of
  // its fields. Only inspect the shifts if the complete grid failed.
  // One missing shift needs a single residual. Several need the
  // ordinary transfer matrix and its original coefficient basis.
  bool prepareTransfer(SymRef Root, llvm::MutableArrayRef<Band> Bands,
                       llvm::ArrayRef<SymRef> Axes, size_t Work) {
    if (!Root || Axes.size() != 2 ||
        !(simpleWord(Ctx, Axes[0]) || simpleWord(Ctx, Axes[1])))
      return false;
    const auto Need = Work + expansionCost(Bands.size(), Axes.size());
    if (!Budget.canConsume(Need) ||
        readingCost(Ctx, Root) > (Budget.available() - Need) / kFactorPasses)
      return false;
    bool Missing = false;
    for (auto &B : Bands) {
      if (B.Position <= B.Padding)
        continue;
      Work += Words;
      if (B.Position > B.Padding + coefficient(B.Term).trailingZeros()) {
        if (Missing)
          return false;
        Missing = true;
        B.Compensate = B.Position < Width;
      }
    }
    return Budget.consume(Work);
  }

  SymRef foldGroups(llvm::MutableArrayRef<Band> Rest, size_t Rows,
                    size_t Storage, size_t Work, bool Remapped,
                    SymRef MixedRoot = {}) {
    constexpr size_t Degree = Band::Degree;
    bool Reduced = Rest.size() != Rows;
    llvm::SmallVector<SymRef, 4> Results;
    size_t Capacity = Rows;
    Results.reserve(Rows);
    while (!Rest.empty()) {
      size_t N = 1;
      while (N < Rest.size() && Rest[N].Axes == Rest.front().Axes)
        ++N;
      auto Group = Rest.take_front(N);
      Rest = Rest.drop_front(N);
      llvm::SmallVector<SymRef, Degree + 1> Axes;
      unsigned Count = 0;
      for (auto W : Group.front().Axes) {
        if (!W)
          break;
        if (!maskable(W)) {
          Axes.clear();
          break;
        }
        Axes.push_back(W);
        if (Ctx.op(W) == SymOp::Mul) {
          if (Ctx.isConst(Ctx.operand(W, 0)) ||
              Ctx.numOperands(W) > Degree - Count) {
            Axes.clear();
            break;
          }
          Count += Ctx.numOperands(W);
        } else if (++Count > Degree) {
          Axes.clear();
          break;
        }
      }
      // For a remapped pair, an uncompensated packed field stays
      // outside the weighted sum. The other row cannot cancel alone.
      if (N < 2 || Axes.empty() ||
          (Remapped && N == 2 && Words > 1 &&
           (Group.front().Packed || Group.back().Packed))) {
        for (auto &B : Group) {
          auto Term = Axes.empty() ? B.Term : projectCell(B, Axes, Storage);
          Results.push_back(Term);
          Reduced |= Term != B.Term;
        }
        continue;
      }
      llvm::SmallVector<Band::Run, Degree / 2> Runs;
      unsigned Permutations = 1;
      for (unsigned I = 0, J; I < Axes.size(); I = J) {
        for (J = I + 1; J < Axes.size() && Axes[J] == Axes[I]; ++J)
          Permutations *= J - I + 1;
        if (J > I + 1)
          Runs.emplace_back(I, J);
      }
      if (auto P = joinGrid(Group, Axes, Runs, Permutations, Storage, Work)) {
        Results.push_back(P);
        Reduced = true;
        continue;
      }
      if (!Remapped && !prepareTransfer(MixedRoot, Group, Axes, Work))
        return {};
      const auto Start = Results.size();
      // Keep space for every unvisited input; even a failed expansion
      // must be able to reproduce the original remaining rows.
      if (Capacity == Rows) {
        const auto Slots =
            (limits::kMaxPolynomialCofactorTerms - Rows) * sizeof(SymRef);
        if (Slots <= Bytes - Storage) {
          Storage += Slots;
          Capacity = limits::kMaxPolynomialCofactorTerms;
          Results.reserve(Capacity);
        }
      }
      const auto Limit = Capacity - Rest.size();
      // Native weights can cancel without materializing any products.
      // An uncompensated packed row, however, survives the corner walk.
      // Allow for building the other cells as well as projecting the
      // original table before opening a partial expansion.
      const auto Base = expansionCost(N, Axes.size());
      bool Enough = Budget.canConsume(Base);
      if (Words == 1 && !Budget.canConsume(Base + N * cellCost(Axes.size()))) {
        const size_t Fixed = llvm::count_if(
            Group, [](const Band &B) { return B.Packed && !B.Compensate; });
        Enough = !Fixed ||
                 Budget.canConsume(Base + (N - Fixed) * cellCost(Axes.size()));
      }
      // With several candidate origins the common-scale check had
      // to stop before inspecting the weights. They may still collapse.
      const bool Expanded =
          (Enough ||
           llvm::count_if(Group, [](const Band &B) { return !B.Position; }) >
               1) &&
          weightedGrid(Group, Axes, Runs, Storage, Results, Limit);
      if (Expanded && Results.size() - Start < Group.size()) {
        Reduced = true;
        continue;
      }
      size_t Size = 0;
      for (auto &B : Group) {
        auto T = projectCell(B, Axes, Storage);
        Size = llvm::SaturatingAdd(Size, readingCost(Ctx, T));
        Reduced |= T != B.Term;
        B.Term = T;
      }
      if (Expanded) {
        size_t Cost = Results.size() - Start - Group.size();
        for (auto T : llvm::ArrayRef(Results).drop_front(Start))
          Cost = llvm::SaturatingAdd(Cost, readingCost(Ctx, T));
        if (Size >= Cost) {
          Reduced = true;
          continue;
        }
      }
      Results.resize(Start);
      for (const auto &B : Group)
        Results.push_back(B.Term);
    }
    if (!Reduced)
      return {};
    if (Results.size() == 1)
      return Results.front();
    return Results.empty() ? Ctx.mkZero(Width) : Ctx.mkAdd(Results);
  }

  // When only the top bit of the origin survives, the other row
  // may carry a different weight. A single displaced coordinate
  // selects another bit of the same word; all other low bits agree.
  SymRef joinTopPair(const Band &High, llvm::ArrayRef<SymRef> Axes,
                     size_t Storage, size_t Work) {
    const size_t Cost = Work + 3 * Words + Axes.size();
    if (!High.Position || High.Position >= Width ||
        3 * Words * sizeof(uint64_t) > Bytes - Storage ||
        !Budget.canConsume(Cost))
      return {};
    size_t I = 0;
    while (I < Axes.size() && High.Begin[I] != High.Position)
      ++I;
    if (I == Axes.size()) {
      // More than one displaced coordinate: keep them independent.
      // The entire origin can still vanish on its own.
      for (auto V : Axes)
        if (Ctx.isConstZero(conditionedBit(Ctx, V, Axes))) {
          Budget.consume(Cost);
          return projectCell(High, Axes, Storage);
        }
      return {};
    }
    const auto Zeros = High.Padding + coefficient(High.Term).trailingZeros();
    if (Zeros >= Width)
      return {};
    auto X = Axes[I];
    const unsigned Live = Width - unsigned(Zeros);
    const bool Repeated = llvm::count(Axes, X) > 1;
    if (High.End[I] - High.Begin[I] < Live) {
      // A clipped digit does not include the rest of the shifted
      // word. When every peer is a single low bit, multiply their
      // conjunction by exactly that digit. A repeated X in the gate
      // already supplies the origin's low X bit.
      if (!Repeated || High.NeedsAlignment || Width > 64 ||
          !llvm::all_of(Axes, [&](SymRef V) { return Ctx.isVar(V); }))
        return {};
      llvm::SmallVector<SymRef, Band::Degree> Gate;
      for (auto [J, V] : llvm::enumerate(Axes)) {
        if (I == J)
          continue;
        if (High.End[J] != 1)
          return {};
        Gate.push_back(V);
      }
      const size_t Needed = Cost + Gate.size() + 8;
      if (Bytes - Storage < (Gate.size() + 9) * sizeof(SymRef) ||
          !Budget.canConsume(Needed))
        return {};
      Budget.consume(Needed);
      Gate.push_back(Ctx.mkOne(Width));
      auto K = Ctx.operand(High.Term, 0);
      auto C = Ctx.isConst(K) ? Ctx.constValue(K) : llvm::APInt(Width, 1);
      C <<= unsigned(High.Padding);
      const unsigned P = High.Begin[I], End = High.End[I];
      // Pay as much of the displacement as the coefficient permits.
      unsigned Offset = std::min(P, C.countr_zero());
      C.lshrInPlace(Offset);
      auto Source =
          P == Offset ? X : Ctx.mkLShr(X, Ctx.mkConst(Width, P - Offset));
      auto M = llvm::APInt::getBitsSet(Width, Offset, End - P + Offset);
      auto Digit = Ctx.mkAnd(Source, Ctx.mkConst(M));
      auto Top = Ctx.mkConst(llvm::APInt::getSignMask(Width));
      return Ctx.mkMul(Ctx.mkAnd(Gate),
                       Ctx.mkAdd(Top, Ctx.mkMul(Ctx.mkConst(C), Digit)));
    }
    if (Ctx.op(X) == SymOp::Xor && Ctx.numOperands(X) > Band::Degree)
      return {};
    size_t WorkNeeded = Cost;
    if (Live > 1)
      for (size_t J = 0; J < Axes.size(); ++J)
        if (J != I && High.End[J] < Live)
          WorkNeeded += Words;
    if (!Budget.canConsume(WorkNeeded))
      return {};
    Budget.consume(WorkNeeded);
    auto Bit = [&] { return Ctx.mkLShr(X, Ctx.mkConst(Width, High.Position)); };
    auto Top = Ctx.mkConst(llvm::APInt::getSignMask(Width));
    // A second copy of X forces its low bit to one; keep all copies
    // in the high row where additional bits may still be observable.
    auto Parity = Repeated ? SymRef{} : conditionedBit(Ctx, X, Axes);
    llvm::SmallVector<SymRef, Band::Degree + 1> Factors(Axes);
    if (Live > 1) {
      // Any nonempty prefix preserves the origin bit. Keep short
      // companion fields at their actual precision in the other row.
      for (size_t J = 0; J < Axes.size(); ++J)
        if (J != I && High.End[J] < Live) {
          auto Mask =
              Ctx.mkConst(llvm::APInt::getLowBitsSet(Width, High.End[J]));
          Factors[J] = Ctx.mkAnd(Axes[J], Mask);
        }
      auto Scale = Ctx.operand(High.Term, 0);
      auto C =
          Ctx.isConst(Scale) ? Ctx.constValue(Scale) : llvm::APInt(Width, 1);
      C <<= unsigned(High.Padding);
      auto Low = Repeated ? Top : Ctx.mkMul(Top, Parity);
      // Re-align a suffix directly for an exact positive or negative
      // unit weight. All other weights must retain their low digits.
      if (C.countr_zero() == High.Position &&
          (C.isPowerOf2() || C.isNegatedPowerOf2())) {
        auto Mask = llvm::APInt::getBitsSetFrom(Width, High.Position);
        auto Field = Ctx.mkAnd(X, Ctx.mkConst(Mask));
        Factors[I] =
            C.isPowerOf2() ? Ctx.mkAdd(Low, Field) : Ctx.mkSub(Low, Field);
      } else
        Factors[I] = Ctx.mkAdd(Low, Ctx.mkMul(Ctx.mkConst(C), Bit()));
    } else if (High.Position == Width - 1 &&
               (Repeated || Ctx.isConstZero(Parity)) &&
               (!Repeated || Ctx.op(X) != SymOp::Not ||
                maskable(Ctx.operand(X, 0))))
      Factors[I] = Ctx.mkAnd(Top, Repeated ? Ctx.mkNot(X) : X);
    else {
      Factors[I] = Repeated ? Ctx.mkNot(Bit()) : Ctx.mkXor(Parity, Bit());
      Factors.push_back(Top);
    }
    return Ctx.mkMul(Factors);
  }

  // Two adjacent fields can have different signed weights. All the
  // other coordinates must be complete at the precision of their own
  // row. Moving the cut through repeated axes is just a permutation.
  SymRef joinAdjacent(const Band &Low, const Band &High,
                      llvm::ArrayRef<SymRef> Axes, unsigned Live, size_t Work) {
    const auto Cut = High.Position;
    const auto Cost = Work + 2 * Axes.size() + 3;
    if (Width > 64 || !Cut || Cut >= Live || !Budget.canConsume(Cost))
      return {};
    auto Z = coefficient(High.Term).trailingZeros() + High.Padding;
    if (Z < Cut || Z >= Width)
      return {};
    SymRef X;
    bool Projected = false;
    for (size_t I = 0; I < Axes.size(); ++I) {
      if (High.End[I] - High.Begin[I] < Width - Z)
        return {};
      if (Low.End[I] < Live) {
        if (X || Low.End[I] != Cut)
          return {};
        X = Axes[I];
      } else
        Projected |= Low.End[I] != Width;
      Projected |= High.End[I] != Width;
    }
    // When only the split itself is masked the full line solver
    // can also exploit relations between the two weights.
    if (!X || !Projected)
      return {};
    size_t I = 0;
    while (I < Axes.size() && High.Begin[I] != Cut)
      ++I;
    if (I == Axes.size() || X != Axes[I])
      return {};
    Budget.consume(Cost);
    auto K =
        llvm::APInt(Width, nativeUnits(Low.Term)).shl(unsigned(Low.Padding));
    auto Q = llvm::APInt(Width, nativeUnits(High.Term))
                 .shl(unsigned(High.Padding))
                 .lshr(unsigned(Cut));
    trimWeight(Q, Width - Cut);
    // K*low + Q*high = Q*X + (K-Q)*low = K*X + (Q-K)*high.
    // If both weights agree after the cut there is no correction;
    // use the low weight even when the short upper residue is a unit.
    llvm::SmallVector<SymRef, Band::Degree + 1> Factors(Axes);
    if ((Q - K).countr_zero() >= Width - Cut) {
      Factors.push_back(Ctx.mkConst(K));
      return Ctx.mkMul(Factors);
    }
    const bool Prefix = Q.isOne() || Q.isAllOnes();
    auto Mask = llvm::APInt::getLowBitsSet(Width, unsigned(Cut));
    auto D = Prefix ? K - Q : Q - K;
    if (!Prefix)
      trimWeight(D, Width - Cut);
    auto Field = Ctx.mkAnd(X, Ctx.mkConst(Prefix ? Mask : ~Mask));
    Factors[I] = Ctx.mkAdd(Ctx.mkMul(Ctx.mkConst(Prefix ? Q : K), X),
                           Ctx.mkMul(Ctx.mkConst(D), Field));
    return Ctx.mkMul(Factors);
  }

  SymRef joinGrid(llvm::MutableArrayRef<Band> Bands,
                  llvm::SmallVectorImpl<SymRef> &Axes,
                  llvm::ArrayRef<Band::Run> Runs, unsigned Permutations,
                  size_t Storage, size_t &IndexWork) {
    size_t Work = IndexWork;
    const size_t Blocks = llvm::divideCeil(Words, limits::kWideMaskBlockLimbs);
    SymRef Origin;
    unsigned OriginPadding = 0, LastCut = 0;
    bool CoversTop = false, InPlace = false;
    size_t Corners = 0;
    for (const auto &B : Bands) {
      unsigned Cuts = 0;
      for (size_t I = 0; I < Axes.size(); ++I) {
        if (B.End[I] != Width) {
          ++Cuts;
          LastCut = std::max(LastCut, B.End[I]);
        }
      }
      CoversTop |= Cuts == 0;
      Corners += size_t(1) << Cuts;
      InPlace |= B.Padding != 0;
      if (!B.Position) {
        if (Origin || B.Padding >= Width)
          return {};
        Origin = B.Term;
        OriginPadding = unsigned(B.Padding);
      }
    }
    if (!Origin)
      return {};
    Band::Counts Balance;
    constexpr size_t Entry =
        sizeof(decltype(Balance)::value_type) + 4 * sizeof(void *);
    if (Corners > (Bytes - Storage) / Entry ||
        !Budget.canConsume(Work + Bands.size()))
      return {};
    const unsigned Zeros = coefficient(Origin).trailingZeros();
    if (Zeros >= Width - OriginPadding)
      return {};
    const unsigned Live = Width - OriginPadding - Zeros;
    if (Bands.size() == 2) {
      auto &Low = Bands[Bands.front().Position ? 1 : 0];
      auto &High = Bands[Bands.front().Position ? 0 : 1];
      if (auto P = Live == 1 ? joinTopPair(High, Axes, Storage, Work)
                             : joinAdjacent(Low, High, Axes, Live, Work))
        return P;
    }
    // At the last cut in every word, only a cell reaching the top on
    // every axis can contribute. If that point is live but uncovered,
    // leave the budget for partial factoring rather than expanding it.
    if (!CoversTop && uint64_t(LastCut) * Axes.size() < Live)
      return {};
    // The pair attempt can intern a node even on a miss. Obtain the
    // coefficient's pool view only after it has finished.
    const auto K = coefficient(Origin);
    // The low word of the odd part of K suffices to propose a count:
    // at most 8! permutations, possibly fewer observable bits. The
    // product of a count and all corner choices fits in a signed word.
    const uint32_t Inverse = Runs.empty() ? 1
                                          : llvm::APInt(32, K.lowPart(Zeros))
                                                .multiplicativeInverse()
                                                .getZExtValue();
    // Evaluate the low limb at all-ones inputs to reject incomplete
    // in-place grids before spending the fallback's budget. Passing this
    // filter proves nothing: the full limb and corner checks still follow.
    uint64_t Residue = Axes.size() % 2 ? 1 : UINT64_MAX;
    if (OriginPadding)
      Work += Blocks;
    bool Scratch = false;
    for (auto &B : Bands) {
      auto T = B.Term;
      const auto C = coefficient(T);
      if (B.Position >= Live) {
        // A complete grid may retain dead high cells. Check the actual
        // scale, not the one predicted by an assumed reconstruction.
        if (B.Padding + C.trailingZeros() < Width)
          return {};
        continue;
      }
      if (B.Padding >= Width)
        return {};
      const auto A = B.alignment(Width, OriginPadding);
      if (!Runs.empty()) {
        B.Copies = (C.lowPart(A.Expected + Zeros, A.Actual) * Inverse) &
                   llvm::maskTrailingOnes<uint32_t>(
                       std::min(32u, Live - unsigned(B.Position)));
        if (!B.Copies || B.Copies > Permutations)
          return {};
        if (!std::has_single_bit(B.Copies) && !K.Data.empty()) {
          Scratch = true;
          Work += Blocks;
        }
      }
      if (InPlace && B.Position < 64) {
        uint64_t Weight = B.Copies;
        for (size_t D = 0; D < Axes.size(); ++D) {
          auto High = llvm::maskTrailingOnes<uint64_t>(std::min(64u, B.End[D]));
          Weight *= High ^ llvm::maskTrailingOnes<uint64_t>(B.Begin[D]);
        }
        Residue += Weight;
      }
      const auto J = A.Expected / 64;
      const auto Mask =
          llvm::maskTrailingOnes<uint64_t>(std::min(64u, A.Bits - 64 * J));
      if (((C.shifted(J, A.Actual) ^ (K.shifted(J, A.Expected) * B.Copies)) &
           Mask) != 0)
        return {};
      // Reject a mismatched high boundary before allocating the
      // balance. The full comparison below is still mandatory.
      const auto Last = (A.Bits - 1) / 64;
      if (J < Last && std::has_single_bit(B.Copies) &&
          ((C.shifted(Last, A.Actual) ^
            K.shifted(Last, size_t(A.Expected) + std::countr_zero(B.Copies))) &
           llvm::maskTrailingOnes<uint64_t>(A.Bits - 64 * Last)))
        return {};
    }
    if (InPlace &&
        (Residue & llvm::maskTrailingOnes<uint64_t>(std::min(64u, Live))))
      return {};
    const size_t Temporary =
        (unsigned(Scratch) + unsigned(OriginPadding != 0)) * Words *
        sizeof(uint64_t);
    if (Temporary > Bytes - Storage - Corners * Entry ||
        !Budget.canConsume(Work + Bands.size()))
      return {};
    Budget.consume(Work);
    // If the balance fails, a weighted expansion reuses this index.
    IndexWork = 0;
    llvm::SmallVector<uint64_t, 4> Scaled;
    Balance[Band::Point{}] = -1;
    for (auto &B : Bands) {
      auto T = B.Term;
      if (B.Position >= Live)
        continue;
      if (T != Origin && !B.matches(K, coefficient(T),
                                    B.alignment(Width, OriginPadding), Scaled))
        return {};
      if (!B.addCorners(Axes, Runs, Live, Budget,
                        [&](const auto &Point, int64_t Count) {
                          Balance[Point] += Count;
                          return true;
                        }))
        return {};
    }
    // Merged columns can fall out of the word before any individual
    // permutation would. Test divisibility at each surviving point.
    for (const auto &[P, Count] : Balance) {
      if (!Count)
        continue;
      unsigned Bits = Live;
      for (auto Start : P)
        Bits -= Start;
      if (unsigned(std::countr_zero(uint64_t(Count))) < Bits)
        return {};
    }
    const auto First = Ctx.operand(Origin, 0);
    if (OriginPadding) {
      auto Weight =
          Ctx.isConst(First) ? Ctx.constValue(First) : llvm::APInt(Width, 1);
      Weight <<= OriginPadding;
      Axes.push_back(Ctx.mkConst(Weight));
    } else if (Ctx.isConst(First))
      Axes.push_back(First);
    return Ctx.mkMul(Axes);
  }

  // A small OR can lose an arm when masked. Applying the same mask
  // to each surviving arm may flatten an arbitrarily large conjunction.
  bool reserveDigitMask(SymRef Word) {
    if (masked(Word))
      Word = Ctx.operand(Word, 1);
    return Ctx.op(Word) != SymOp::Or || simpleWord(Ctx, Word) ||
           reserveProjection(Word);
  }

  // If K supplies the entire displacement, move the digit back into
  // its source word. Require a unit or a scale already present in
  // another row. Padding counts only guaranteed zeros from the other
  // factors, never from the digit.
  SymRef paidMask(SymRef F, llvm::APInt &K, unsigned Padding,
                  uint64_t Shared = 0) {
    if (Width > 64 || K[0] || Padding >= Width)
      return {};
    const auto Op = Ctx.op(F);
    const bool Shift = shifted(F);
    if (!Shift && Op != SymOp::SExt && Op != SymOp::ZExt)
      return {};
    auto D = Ctx.operand(F, 0);
    if (Shift ? Ctx.width(Ctx.operand(F, 1)) > 64 : Ctx.op(D) != SymOp::Extract)
      return {};
    auto X = Shift ? D : Ctx.operand(D, 0);
    const auto Offset =
        Shift ? Ctx.constWords(Ctx.operand(F, 1)).front() : Ctx.node(D).Aux;
    const unsigned Zeros = K.countr_zero();
    if (!Offset || Offset > Zeros || Zeros >= Width - Padding ||
        Ctx.width(X) != Width || !maskable(X))
      return {};
    const unsigned P = Offset, N = Shift ? Width - P : Ctx.width(D);
    const unsigned Live = Width - Padding - Zeros;
    // AShr fill is dead because P <= Zeros. A shorter signed digit
    // may still expose its fill; a single signed bit is minus that bit.
    const bool Negate = Op == SymOp::SExt && N < Live;
    if (Negate && N != 1)
      return {};
    auto Scale = K.lshr(P);
    if (Negate)
      Scale.negate();
    const unsigned Bits = Width - Padding - P;
    trimWeight(Scale, Bits);
    if (!Scale.isOne() && !Scale.isAllOnes()) {
      if (!Shared)
        return {};
      // The restored mask supplies P low zeros. Only the low Bits of
      // this quotient survive, even when the other row has a different
      // mask. Keep that row's *full* coefficient outside the sum.
      const uint64_t Q = Scale.getZExtValue();
      const uint64_t Keep = llvm::maskTrailingOnes<uint64_t>(Bits);
      if (!((Q - Shared) & Keep))
        Scale = llvm::APInt(Width, Shared);
      else if (!((Q + Shared) & Keep))
        Scale = -llvm::APInt(Width, Shared);
      else
        return {};
    }
    if (!reserveDigitMask(X) || !Budget.canConsume(2))
      return {};
    Budget.consume(2);
    auto M = llvm::APInt::getBitsSet(Width, P, N >= Live ? Width : P + N);
    auto V = Ctx.mkAnd(X, Ctx.mkConst(M));
    // Keep the restored low zeros explicit for parity and deduplication.
    if (!masked(V) || unsigned(std::countr_zero(nativeUnits(V))) < P)
      return {};
    K = std::move(Scale);
    return V;
  }

  // When expansion would grow an incomplete table, remove shifts and
  // dead masks independently in each aligned cell.
  SymRef projectCell(const Band &B, llvm::ArrayRef<SymRef> Axes,
                     size_t Storage) {
    if (2 * Words * sizeof(uint64_t) > Bytes - Storage ||
        !Budget.canConsume(Words))
      return B.Term;
    Budget.consume(Words);
    const uint64_t Zeros = coefficient(B.Term).trailingZeros() + B.Padding;
    if (Zeros >= Width)
      return Ctx.mkZero(Width);
    // The coefficient and low padding pay for Position bits of right
    // shifts. If a gap remains, keep that many actual logical shifts.
    // This is not valid for a field relying on restored sign padding.
    const auto Paid = std::min(Zeros, B.Position);
    uint64_t Gap = B.Position - Paid;
    if (Gap && B.NeedsAlignment)
      return B.Term;
    const auto First = Ctx.operand(B.Term, 0);
    auto C = Ctx.isConst(First) ? Ctx.constValue(First) : llvm::APInt(Width, 1);
    if (Paid > B.Padding)
      C.lshrInPlace(unsigned(Paid - B.Padding));
    else
      C <<= unsigned(B.Padding - Paid);
    unsigned Remaining = unsigned(Paid);
    llvm::SmallVector<SymRef, Band::Degree + 1> Terms(1);
    const unsigned Live = Width - unsigned(Zeros);
    // Prefer one complete suffix over shifting several masked fields.
    // Any distribution of Gap over the low zeros is exact.
    size_t FirstDrop = 0;
    if (Gap)
      for (size_t I = 0; I < Axes.size(); ++I) {
        if (B.Begin[I] < Gap)
          continue;
        if (B.End[I] == Width || B.End[I] - B.Begin[I] >= Live) {
          FirstDrop = I;
          break;
        }
        if (Ctx.isVar(Axes[I]))
          FirstDrop = I;
      }
    for (size_t I = 0; I < Axes.size(); ++I) {
      auto V = Axes[I];
      const auto Start = B.Begin[I];
      if (!Start && B.End[I] == Width) {
        // A mask may itself reserve a projection. Keep the live
        // band index and the two working coefficients out of its pool.
        const size_t Held = Storage + 2 * Words * sizeof(uint64_t);
        Bytes -= Held;
        auto M = paidMask(V, C, Remaining);
        Bytes += Held;
        if (M)
          V = M;
      }
      // An opaque masked word (e.g. a sign-filled slice) can still
      // supply low zeroes not counted by a source displacement.
      if (!Start && masked(V)) {
        unsigned Z = std::countr_zero(nativeUnits(V));
        if (Z >= Width - Remaining)
          return Ctx.mkZero(Width);
        Remaining += Z;
      }
      if (!Start && Live == 1 && squareAxis(V))
        V = Ctx.operand(V, 0);
      auto End = B.End[I] - Start >= Live ? Width : B.End[I];
      // If a and b agree on d nonempty low bits, a+b is even and
      // a^2-b^2 vanishes through d+1. Each doubling of a repeated
      // power therefore restores one extra bit of the word.
      if (!Start && End != Width && Axes.size() > 1) {
        unsigned Copies = 0;
        for (size_t J = 0; J < Axes.size(); ++J)
          Copies += Axes[J] == V && !B.Begin[J] && B.End[J] == End;
        if (unsigned(std::countr_zero(Copies)) >= Live - End)
          End = Width;
      }
      unsigned Drop = I < FirstDrop ? 0 : std::min<uint64_t>(Start, Gap);
      Gap -= Drop;
      if (Drop && Drop < Start && (End == Width || Ctx.isVar(V))) {
        // Taking the whole suffix with one shift instead of masking
        // before a partial shift returns the unused scale to C.
        C <<= Start - Drop;
        Remaining -= Start - Drop;
        Drop = Start;
      }
      // A clipped suffix needs only a narrow extract rather than
      // another full-width mask followed by a right shift.
      if (Drop && End < Width && Ctx.isVar(V)) {
        if (!Budget.canConsume(2))
          return B.Term;
        Budget.consume(2);
        Terms.push_back(
            Ctx.mkZExt(Ctx.mkExtract(V, Start, End - Start), Width));
        continue;
      }
      if (Start != Drop || End != Width) {
        if (!Budget.canConsume(Words))
          return B.Term;
        Budget.consume(Words);
        auto Mask = llvm::APInt::getBitsSet(Width, Start, End);
        V = Ctx.mkAnd(V, Ctx.mkConst(Mask));
      }
      if (Drop) {
        if (!Budget.canConsume(Words))
          return B.Term;
        Budget.consume(Words);
        V = Ctx.mkLShr(V, Ctx.mkConst(Width, Drop));
      }
      Terms.push_back(V);
    }
    trimWeight(C, Width - Remaining);
    Terms[0] = Ctx.mkConst(C);
    if (Width <= 64 && C.isSignMask() && Terms.size() > 3)
      for (auto &F : Terms)
        if ((Ctx.op(F) == SymOp::Xor || Ctx.op(F) == SymOp::Add ||
             Ctx.op(F) == SymOp::Or) &&
            Budget.canConsume(1)) {
          Budget.consume(1);
          F = conditionedBit(Ctx, F, Terms);
        }
    auto T = Ctx.mkMul(Terms);
    return readingScore(Ctx, T) < readingScore(Ctx, B.Term) ? T : B.Term;
  }

  using GridWeights = std::map<Band::Point, Weight>;

  // A profile along one axis is a sequence of constant coefficients.
  // Where each coefficient is either zero or K at the remaining precision,
  // a single mask selects exactly the intervals carrying K.
  SymRef maskedLine(const GridWeights &Weights, llvm::ArrayRef<SymRef> Axes,
                    unsigned Axis) {
    const size_t Cost = Words * (Weights.size() + 1);
    if (!Budget.canConsume(Cost))
      return {};
    Budget.consume(Cost);
    auto K = Weights.begin()->second.value(Width);
    llvm::APInt Acc(Width, 0), Mask(Width, 0);
    for (auto It = Weights.begin(); It != Weights.end(); ++It) {
      const unsigned Start = It->first[Axis];
      Acc += It->second.value(Width);
      if (Acc.countr_zero() >= Width - Start)
        continue;
      if ((Acc ^ K).countr_zero() < Width - Start) {
        if (Weights.size() != 2 || !Start || Weights.begin()->first[Axis])
          return {};
        const auto X = Axes[Axis];
        const unsigned Bits = Width - Start;
        llvm::SmallVector<SymRef, Band::Degree + 1> Terms(Axes);
        // With unit weight above the split, only the low interval
        // needs a correction. The negated case can share its sign.
        if (K.isSignedIntN(2) && K.getSExtValue() == -2 &&
            (Acc + 1).countr_zero() >= Bits) {
          auto Low = Ctx.mkAnd(
              X, Ctx.mkConst(llvm::APInt::getLowBitsSet(Width, Start)));
          Terms[Axis] = Ctx.mkNeg(Ctx.mkAdd(X, Low));
        } else if (Ctx.op(X) != SymOp::Add && (Acc - 1).countr_zero() >= Bits) {
          auto Low = Ctx.mkAnd(
              X, Ctx.mkConst(llvm::APInt::getLowBitsSet(Width, Start)));
          Terms[Axis] = Ctx.mkAdd(X, Ctx.mkMul(Ctx.mkConst(K - 1), Low));
        } else {
          // For weights K and 2K, add the high part once. For K
          // and -K, complement just the high part and undo the bias:
          // (X xor M) - M = X - 2*(X & M).
          if (!Budget.canConsume(Words))
            return {};
          Budget.consume(Words);
          if ((Acc - K - K).countr_zero() >= Bits) {
            auto High = Ctx.mkAnd(
                X, Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Bits)));
            Terms[Axis] = Ctx.mkAdd(X, High);
          } else if ((Acc + K).countr_zero() >= Bits &&
                     (Ctx.op(X) != SymOp::Xor ||
                      Ctx.numOperands(X) <= Band::Degree)) {
            auto High = Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Bits));
            Terms[Axis] = Ctx.mkSub(Ctx.mkXor(X, High), High);
          } else
            return {};
          Terms.push_back(Ctx.mkConst(K));
        }
        return Ctx.mkMul(Terms);
      }
      const auto Next = std::next(It);
      Mask.setBits(Start, Next == Weights.end() ? Width : Next->first[Axis]);
    }
    llvm::SmallVector<SymRef, Band::Degree + 1> Product(Axes);
    Product[Axis] = Ctx.mkAnd(Product[Axis], Ctx.mkConst(Mask));
    Product.push_back(Ctx.mkConst(K));
    return Ctx.mkMul(Product);
  }

  // A damaged or incomplete grid need not have a common coefficient.
  // Expand its actual aligned weights, preserving every unmatched cell.
  bool weightedGrid(llvm::MutableArrayRef<Band> Bands,
                    llvm::ArrayRef<SymRef> Axes, llvm::ArrayRef<Band::Run> Runs,
                    size_t Storage, llvm::SmallVectorImpl<SymRef> &Results,
                    size_t Limit) {
    GridWeights Weights;
    const size_t StartSize = Results.size();
    const size_t Scratch = 5 * Words * sizeof(uint64_t) +
                           Band::Degree * sizeof(std::pair<unsigned, SymRef>);
    const size_t Entry = sizeof(decltype(Weights)::value_type) +
                         4 * sizeof(void *) + Words * sizeof(uint64_t);
    if (Scratch > Bytes - Storage)
      return false;
    size_t Spare = Bytes - Storage - Scratch;
    llvm::SmallVector<unsigned, Band::Degree> Squares;
    for (unsigned I = 0; I < Axes.size(); ++I) {
      const auto X = Axes[I];
      if (Width > 1 && squareAxis(X))
        Squares.push_back(I);
    }
    for (auto &B : Bands) {
      // A nonzero low limb may already prove that this coefficient
      // cannot pay for the displacement. Such an uncompensated row
      // never enters the corner sum; do not materialize the weight.
      if (B.Packed && !B.Compensate) {
        Results.push_back(B.Term);
        continue;
      }
      if (!Budget.consume(Words))
        return false;
      const auto First = Ctx.operand(B.Term, 0);
      auto C =
          Ctx.isConst(First) ? Ctx.constValue(First) : llvm::APInt(Width, 1);
      const unsigned Trailing = C.countr_zero();
      const uint64_t Pad = B.Padding + Trailing;
      if (Pad >= Width)
        continue;
      unsigned Power = 0;
      if (Pad < B.Position) {
        // Supply the missing shift for the corner walk. Keep the
        // difference at its original precision, including sign fill.
        if (!B.Compensate) {
          Results.push_back(B.Term);
          continue;
        }
        // Scale C by 1-2^gap with a shift and subtraction even when
        // both the input weight and the gap span many limbs.
        if (!Budget.consume(Words + Ctx.numOperands(B.Term)))
          return false;
        llvm::SmallVector<SymRef, Band::Degree + 1> Args(unscaled(B.Term));
        Args.push_back(Ctx.mkConst(C - C.shl(unsigned(B.Position - Pad))));
        Results.push_back(Ctx.mkMul(Args));
      } else
        Power = unsigned(Pad - B.Position);
      const unsigned Live = Width - Power;
      C.ashrInPlace(Trailing);
      // Padding already consumes high coefficient bits. Even a literal
      // with unrelated high limbs may need only its native low word.
      if (Width > 64 && (Width - Pad <= 64 || C.isSignedIntN(64)))
        C = C.trunc(64);
      B.Copies = 1;
      if (!B.addCorners(
              Axes, Runs, Live, Budget, [&](auto Point, int64_t Count) {
                // H(x*x,1) == H(x*x,2) since bit one is always zero.
                for (auto I : Squares)
                  if (Point[I] == 1)
                    Point[I] = 2;
                auto It = Weights.lower_bound(Point);
                if (It == Weights.end() || It->first != Point) {
                  if (Entry > Spare)
                    return false;
                  Spare -= Entry;
                  It = Weights.emplace_hint(It, Point,
                                            Weight{llvm::APInt(1, 0), 0});
                }
                // The corner walk includes a single native weight operation.
                // Charge the remaining limbs and any separate scaling pass.
                if (!Budget.consume(C.getNumWords() - 1))
                  return false;
                const auto Scale = uint64_t(Count < 0 ? -Count : Count);
                if (Scale == 1)
                  return It->second.accumulate(C, Power, Count < 0, Width,
                                               Budget);
                const bool Wide =
                    C.getBitWidth() < Width &&
                    C.getSignificantBits() + llvm::Log2_64_Ceil(Scale) > 64;
                const unsigned Bits = Wide ? Width : C.getBitWidth();
                if (!Budget.consume(llvm::APInt::getNumWords(Bits)))
                  return false;
                auto Delta = C.sextOrTrunc(Bits);
                Delta *= Scale;
                return It->second.accumulate(Delta, Power, Count < 0, Width,
                                             Budget);
              }))
        return false;
    }
    unsigned Axis = Axes.size();
    bool Line = true;
    for (auto It = Weights.begin(); It != Weights.end();) {
      const auto &[P, C] = *It;
      if (!Budget.consume(C.Units.getNumWords()))
        return false;
      uint64_t Zeros =
          C.Units.isZero() ? Width : uint64_t(C.Shift) + C.Units.countr_zero();
      for (auto Start : P)
        Zeros += Start;
      if (Zeros >= Width) {
        It = Weights.erase(It);
        continue;
      }
      if (Line)
        for (unsigned I = 0; I < Axes.size(); ++I) {
          if (!P[I])
            continue;
          Line &= Axis == Axes.size() || Axis == I;
          Axis = I;
        }
      ++It;
    }
    if (Weights.size() > 1 && Line && Results.size() < Limit) {
      if (auto Term = maskedLine(Weights, Axes, Axis)) {
        Results.push_back(Term);
        return true;
      }
    }
    // Do not spend the last full pass materializing a second, no
    // smaller table. Leave room for direct projection and factoring.
    if (Weights.size() + Results.size() - StartSize >= Bands.size()) {
      const size_t Project =
          Words * (Bands.size() * (1 + Axes.size()) +
                   (Results.size() - StartSize) * Axes.size());
      const size_t Build = Weights.size() * cellCost(Axes.size());
      const size_t Factor = kFactorPasses * Bands.size() * (2 + Axes.size());
      if (!Budget.canConsume(Project + Build + Factor))
        return false;
    }
    if (Weights.size() > Limit - Results.size() ||
        !Budget.consume(Weights.size() * Axes.size()))
      return false;
    std::array<std::pair<unsigned, SymRef>, Band::Degree> Last{};
    for (auto It = Weights.begin(); It != Weights.end();) {
      const auto &[P, C] = *It++;
      // Opposite weights that differ along just one coordinate select
      // a bounded interval. Cancellation is only needed at the precision
      // of the higher corner.
      unsigned Clipped = Axes.size(), End = 0;
      auto Close = [&](const auto &Entry) {
        const auto &[Next, D] = Entry;
        unsigned Bits = Width, Index = Axes.size();
        for (unsigned I = 0; I < Axes.size(); ++I) {
          Bits -= Next[I];
          if (Next[I] != P[I]) {
            if (Index != Axes.size())
              return false;
            Index = I;
          }
        }
        if (!C.cancels(D, Bits, Width, Budget))
          return false;
        Clipped = Index;
        End = Next[Index];
        return true;
      };
      if (It != Weights.end()) {
        if (Close(*It))
          ++It;
        else if (Axes.size() == 2 && P[0] && !P[1] && It->first[0] == P[0]) {
          // A cross coefficient inside this row can separate the
          // intercept from the next one along the first axis.
          const size_t Cost = llvm::Log2_64_Ceil(Weights.size());
          if (Budget.canConsume(Cost)) {
            Budget.consume(Cost);
            auto Row = Weights.upper_bound({P[0], Width});
            if (Row != Weights.end() && Close(*Row))
              Weights.erase(Row);
          }
        }
      }
      llvm::SmallVector<SymRef, Band::Degree + 1> Factors;
      if (C.Shift || !C.Units.isOne()) {
        if (!Budget.consume(Words))
          return false;
        auto K = C.value(Width);
        unsigned Bits = Width;
        for (auto Offset : P)
          Bits -= Offset;
        trimWeight(K, Bits);
        if (!K.isOne())
          Factors.push_back(Ctx.mkConst(K));
      }
      for (size_t I = 0; I < Axes.size(); ++I) {
        auto V = Axes[I];
        if (I == Clipped) {
          if (!Budget.consume(Words))
            return false;
          auto M = llvm::APInt::getBitsSet(Width, P[I], End);
          V = Ctx.mkAnd(V, Ctx.mkConst(M));
        } else if (P[I]) {
          if (Last[I].first != P[I]) {
            if (!Budget.consume(Words))
              return false;
            const auto M = llvm::APInt::getHighBitsSet(Width, Width - P[I]);
            Last[I] = {P[I], Ctx.mkAnd(V, Ctx.mkConst(M))};
          }
          V = Last[I].second;
        }
        Factors.push_back(V);
      }
      Results.push_back(Ctx.mkMul(Factors));
    }
    return true;
  }

  struct Difference {
    llvm::SmallVector<uint64_t, 4> Digits;
    bool Borrow = false;
    void append(uint64_t X, uint64_t Y) {
      Digits.push_back(X - Y - Borrow);
      Borrow = X < Y || (Borrow && X == Y);
    }
  };

  struct SquareProducts {
    SymRef LowSquare, MiddleSquare, LowMiddle, LowHigh, MiddleHigh, HighSquare;
  };
  struct Residues {
    llvm::APInt U, V;
    bool Aligned, UnequalSquares;
  };

  // Read the diagonal and both corrections in lockstep. In
  // particular, alignment can be checked on the original weights:
  // (D-2^(b+1) K) == (C-2^(a+1) K) << (b-a) iff D == C << (b-a).
  // The two subtractions carry independently, even past a zero limb.
  std::optional<Residues> squareRow(unsigned A, unsigned B,
                                    const SquareProducts &Row, size_t Work,
                                    size_t Space, bool IsSigned) {
    const auto K = coefficient(Row.LowSquare),
               Diagonal = coefficient(Row.MiddleSquare);
    const auto C = coefficient(Row.LowMiddle), D = coefficient(Row.LowHigh);
    const auto Cross = coefficient(Row.MiddleHigh),
               Top = coefficient(Row.HighSquare);
    // The upper square can have its own scale. The middle diagonal
    // fixes it modulo 2^(Width-2A), enough for both higher products.
    bool UnequalSquares = false;
    const auto Last =
        llvm::maskTrailingOnes<uint64_t>(Width - 64 * (Words - 1));
    auto Matches = [&](size_t I, uint64_t Mask) {
      if ((K.shifted(I, 2 * A) & Mask) != Diagonal.limb(I)) {
        if (IsSigned)
          return false;
        const size_t First = 64 * I;
        if (First < 2 * A &&
            (Diagonal.limb(I) & llvm::maskTrailingOnes<uint64_t>(
                                    std::min<size_t>(64, 2 * A - First))))
          return false;
        UnequalSquares = true;
      }
      return B >= Width - A ||
             ((Diagonal.shifted(I, B - A + 1) & Mask) == Cross.limb(I) &&
              (Diagonal.shifted(I, size_t(2) * (B - A)) & Mask) == Top.limb(I));
    };
    // The end of the diagonal and the low-field cut are inexpensive
    // rejection tests, never proof of the intervening limbs.
    if (!Matches(Words - 1, Last) ||
        (A / 64 != Words - 1 && !Matches(A / 64, UINT64_MAX)))
      return std::nullopt;
    Budget.consume(Work);
    Bytes -= Space;
    Difference Mid, High;
    Mid.Digits.reserve(Words);
    High.Digits.reserve(Words);
    bool Aligned = true;
    for (size_t I = 0; I < Words; ++I) {
      const auto Mask = I + 1 == Words ? Last : UINT64_MAX;
      if (I + 1 != Words && !Matches(I, Mask))
        return std::nullopt;
      Mid.append(C.limb(I), K.shifted(I, A + 1));
      High.append(D.limb(I), K.shifted(I, B + 1));
      Aligned &= (C.shifted(I, B - A) & Mask) == D.limb(I);
    }
    // When no upper products survive there is no high cross
    // term to collect. Literal factoring can also exploit a short
    // middle digit (for example, one whose square is itself).
    if (UnequalSquares && !Aligned && !Row.MiddleHigh && !Row.HighSquare)
      return std::nullopt;
    return Residues{llvm::APInt(Width, Mid.Digits),
                    llvm::APInt(Width, High.Digits), Aligned, UnequalSquares};
  }

  // For S = 2^A M + 2^B H, propose J from the M*M weight, then
  // compare every bit of J*S*S with the three original coefficients.
  // A missing product has zero weight. A single differing wide literal
  // can stay attached to its original product, with both H views intact.
  SymRef upperSquareWeight(const SquareProducts &Row, unsigned A, unsigned B,
                           size_t Work, size_t Space, bool RequireExact,
                           llvm::SmallVectorImpl<SymRef> &Rest) {
    if (Width > 64) {
      Budget.consume(Work);
      Bytes -= Space;
    }
    // No borrow or limb-wise residual solve. Compare the three
    // projected literals directly, using the grid's block matcher.
    const auto D = Ctx.operand(Row.MiddleSquare, 0);
    auto J = Ctx.constValue(D).ashr(2 * A);
    const Literal Unit{{J.getRawData(), J.getNumWords()}, 0};
    const auto Blocks = llvm::divideCeil(Words, limits::kWideMaskBlockLimbs);
    SymRef Correction;
    unsigned Position = 0;
    auto Match = [&](SymRef T, unsigned Offset) {
      llvm::SmallVector<uint64_t, 0> Scratch;
      if (Band{}.matches(Unit, coefficient(T), {0, Offset, Width}, Scratch))
        return true;
      if (!T || Width <= 64 || RequireExact || Correction)
        return false;
      Correction = T;
      Position = Offset;
      return true;
    };
    if (!Match(Row.MiddleSquare, 2 * A) ||
        (B < Width - A && !Match(Row.MiddleHigh, A + B + 1)) ||
        (B < Width - B && !Match(Row.HighSquare, 2 * B)))
      return {};
    if (Width <= 64) {
      Budget.consume(Work);
      Bytes -= Space;
    }
    if (Correction) {
      const auto Edges = Ctx.numOperands(Correction);
      if (!Budget.canConsume(Blocks + Edges + 1))
        return {};
      Budget.consume(Blocks);
      auto K = Ctx.operand(Correction, 0);
      auto Left = Ctx.isConst(K) ? Ctx.constValue(K) : llvm::APInt(Width, 1);
      auto Right = J.shl(Position);
      auto Different = Left ^ Right;
      const auto First = Different.countr_zero();
      const auto End = Different.getActiveBits();
      // The common prefix and suffix cancel. Keep one extra bit
      // above the differing interval for the subtraction's sign.
      const auto Bits = End - First + (End != Width);
      const size_t Fix = Edges + llvm::APInt::getNumWords(Bits);
      if (!Budget.canConsume(Fix))
        return {};
      Budget.consume(Fix);
      auto Delta =
          Left.extractBits(Bits, First) - Right.extractBits(Bits, First);
      Delta = Delta.sext(Width).shl(First);
      auto F = llvm::to_vector(unscaled(Correction));
      F.push_back(Ctx.mkConst(Delta));
      Rest.push_back(Ctx.mkMul(F));
    }
    return Ctx.mkConst(J);
  }

  // With Y = L + S and S = 2^a M + 2^b H, start with K*Y^2.
  // The M^2 diagonal fixes the remaining weight of S^2. Only M^2
  // contributes to that upper square when a+b reaches the width.
  // Read the two mixed coefficients directly, including any imbalance,
  // instead of expanding the entire sum into products of suffixes.
  SymRef joinSquares(llvm::ArrayRef<SymRef> Terms, size_t Cost, bool Local) {
    if (Terms.size() < 3 || Terms.size() > limits::kMaxQuadraticRowTerms)
      return {};
    SymRef Middle, MaskedLow;
    SquareProducts Row;
    bool SeveralMasks = false;
    size_t Edges = 0;
    for (auto T : Terms) {
      if (Ctx.op(T) != SymOp::Mul)
        continue;
      auto Ops = Ctx.operands(T);
      Edges += Ops.size();
      if (Ops.size() > 1 + limits::kMaxSliceProductFactors ||
          Edges > limits::kStructuralFactorMaxEdges)
        return {};
      const bool Even = Ctx.isConst(Ops.front()) &&
                        !(Ctx.constWords(Ops.front()).front() & 1);
      for (size_t I = Ctx.isConst(Ops.front()) ? 2 : 1; I < Ops.size(); ++I) {
        auto V = Ops[I];
        if (V != Ops[I - 1])
          continue;
        // The low square can have an overlapping or notched mask.
        // Only a complete low prefix can be replaced by Y - S.
        if (masked(V)) {
          SeveralMasks |= MaskedLow && MaskedLow != V;
          MaskedLow = V;
        }
        if (Even && (Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt) &&
            Ctx.op(Ctx.operand(V, 0)) == SymOp::Extract &&
            Ctx.node(Ctx.operand(V, 0)).Aux) {
          Middle = V;
          Row.MiddleSquare = T;
          break;
        }
      }
    }
    if (!Middle) {
      // Without a middle diagonal, an odd row sharing one literal
      // low digit has no aligned carry to reconstruct.
      if (Local && Width <= 64 && MaskedLow && !SeveralMasks &&
          llvm::all_of(Terms, [&](SymRef T) {
            return Ctx.op(T) == SymOp::Mul && (nativeUnits(T) & 1) &&
                   llvm::is_contained(unscaled(T), MaskedLow);
          }))
        return factor(Ctx.mkAdd(Terms));
      return {};
    }
    auto E = Ctx.operand(Middle, 0), Word = Ctx.operand(E, 0);
    const unsigned A = Ctx.node(E).Aux, B = A + Ctx.width(E);
    const bool IsSigned = Ctx.op(Middle) == SymOp::SExt;
    if ((IsSigned && Width > 64) || Ctx.width(Word) != Width ||
        A >= Width - A || (IsSigned && B < Width - A) || B == Width)
      return {};
    // Pay for the operand index and one streamed row. When the low
    // mask is not already available it needs a separate construction.
    // The signed case additionally builds three suffixes and weights.
    if (MaskedLow &&
        (IsSigned || SeveralMasks || Ctx.operand(MaskedLow, 1) != Word))
      MaskedLow = {};
    const size_t Index = Edges + Terms.size();
    const size_t Blocks = llvm::divideCeil(Words, limits::kWideMaskBlockLimbs);
    bool SeparateLow = false;
    if (MaskedLow) {
      if (!Budget.canConsume(Index + Blocks))
        return factor(Ctx.mkAdd(Terms));
      unsigned Start, End;
      SeparateLow = !maskInterval(Ctx.constWords(Ctx.operand(MaskedLow, 0)),
                                  Start, End) ||
                    Start != 0 || End != A;
    }
    const size_t Passes = IsSigned ? 10 : 1 + size_t(!MaskedLow);
    const size_t Work = Index + (SeparateLow ? 4 * Blocks : Passes * Words);
    const size_t Space =
        (Edges + Terms.size()) * sizeof(SymRef) + 8 * Words * sizeof(uint64_t);
    if (Bytes < Space)
      return {};
    auto Common = llvm::to_vector(Ctx.operands(Row.MiddleSquare).drop_front());
    auto It = llvm::find(Common, Middle);
    Common.erase(It, It + 2);
    if (IsSigned) {
      // A signed square without a top term can introduce a new
      // live digit. With a separate tail, prefer factoring instead.
      // An unrelated mention of the middle digit does not count.
      bool Mix = false, Top = B + 1 == Width;
      for (auto T : Terms) {
        if (T == Row.MiddleSquare || Ctx.op(T) != SymOp::Mul)
          continue;
        auto F = unscaled(T);
        if (F.size() != Common.size() + 2 ||
            !std::includes(F.begin(), F.end(), Common.begin(), Common.end()))
          continue;
        Mix |= llvm::is_contained(F, Middle);
        Top |= llvm::any_of(F, [&](SymRef V) {
          return (Ctx.op(V) == SymOp::AShr || Ctx.op(V) == SymOp::LShr) &&
                 Ctx.operand(V, 0) == Word;
        });
      }
      if (!Mix || (!Top && Terms.size() > 3))
        return {};
    }
    // The full-width coefficient operations may dominate a tiny
    // request. Structural factoring needs no coefficient values.
    if (!Budget.canConsume(Work))
      return factor(Ctx.mkAdd(Terms));
    SymRef Low = MaskedLow;
    if (!Low)
      Low = Ctx.mkAnd(Word, Ctx.mkConst(llvm::APInt::getLowBitsSet(Width, A)));
    SymRef High, CrossHigh;
    llvm::SmallVector<SymRef, 8> Rest;
    auto IsShift = [&](SymRef V) {
      return (Ctx.op(V) == SymOp::AShr || Ctx.op(V) == SymOp::LShr) &&
             Ctx.operand(V, 0) == Word;
    };
    auto IsHigh = [&](SymRef V) {
      if (!IsShift(V))
        return false;
      auto Count = Ctx.operand(V, 1);
      return Ctx.isConst(Count) && Ctx.constWords(Count).front() == B;
    };
    for (auto T : Terms) {
      if (T == Row.MiddleSquare)
        continue;
      if (Ctx.op(T) == SymOp::Mul) {
        auto Ops = unscaled(T);
        if (Ops.size() == Common.size() + 2) {
          llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Pair;
          std::set_difference(Ops.begin(), Ops.end(), Common.begin(),
                              Common.end(), std::back_inserter(Pair));
          // With an earlier upper cut even M*H and H^2 may be
          // live. Either sign extension gives the same aligned digit.
          if (B < Width - A && Pair.size() == 2) {
            if (!Row.MiddleHigh && ((Pair[0] == Middle && IsHigh(Pair[1])) ||
                                    (Pair[1] == Middle && IsHigh(Pair[0])))) {
              Row.MiddleHigh = T;
              CrossHigh = Pair[0] == Middle ? Pair[1] : Pair[0];
              continue;
            }
            if (B < Width - B && !Row.HighSquare && IsHigh(Pair[0]) &&
                IsHigh(Pair[1])) {
              Row.HighSquare = T;
              continue;
            }
          }
          if (Pair.size() == 2 && (Pair[0] == Low || Pair[1] == Low)) {
            auto Other = Pair[0] == Low ? Pair[1] : Pair[0];
            if (Other == Low) {
              Row.LowSquare = T;
              continue;
            }
            if (Other == Middle) {
              Row.LowMiddle = T;
              continue;
            }
            // Only the full-word reconstruction needs the L*H
            // displacement. A separate L row keeps its literal view.
            if (!Row.LowHigh &&
                (SeparateLow ? IsShift(Other) : IsHigh(Other))) {
              Row.LowHigh = T;
              High = Other;
              continue;
            }
          }
        }
      }
      Rest.push_back(T);
    }
    // Prefer a literal low row if its square is not shifted. When
    // L also contains the isolated sign bit, it vanishes from L*L
    // for even L, but an odd L*M still observes it. Leave parity
    // squares and lone bits with no such cross term to the grid.
    auto KeepLow = [&] {
      const auto Mask = nativeUnits(MaskedLow);
      if (Mask & 1)
        return true;
      if (Width > 64 || B + 1 != Width || !(Mask >> B) ||
          2 * unsigned(std::countr_zero(Mask)) + 2 >= Width)
        return false;
      return std::popcount(Mask) > 2 ||
             (Row.LowMiddle && (nativeUnits(Row.LowMiddle) & 1));
    };
    const bool Detached = SeparateLow && Row.LowSquare &&
                          (Rest.empty() || Width > 64) &&
                          (nativeUnits(Row.LowSquare) & 1) && KeepLow();
    // Without H*H a correction repeats the middle digit. If the
    // weights do not match, keep the two products in one M row.
    const bool Pair = Detached && Width > 64 && Row.MiddleHigh &&
                      !Row.HighSquare && Rest.empty();
    SymRef UpperWeight;
    if (Detached)
      UpperWeight = upperSquareWeight(Row, A, B, Work, Space, Pair, Rest);
    auto Residual =
        Row.LowSquare && (Row.LowMiddle || !IsSigned) && !SeparateLow
            ? squareRow(A, B, Row, Work, Space, IsSigned)
            : std::nullopt;
    if (!Residual && !UpperWeight && !Pair) {
      // An incomplete row can still share its literal factors. Prefer
      // that reading when the general expansion cannot even budget one
      // coefficient per node. A missing common diagonal needs separate
      // factor passes; a live high square opens the full triangle.
      // In the partial pass between a structural revisit and a
      // full expansion, project an explicit scale before factoring.
      // Leave shifted masks with a parity-only diagonal to the grid.
      const size_t Reach = Budget.available() / kFactorPasses;
      if (Width <= 64 && !Row.HighSquare && MaskedLow && Row.LowSquare &&
          Reach < Cost && Reach + Terms.size() >= Cost &&
          ((nativeUnits(MaskedLow) & 1) ||
           (Ctx.isConst(Ctx.operand(Row.LowSquare, 0)) &&
            Width - std::countr_zero(nativeUnits(Row.MiddleSquare)) > 2))) {
        auto Original = llvm::to_vector(Terms);
        return factorOriginal(Original, true);
      }
      if (Width > 64 || Row.HighSquare) {
        auto Sum = Ctx.mkAdd(Terms);
        const size_t Visits = Row.LowSquare ? std::max(Words, kFactorPasses)
                                            : Words * kFactorPasses;
        if (Budget.available() / Visits < readingCost(Ctx, Sum))
          return factor(Sum);
      }
      return {};
    }
    if (!High)
      High = Ctx.mkAShr(Word, Ctx.mkConst(Width, B));
    auto Scale = Ctx.operand(Row.LowSquare, 0);
    if (!Ctx.isConst(Scale))
      Scale = Ctx.mkOne(Width);
    // Keep the low row literal if its mask overlaps the upper
    // square or has a hole. Only the upper triangle needs alignment;
    // an unaligned L*H must use its actual shift, including sign fill.
    auto FromDigits = [&](SymRef First, SymRef Last, SymRef Weight) {
      auto Weighted = [&](SymRef T, SymRef F) {
        if (!T || !F)
          return Ctx.mkZero(Width);
        auto K = Ctx.operand(T, 0);
        return Ctx.isConst(K) ? Ctx.mkMul(K, F) : F;
      };
      auto Line =
          Ctx.mkAdd({Ctx.mkMul(Scale, First), Weighted(Row.LowMiddle, Middle),
                     Weighted(Row.LowHigh, Last)});
      if (Pair && !UpperWeight) {
        // M*H and L*H can observe different sign extensions.
        auto Extra = Ctx.mkAdd(Weighted(Row.MiddleSquare, Middle),
                               Weighted(Row.MiddleHigh, CrossHigh));
        return joinSquareTail(Common, Rest, Ctx.mkMul(Middle, Extra), Low,
                              Line);
      }
      auto Axis = Middle;
      if (Weight)
        Axis = Ctx.mkAnd(
            Word, Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Width - A)));
      auto D = Weight ? Weight : Ctx.operand(Row.MiddleSquare, 0);
      auto Top = Ctx.mkMul({D, Axis, Axis});
      if (!Weight) {
        const unsigned Live =
            Width - std::countr_zero(nativeUnits(Row.MiddleSquare));
        if (Live <= 2 && Budget.canConsume(2)) {
          Budget.consume(2);
          Top = reducePowers(Top, Live);
        }
      }
      if (UpperWeight && !Rest.empty()) {
        // Keep the two products visible to the factor search: a
        // remaining term can share either L or an outer factor.
        auto Pieces = llvm::to_vector(Rest);
        Common.push_back(Top);
        Pieces.push_back(Ctx.mkMul(Common));
        Common.back() = Line;
        Common.push_back(Low);
        Pieces.push_back(Ctx.mkMul(Common));
        return factor(Ctx.mkAdd(Pieces));
      }
      // Only repeat a shorter common block to share L with the tail.
      if (!Row.LowMiddle ||
          (Rest.size() == 1 && Ctx.op(Rest.front()) == SymOp::Mul &&
           Common.size() >= unscaled(Rest.front()).size())) {
        Top = Ctx.mkAdd(Ctx.mkMul(Low, Line), Top);
        Line = Ctx.mkZero(Width);
      }
      return joinSquareTail(Common, Rest, Top, Low, Line);
    };
    if (UpperWeight || Pair) {
      const bool KeepPower =
          Width <= 64 && !Row.MiddleHigh && !Row.HighSquare &&
          Width - std::countr_zero(nativeUnits(Row.MiddleSquare)) <= 2;
      return FromDigits(Low, High, KeepPower ? SymRef{} : UpperWeight);
    }
    const auto &[U, V, Aligned, UnequalSquares] = *Residual;
    if (UnequalSquares && !Row.LowMiddle) {
      const auto D = Ctx.operand(Row.MiddleSquare, 0);
      return FromDigits(Low, High, Ctx.mkConst(Ctx.constValue(D).ashr(2 * A)));
    }
    // Exposing a signed borrow may cost more than sharing the
    // original digits. Compare both before returning the expansion.
    auto Select = [&](SymRef Joined) {
      if (!IsSigned ||
          readingCost(Ctx, Joined) <
              llvm::divideCeil(Cost, limits::kSignedSquareRevisitCostDivisor) ||
          (Local && Budget.available() < Cost))
        return Joined;
      const bool Fuse = !Rest.empty() && Row.LowHigh &&
                        Ctx.constValue(Scale).shl(B).getZExtValue() ==
                            nativeUnits(Row.LowHigh);
      // Share a residual's factors with the joined square. Only
      // revisit all original terms if the middle square could
      // project onto its low bit and there is room for a full pass.
      if (!Fuse && !Rest.empty()) {
        const unsigned Zeros = std::countr_zero(nativeUnits(Row.MiddleSquare));
        if (Width - Zeros > 2 ||
            (Local && Budget.available() / kFactorPasses < Cost))
          return factor(Joined);
      }
      auto Original = llvm::to_vector(Terms);
      // With a separate tail, factor the low and high digits together
      // first. If the high coefficient is K*2^B, either shift gives
      // K*L*(Y & (lowMask | highMask)) in place of K*L*L+C*L*H.
      if (Fuse) {
        const auto Work = Ctx.numOperands(Row.LowSquare) + Words;
        if (!Budget.canConsume(Work))
          return Joined;
        Budget.consume(Work);
        auto Mask = llvm::APInt::getLowBitsSet(Width, A);
        Mask.setHighBits(Width - B);
        auto Wide = Ctx.mkAnd(Word, Ctx.mkConst(Mask));
        // The diagonal and both mixed products already share Common.
        // Keep that block intact instead of rediscovering it in each row.
        if (Rest.size() == 1 && Ctx.op(Rest.front()) == SymOp::Mul &&
            !Common.empty()) {
          const size_t Build = Ctx.numOperands(Row.LowMiddle) +
                               Ctx.numOperands(Row.MiddleSquare);
          if (!Budget.canConsume(Build))
            return Joined;
          Budget.consume(Build);
          auto Other = FromDigits(Wide, {}, {});
          return factor(readingScore(Ctx, Other) < readingScore(Ctx, Joined)
                            ? Other
                            : Joined);
        }
        auto Factors = llvm::to_vector(Ctx.operands(Row.LowSquare));
        *llvm::find(Factors, Low) = Wide;
        *llvm::find(Original, Row.LowSquare) = Ctx.mkMul(Factors);
        Original.erase(llvm::find(Original, Row.LowHigh));
      }
      auto Folded = factorOriginal(Original, false, !Local);
      return readingScore(Ctx, Folded) < readingScore(Ctx, Joined) ? Folded
                                                                   : Joined;
    };
    if (IsSigned) {
      if (auto Full =
              signedSquare(Word, Low, A, B, Ctx.constValue(Scale), U, V))
        return Select(
            joinSquareTail(Common, Rest, Full, Low, Ctx.mkZero(Width)));
    }
    // A signed middle digit borrows one unit from bit B. Its
    // square is unchanged, since A+B reaches the width. The
    // cross term still needs -2^(B+1) * sign * Low, where Low
    // can be replaced by Word at that precision.
    auto Adjusted = Word;
    if (IsSigned && B + 1 < Width) {
      auto Sign = Ctx.mkConst(llvm::APInt::getOneBitSet(Width, B - 1));
      Adjusted =
          Ctx.mkAdd(Word, Ctx.mkMul(Ctx.mkConst(llvm::APInt(Width, -4, true)),
                                    Ctx.mkAnd(Word, Sign)));
    }
    auto Full = Ctx.mkMul({Scale, Word, Adjusted});
    SymRef R;
    if (UnequalSquares) {
      const auto Diagonal = Ctx.constValue(Ctx.operand(Row.MiddleSquare, 0));
      auto K = Ctx.constValue(Scale);
      auto Delta = Diagonal - K.shl(2 * A);
      auto Mask = Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Width - A));
      auto Upper = Ctx.mkAnd(Word, Mask);
      auto Square = [&](const llvm::APInt &N, SymRef F) {
        return Ctx.mkMul({Ctx.mkConst(N), F, F});
      };
      // The remaining correction is d*S^2 + r*L*S for S = Y-L.
      // If r=d it shares Y; if r=2d it is d*(Y^2-L^2). Compare
      // at diagonal precision, not at an arbitrary lift of d.
      if (Aligned && U.countr_zero() >= A && U.shl(A) == Delta) {
        Full = Ctx.mkMul(Word,
                         Ctx.mkAdd(Ctx.mkMul(Scale, Word),
                                   Ctx.mkMul(Ctx.mkConst(U.ashr(A)), Upper)));
        return joinSquareTail(Common, Rest, Full, Low, Ctx.mkZero(Width));
      }
      if (Aligned && U.countr_zero() > A && U.shl(A - 1) == Delta) {
        // The mixed coefficient fixes J only up to this precision.
        // Use the same lift in both squares so the low bits cancel.
        auto J = (K + U.ashr(A + 1)).trunc(Width - A - 1);
        auto Weight = J.isOne() ? J.zext(Width) : J.sext(Width);
        Full = Ctx.mkAdd(Square(Weight, Word), Square(K - Weight, Low));
        return joinSquareTail(Common, Rest, Full, Low, Ctx.mkZero(Width));
      }
      Full = Ctx.mkAdd(Full, Square(Delta.ashr(2 * A), Upper));
    }
    if (U.isZero() && V.isZero())
      R = Ctx.mkZero(Width);
    else if (!IsSigned && Aligned && U.countr_zero() >= A) {
      auto Mask = Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Width - A));
      R = Ctx.mkMul(Ctx.mkConst(U.ashr(A)), Ctx.mkAnd(Word, Mask));
      // In this case (U >> A) times the upper field squared is zero.
      // Replace L by the complete word in the remaining cross term.
      if (!UnequalSquares && U.countr_zero() >= Width - A) {
        Full = Ctx.mkMul(Word, Ctx.mkAdd(Ctx.mkMul(Scale, Word), R));
        R = Ctx.mkZero(Width);
      }
    } else if (U == V) {
      R = Ctx.mkMul(Ctx.mkConst(U), Ctx.mkAdd(Middle, High));
    } else {
      R = Ctx.mkAdd(Ctx.mkMul(Ctx.mkConst(U), Middle),
                    Ctx.mkMul(Ctx.mkConst(V), High));
    }
    return Select(joinSquareTail(Common, Rest, Full, Low, R));
  }

  SymRef signedSquare(SymRef Word, SymRef Low, unsigned A, unsigned B,
                      const llvm::APInt &K, const llvm::APInt &U,
                      const llvm::APInt &V) {
    if (U.countr_zero() < A || V.countr_zero() < B)
      return {};
    const auto Scale = Ctx.mkConst(K);
    // For H(i) = Y with i low bits cleared, the signed middle
    // contributes H(a) + H(b) - 2*H(b-1) instead of H(a) - H(b).
    // Only H(a)^2 may survive in the product with the low digit.
    auto P = U.ashr(A);
    // The borrow contributes -4*K*(H(b-1) - H(b)). Keep both
    // suffixes: 4*K on H(b) survives when more than two bits remain.
    auto Q = P + V.ashr(B) + K.shl(2);
    auto N = -(P + K.shl(1)).shl(1);
    if (B - 1 == A) {
      P += N;
      N.clearAllBits();
    }
    // A live third suffix favors keeping the signed digit intact.
    if (P.countr_zero() >= Width - 2 * A || Q.countr_zero() >= Width - B ||
        N.countr_zero() >= Width - B + 1) {
      auto Suffix = [&](unsigned I) {
        auto Mask = Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Width - I));
        return Ctx.mkAnd(Word, Mask);
      };
      auto Term = [&](const llvm::APInt &C, unsigned I) {
        if (C.countr_zero() >= Width - I)
          return Ctx.mkZero(Width);
        auto Weight = C.trunc(Width - I);
        auto Factor =
            Weight.isOne() ? Ctx.mkOne(Width) : Ctx.mkConst(Weight.sext(Width));
        return Ctx.mkMul(Factor, Suffix(I));
      };
      auto M = Term(P, A), H = Term(Q, B), Sign = Term(N, B - 1);
      if (Ctx.isConstZero(H) && Ctx.isConstZero(Sign)) {
        return Ctx.mkAdd(Ctx.mkMul({Scale, Word, Word}), Ctx.mkMul(Low, M));
      }
      auto Y = Ctx.mkAdd({Ctx.mkMul(Scale, Word), M, H, Sign});
      auto Full = Ctx.mkMul(Word, factor(Y, 0, true));
      if (P.countr_zero() < Width - 2 * A) {
        auto W = (-P).trunc(Width - 2 * A);
        auto Coeff = W.isOne() ? Ctx.mkOne(Width) : Ctx.mkConst(W.sext(Width));
        Full = Ctx.mkAdd(Full, Ctx.mkMul({Coeff, Suffix(A), Suffix(A)}));
      }
      return Full;
    }
    return {};
  }

  SymRef joinSquareTail(llvm::SmallVectorImpl<SymRef> &Common,
                        llvm::ArrayRef<SymRef> Rest, SymRef Full, SymRef Low,
                        SymRef R) {
    // Preserve the already matched prefix for a possible second reading.
    auto WithCommon = [&](SymRef Term) {
      Common.push_back(Term);
      auto Product = Ctx.mkMul(Common);
      Common.pop_back();
      return Product;
    };
    // Prefer sharing L across several remaining products. If only
    // a single tail uses L, it may share a digit with the correction
    // instead. Do not distribute the unrelated factors of that tail.
    if (!Rest.empty() && !Ctx.isConstZero(R)) {
      llvm::SmallVector<SymRef, 4> Shared, Other;
      for (auto T : Rest) {
        if (Ctx.op(T) == SymOp::Mul &&
            llvm::is_contained(Ctx.operands(T), Low)) {
          auto Q = llvm::to_vector(Ctx.operands(T));
          Q.erase(llvm::find(Q, Low));
          Shared.push_back(Ctx.mkMul(Q));
        } else
          Other.push_back(T);
      }
      if (Shared.size() == 1 && Other.empty() && Ctx.op(R) == SymOp::Add) {
        for (auto T : llvm::to_vector(Ctx.operands(R)))
          Shared.push_back(WithCommon(T));
        return Ctx.mkAdd(WithCommon(Full),
                         Ctx.mkMul(Low, factor(Ctx.mkAdd(Shared))));
      }
      if (Shared.size() > 1) {
        auto Folded = Ctx.mkAdd(WithCommon(R), factor(Ctx.mkAdd(Shared)));
        Other.push_back(Ctx.mkMul(Low, Folded));
        Other.push_back(WithCommon(Full));
        return Ctx.mkAdd(Other);
      }
    }
    auto Inner = Ctx.mkAdd(Full, Ctx.mkMul(Low, R));
    if (auto Scale = outerScale(Full); Scale && Scale == outerScale(R))
      Inner = factor(Inner, 0, true);
    auto Body = WithCommon(Inner);
    if (Rest.empty())
      return Body;
    if (Rest.size() == 1 && outerScale(Body) &&
        outerScale(Body) == outerScale(Rest.front()))
      return factor(Ctx.mkAdd(Body, Rest.front()), 0, true);
    return Ctx.mkAdd(Body, factor(Ctx.mkAdd(Rest), 0, true));
  }

  struct Column {
    SymRef Word;
    unsigned Count;
    uint64_t Signed = 0, Unsigned = 0;
  };
  using ColumnList = llvm::SmallVector<Column, limits::kMaxSliceProductFactors>;

  bool addColumn(SymRef T, unsigned D, ColumnList &Columns) {
    auto Factors = unscaled(T);
    std::array<unsigned, limits::kMaxSliceProductFactors> Counts{};
    SymRef High;

    for (auto V : Factors) {
      auto It =
          llvm::find_if(Columns, [&](const auto &C) { return C.Word == V; });
      if (It != Columns.end())
        ++Counts[It - Columns.begin()];
      else if (!High)
        High = V;
      else
        return false;
    }
    if (!High)
      return false;
    auto F = readSlice(Ctx, High, Budget);
    if (!F.Word || F.Begin != D || F.Low || F.End != Width)
      return false;
    for (auto [I, C] : llvm::enumerate(Columns)) {
      bool Changed = F.Word == C.Word;
      if (Counts[I] + unsigned(Changed) != C.Count)
        return false;
      if (Changed)
        (F.Signed ? C.Signed : C.Unsigned) += nativeUnits(T);
    }
    return true;
  }

  bool addWrappedColumn(SymRef T, unsigned Degree, unsigned D, uint64_t Unit,
                        ColumnList &Columns,
                        llvm::SmallVectorImpl<SymRef> &Residuals) {
    const uint64_t Mask = (uint64_t(1) << D) - 1;
    if (!scaledAtom(Ctx, T))
      return false;
    auto C = nativeUnits(T);
    auto Ext = Ctx.operand(T, 1);
    if ((Ctx.op(Ext) != SymOp::SExt && Ctx.op(Ext) != SymOp::ZExt) ||
        Ctx.width(Ctx.operand(Ext, 0)) != Width - D)
      return false;
    auto P = Ctx.operand(Ext, 0);
    llvm::SmallVector<SymRef, 4> Products;
    if (Ctx.op(P) == SymOp::Add)
      Products.append(Ctx.operands(P).begin(), Ctx.operands(P).end());
    else
      Products.push_back(P);
    // Only a multiple of 2^D can leave a (Width-D)-bit wrap.
    // Leave the difference on the original sign or zero extension.
    auto Lift = (C & Mask) ? Unit << D : C;
    for (auto &M : Products) {
      if (Ctx.op(M) != SymOp::Mul || Ctx.numOperands(M) != Degree)
        return false;
      std::array<unsigned, limits::kMaxSliceProductFactors> Counts{};
      unsigned High = Columns.size();
      auto F = llvm::to_vector(Ctx.operands(M));
      for (auto &V : F) {
        auto Field = readSlice(Ctx, V, Budget);
        if (!Field.Word || Field.Low || Field.End != Field.Begin + Width - D ||
            (Field.Begin != 0 && Field.Begin != D))
          return false;
        auto It = llvm::find_if(
            Columns, [&](const auto &Col) { return Col.Word == Field.Word; });
        if (It == Columns.end())
          return false;
        unsigned I = It - Columns.begin();
        if (++Counts[I] > It->Count)
          return false;
        if (Field.Begin) {
          if (High != Columns.size())
            return false;
          High = I;
        }
        if (C != Lift)
          V = Ctx.mkExtract(Field.Word, Field.Begin, Width - D);
      }
      if (High == Columns.size())
        return false;
      Columns[High].Unsigned += Lift;
      if (C != Lift) {
        M = Ctx.mkMul(F);
        if (Width - D <= 2 && Ctx.op(M) == SymOp::Mul)
          M = reducePowers(M, Width - D);
      }
    }
    if (C != Lift) {
      auto Narrow = factor(Ctx.mkAdd(Products));
      Residuals.push_back(
          Ctx.mkMul(Ctx.mkConst(Width, C - Lift), Ctx.rebuild(Ext, {Narrow})));
    }
    return true;
  }

  // If every high half is a multiple of 2^D, 2D >= Width, no two
  // can meet in a live column.  Match each replacement of one low
  // digit by its high part in a single pass, including repeated words.
  SymRef joinColumns(llvm::ArrayRef<SymRef> Terms, bool Wrapped) {
    SymRef Base;
    size_t Edges = 0, Degree = 0, Rebuilt = 0;
    unsigned Precision = 0;
    for (auto T : Terms) {
      if (Ctx.op(T) != SymOp::Mul)
        return {};
      auto Ops = unscaled(T);
      if (Wrapped && Ops.size() == 1) {
        auto Ext = Ops.front();
        if (Ctx.op(Ext) != SymOp::ZExt && Ctx.op(Ext) != SymOp::SExt)
          return {};
        auto P = Ctx.operand(Ext, 0);
        // Every wrapped product must expose the same high column.
        if (Precision && Precision != Ctx.width(P))
          return {};
        Precision = Ctx.width(P);
        const auto Start = Edges;
        if (Ctx.op(P) == SymOp::Add) {
          if (Ctx.numOperands(P) > limits::kMaxSliceProductFactors)
            return {};
          for (auto F : Ctx.operands(P))
            Edges += Ctx.numOperands(F);
        } else
          Edges += Ctx.numOperands(P);
        // Only unaligned terms need the narrow product rebuilt.
        if (unsigned(std::countr_zero(nativeUnits(T))) < Width - Ctx.width(P))
          Rebuilt += Edges - Start;
        continue;
      }
      if (Ops.size() < 2 || Ops.size() > limits::kMaxSliceProductFactors ||
          (Degree && Degree != Ops.size()))
        return {};
      Degree = Ops.size();
      Edges += Degree;
      unsigned Low = 0;
      for (auto V : Ops) {
        if (Ctx.op(V) == SymOp::And && Ctx.isConst(Ctx.operand(V, 0)))
          ++Low;
        if (Ctx.op(V) == SymOp::ZExt) {
          auto E = Ctx.operand(V, 0);
          if (Ctx.op(E) != SymOp::Extract)
            return {};
          Low += !Ctx.node(E).Aux && Ctx.width(Ctx.operand(E, 0)) == Width &&
                 Ctx.op(Ctx.operand(E, 0)) != SymOp::LShr &&
                 Ctx.op(Ctx.operand(E, 0)) != SymOp::AShr;
        }
      }
      if (Low) {
        if (Low != Degree || Base)
          return {};
        Base = T;
      } else if (Wrapped)
        return {};
    }
    if (!Base || Edges > limits::kStructuralFactorMaxEdges)
      return {};
    auto Ops = unscaled(Base);
    const size_t Work = Edges + Terms.size() + 2 * Ops.size() + Rebuilt;
    const size_t Space =
        Ops.size() * sizeof(Column) + (Edges + Rebuilt) * sizeof(SymRef);
    if (!Budget.canConsume(Work + (Wrapped ? Ops.size() : Edges)) ||
        Bytes < Space)
      return {};

    ColumnList Columns;
    unsigned D = 0;
    for (auto V : Ops) {
      auto F = readSlice(Ctx, V, Budget);
      if (!F.Word || F.Begin || F.Signed || F.Low || F.End == Width ||
          F.End < Width - F.End || Ctx.width(F.Word) != Width ||
          (D && D != F.End))
        return {};
      D = F.End;
      auto C = llvm::find_if(Columns,
                             [&](const auto &C) { return C.Word == F.Word; });
      if (C == Columns.end())
        Columns.push_back({F.Word, 1});
      else
        ++C->Count;
    }
    const auto Unit = nativeUnits(Base);
    llvm::SmallVector<SymRef, 4> Residuals;
    for (auto T : Terms) {
      if (T == Base)
        continue;
      if (Wrapped) {
        if (!addWrappedColumn(T, Degree, D, Unit, Columns, Residuals))
          return {};
      } else if (!addColumn(T, D, Columns))
        return {};
    }
    if (!Budget.canConsume(Work) || Bytes < Space)
      return {};
    Budget.consume(Work);
    Bytes -= Space;
    return assembleColumns(Columns, D, Unit, Residuals);
  }

  SymRef assembleColumns(ColumnList &Columns, unsigned D, uint64_t Unit,
                         llvm::SmallVectorImpl<SymRef> &Residuals) {
    const uint64_t Mask = (uint64_t(1) << D) - 1;
    auto K = Ctx.mkConst(Width, D);
    auto Body = Ctx.mkConst(Width, Unit);
    llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Common, Prefix;
    // The last nonzero correction repeats each earlier word.
    // Put the most expensive words outside that prefix.
    llvm::sort(Columns, [&](const auto &X, const auto &Y) {
      return std::pair(readingCost(Ctx, X.Word), X.Word) <
             std::pair(readingCost(Ctx, Y.Word), Y.Word);
    });
    for (auto [Word, Count, S, U] : Columns) {
      // The two readings of a suffix differ by a multiple of
      // 2^(Width-D); a D-aligned coefficient can move between them.
      uint64_t Correction = (Count * Unit) << D;
      if (!(S & Mask)) {
        U += S - Correction;
        S = 0;
      } else if (!(U & Mask)) {
        S += U - Correction;
        U = 0;
      } else
        S -= Correction;
      auto A = Ctx.mkConst(Width, S), B = Ctx.mkConst(Width, U);
      if (Ctx.isConstZero(A) && Ctx.isConstZero(B)) {
        Common.append(Count, Word);
        continue;
      }
      Common.append(Count - 1, Word);
      auto Signed = Ctx.isConstZero(A) ? A : Ctx.mkMul(A, Ctx.mkAShr(Word, K));
      auto Unsigned =
          Ctx.isConstZero(B) ? B : Ctx.mkMul(B, Ctx.mkLShr(Word, K));
      auto Delta = Ctx.mkAdd(Signed, Unsigned);
      // Product rule: append X as X*Body + Delta*old product.
      Prefix.push_back(Delta);
      Body = Ctx.mkAdd(Ctx.mkMul(Word, Body), Ctx.mkMul(Prefix));
      Prefix.back() = Word;
    }
    Common.push_back(Body);
    auto Result = Ctx.mkMul(Common);
    if (Residuals.empty())
      return Result;
    Residuals.push_back(Result);
    return Ctx.mkAdd(Residuals);
  }

  // Distinct scaled extensions can only share their literal.
  // Allow one additional product if none of its factors is an
  // extension. Even sharing every scale then saves at most one
  // literal and one multiply per additional term.
  bool scalesCannotWin(SymRef E, SymRef Best) {
    if (Ctx.op(E) != SymOp::Add)
      return false;
    const auto N = Ctx.numOperands(E);
    if (N > limits::kStructuralFactorMaxTerms ||
        llvm::SaturatingAdd(readingCost(Ctx, Best), size_t(2) * (N - 1)) >=
            readingCost(Ctx, E) ||
        !Budget.canConsume(N))
      return false;
    auto Extension = [&](SymRef V) {
      return Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt;
    };
    size_t Work = N;
    for (auto T : Ctx.operands(E)) {
      if (Extension(scaledAtom(Ctx, T) ? Ctx.operand(T, 1) : T))
        continue;
      if (Work != N || Ctx.op(T) != SymOp::Mul)
        return false;
      auto Tail = unscaled(T);
      Work += Tail.size();
      if (Tail.size() < 2 || !Budget.canConsume(Work) ||
          llvm::any_of(Tail, Extension))
        return false;
    }
    Budget.consume(Work);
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
    struct Run {
      SymRef Value;
      unsigned Copies;
      unsigned Index, Offset;
    };
    llvm::SmallVector<Run, limits::kStructuralFactorMaxEdges> Keys;
    std::bitset<limits::kStructuralFactorMaxEdges> Seen;
    bool Repeated = false;
    unsigned ProductCount = 0;
    for (auto [I, T] : llvm::enumerate(Terms)) {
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
        // A collision only keeps the exact run comparison below.
        const auto Bit = V.index() % Seen.size();
        Repeated |= Seen[Bit];
        Seen[Bit] = true;
        Keys.push_back({V, Copies, unsigned(I),
                        unsigned(Ctx.numOperands(T) - Factors.size())});
        Factors = Factors.drop_front(Copies);
      }
    }
    if (ProductCount < 2 || !Repeated)
      return E;
    const size_t Edges = Keys.size() + Terms.size();
    const size_t Storage = Keys.size() * sizeof(Run) +
                           2 * Edges * sizeof(SymRef) +
                           Terms.size() * sizeof(unsigned);
    if (!Budget.canConsume(Edges) || Bytes < Storage)
      return E;

    // Equal factors sort by their run length. The first run gives the
    // largest exponent that can be taken from every selected product.
    llvm::sort(Keys, [](Run A, Run B) {
      return std::pair(A.Value, A.Copies) < std::pair(B.Value, B.Copies);
    });
    using Group = llvm::ArrayRef<Run>;
    llvm::SmallVector<Group, 1 + limits::kMaxSliceProductFactors> Divisor;
    static_assert(limits::kStructuralFactorMaxTerms <= 64);
    uint64_t Selected = 0;
    Group Best;
    Group Pending(Keys);
    while (!Pending.empty()) {
      auto V = Pending.front().Value;
      auto Matches = Pending.take_while([V](Run K) { return K.Value == V; });
      Pending = Pending.drop_front(Matches.size());
      if (Matches.size() < 2 || Matches.size() < Best.size())
        continue;
      // All factors with the same set of rows can be taken together,
      // even if other rows of the sum do not contain any of them.
      uint64_t Rows = 0;
      for (auto K : Matches)
        Rows |= uint64_t(1) << K.Index;
      const bool Prefer =
          Matches.size() > Best.size() ||
          readingCost(Ctx, V) > readingCost(Ctx, Best.front().Value);
      if (Rows != Selected) {
        if (!Prefer)
          continue;
        Divisor.clear();
        Selected = Rows;
      }
      if (Prefer)
        Best = Matches;
      Divisor.push_back(Matches);
    }
    if (Best.empty()) {
      Budget.consume(Edges);
      return E;
    }

    // Each run carries its original operand offset. Mark exactly the
    // copies in the common divisor; the remaining set bits enumerate
    // the quotient without searching or erasing from the product again.
    static_assert(1 + limits::kMaxSliceProductFactors <
                  std::numeric_limits<unsigned>::digits);
    auto Bits = [](unsigned N) { return (1u << N) - 1; };
    std::array<unsigned, limits::kStructuralFactorMaxTerms> Remove{};
    llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Factors;
    for (auto G : Divisor) {
      const unsigned N = G.front().Copies;
      Factors.append(N, G.front().Value);
      for (auto K : G)
        Remove[K.Index] |= Bits(N) << K.Offset;
    }
    // For a pair, a common scale outside the divisor search can
    // expose two single terms (often disjoint fields of one word).
    // Include it now instead of rebuilding both scaled quotients.
    if (!IncludeScales && Terms.size() == 2) {
      auto K = Ctx.operand(Terms.front(), 0);
      if (Ctx.isConst(K) && Ctx.operand(Terms.back(), 0) == K &&
          llvm::all_of(Best, [&](Run R) {
            auto Keep =
                Bits(Ctx.numOperands(Terms[R.Index])) & ~(Remove[R.Index] | 1u);
            return std::has_single_bit(Keep) &&
                   maskable(
                       Ctx.operand(Terms[R.Index], std::countr_zero(Keep)));
          })) {
        Factors.push_back(K);
        Remove[0] |= 1;
        Remove[1] |= 1;
      }
    }
    // Snapshot the unaffected terms and all single-factor quotients
    // directly. Only the remaining products need to be rebuilt; none
    // of their operand views can survive interning the next product.
    llvm::SmallVector<SymRef, 8> Rest, Quotients;
    llvm::SmallVector<std::pair<unsigned, unsigned>, 8> Rebuild;
    size_t Work = Edges;
    for (auto [I, T] : llvm::enumerate(Terms)) {
      if (!Remove[I]) {
        Rest.push_back(T);
        continue;
      }
      unsigned Keep = Bits(Ctx.numOperands(T)) & ~Remove[I];
      if (std::has_single_bit(Keep)) {
        Quotients.push_back(Ctx.operand(T, std::countr_zero(Keep)));
        continue;
      }
      Work += !Keep || llvm::isShiftedMask_32(Keep) ? 1 : std::popcount(Keep);
      Rebuild.emplace_back(Quotients.size(), Keep);
      Quotients.push_back(T);
    }
    if (!Budget.canConsume(Work))
      return E;
    Budget.consume(Work);
    Bytes -= Storage;
    for (auto [I, Keep] : Rebuild) {
      auto Ops = Ctx.operands(Quotients[I]);
      if (!Keep) {
        Quotients[I] = Ctx.mkOne(Ctx.width(E));
      } else if (llvm::isShiftedMask_32(Keep)) {
        Quotients[I] =
            Ctx.mkMul(Ops.slice(std::countr_zero(Keep), std::popcount(Keep)));
      } else {
        llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Q;
        for (; Keep; Keep &= Keep - 1)
          Q.push_back(Ops[std::countr_zero(Keep)]);
        Quotients[I] = Ctx.mkMul(Q);
      }
    }
    // A single remaining edge can hide an arbitrarily wide sum.
    // Two disjoint masks can also restore the entire word and expose
    // a product to the final multiplication. Pay for those extra
    // operand lists before either builder can open them.
    for (auto Q : Quotients) {
      if (Ctx.op(Q) == SymOp::And && Ctx.numOperands(Q) == 2 &&
          Ctx.isConst(Ctx.operand(Q, 0)))
        Q = Ctx.operand(Q, 1);
      if ((Ctx.op(Q) == SymOp::Add || Ctx.op(Q) == SymOp::Mul) &&
          Ctx.numOperands(Q) > limits::kMaxSliceProductFactors &&
          !reserveProjection(Q))
        return E;
    }
    if (Rest.size() > 1) {
      auto Other = factor(Ctx.mkAdd(Rest), Depth + 1, IncludeScales);
      Rest.assign(1, Other);
    }
    Factors.push_back(factor(Ctx.mkAdd(Quotients), Depth + 1, IncludeScales));
    Rest.push_back(Ctx.mkMul(Factors));
    auto R = Ctx.mkAdd(Rest);
    return readingScore(Ctx, R) < readingScore(Ctx, E) ? R : E;
  }

  // Scaling an isolated shift can mask its source. Include a
  // coefficient already in the digit: multiplication flattens it
  // before matching the shift count, modulo the word width.
  bool reserveDigitScale(SymRef V, llvm::APInt K) {
    if (scaledAtom(Ctx, V)) {
      K *= nativeUnits(V);
      V = Ctx.operand(V, 1);
    }
    return Ctx.op(V) != SymOp::LShr ||
           !matchingShiftPower(Ctx, Ctx.operand(V, 1), K) ||
           reserveProjection(Ctx.operand(V, 0));
  }

  // Reassemble A*lo(X,p)*Y + B*hi(X,p)*Y even if Y is masked
  // differently in the two terms. A single signed bit is minus the
  // same unsigned bit. For a longer signed digit only the
  // contribution moved into the low row must hide its sign padding.
  SymRef joinDigits(SymRef L, SymRef H, bool Residual = false) {
    auto Low = unscaled(L), High = unscaled(H);
    if (Low.size() != 2 || High.size() != 2 || Bytes < 3 * sizeof(SymRef))
      return {};
    auto Slice = [&](SymRef F) {
      return shifted(F) ||
             ((Ctx.op(F) == SymOp::SExt || Ctx.op(F) == SymOp::ZExt) &&
              Ctx.op(Ctx.operand(F, 0)) == SymOp::Extract);
    };
    const auto Bits = llvm::maskTrailingOnes<uint64_t>(Width);
    auto J = Slice(High[0]) ? 0u : 1u;
    const bool Aligned = !Slice(High[J]);
    if (Aligned) {
      // Multiplication can put the digit back in place before
      // the product solver sees it. Accept a complete suffix only.
      auto Suffix = [&](SymRef F) {
        return masked(F) && std::has_single_bit((-nativeUnits(F)) & Bits);
      };
      J = Suffix(High[0]) ? 0u : 1u;
      if (!Suffix(High[J]))
        return {};
    }
    auto D = High[J];
    auto View = Ctx.operand(D, 0);
    const bool Shift = shifted(D);
    const auto X = Aligned ? Ctx.operand(D, 1)
                   : Shift ? View
                           : Ctx.operand(View, 0);
    const uint64_t Position = Aligned ? std::countr_zero(nativeUnits(D))
                              : Shift
                                  ? Ctx.constWords(Ctx.operand(D, 1)).front()
                                  : Ctx.node(View).Aux;
    if (!Position || Position >= Width || Ctx.width(X) != Width)
      return {};
    const unsigned P = Position;
    const unsigned N = Shift || Aligned ? Width - P : Ctx.width(View);
    auto Mask = llvm::maskTrailingOnes<uint64_t>(P);
    const auto Prefix = [&](SymRef F) {
      if (masked(F))
        return Ctx.operand(F, 1) == X && nativeUnits(F) == Mask;
      if (Ctx.op(F) != SymOp::ZExt && !(P == 1 && Ctx.op(F) == SymOp::SExt))
        return false;
      auto Digit = Ctx.operand(F, 0);
      return Ctx.op(Digit) == SymOp::Extract && !Ctx.node(Digit).Aux &&
             Ctx.width(Digit) == P && Ctx.operand(Digit, 0) == X;
    };
    unsigned I = Prefix(Low[0]) ? 0 : 1;
    if (!Prefix(Low[I]))
      return {};
    auto A = Low[1 - I], B = High[1 - J];
    auto Word = [&](SymRef F) { return masked(F) ? Ctx.operand(F, 1) : F; };
    auto Y = Word(A);
    auto Degree = [&](SymRef V) {
      return Ctx.op(V) == SymOp::Mul ? Ctx.numOperands(V) : 1u;
    };
    if (Y != Word(B) || !maskable(X) || Degree(X) + Degree(Y) > Band::Degree)
      return {};
    const auto Q = nativeUnits(H);
    auto K = nativeUnits(L);
    const unsigned Live =
        Width -
        std::min<unsigned>(Width, std::countr_zero(Q) + (Aligned ? P : 0));
    if (Ctx.op(Low[I]) == SymOp::SExt)
      K = -K & Bits;
    const auto M = masked(A) ? nativeUnits(A) : Bits;
    const auto R = masked(B) ? nativeUnits(B) : Bits;
    const bool Negate = N == 1 && Ctx.op(D) == SymOp::SExt;
    const unsigned End = P + N;
    const unsigned Needed = Width - std::countr_zero(K);
    const bool Whole = End + std::countr_zero(M) >= Needed;
    if (!Whole && !Negate && Ctx.op(D) == SymOp::SExt)
      return {};
    const auto Moved = (Negate ? -K : K) << (Aligned ? 0 : P);
    const unsigned Precision = Width - (Aligned ? P : 0);
    auto Delta = (Q - Moved) & llvm::maskTrailingOnes<uint64_t>(Precision);
    if (((M ^ R) & llvm::maskTrailingOnes<uint64_t>(Live)) != 0) {
      // Different peer masks need not prevent the join. After
      // completing X in the low row, the upper digit D multiplies
      // Q*(Y&R) - Moved*(Y&M). Rebuild only a single residual mask.
      if (!Residual || !Whole || !(Ctx.isVar(X) || simpleWord(Ctx, X)) ||
          !(Ctx.isVar(Y) || simpleWord(Ctx, Y)))
        return {};
      MaskWeight Pieces(Precision);
      if (!Pieces.add(M & ~R, -Moved) || !Pieces.add(R & ~M, Q) ||
          !Pieces.add(M & R, Delta))
        return {};
      const size_t Work = 6 + (Pieces.Mask ? 5 : 0);
      if (!Budget.canConsume(Work) || Bytes < Work * sizeof(SymRef))
        return {};
      Budget.consume(Work);
      if (unsigned(std::countr_one(M)) >= Needed)
        A = Y;
      auto Base = Ctx.mkMul({Ctx.mkConst(Width, K), X, A});
      if (!Pieces.Mask)
        return Base;
      const unsigned Z = std::countr_zero(Pieces.Mask);
      auto Scale = llvm::APInt(Width, Pieces.Unit & Bits);
      trimWeight(Scale, Precision - Z);
      auto Peer = unsigned(std::countr_one(Pieces.Mask)) >=
                          Precision - Scale.countr_zero()
                      ? Y
                      : Ctx.mkAnd(Y, Ctx.mkConst(Width, Pieces.Mask));
      if (!Aligned)
        if (auto Field = paidMask(D, Scale, Z))
          D = Field;
      return Ctx.mkAdd(Base, Ctx.mkMul({Ctx.mkConst(Scale), D, Peer}));
    }
    if (Residual || (Aligned && Delta) || !Budget.canConsume(6))
      return {};
    Budget.consume(6);
    // The low prefix is X minus the displaced digit. Only this
    // subtraction has to hide sign padding: the original high weight
    // still multiplies the actual, possibly signed, digit.
    auto Keep = llvm::maskTrailingOnes<uint64_t>(End);
    if (!Delta && X == Y && Keep == M && End + 1 >= Needed)
      return Ctx.mkMul({Ctx.mkConst(Width, K), X, X});
    if (!Whole && !reserveDigitMask(X))
      return {};
    auto V = Whole ? X : Ctx.mkAnd(X, Ctx.mkConst(Width, Keep));
    if (unsigned(std::countr_one(M)) >= std::max(Needed, Live))
      A = Y;
    if (Whole && Delta && simpleWord(Ctx, X) &&
        !((Delta + 2 * Moved) & llvm::maskTrailingOnes<uint64_t>(Precision))) {
      // K*X - 2*K*(X&M) = K*((X^M)-M). Form the correction
      // before addition can flatten the original word.
      if (Ctx.op(X) == SymOp::Xor) {
        const auto Extra = Ctx.numOperands(X) - 1;
        if (!Budget.canConsume(Extra) || Bytes < (3 + Extra) * sizeof(SymRef))
          return {};
        Budget.consume(Extra);
      }
      const auto MovedMask = Bits ^ Mask;
      auto V = Ctx.mkXor(X, Ctx.mkConst(Width, MovedMask));
      return Ctx.mkMul({Ctx.mkConst(Width, K), A,
                        Ctx.mkAdd(V, Ctx.mkConst(Width, -MovedMask))});
    }
    if (!reserveDigitScale(V, llvm::APInt(Width, K))) {
      // Without a correction the nonconstant peer can stay in the
      // product, so there is no need to scale the shifted digit alone.
      if (Delta)
        return {};
      return Ctx.mkMul({Ctx.mkConst(Width, K), V, A});
    }
    auto Full = Ctx.mkMul(Ctx.mkConst(Width, K), V);
    if (Delta) {
      // The two scales may cancel, exposing a sum. Adding the
      // correction reopens the factor lists of its scaled terms.
      if (Ctx.op(Full) == SymOp::Add && !simpleWord(Ctx, Full) &&
          !reserveProjection(Full))
        return {};
      auto Scale = llvm::APInt(Width, Delta);
      const unsigned Padding = std::countr_zero(M);
      if (Padding < Live) {
        if (auto Field = paidMask(D, Scale, Padding))
          D = Field;
      }
      if (!reserveDigitScale(D, Scale))
        return {};
      Full = Ctx.mkAdd(Full, Ctx.mkMul(Ctx.mkConst(Scale), D));
    }
    // The restored scale can fold to a literal, leaving a lone
    // shift in what was the common, unscaled peer.
    if (Ctx.isConst(Full) && !reserveDigitScale(A, Ctx.constValue(Full)))
      return {};
    return Ctx.mkMul(A, Full);
  }

  // Only two product bits survive. A mask ending in 01 selects a
  // Boolean modulo four; any number of such factors multiply as AND.
  SymRef projectTwoBitGates(SymRef T, unsigned Gates) {
    auto Ops = unscaled(T);
    const auto N = std::popcount(Gates);
    // Read and rebuild one bounded row, including the two edges of
    // each selected mask. Keep the original projection if it cannot fit.
    const size_t Work = 2 * (Ctx.numOperands(T) + N);
    if (Bytes < Work * sizeof(SymRef) || !Budget.canConsume(Work))
      return {};
    if (N > 1) {
      llvm::SmallVector<SymRef, 1 + Band::Degree> Bits, Rest;
      for (auto [I, V] : llvm::enumerate(Ops)) {
        if (!(Gates & (1u << I))) {
          Rest.push_back(V);
          continue;
        }
        auto X = Ctx.operand(V, 1);
        if (!Ctx.isVar(X) && !simpleWord(Ctx, X))
          return {};
        Bits.push_back(V);
      }
      Budget.consume(Work);
      auto Combined = Ctx.mkAnd(Bits);
      // Gates can intersect to a literal, exposing K*(X >> p).
      // Its strength reduction can flatten the entire source.
      if (Ctx.isConst(Combined) && !Ctx.isConstZero(Combined) &&
          Rest.size() == 1 && Ctx.op(Rest.front()) == SymOp::LShr &&
          !reserveProjection(Ctx.operand(Rest.front(), 0)))
        return {};
      Rest.push_back(Combined);
      Rest.push_back(Ctx.mkConst(Width, nativeUnits(T)));
      return Ctx.mkMul(Rest);
    }
    if (Ops.size() != 3)
      return {};
    auto Word = [&](SymRef F) {
      return masked(F) && (nativeUnits(F) & 3) == 3 ? Ctx.operand(F, 1) : F;
    };
    const auto I = std::countr_zero(Gates);
    auto X = Ctx.operand(Ops[I], 1);
    auto Y = Word(Ops[(I + 1) % 3]), Z = Word(Ops[(I + 2) % 3]);
    if (!Ctx.isVar(Y))
      std::swap(Y, Z);
    const bool Sum = Ctx.op(Z) == SymOp::Add;
    if (!Ctx.isVar(X) || !Ctx.isVar(Y) || (!Sum && Ctx.op(Z) != SymOp::Xor) ||
        Ctx.numOperands(Z) != 2 || Ctx.operand(Z, 0) != std::min(X, Y) ||
        Ctx.operand(Z, 1) != std::max(X, Y))
      return {};
    // For odd X, X xor Y = X-Y and Y^2 = (XY & 1) modulo four.
    // Y*(X xor Y) thus keeps bit one of XY; Y*(X+Y) keeps that of
    // -XY. Masking by 2*X also clears both bits for even X.
    Budget.consume(Work);
    auto P = Ctx.mkMul(X, Y);
    auto M = Ctx.mkMul(Ctx.mkConst(Width, 2), X);
    auto D = Ctx.mkAnd(Sum ? Ctx.mkNeg(P) : P, M);
    return Ctx.mkMul(Ctx.mkConst(Width, nativeUnits(T)), D);
  }

  // K*U*V + Q*digit(X,p)*B can share K even if V and B differ.
  // Restore the displaced field only when its observable weight is
  // +/-1 or +/-K. In particular, do not drop a live signed extension.
  SymRef shareDisplaced(SymRef L, SymRef H) {
    if (Ctx.numOperands(H) != 3 || !Ctx.isConst(Ctx.operand(H, 0)) ||
        (nativeUnits(H) & 1) || unscaled(L).size() != 2)
      return {};
    const auto Fields = unscaled(H);
    const unsigned I = masked(Fields[0]) || Ctx.isVar(Fields[0]) ? 1 : 0;
    const auto B = Fields[1 - I];
    if (!masked(B) && !Ctx.isVar(B))
      return {};
    // Visit both rows and rebuild the two products. The mask builder
    // pays separately for a projection. Copy refs before it can relocate
    // operands.
    const size_t Work = Ctx.numOperands(L) + Ctx.numOperands(H) + 2;
    if (Bytes < 6 * sizeof(SymRef) + 2 * sizeof(uint64_t) ||
        !Budget.canConsume(Work + 2))
      return {};
    const auto U = unscaled(L)[0], V = unscaled(L)[1];
    const auto K = nativeUnits(L);
    const unsigned Pad = masked(B) ? std::countr_zero(nativeUnits(B)) : 0;
    auto Scale = Ctx.constValue(Ctx.operand(H, 0));
    auto Field = paidMask(Fields[I], Scale, Pad, K);
    if (!Field || !Budget.canConsume(Work))
      return {};
    Budget.consume(Work);
    auto Term = Ctx.mkMul(Field, B);
    if (Scale.isOne())
      return Ctx.mkAdd(L, Term);
    if (Scale.isAllOnes())
      return Ctx.mkSub(L, Term);
    auto Other = Ctx.mkMul(U, V);
    auto Pair = Scale.getZExtValue() == K ? Ctx.mkAdd(Other, Term)
                                          : Ctx.mkSub(Other, Term);
    return Ctx.mkMul(Ctx.mkConst(Width, K), Pair);
  }

  // In L + Q * D * B, only W-ctz(Q) bits of the companion B can
  // matter. Conversely, every low zero of B also hides a bit of D or Q.
  // Use these two bounds independently: never spend B's zeros on B.
  SymRef projectPeer(SymRef L, SymRef H, bool TryDisplaced) {
    if (unscaled(L).size() != 2 || unscaled(H).size() != 2)
      return {};
    auto Word = [&](SymRef F) {
      auto Op = Ctx.op(F);
      return Ctx.isVar(F) ||
             ((Op == SymOp::Add || Op == SymOp::Mul || isBitwise(Op)) &&
              Ctx.numOperands(F) == 2 && Ctx.isVar(Ctx.operand(F, 0)) &&
              Ctx.isVar(Ctx.operand(F, 1)));
    };
    auto Extended = [&](SymRef F) {
      if (Ctx.op(F) != SymOp::SExt && Ctx.op(F) != SymOp::ZExt)
        return false;
      auto D = Ctx.operand(F, 0);
      if (Ctx.op(D) != SymOp::Extract)
        return false;
      auto X = Ctx.operand(D, 0);
      return Ctx.width(X) == Width && Word(X);
    };
    auto Plain = [&](SymRef F) { return masked(F) ? Ctx.operand(F, 1) : F; };
    // The product builder can have restored the shift already. Even
    // a non-contiguous mask supplies its leading run of low zero bits.
    auto Aligned = [&](SymRef F) {
      return masked(F) && !(nativeUnits(F) & 1) && Word(Plain(F));
    };
    auto Digit = [&](SymRef F) {
      return Aligned(F) || Extended(Plain(F)) ||
             (shifted(F) && Word(Ctx.operand(F, 0)));
    };
    auto D = unscaled(H)[0], B = unscaled(H)[1];
    if (!Digit(D) || !Word(Plain(B)))
      std::swap(D, B);
    if (!Digit(D) || !Word(Plain(B)))
      return {};
    const auto U = unscaled(L)[0], V = unscaled(L)[1];
    if ((!Word(Plain(U)) && !Digit(U)) || (!Word(Plain(V)) && !Digit(V)))
      return {};
    const unsigned Fixed = Aligned(D) ? std::countr_zero(nativeUnits(D)) : 0;
    const bool Clip = masked(D) && !Fixed;
    const auto Y = Plain(B);
    const auto All = llvm::maskTrailingOnes<uint64_t>(Width);
    const auto R = masked(B) ? nativeUnits(B) : All;
    const unsigned Pad = std::countr_zero(R);
    const auto K = nativeUnits(L);
    auto Q = nativeUnits(H);
    // Bounded binary factors only. Own all handles before any builder can
    // relocate the operand pool. Include the final products and the sum.
    const size_t Work = Ctx.numOperands(L) + Ctx.numOperands(H) + 4 + 2 * Clip;
    if (Bytes < 10 * sizeof(SymRef) + 4 * sizeof(uint64_t) ||
        !Budget.canConsume(Work))
      return {};
    if (Pad + Fixed + std::countr_zero(Q) >= Width) {
      Budget.consume(Work);
      return L;
    }

    unsigned Cut = 0;
    bool Bit = false;
    if (Clip) {
      const auto Ext = Plain(D), A = Ctx.operand(Ext, 0);
      const unsigned Live = Width - Pad - std::countr_zero(Q);
      const auto M = nativeUnits(D) & llvm::maskTrailingOnes<uint64_t>(Live);
      if (!M) {
        Budget.consume(Work);
        return L;
      }
      // A one-bit sign extension is zero or all ones. A clipped copy
      // is exactly M times the unsigned bit, including disconnected M.
      if (Ctx.op(Ext) == SymOp::SExt && Ctx.width(A) == 1 && Q != 1 &&
          Q != All) {
        Q = (Q * M) & All;
        Bit = true;
      } else {
        if (M & (M + 1))
          return {};
        const unsigned Count = std::countr_one(M);
        if (Count < Live)
          Cut = Count;
      }
      D = Ext;
    }
    const auto Visible =
        llvm::maskTrailingOnes<uint64_t>(Width - Fixed - std::countr_zero(Q));
    const bool Drop = masked(B) && (R & Visible) == Visible;
    auto Shares = [&](SymRef A) {
      if (Plain(A) == Y) {
        const auto M = masked(A) ? nativeUnits(A) : All;
        return !((M ^ R) & Visible);
      }
      // A signed low digit has the original low bits only up to its
      // own width. Never use the original word for an observed sign copy.
      if ((R & Visible) != Visible || !Extended(A))
        return false;
      const auto Low = Ctx.operand(A, 0);
      return !Ctx.node(Low).Aux && Ctx.operand(Low, 0) == Y &&
             Ctx.width(Low) >= unsigned(std::bit_width(Visible));
    };
    const auto Peer = Shares(U) ? U : Shares(V) ? V : SymRef{};
    const auto Keep = llvm::maskTrailingOnes<uint64_t>(Width - Pad - Fixed);
    auto Same = [&](uint64_t T) { return !((Q ^ T) & Keep); };
    const bool Unit = Q != 1 && Q != All && (Same(1) || Same(All));
    const bool Common =
        K != 1 && K != All && Q != 1 && Q != All && (Same(K) || Same(-K));
    if (!Clip && !Peer && !Drop && !Unit && !Common)
      return TryDisplaced && !Fixed ? shareDisplaced(L, H) : SymRef{};

    Budget.consume(Work);
    if (Bit) {
      D = Ctx.mkZExt(Ctx.operand(D, 0), Width);
    } else if (Cut) {
      // Preserve exactly the observed copies of the sign. Narrower
      // masks see only payload; wider masks see the complete extension.
      auto A = Ctx.operand(D, 0);
      if (Cut < Ctx.width(A))
        A = Ctx.mkExtract(Ctx.operand(A, 0), Ctx.node(A).Aux, Cut);
      else if (Ctx.op(D) == SymOp::SExt && Cut > Ctx.width(A))
        A = Ctx.mkSExt(A, Cut);
      D = Ctx.mkZExt(A, Width);
    }
    if (Unit)
      Q = Same(1) ? 1 : All;
    if (Peer) {
      auto Other = Ctx.mkMul(Ctx.mkConst(Width, K), Peer == U ? V : U);
      auto Part = Ctx.mkMul(Ctx.mkConst(Width, Q), D);
      return Ctx.mkMul(Peer, Ctx.mkAdd(Other, Part));
    }
    if (Drop)
      B = Y;
    if (Common && !Unit) {
      auto Other = Ctx.mkMul(U, V);
      auto Term = Ctx.mkMul(D, B);
      auto Pair = Same(K) ? Ctx.mkAdd(Other, Term) : Ctx.mkSub(Other, Term);
      return Ctx.mkMul(Ctx.mkConst(Width, K), Pair);
    }
    return Ctx.mkAdd(L, Ctx.mkMul({Ctx.mkConst(Width, Q), D, B}));
  }

  // A split sign-bit product can use the same word several times
  // at different offsets. Project the two weights separately before
  // looking for common factors: only bit zero is idempotent.
  SymRef projectPair(llvm::ArrayRef<SymRef> Terms, bool HaveReduction) {
    if (Width > 64 || !llvm::all_of(Terms, [&](SymRef T) {
          return Ctx.op(T) == SymOp::Mul &&
                 Ctx.numOperands(T) <= 1 + Band::Degree;
        }))
      return {};
    const auto Narrow = [&](SymRef T) {
      const auto Scale = Ctx.operand(T, 0);
      return Ctx.isConst(Scale) &&
             unsigned(std::countr_zero(nativeUnits(T))) + 2 >= Width;
    };
    if (!Narrow(Terms.front()) && !Narrow(Terms.back()))
      return {};
    // Leave products with several whole variables to the
    // column solver, which has the complete coefficient basis.
    for (auto T : Terms)
      if (llvm::count_if(unscaled(T), [&](SymRef X) { return Ctx.isVar(X); }) >
              1 &&
          !Narrow(T))
        return {};
    const size_t Edges =
        Ctx.numOperands(Terms.front()) + Ctx.numOperands(Terms.back());
    if (Bytes < std::max<size_t>(Edges, 1 + Band::Degree) * sizeof(SymRef) ||
        !Budget.canConsume(2 * Edges))
      return {};
    Budget.consume(2 * Edges);
    llvm::SmallVector<SymRef, 2> Rows(Terms);
    // Keep the common scale available to factor(). A shorter existing
    // projection already covered a two-factor row; an extra coordinate
    // can still hide a paid shift behind an independent unpacked field.
    const bool Shared =
        Ctx.operand(Terms.front(), 0) == Ctx.operand(Terms.back(), 0);
    std::array<unsigned, 2> Gates{};
    for (auto [Row, T] : llvm::enumerate(Rows)) {
      const bool Restore =
          !Shared && (!HaveReduction || unscaled(T).size() > 2);
      auto K = nativeUnits(T);
      unsigned Padding = 0, NarrowBits = 0;
      for (auto [I, F] : llvm::enumerate(unscaled(T)))
        if (masked(F)) {
          const auto Mask = nativeUnits(F);
          Padding += std::countr_zero(Mask);
          if ((Mask & 3) == 1)
            NarrowBits |= 1u << I;
        }
      if (Padding + std::countr_zero(K) >= Width) {
        T = Ctx.mkZero(Width);
        continue;
      }
      const unsigned Live = Width - std::countr_zero(K) - Padding;
      if (Live == 2)
        Gates[Row] = NarrowBits;
      llvm::SmallVector<SymRef, 1 + Band::Degree> Factors;
      size_t Degree = 0;
      const auto Count = Ctx.numOperands(T);
      for (size_t I = 0; I < Count; ++I) {
        auto F = Ctx.operand(T, I);
        if (!I && Padding && Ctx.isConst(F)) {
          auto Scale = llvm::APInt(Width, K);
          trimWeight(Scale, Width - Padding);
          F = Ctx.mkConst(Scale);
        }
        // A single bit is idempotent and equals the original word
        // squared modulo four. Reserve space for the rest of the row
        // and don't duplicate a compound expression to expose a square.
        if (Live == 2 && masked(F) && nativeUnits(F) == 1) {
          auto X = Ctx.operand(F, 1);
          const size_t Start = I;
          while (I + 1 < Count && Ctx.operand(T, I + 1) == F)
            ++I;
          if ((Ctx.isVar(X) || (I != Start && simpleWord(Ctx, X))) &&
              Degree + 2 + (Count - I - 1) <= Band::Degree) {
            Degree += 2;
            Factors.push_back(X);
            Factors.push_back(X);
            continue;
          }
        }
        if (masked(F) && unsigned(std::countr_one(nativeUnits(F))) >= Live)
          F = Ctx.operand(F, 1);
        if (Restore && I && !(K & 1)) {
          auto Scale = llvm::APInt(Width, K);
          if (auto M = paidMask(F, Scale, Padding)) {
            Factors.front() = Ctx.mkConst(Scale);
            K = Scale.getZExtValue();
            F = M;
          }
        }
        if (Ctx.op(F) == SymOp::ZExt || Ctx.op(F) == SymOp::SExt) {
          auto Digit = Ctx.operand(F, 0);
          if (Ctx.width(Digit) >= Live) {
            if (Ctx.op(Digit) == SymOp::Extract &&
                Ctx.width(Ctx.operand(Digit, 0)) == Width) {
              const auto Start = Ctx.node(Digit).Aux;
              F = Ctx.operand(Digit, 0);
              if (Start)
                F = Ctx.mkLShr(F, Ctx.mkConst(Width, Start));
            } else if (auto Pair = projectedVariables(Ctx, Digit, Width);
                       Pair[0] && Budget.canConsume(3)) {
              Budget.consume(3);
              F = Ctx.rebuild(Digit, Pair);
            }
          }
        }
        if (Live == 1 && Ctx.op(F) == SymOp::AShr &&
            Ctx.isConst(Ctx.operand(F, 1)) &&
            Ctx.constWords(Ctx.operand(F, 1)).front() < Width)
          F = Ctx.mkLShr(Ctx.operand(F, 0), Ctx.operand(F, 1));
        // Only parity factors are idempotent. A newly folded
        // constant may match the scale; a padded operand carries
        // its low zeros once per occurrence.
        if (Live == 1 && !Ctx.isConst(F) && llvm::is_contained(Factors, F) &&
            (!masked(F) || (nativeUnits(F) & 1)))
          continue;
        // Removing a mask can expose an entire nested product.
        if (!Ctx.isConst(F)) {
          Degree += Ctx.op(F) == SymOp::Mul ? unscaled(F).size() : 1;
          if (Degree > Band::Degree)
            return {};
        }
        Factors.push_back(F);
      }
      if (Live == 1)
        for (auto &F : Factors)
          F = conditionedBit(Ctx, F, Factors);
      // Removing repeated parity factors can expose K*(X >> p).
      // Keep this row if rebuilding its source mask would not fit.
      if (Factors.size() == 2 && Ctx.isConst(Factors.front()) &&
          !reserveDigitScale(Factors.back(), Ctx.constValue(Factors.front())))
        continue;
      T = Ctx.mkMul(Factors);
    }
    // Try the original shared-factor reading first: merging two
    // masks in one row can hide a factor common to both rows.
    auto Best = factor(Ctx.mkAdd(Rows), 0, true);
    bool Changed = false;
    for (auto [I, Gate] : llvm::enumerate(Gates)) {
      if (!Gate)
        continue;
      auto P = projectTwoBitGates(Terms[I], Gate);
      if (P && readingScore(Ctx, P) < readingScore(Ctx, Rows[I])) {
        Rows[I] = P;
        Changed = true;
      }
    }
    if (!Changed)
      return Best;
    auto Other = Ctx.mkAdd(Rows);
    return readingScore(Ctx, Other) < readingScore(Ctx, Best) ? Other : Best;
  }

  // Two independent products of masked fields have no literal factor
  // to share. If the grid didn't reduce, expose each shifted field's
  // actual width. An arithmetic shift can retain part of its sign fill.
  SymRef clipShifts(llvm::ArrayRef<SymRef> Terms) {
    for (auto T : Terms)
      if (Ctx.op(T) != SymOp::Mul || unscaled(T).size() != 2 ||
          !llvm::all_of(unscaled(T), [&](SymRef V) { return masked(V); }))
        return {};
    for (auto V : unscaled(Terms.front()))
      if (llvm::is_contained(unscaled(Terms.back()), V))
        return {};
    llvm::SmallVector<SymRef, 2> Rows(Terms);
    bool Changed = false;
    for (auto &T : Rows) {
      llvm::SmallVector<SymRef, 3> Factors(Ctx.operands(T));
      for (auto &M : llvm::MutableArrayRef(Factors).take_back(2)) {
        auto S = Ctx.operand(M, 1);
        if (!shifted(S) || !Ctx.isVar(Ctx.operand(S, 0)))
          continue;
        const auto Work = Words + Factors.size();
        if (Bytes < Work * sizeof(uint64_t) || !Budget.canConsume(Work))
          break;
        Budget.consume(Work);
        unsigned Begin, End;
        if (!maskInterval(Ctx.constWords(Ctx.operand(M, 0)), Begin, End) ||
            Begin)
          continue;
        auto X = Ctx.operand(S, 0);
        auto Count = Ctx.operand(S, 1);
        const auto Amount = Ctx.constWords(Count).front();
        if (Amount >= Width)
          continue;
        const unsigned P = unsigned(Amount);
        const unsigned Data = Width - P;
        if (End == Data || (End > Data && Ctx.op(S) == SymOp::LShr))
          M = Ctx.mkLShr(X, Count);
        else {
          auto Field = Ctx.mkExtract(X, P, std::min(End, Data));
          if (End > Data)
            Field = Ctx.mkSExt(Field, End);
          M = Ctx.mkZExt(Field, Width);
        }
      }
      if (!Ctx.operands(T).equals(Factors)) {
        T = Ctx.mkMul(Factors);
        Changed = true;
      }
    }
    return Changed ? Ctx.mkAdd(Rows) : SymRef{};
  }

  // Neither a nonzero offset nor a non-arithmetic outer node
  // guarantees a local extract. For example, crossing a rotation
  // may expose bit zero of a large product. Reserve the tree before
  // entering a builder that can distribute the projection.
  bool reserveProjection(SymRef Word, unsigned Low = 0) {
    // A nonzero slice of a binary sum or bitwise operation on
    // leaves cannot expose a nested arithmetic projection.
    if (Ctx.isVar(Word) ||
        (Low && Ctx.numOperands(Word) == 2 && simpleWord(Ctx, Word)))
      return true;
    const auto Work = readingCost(Ctx, Word);
    if (!Budget.canConsume(Work) || Work > Bytes / sizeof(SymRef))
      return false;
    Budget.consume(Work);
    Bytes -= Work * sizeof(SymRef);
    return true;
  }

  // A window crossing the high end of a shift keeps its zero or sign
  // fill. An inner power of two is removable only if the selected
  // window lies wholly above its low zeros.
  SymRef projectDigit(SymRef E) {
    if (Ctx.op(E) != SymOp::Extract)
      return E;
    auto Word = Ctx.operand(E, 0);
    const unsigned Len = Ctx.width(E);
    unsigned Low = Ctx.node(E).Aux;
    if (isLogicalSelfShift(Ctx, Word)) {
      const auto Cost = llvm::APInt::getNumWords(Len);
      if (!Budget.canConsume(Cost) || Bytes < Cost * sizeof(uint64_t))
        return E;
      Budget.consume(Cost);
      Bytes -= Cost * sizeof(uint64_t);
      return Ctx.mkZero(Len);
    }
    if ((Ctx.op(Word) == SymOp::LShr || Ctx.op(Word) == SymOp::AShr) &&
        Ctx.isConst(Ctx.operand(Word, 1))) {
      const unsigned N = Ctx.constWords(Ctx.operand(Word, 1)).front();
      if (N > Ctx.width(Word) - Low - Len) {
        const unsigned W = Ctx.width(Word);
        if (W > 64 || !Budget.canConsume(2))
          return E;
        Budget.consume(2);
        const auto X = Ctx.operand(Word, 0);
        const bool Signed = Ctx.op(Word) == SymOp::AShr;
        if (N >= W - Low && !Signed)
          return Ctx.mkZero(Len);
        if (!reserveProjection(X, N >= W - Low ? W - 1 : Low + N))
          return E;
        if (N >= W - Low)
          return Ctx.mkSExt(Ctx.mkExtract(X, W - 1, 1), Len);
        const auto High = Ctx.mkExtract(X, Low + N, W - Low - N);
        return Signed ? Ctx.mkSExt(High, Len) : Ctx.mkZExt(High, Len);
      }
      Low += N;
      Word = Ctx.operand(Word, 0);
    } else if (!Low || !scaledAtom(Ctx, Word))
      return E;
    if (scaledAtom(Ctx, Word)) {
      auto Units = llvm::APInt::getNumWords(Ctx.width(Word));
      if (!Budget.canConsume(Units))
        return E;
      Budget.consume(Units);
      // The original source can be much wider than this digit.
      // Inspect its pooled coefficient without copying the whole word.
      unsigned Begin, End;
      if (!maskInterval(Ctx.constWords(Ctx.operand(Word, 0)), Begin, End) ||
          Begin + 1 != End || Begin > Low)
        return E;
      Low -= Begin;
      Word = Ctx.operand(Word, 1);
    }
    if (!reserveProjection(Word, Low))
      return E;
    return Ctx.mkExtract(Word, Low, Len);
  }

  // If the constructor already pushed the truncation through the
  // low-word arithmetic, shorten its individual shifted digits instead.
  // Stop at each extract: its input may have a different precision.
  SymRef projectLowDigits(SymRef V, bool Refine) {
    using Children = llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors>;
    const auto N = Ctx.numOperands(V);
    if (!N || N > limits::kMaxSliceProductFactors || Bytes < sizeof(Children) ||
        !Budget.consume(N + 1))
      return V;
    switch (Ctx.op(V)) {
    case SymOp::Extract: {
      // Only open an interior slice when a following word pass
      // can combine it. Terminal slices expose the fill directly.
      auto S = Ctx.operand(V, 0);
      if (Ctx.width(S) > 64 ||
          (Ctx.op(S) != SymOp::LShr && Ctx.op(S) != SymOp::AShr) ||
          !Ctx.isConst(Ctx.operand(S, 1)) ||
          (!Refine && Ctx.constWords(Ctx.operand(S, 1)).front() <
                          Ctx.width(S) - Ctx.width(V) - Ctx.node(V).Aux))
        return V;
      auto D = projectDigit(V);
      // Expose a complemented input to the XOR reader. A nonzero
      // extract of ~x need not already be spelled ~extract(x).
      if (Refine && Ctx.op(D) == SymOp::Extract &&
          Ctx.op(Ctx.operand(D, 0)) == SymOp::Not) {
        auto X = Ctx.operand(Ctx.operand(D, 0), 0);
        if (Ctx.isVar(X) && Budget.consume(2))
          return Ctx.mkNot(Ctx.mkExtract(X, Ctx.node(D).Aux, Ctx.width(D)));
      }
      return D;
    }
    case SymOp::Add:
    case SymOp::Mul:
    case SymOp::And:
    case SymOp::Or:
    case SymOp::Xor:
    case SymOp::Not:
      break;
    default:
      return V;
    }
    Bytes -= sizeof(Children);
    Children Ops(Ctx.operands(V));
    for (auto &Child : Ops)
      Child = projectLowDigits(Child, Refine);
    return Ctx.operands(V).equals(Ops) ? V : Ctx.rebuild(V, Ops);
  }

  // Extending a newly constant digit materializes the entire result,
  // even when the source value occupies a single limb.
  SymRef extendProjection(SymRef Ext, SymRef V) {
    if (Ctx.isConst(V) && Words > 1) {
      if (!Budget.canConsume(Words) || Bytes < Words * sizeof(uint64_t))
        return Ext;
      Budget.consume(Words);
      Bytes -= Words * sizeof(uint64_t);
    }
    return Ctx.rebuild(Ext, {V});
  }

  SymRef projectWrapped(SymRef Ext) {
    if (Ctx.op(Ext) != SymOp::SExt && Ctx.op(Ext) != SymOp::ZExt)
      return Ext;
    auto Body = Ctx.operand(Ext, 0);
    auto Product = projectFactors(Body, false);
    if (Ctx.op(Product) == SymOp::Mul && Ctx.width(Product) <= 2 &&
        Ctx.numOperands(Product) <= Band::Degree) {
      Product = reducePowers(Product, Ctx.width(Product), /*Project=*/true);
    }
    return Product == Body ? Ext : extendProjection(Ext, Product);
  }

  // A column may wrap the complete product or just a single digit.
  // In both cases read only the bits below padding and sign fill.
  SymRef projectFactors(SymRef Body, bool Individual) {
    const unsigned N = Ctx.numOperands(Body);
    if (Ctx.op(Body) != SymOp::Mul || N > limits::kMaxSliceProductFactors ||
        !Budget.canConsume(N) || Bytes < N * sizeof(SymRef))
      return Body;
    llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Values;
    for (unsigned I = 0; I < N; ++I) {
      auto F = Ctx.operand(Body, I);
      if (Individual && Ctx.op(F) != SymOp::ZExt && Ctx.op(F) != SymOp::SExt)
        continue;
      auto E = Individual ? Ctx.operand(F, 0) : F;
      auto D = projectDigit(E);
      if (D == E)
        continue;
      if (Values.empty()) {
        if (!Budget.canConsume(N) || Bytes < N * sizeof(SymRef))
          return Body;
        Budget.consume(N);
        Bytes -= N * sizeof(SymRef);
        auto Ops = Ctx.operands(Body);
        Values.assign(Ops.begin(), Ops.end());
      }
      Values[I] = Individual ? extendProjection(F, D) : D;
    }
    if (Values.empty())
      return Body;
    if (Individual)
      return Ctx.mkMul(Values);
    // Only an odd companion A can contribute to the top column of
    // A*(A^B). In that column the XOR therefore reads as ~B.
    const size_t Cost = llvm::APInt::getNumWords(Ctx.width(Body)) + N * N;
    if (Ctx.isConst(Values.front()) && N > 2 && Budget.canConsume(Cost)) {
      Budget.consume(Cost);
      unsigned Begin, End;
      if (maskInterval(Ctx.constWords(Values.front()), Begin, End) &&
          Begin + 1 == Ctx.width(Body)) {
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
    return Ctx.mkMul(Values);
  }

  // Keep the wrap, even when its product cannot be aligned. Read the
  // independent digits once rather than opening all their descendants.
  SymRef projectTerms(SymRef E, llvm::SmallVectorImpl<SymRef> &Terms) {
    bool Changed = false;
    for (auto &T : Terms) {
      const bool Scaled = scaledAtom(Ctx, T);
      auto V = Scaled ? Ctx.operand(T, 1) : T;
      // At a sign-mask weight each product contributes only the
      // conjunction of its factors' low bits, including repeated ones.
      if (!Scaled && Width <= 64 && Ctx.op(T) == SymOp::Mul &&
          Ctx.numOperands(T) <= 1 + Band::Degree && outerScale(T) &&
          nativeUnits(T) == (uint64_t{1} << (Width - 1))) {
        auto Product = reducePowers(T, 1, /*Project=*/true);
        Changed |= Product != T;
        T = Product;
        continue;
      }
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
  // Projected terms need a fresh operand list. In an already admitted
  // product pass the caller accounted for that list.
  SymRef reducePowers(SymRef T, unsigned Live, bool Project = false) {
    const auto Args = Ctx.operands(T);
    // The canonical product contains at most one constant, always
    // first. Only the sorted nonconstant suffix can repeat.
    auto Factors = unscaled(T);
    if (std::adjacent_find(Factors.begin(), Factors.end()) == Factors.end())
      return T;
    // Collapsing all duplicates can leave 2^k * (X >> k).
    // The multiplication builder masks X and can visit all operands of X.
    if (Live == 1 && Args.size() != Factors.size() &&
        Factors.front() == Factors.back() &&
        Ctx.op(Factors.front()) == SymOp::LShr) {
      auto Source = Ctx.operand(Factors.front(), 0);
      if (!reserveProjection(Source))
        return T;
    }
    // A slice of a variable already has an absolute bit coordinate.
    // Read its first bit directly, just like the low bit of a variable.
    // Do not open a projection of its full source or charge for one.
    auto VariableSlice = [&](SymRef V) {
      return Ctx.op(V) == SymOp::Extract && Ctx.isVar(Ctx.operand(V, 0));
    };
    if (Project || Live == 2) {
      size_t Work = Project ? Args.size() : 0;
      // A prepaid factor list covers leaves but not the tree opened
      // by a low-bit extract. Charge that tree once per repeated run.
      if (Live == 2) {
        for (size_t I = 1; I < Factors.size(); ++I)
          if (Factors[I] == Factors[I - 1] &&
              (I == 1 || Factors[I] != Factors[I - 2]) &&
              (Project ||
               (!Ctx.isVar(Factors[I]) && !VariableSlice(Factors[I]))))
            Work = llvm::SaturatingAdd(Work, readingCost(Ctx, Factors[I]));
      }
      if (!Budget.canConsume(Work) || Work > Bytes / sizeof(SymRef))
        return T;
      Budget.consume(Work);
      Bytes -= Work * sizeof(SymRef);
    }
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
      const auto Low = VariableSlice(V) ? Ctx.mkExtract(Ctx.operand(V, 0),
                                                        Ctx.node(V).Aux, 1)
                                        : Ctx.mkExtract(V, 0, 1);
      F.push_back(Ctx.mkZExt(Low, Ctx.width(T)));
    }
    auto M = Ctx.mkMul(F);
    return readingScore(Ctx, M) < readingScore(Ctx, T) ? M : T;
  }

  // A scaled power may expose just one or two low bits. Reject
  // ordinary coefficients by looking at the first limb alone.
  SymRef factorOriginal(llvm::SmallVectorImpl<SymRef> &Terms, bool Project,
                        bool IncludeScales = false) {
    for (auto &T : Terms) {
      if (Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) < 3 ||
          Ctx.numOperands(T) > 1 + limits::kMaxSliceProductFactors)
        continue;
      if (Project) {
        T = projectFactors(T, true);
        if (Ctx.op(T) != SymOp::Mul)
          continue;
      }
      const auto Scale = Ctx.operand(T, 0);
      if (!Ctx.isConst(Scale))
        continue;
      const unsigned LowZeros = std::countr_zero(Ctx.constWords(Scale).front());
      if (LowZeros < 64 && LowZeros + 2 < Width)
        continue;
      // A nonzero low limb already determines the exact trailing
      // zeros. No copy of the full coefficient is needed.
      const auto Work = unscaled(T).size() + (LowZeros == 64 ? Words : 0);
      if (Budget.canConsume(Work)) {
        Budget.consume(Work);
        const auto Zeros =
            LowZeros < 64 ? LowZeros : coefficient(T).trailingZeros();
        const auto Live = Width - Zeros;
        if (Live <= 2)
          T = reducePowers(T, Live);
      }
    }
    return factor(Ctx.mkAdd(Terms), 0, IncludeScales);
  }

  // Compact the digit inside the residual, not the aligned product.
  // Its original precision is still observable after the transfer.
  SymRef compactProduct(SymRef Term) {
    llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Values;
    const auto N = Ctx.numOperands(Term);
    for (unsigned I = 0; I < N; ++I) {
      const auto V = Ctx.operand(Term, I);
      const auto Op = Ctx.op(V);
      if (Op != SymOp::Extract && Op != SymOp::AShr && Op != SymOp::LShr)
        continue;
      const auto F = Views.lookup(V.index());
      if (!F.Word || !F.Begin)
        continue;
      SymRef Projected;
      if (ProjectScales && Op == SymOp::Extract && scaledAtom(Ctx, F.Word)) {
        Projected = projectDigit(V);
        if (Projected == V || (Values.empty() && !Budget.canConsume(N)))
          continue;
      } else if ((!Ctx.isVar(F.Word) &&
                  !(Coupled && simpleWord(Ctx, F.Word))) ||
                 F.Signed || F.Low || Ctx.operand(V, 0) == F.Word)
        continue;
      if (Values.empty()) {
        if (!Budget.consume(N))
          return {};
        auto Ops = Ctx.operands(Term);
        Values.assign(Ops.begin(), Ops.end());
      }
      if (!Projected) {
        auto Part = Ctx.mkExtract(F.Word, F.Begin, F.End - F.Begin);
        Projected = Ctx.mkZExtOrTrunc(Part, Ctx.width(V));
      }
      Values[I] = Projected;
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
    auto Adjustment = [&] {
      return llvm::APInt(Width, 1) - llvm::APInt::getOneBitSet(Width, C.Gap);
    };
    if (!Merge || C.Begin == C.End || Parts[C.Begin].Target->Units.isZero())
      return Ctx.mkMul(Ctx.mkConst(Adjustment()), T);
    auto Row = llvm::ArrayRef(Parts).slice(C.Begin, C.End - C.Begin);
    auto Rest = Row.drop_front();
    // Replacing the leading weight writes one zero limb; unlike the
    // other columns it does not require a full-width subtraction.
    if (!Budget.consume(1 + Words * (1 + Rest.size())))
      return {};
    // The first column consists entirely of lower endpoints. It has
    // unit coefficient, so transferring D clears the slot directly.
    // Later columns may still contribute to this same key.
    auto &First = Row.front();
    assert(!First.Negative && !First.Shift);
    const auto D = First.Target->value(Width);
    First.Target->Units = llvm::APInt(1, 0);
    First.Target->Shift = 0;
    for (auto [A, Shift, Negative] : Rest)
      if (!A->accumulate(D, Shift, !Negative, Width, Budget))
        return {};
    // When no other product has changed this column, the transfer
    // simply restores its original coefficient. Keep the term intact.
    if (Width <= 64) {
      const auto K = Ctx.op(T) == SymOp::Mul ? nativeUnits(T) : 1;
      const auto Shifted = D.getZExtValue() << C.Right;
      if (((Shifted - (K << C.Gap)) &
           llvm::maskTrailingOnes<uint64_t>(Width)) == 0)
        return T;
    }
    if (!Budget.consume(2 * Words))
      return {};
    auto Delta = Adjustment();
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
              unsigned Power, unsigned Zeros, bool Negative,
              unsigned Copies = 1) {
    if (Zeros >= Width)
      return true;
    if (!Budget.consume())
      return false;
    if (Fields.empty()) {
      Product Sorted = Key;
      // The builder flattens products in the proposed answer. Do the
      // same only for whole zero-offset factors of the proof key.
      // A nonzero suffix still refers to the product as a single word.
      if (ProductAxes) {
        for (size_t I = 0; I < Key.size(); ++I) {
          const auto [V, Start] = Key[I];
          if (Start || Ctx.op(V) != SymOp::Mul ||
              Ctx.isConst(Ctx.operand(V, 0)))
            continue;
          const auto Factors = Ctx.operands(V);
          if (Factors.size() - 1 >
              limits::kMaxSliceProductFactors - Sorted.size())
            return false;
          Sorted[I].first = Factors.front();
          for (auto X : Factors.drop_front())
            Sorted.emplace_back(X, 0);
        }
      }
      if (!Budget.consume(Sorted.size() + Scale.getNumWords()))
        return false;
      llvm::sort(Sorted);
      auto It = Coefficients.lower_bound(Sorted);
      if (It == Coefficients.end() || It->first != Sorted) {
        const size_t Cost =
            sizeof(decltype(Coefficients)::value_type) + 4 * sizeof(void *) +
            Sorted.size() * sizeof(Suffix) + Words * sizeof(uint64_t);
        if (Cost > Bytes)
          return false;
        Bytes -= Cost;
        It = Coefficients.emplace_hint(
            It, std::move(Sorted),
            Weight{llvm::APInt(1, 0), 0, HasWrap ? Width - Zeros + Power : 0});
      }
      assert(!HasWrap || It->second.Live == Width - Zeros + Power);
      if (Track) {
        if (Bytes < sizeof(Part))
          return false;
        Bytes -= sizeof(Part);
        Parts.push_back({&It->second, Power, Negative});
      }
      // Zeros includes Power plus the low zeros of this suffix product.
      // The latter are a property of the key, so every contribution to
      // the proof can use the same reduced precision, regardless of its
      // scale or sign. Keep native weights in their original limb.
      const unsigned Bits = CheckingBands && Width > 64
                                ? std::max(64u, Width - Zeros + Power)
                                : Width;
      if (Copies == 1 && Scale.getBitWidth() <= Bits)
        return It->second.accumulate(Scale, Power, Negative, Bits, Budget);
      const size_t Limbs = llvm::APInt::getNumWords(Bits);
      if (Limbs * sizeof(uint64_t) > Bytes || !Budget.consume(Limbs))
        return false;
      auto Total = Scale.sextOrTrunc(Bits);
      if (Copies != 1)
        Total *= uint64_t(Copies);
      return It->second.accumulate(Total, Power, Negative, Bits, Budget);
    }
    const auto &F = Fields.front();
    // The independent check has already removed every right shift.
    // Equal unsigned fields then give the same suffix product for every
    // choice of I upper endpoints. Visit that key once instead of doing
    // a wide integer addition for each permutation. Keep the individual
    // contributions when building corrections in the simplifier.
    unsigned Run = 1;
    if (CheckingBands && !F.Signed && Scale.getBitWidth() > 64)
      for (const auto &Next : Fields.drop_front()) {
        if (Next.Word != F.Word || Next.Begin != F.Begin || Next.End != F.End ||
            Next.Signed)
          break;
        ++Run;
      }
    auto Rest = Fields.drop_front(Run);
    if (Run == 1)
      Key.emplace_back(F.Word, F.Begin);
    else
      Key.append(Run, {F.Word, F.Begin});
    if (!expand(Rest, Scale, Power, Zeros, Negative, Copies))
      return false;
    const unsigned Size = F.End - F.Begin;
    if (F.End < Ctx.width(F.Word)) {
      unsigned Offset = Zeros, Count = Copies;
      for (unsigned I = 1; I <= Run && Size < Width - Offset; ++I) {
        Key[Key.size() - I].second = F.End;
        Offset += Size;
        // Each factor contributes at most two choices across all runs.
        // Even before division the count is bounded by 8 * 2^8.
        Count = Count * (Run + 1 - I) / I;
        if (!expand(Rest, Scale, Power, Offset,
                    F.Signed || I % 2 == 0 ? Negative : !Negative, Count))
          return false;
      }
    }
    // Signed [i,j) is H(i) + H(j) - 2 H(j-1). The last two
    // contributions both have j guaranteed zero low bits.
    if (F.Signed && Size < Width - Zeros) {
      Key.back().second = F.End - 1;
      if (!expand(Rest, Scale, Power + 1, Zeros + Size, !Negative, Copies))
        return false;
    }
    Key.pop_back_n(Run);
    return true;
  }

  // Any two upper endpoints would shift the whole product out of
  // range. Emit the lower corner, then patch one coordinate at a time
  // in expansion order. Never group the parts of a tracked transfer.
  bool expandSingleCorners(llvm::ArrayRef<Slice> Fields,
                           const llvm::APInt &Scale, unsigned Power,
                           unsigned Zeros) {
    assert(!CheckingBands);
    assert(Key.empty());
    for (const auto &F : Fields)
      Key.emplace_back(F.Word, F.Begin);
    if (!expand({}, Scale, Power, Zeros, false))
      return false;
    for (size_t I = Fields.size(); I;) {
      const auto &F = Fields[--I];
      const unsigned Span = F.End - F.Begin;
      if (Span >= Width - Zeros)
        continue;
      if (F.End < Ctx.width(F.Word)) {
        unsigned Copies = 1;
        while (!Track && !F.Signed && I && Fields[I - 1].Word == F.Word &&
               Fields[I - 1].Begin == F.Begin && Fields[I - 1].End == F.End &&
               !Fields[I - 1].Signed) {
          --I;
          ++Copies;
        }
        Key[I].second = F.End;
        // For an unweighted column the run length is the coefficient
        // itself. There is no prior scale to multiply or realign.
        if (Copies != 1 && !Power && Scale.getBitWidth() == Width &&
            Scale.isOne()) {
          if (!expand({}, llvm::APInt(Width, Copies, false, true), 0,
                      Zeros + Span, true))
            return false;
        } else if (!expand({}, Scale, Power, Zeros + Span, !F.Signed, Copies))
          return false;
      }
      if (F.Signed) {
        Key[I].second = F.End - 1;
        if (!expand({}, Scale, Power + 1, Zeros + Span, true))
          return false;
      }
      Key[I].second = F.Begin;
    }
    Key.clear();
    return true;
  }

  bool add(SymRef Term, unsigned Outer = 0,
           const llvm::APInt *Multiplier = nullptr, bool SingleCell = false,
           llvm::ArrayRef<SymRef> Shared = {}) {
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
        Factors.size() + Shared.size() > limits::kMaxSliceProductFactors ||
        ++Products > limits::kMaxPolynomialCofactorTerms ||
        !Budget.consume(Factors.size() + Shared.size() + 1))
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
    int64_t Displacement = 0;
    llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Combined;
    if (CheckingBands || !Shared.empty()) {
      Combined.append(Factors.begin(), Factors.end());
      Combined.append(Shared.begin(), Shared.end());
      Factors = Combined;
    }
    for (auto V : Factors) {
      auto F = Views.lookup(V.index());
      if (!F.Word) {
        constexpr size_t EntryBytes = 2 * (sizeof(uint32_t) + sizeof(Slice));
        if (Bytes < EntryBytes)
          return false;
        Bytes -= EntryBytes;
        F = CheckingBands ? checkedField(Ctx, V, Budget)
                          : readSlice(Ctx, V, Budget);
        if (!F.Word)
          return false;
        if (CheckingBands && !F.Begin && Ctx.op(F.Word) == SymOp::Mul)
          ProductAxes = true;
        Views.try_emplace(V.index(), F);
      }
      Displacement += int64_t(F.Begin) - F.Low;
      Split |= F.Begin != 0;
      Fields.push_back(F);
    }
    // Opposite shifts on different axes can cancel. A remaining left
    // displacement contributes to the product weight, not its odd part.
    if (CheckingBands && Displacement > Zeros) {
      // A column needing more right alignment than the coefficient
      // supplies can be discarded only when every product bit is dead.
      uint64_t Padding = Zeros;
      for (const auto &F : Fields)
        Padding += F.Low;
      return Padding >= Width;
    }
    if (Displacement >= Width)
      return false;
    if (Displacement < 0) {
      if (-Displacement >= Width - Zeros)
        return true;
      Zeros += unsigned(-Displacement);
    }
    const unsigned Right = Displacement > 0 ? unsigned(Displacement) : 0;
    if (Right > Zeros) {
      if (Outer || !Shared.empty() ||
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
    unsigned MinSpan = Width;
    for (auto &F : Fields) {
      if (F.Begin >= Width - Zeros)
        return true;
      Zeros += F.Begin;
      MinSpan = std::min(MinSpan, F.End - F.Begin);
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
    if (HasWrap && Width <= 64 && 2 * MinSpan >= Width - Zeros) {
      if (!expandSingleCorners(Fields, Scale, Power, Zeros))
        return false;
    } else if (!expand(Fields, Scale, Power, Zeros, false))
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

// Two copies under complementary masks partition the bits of a word.
// The AND arms are disjoint, so XOR also joins them. The dual OR arms
// overlap on the word and require an AND join.
struct PartitionedWord {
  SymRef Word;
  SymRef Selector{}, Difference{};
  SymOp Join{};
  bool Inverse = false;
  // Keep a disturbed partition intact when another factor splits
  // that whole expression under a second, exact pair of masks.
  SymRef match(SymRef Original, bool Correct) const {
    return Difference && !Correct ? Original : Word;
  }

  SymRef rebuild(SymContext &Ctx) const {
    // Q = S ^ D, so S ^ Q = D, S | Q = S | D and S & Q = S & ~D.
    // The last form belongs to the dual (W|S) & (W|Q).
    auto D =
        Inverse != (Join == SymOp::And) ? Ctx.mkNot(Difference) : Difference;
    if (Join == SymOp::And)
      return Ctx.mkOr(Word, Ctx.mkAnd(Selector, D));
    if (Join == SymOp::Or)
      D = Ctx.mkOr(Selector, D);
    return Ctx.mkAnd(Word, D);
  }
};

PartitionedWord partitionWord(const SymContext &Ctx, SymRef R) {
  const auto Op = Ctx.op(R);
  if (Ctx.numOperands(R) != 2 ||
      (Op != SymOp::Or && Op != SymOp::And && Op != SymOp::Xor))
    return {R};
  const auto Gate = Op == SymOp::And ? SymOp::Or : SymOp::And;
  const auto L = Ctx.operand(R, 0), H = Ctx.operand(R, 1);
  if (Ctx.op(L) != Gate || Ctx.op(H) != Gate || Ctx.numOperands(L) != 2 ||
      Ctx.numOperands(H) != 2)
    return {R};
  const auto A = Ctx.operands(L), B = Ctx.operands(H);
  for (unsigned I = 0; I < 2; ++I)
    for (unsigned J = 0; J < 2; ++J) {
      if (A[I] != B[J])
        continue;
      auto P = A[1 - I], Q = B[1 - J];
      if (isDirectComplement(Ctx, P, Q))
        return {A[I]};
      // A selector with a variable or scaled base and one toggled
      // variable can retain a nonempty disagreement column.
      for (unsigned K = 0; K != 2; ++K, std::swap(P, Q)) {
        if (!Ctx.isVar(P) &&
            !(scaledAtom(Ctx, P) && Ctx.isVar(Ctx.operand(P, 1))))
          continue;
        const auto Inverse = Ctx.op(Q) == SymOp::Not;
        const auto T = Inverse ? Ctx.operand(Q, 0) : Q;
        if (Ctx.op(T) != SymOp::Xor || Ctx.numOperands(T) != 2)
          continue;
        for (unsigned N = 0; N < 2; ++N)
          if (Ctx.operand(T, N) == P && Ctx.isVar(Ctx.operand(T, 1 - N)))
            return {A[I], P, Ctx.operand(T, 1 - N), Op, Inverse};
      }
    }
  return {R};
}

// A single gate on scalar views is already one product coordinate.
// Leave nested gates and arithmetic open to the normal inner walk.
bool directGate(const SymContext &Ctx, SymRef V) {
  auto Field = [&](SymRef R) {
    if (Ctx.isVar(R) || Ctx.isConst(R))
      return true;
    if (Ctx.op(R) == SymOp::ZExt || Ctx.op(R) == SymOp::SExt)
      R = Ctx.operand(R, 0);
    return Ctx.op(R) == SymOp::Extract && Ctx.isVar(Ctx.operand(R, 0));
  };
  auto Atom = [&](SymRef R) {
    if (Ctx.op(R) == SymOp::AShr || Ctx.op(R) == SymOp::LShr ||
        Ctx.op(R) == SymOp::Shl)
      return !isLogicalSelfShift(Ctx, R) && Ctx.isVar(Ctx.operand(R, 0)) &&
             Field(Ctx.operand(R, 1));
    return Field(R) || (scaledAtom(Ctx, R) && Ctx.isVar(Ctx.operand(R, 1)));
  };
  return Atom(V) || (isBitwise(Ctx.op(V)) && Ctx.numOperands(V) == 2 &&
                     !Ctx.isConst(Ctx.operand(V, 0)) &&
                     llvm::all_of(Ctx.operands(V), Atom));
}

// A sum of distinct unscaled terms needs no coefficient, mask
// merge or wide literal. Count its edges without descending into
// the data words. A flattened product or a repeated term would
// require a different reservation.
bool collectUnscaledSum(const SymContext &Ctx, SymRef U, SymRef V,
                        llvm::SmallVectorImpl<SymRef> &Terms,
                        bool *Independent = nullptr) {
  for (auto R : {U, V}) {
    const auto T =
        Ctx.op(R) == SymOp::Add ? Ctx.operands(R) : llvm::ArrayRef(R);
    if (T.size() > limits::kMaxSliceProductFactors - Terms.size())
      return false;
    for (auto F : T) {
      if (Ctx.isConst(F) ||
          ((Ctx.op(F) == SymOp::And || Ctx.op(F) == SymOp::Mul) &&
           Ctx.isConst(Ctx.operand(F, 0))) ||
          llvm::is_contained(Terms, F))
        return false;
      // AND and OR of the same pair still add to the sum of
      // their inputs. Do not close such a product prematurely.
      if (Independent && isBitwise(Ctx.op(F)) && Ctx.numOperands(F) == 2 &&
          llvm::any_of(Terms, [&](SymRef T) {
            return isBitwise(Ctx.op(T)) && Ctx.operands(F) == Ctx.operands(T);
          }))
        *Independent = false;
      Terms.push_back(F);
    }
  }
  return true;
}

// A square observed modulo four is just its low bit. A product
// observed modulo two is idempotent in every factor. Read these
// independent columns before a speculative alignment can lose either.
SymRef joinTopPowers(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                     size_t Bytes, ProductFold &Status) {
  const unsigned W = Ctx.width(Root);
  auto Terms = Ctx.operands(Root);
  if (W < 2 || W > 64 || Terms.size() < 3 ||
      Terms.size() > limits::kMaxQuadraticRowTerms)
    return {};
  const auto Sign = uint64_t{1} << (W - 1);
  SymRef Square, Top;
  // One scan and one rebuild, the product operands, the low mask
  // and its scale, and the top product. A sum exposed inside that
  // product needs its own charge.
  size_t Work = 2 * Terms.size() + 3;
  for (auto T : Terms) {
    if (Ctx.op(T) != SymOp::Mul ||
        Ctx.numOperands(T) > limits::kMaxSliceProductFactors + 1)
      return {};
    auto F = Ctx.operands(T);
    auto K = uint64_t{1};
    if (Ctx.isConst(F.front())) {
      K = Ctx.constWords(F.front()).front();
      F = F.drop_front();
    }
    Work += F.size();
    if (!Top && K == Sign && F.size() >= 3 &&
        std::adjacent_find(F.begin(), F.end()) != F.end())
      Top = T;
    if (!Square && F.size() == 2 && F.front() == F.back() &&
        (K & (Sign - 1)) == Sign / 2)
      Square = T;
  }
  if (!Square || !Top)
    return {};
  const auto V = Ctx.operands(Square).back();
  // A mask over an addition or a flattened intersection may open its
  // operands. Retain the ordinary projection path for these inputs.
  if (!Ctx.isVar(V) && (!isBitwise(Ctx.op(V)) || Ctx.op(V) == SymOp::And ||
                        Ctx.numOperands(V) > limits::kMaxSliceProductFactors))
    return {};
  Work += Ctx.numOperands(V);
  if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work))
    return {};
  Budget.consume(Work);
  SliceSum Sum{Ctx, Budget, Bytes - Work * sizeof(SymRef), W, 1, {}, {}};
  auto Kept = llvm::to_vector(Terms);
  auto Low = Ctx.mkAnd(V, Ctx.mkOne(W));
  if (auto K = Sum.outerScale(Square))
    Low = Ctx.mkMul(K, Low);
  // K*P*(A+(P&B)) = K*P*(A+B) for K at the sign bit:
  // if P is even the whole term is zero; otherwise P&B has B's parity.
  auto Project = [&]() -> SymRef {
    const auto Factors = Sum.unscaled(Top);
    auto X = Factors.front(), Y = Factors.back();
    // A third factor, even between two runs, must not be discarded.
    if (X == Y ||
        !llvm::all_of(Factors, [&](SymRef V) { return V == X || V == Y; }))
      return {};
    for (auto S : {X, Y}) {
      auto P = S == X ? Y : X;
      if (Ctx.op(S) != SymOp::Add || Ctx.numOperands(S) != 2)
        continue;
      for (unsigned J : {0u, 1u}) {
        auto Gate = Ctx.operand(S, J);
        if (Ctx.op(Gate) != SymOp::And || Ctx.numOperands(Gate) != 2 ||
            !llvm::is_contained(Ctx.operands(Gate), P))
          continue;
        auto B = Ctx.operand(Gate, Ctx.operand(Gate, 0) == P ? 1 : 0);
        auto A = Ctx.operand(S, 1 - J);
        llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Add;
        if (!collectUnscaledSum(Ctx, A, B, Add))
          continue;
        auto Extra = Add.size() * (Add.size() + 1);
        if (!Budget.canConsume(Extra) || Extra > Sum.Bytes / sizeof(SymRef))
          return {};
        Budget.consume(Extra);
        return Ctx.mkMul({Ctx.operand(Top, 0), P, Ctx.mkAdd(Add)});
      }
    }
    return {};
  };
  auto High = Project();
  if (!High)
    High = Sum.reducePowers(Top, 1);
  *llvm::find(Kept, Square) = Low;
  *llvm::find(Kept, Top) = High;
  auto Out = Ctx.mkAdd(Kept);
  if (readingScore(Ctx, Out) >= readingScore(Ctx, Root))
    return {};
  if (!Budget.unlimited())
    Status = ProductFold::Local;
  return Out;
}

SymRef readShiftedProduct(SymContext &, SymRef, WorkBudget &, size_t,
                          bool Paired = false);

// Compare the extension of a low word with a masked copy of a
// product. Reconstruct the truncation in the context: the builder
// may have distributed it into every operand.
struct ProductViews {
  SymContext &Ctx;
  WorkBudget &Budget;
  size_t Bytes;
  SymRef Low, Masked, X, Y, Other;
  bool Signed;

  SymRef project(SymRef Source, size_t Cost) {
    // The low-word projector and width walk both memoize a shared
    // factor. Still charge the second reference and reserve the
    // projection stack and visited index for a cold constructor.
    auto Work = Cost + 8;
    if (Ctx.op(Source) == SymOp::Add &&
        Ctx.numOperands(Source) <= limits::kMaxSliceProductFactors)
      for (auto Child : Ctx.operands(Source)) {
        if (Ctx.op(Child) != SymOp::Mul || Ctx.numOperands(Child) != 2)
          continue;
        auto Repeated = Ctx.operand(Child, 0);
        if (Repeated == Ctx.operand(Child, 1) && isBitwise(Ctx.op(Repeated)))
          Work -= readingCost(Ctx, Repeated) - 1;
      }
    if (!Budget.canConsume(Work) ||
        Cost + 8 > Bytes / (4 * sizeof(std::pair<SymRef, bool>)))
      return {};
    Budget.consume(Work);
    return Ctx.fitsU64(Source) ? Ctx.mkExtract(Source, 0, Ctx.width(Low))
                               : SymRef{};
  }

  // Preserve the distinct sign fill. A pair of shifts can reuse
  // the original word without repeating its projected subterms.
  SymRef signFill(SymRef Source) {
    const auto W = Ctx.width(Source);
    auto N = Ctx.mkConst(W, W - Ctx.width(Low));
    return Ctx.mkAdd(Ctx.mkMul(X, Ctx.mkAShr(Ctx.mkShl(Source, N), N)), Other);
  }

  SymRef join(SymRef Source, SymRef V, bool Shift) {
    if (V == Low) {
      if (Shift)
        return signFill(Source);
      // Only a single sign bit is the negative of its zero extension.
      auto Sum = Signed ? Ctx.mkSub(Y, X) : Ctx.mkAdd(X, Y);
      return Ctx.mkMul(Masked, Sum);
    }
    if (!Budget.canConsume(8))
      return {};
    Budget.consume(8);
    if (Ctx.mkNot(V) == Low ||
        (Ctx.width(Low) == 1 && Ctx.mkAdd(V, Ctx.mkOne(1)) == Low)) {
      // A complement stays inside the truncation. In a zero
      // extension it subtracts the field from its mask, not -1.
      if (Shift)
        return signFill(Ctx.mkNot(Source));
      auto Bias = Signed ? Ctx.mkNeg(X) : Ctx.mkMul(Ctx.operand(Masked, 0), X);
      auto Scale = Signed ? Ctx.mkAdd(Y, X) : Ctx.mkSub(Y, X);
      return Ctx.mkAdd(Bias, Ctx.mkMul(Masked, Scale));
    }
    // Prove the displaced reading by rebuilding it. A bias can
    // cross the field boundary, so apply the mask after adding.
    if (Ctx.op(Low) != SymOp::Add || !Ctx.isConst(Ctx.operand(Low, 0)) ||
        Ctx.numOperands(Low) > limits::kMaxSliceProductFactors ||
        Ctx.op(V) != SymOp::Add ||
        Ctx.numOperands(V) > limits::kMaxSliceProductFactors)
      return {};
    auto K = Ctx.operand(Low, 0);
    if (Ctx.mkAdd(V, K) != Low)
      return {};
    auto Adjusted = Ctx.mkAdd(Source, Ctx.mkZExt(K, Ctx.width(Source)));
    if (Shift)
      return signFill(Adjusted);
    auto Product = Ctx.mkMul(Ctx.mkAnd(Ctx.operand(Masked, 0), Adjusted), X);
    return Ctx.mkAdd(Signed ? Ctx.mkNeg(Product) : Product, Other);
  }

  // A mask after a fixed right shift reads an interior slice, not
  // bit zero of the unshifted input. The shift alone supplies the
  // whole unsigned field only at the zero-filled upper boundary.
  SymRef offsetView(SymRef View, size_t Cost) {
    auto S = Ctx.operand(Masked, 1);
    const auto Op = Ctx.op(S);
    if (Signed || (Op != SymOp::LShr && Op != SymOp::AShr) ||
        !Ctx.isConst(Ctx.operand(S, 1)))
      return {};
    const unsigned W = Ctx.width(S), N = Ctx.width(Low);
    const auto Offset = Ctx.constWords(Ctx.operand(S, 1)).front();
    if (Offset > W - N)
      return {};
    auto Word = Ctx.operand(S, 0);
    const bool Direct =
        Ctx.op(Low) == SymOp::Extract && Ctx.operand(Low, 0) == Word;
    const bool Same = Direct && Ctx.node(Low).Aux == Offset;
    const bool Whole = Op == SymOp::LShr && Offset == W - N;
    // Two products and the sum are bounded. A fresh interior
    // extraction additionally reserves the unshifted source walk.
    const size_t Work = Whole || Same ? 8 : Cost + 8;
    if (Cost + 8 > Bytes / (4 * sizeof(std::pair<SymRef, bool>)) ||
        !Budget.canConsume(Work))
      return {};
    if (!Direct) {
      // A distributed truncation of the original word is a distinct
      // reading. Prove it independently and keep both offsets.
      if (Ctx.op(Low) != Ctx.op(Word) || !Budget.canConsume(Work + Cost + 8) ||
          project(Word, Cost) != Low)
        return {};
    }
    Budget.consume(Work);
    if (Same)
      return Ctx.mkMul(Whole ? S : View, Ctx.mkAdd(X, Y));
    if (!Whole && Direct && !Ctx.fitsU64(Word))
      return {};
    if (!Direct && readingCost(Ctx, View) > Cost)
      View = Ctx.mkAnd(Ctx.operand(Masked, 0), Word);
    auto Digit = Whole ? S : Ctx.mkZExt(Ctx.mkExtract(Word, Offset, N), W);
    return Ctx.mkAdd(Ctx.mkMul(View, X), Ctx.mkMul(Digit, Y));
  }

  // For a W-bit count C, C >> C is zero: C < 2^C, including
  // zero, and a logical overshift is zero. Thus U = V or V ^ C
  // gives U >> C == V >> C. In ashr(~U,C) + (V >> C) the payload
  // bits are complementary (no carry); above them only ~U's sign
  // survives. The answer is all ones shifted by C iff U is negative,
  // otherwise all ones. This includes C >= W, with no payload left.
  SymRef fillPair(size_t Cost) {
    auto Source = Ctx.operand(Masked, 1);
    if (Ctx.width(Low) == 1 || Ctx.op(Source) != SymOp::Add ||
        Ctx.numOperands(Source) > limits::kMaxSliceProductFactors)
      return {};
    SymRef A, B;
    for (auto T : Ctx.operands(Source)) {
      if (Ctx.op(T) == SymOp::AShr) {
        if (A)
          return {};
        A = T;
      }
      if (Ctx.op(T) == SymOp::LShr) {
        if (B)
          return {};
        B = T;
      }
    }
    if (!A || !B)
      return {};
    const auto W = Ctx.width(Source);
    auto Count = Ctx.operand(A, 1);
    if (Count != Ctx.operand(B, 1) || !Ctx.isVar(Count) ||
        Ctx.width(Count) != W)
      return {};
    auto P = Ctx.operand(A, 0), V = Ctx.operand(B, 0);
    const bool Toggle = !isDirectComplement(Ctx, P, V);
    if (Toggle) {
      if (Ctx.op(P) != SymOp::Xor || Ctx.numOperands(P) != 2)
        return {};
      auto L = Ctx.operand(P, 0), R = Ctx.operand(P, 1);
      if (R == Count || isDirectComplement(Ctx, R, Count))
        std::swap(L, R);
      if (!(L == Count && isDirectComplement(Ctx, R, V)) &&
          !(R == V && isDirectComplement(Ctx, L, Count)))
        return {};
    }
    // Charge the new sum, a second low-word projection and the
    // two products separately from proving the original reading.
    using Terms = llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors>;
    const size_t Work = 2 * Cost + 24;
    if (!Budget.canConsume(Work + Cost + 8) || Bytes < sizeof(Terms) ||
        Cost + 8 >
            (Bytes - sizeof(Terms)) / (4 * sizeof(std::pair<SymRef, bool>)))
      return {};
    auto Original = project(Source, Cost);
    if (!Original)
      return {};
    Budget.consume(Work);
    SymRef Bias;
    if (Original != Low) {
      if (Ctx.op(Low) != SymOp::Add || !Ctx.isConst(Ctx.operand(Low, 0)))
        return {};
      Bias = Ctx.operand(Low, 0);
      if (Ctx.mkAdd(Original, Bias) != Low)
        return {};
    }
    auto U = Toggle ? Ctx.mkXor(V, Count) : V;
    auto Sign = Ctx.mkAShr(U, Ctx.mkConst(W, W - 1));
    Terms Ops;
    for (auto T : Ctx.operands(Source))
      if (T != A && T != B)
        Ops.push_back(T);
    Ops.push_back(Ctx.mkLShr(Ctx.mkOnes(W), Ctx.mkAnd(Count, Sign)));
    auto Sum = Ctx.mkAdd(Ops);
    if (readingCost(Ctx, Sum) >= Cost)
      return {};
    auto Mask = Ctx.operand(Masked, 0);
    auto Base = Ctx.mkAnd(Mask, Sum);
    if (!Signed && !Bias)
      return Ctx.mkMul(Base, Ctx.mkAdd(X, Y));
    if (Bias)
      Sum = Ctx.mkAdd(Sum, Ctx.mkZExt(Bias, W));
    auto Left = Signed ? Ctx.mkSExt(Ctx.mkExtract(Sum, 0, Ctx.width(Low)), W)
                       : Ctx.mkAnd(Mask, Sum);
    return Ctx.mkAdd(Ctx.mkMul(X, Left), Ctx.mkMul(Y, Base));
  }

  SymRef fold(SymRef Root, SymRef View, size_t Cost, ProductFold &Status) {
    if (auto D = fillPair(Cost);
        D && readingCost(Ctx, D) < readingCost(Ctx, Root)) {
      if (!Budget.unlimited())
        Status = ProductFold::Local;
      return D;
    }
    if (auto D = offsetView(View, Cost);
        D && readingCost(Ctx, D) < readingCost(Ctx, Root)) {
      if (!Budget.unlimited())
        Status = ProductFold::Local;
      return D;
    }
    const auto Bits = Ctx.width(Low);
    const bool Shift = Signed && Bits != 1;
    const bool Refine =
        Budget.available() / kFactorPasses >= limits::kStructuralFactorMaxEdges;
    const bool Biased =
        Ctx.op(Low) == SymOp::Add && Ctx.isConst(Ctx.operand(Low, 0));
    SymRef Out;
    bool Read = Refine;
    // Reusing the word via two shifts conceals interior projections.
    // A bias may also need to be rebuilt. Refine the narrow digits
    // independently instead when they can still be combined.
    if (Shift && (Biased || Cost + 4 >= readingCost(Ctx, View) ||
                  !Budget.canConsume(Cost + 8) || Refine)) {
      if (readingCost(Ctx, View) > 2 * limits::kMaxBooleanBoundaryNodes ||
          sizeof(SliceSum) > Bytes || !Budget.consume(4))
        return Root;
      SliceSum Sum{Ctx, Budget, Bytes - sizeof(SliceSum), Bits, 1, {}, {}};
      auto Digit = Sum.projectLowDigits(Low, Refine || Biased);
      if (Digit == Low)
        return Root;
      if (Refine)
        Digit = Sum.factor(Digit);
      Out = Ctx.mkAdd(Ctx.mkMul(X, Ctx.mkSExt(Digit, Ctx.width(Root))), Other);
      Bytes = Sum.Bytes;
    } else {
      auto Source = Ctx.operand(Masked, 1);
      auto V = project(Source, Cost);
      if (!V)
        return Root;
      Out = join(Source, V, Shift);
      if (!Out)
        return Root;
      Read &= V != Low;
    }
    bool Local = !Refine;
    if (Read && !Budget.unlimited())
      if (auto Short = readShiftedProduct(Ctx, Out, Budget, Bytes, true)) {
        Out = Short;
        Local = true;
      }
    if (readingCost(Ctx, Out) >= readingCost(Ctx, Root))
      return Root;
    if (!Budget.unlimited() && (Local || Budget.available() / kFactorPasses <
                                             limits::kStructuralFactorMaxEdges))
      Status = ProductFold::Local;
    return Out;
  }
};

SymRef joinLowWordViews(SymContext &Ctx, SymRef Root, SymRef L, SymRef R,
                        WorkBudget &Budget, size_t Bytes, ProductFold &Status,
                        SymRef &LowProduct) {
  const auto W = Ctx.width(Root);
  if (W > 64)
    return Root;
  for (auto P : {L, R})
    for (unsigned I = 0; I < 2; ++I) {
      auto View = Ctx.operand(P, I);
      const bool Signed = Ctx.op(View) == SymOp::SExt;
      if (!Signed && Ctx.op(View) != SymOp::ZExt)
        continue;
      const auto Low = Ctx.operand(View, 0);
      const auto Bits = Ctx.width(Low);
      const auto Q = P == L ? R : L;
      for (unsigned J = 0; J < 2; ++J) {
        const auto Masked = Ctx.operand(Q, J);
        if (Ctx.op(Masked) != SymOp::And || Ctx.numOperands(Masked) != 2 ||
            !Ctx.isConst(Ctx.operand(Masked, 0)) ||
            Ctx.constWords(Ctx.operand(Masked, 0)).front() !=
                llvm::maskTrailingOnes<uint64_t>(Bits))
          continue;
        const auto Source = Ctx.operand(Masked, 1);
        const bool Shift = Signed && Bits != 1;
        const auto Cost = readingCost(Ctx, Source);
        if (Cost > limits::kMaxBooleanBoundaryNodes ||
            (Shift && Budget.unlimited()))
          continue;
        const auto X = Ctx.operand(P, 1 - I), Y = Ctx.operand(Q, 1 - J);
        if (Ctx.numOperands(X) > limits::kMaxSliceProductFactors ||
            Ctx.numOperands(Y) > limits::kMaxSliceProductFactors ||
            Ctx.op(X) == SymOp::Add || Ctx.op(Y) == SymOp::Add)
          continue;
        // Adding two disjoint constant masks can expose an unbounded
        // sum or product under them. Doubling a right shift can open
        // its full input as an AND. Neither walk is in the field bill.
        auto MaskedFactor = [&](SymRef V) {
          return Ctx.op(V) == SymOp::And && Ctx.isConst(Ctx.operand(V, 0));
        };
        if ((MaskedFactor(X) && MaskedFactor(Y)) ||
            (X == Y && Ctx.op(X) == SymOp::LShr))
          continue;
        // For Lx*Ly + 2^b * (Hx*y + x*Hy), projecting the high
        // column to compare it with a low digit wastes the budget.
        // Mark the low product for alignment, even when Lx is a
        // truncated XOR. SliceSum still has to prove both cross terms.
        const bool ScaledView = Ctx.isConst(X);
        const auto Scale = ScaledView ? X : Y;
        const auto High = ScaledView ? Low : Source;
        auto LowDigit = [&](SymRef V) {
          if (MaskedFactor(V))
            return Ctx.numOperands(V) == 2 &&
                   Ctx.operand(V, 0) == Ctx.operand(Masked, 0) &&
                   directGate(Ctx, Ctx.operand(V, 1));
          return Ctx.op(V) == SymOp::ZExt &&
                 Ctx.width(Ctx.operand(V, 0)) == Bits &&
                 directGate(Ctx, Ctx.operand(V, 0));
        };
        if (Bits == W - Bits && Ctx.isConst(Scale) &&
            Ctx.constWords(Scale).front() == (uint64_t{1} << Bits) &&
            Ctx.op(High) == SymOp::Add && Ctx.numOperands(High) == 2 &&
            (ScaledView || !Signed) && LowDigit(ScaledView ? Y : X) &&
            directGate(Ctx, ScaledView ? Source : Low) &&
            llvm::all_of(Ctx.operands(High), [&](SymRef V) {
              return Ctx.op(V) == SymOp::Mul && Ctx.numOperands(V) == 2;
            })) {
          LowProduct = ScaledView ? Q : P;
          return Root;
        }
        ProductViews Pair{Ctx, Budget, Bytes, Low, Masked, X, Y, Q, Signed};
        return Pair.fold(Root, View, Cost, Status);
      }
    }
  return Root;
}

// A shared factor need not be independent of either selector. In the
// product ring, (X&S) + (X&(~S|M)) = X + (X&S&M): every bit is covered
// once and the intersection is a second addend, not a bitwise union.
SymRef joinCoveredProduct(SymContext &Ctx, llvm::ArrayRef<SymRef> L,
                          llvm::ArrayRef<SymRef> R, WorkBudget &Budget,
                          size_t Bytes, ProductFold &Status) {
  auto Shared = [](llvm::ArrayRef<SymRef> A,
                   llvm::ArrayRef<SymRef> B) -> std::array<SymRef, 3> {
    for (unsigned I = 0; I < 2; ++I)
      for (unsigned J = 0; J < 2; ++J)
        if (A[I] == B[J])
          return {A[I], A[1 - I], B[1 - J]};
    return {};
  };
  auto [P, A, B] = Shared(L, R);
  if (!P || Ctx.isConst(P) || Ctx.width(P) == 1 || Ctx.op(A) != SymOp::And ||
      Ctx.op(B) != SymOp::And || Ctx.numOperands(A) != 2 ||
      Ctx.numOperands(B) != 2)
    return {};
  auto [X, S, T] = Shared(Ctx.operands(A), Ctx.operands(B));
  if (!X || Ctx.isConst(X) || Ctx.op(X) == SymOp::Mul)
    return {};
  SymRef Mask;
  if (!isDirectComplement(Ctx, S, T)) {
    if (Ctx.op(S) == SymOp::Or) {
      std::swap(S, T);
      std::swap(A, B);
    }
    // Keep the correction bounded: no nested union, additive list or
    // multi-limb literal can be opened by the AND and ADD builders.
    if (!Ctx.isVar(X) || (!Ctx.isVar(S) && Ctx.op(S) != SymOp::Not) ||
        Ctx.op(T) != SymOp::Or || Ctx.numOperands(T) != 2)
      return {};
    for (unsigned I = 0; I < 2; ++I)
      if (isDirectComplement(Ctx, S, Ctx.operand(T, I)))
        Mask = Ctx.operand(T, 1 - I);
    if (!Mask ||
        (!Ctx.isVar(Mask) && !(Ctx.isConst(Mask) && Ctx.width(Mask) <= 64)))
      return {};
  }
  // Ten input edges, eight pair comparisons, the complement and final
  // product. Reserve the optional union, intersection and sum separately.
  const size_t Work = Mask ? 36 : 24;
  if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work))
    return {};
  Budget.consume(Work);
  if (Budget.available() / kFactorPasses < limits::kStructuralFactorMaxEdges)
    Status = ProductFold::Local;
  if (Mask)
    X = Ctx.mkAdd(X, Ctx.mkAnd(A, Mask));
  return Ctx.mkMul(P, X);
}

// Let Y = H + b, with b the low bit. When every nonzero H shifts
// the whole live part of X out, both shifts below then vanish. At H=0
// the factor X|~Y is -1 except when b=1 and X is even: it is then -2,
// and doubling X>>1 restores X exactly. Thus in the full word ring
//   (X >> Y) * (X | ~Y) = -(X >> (Y & (X | ~1))).
// Dropping H from the replacement count would resurrect overshifts.
SymRef absorbShiftWeight(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                         size_t Bytes, ProductFold &Status) {
  const unsigned Width = Ctx.width(Root);
  if (Width == 1)
    return {};
  for (unsigned I = 0; I < 2; ++I) {
    const auto Term = Ctx.operand(Root, I);
    if (Ctx.op(Term) != SymOp::Mul || Ctx.numOperands(Term) != 2)
      continue;
    auto Shift = Ctx.operand(Term, 0), Gate = Ctx.operand(Term, 1);
    if (Ctx.op(Shift) != SymOp::LShr)
      std::swap(Shift, Gate);
    if (Ctx.op(Shift) != SymOp::LShr)
      continue;
    const auto X = Ctx.operand(Shift, 0), Y = Ctx.operand(Shift, 1);
    if (Ctx.width(Y) != Width)
      continue;
    // Accept either polarity of the same gate, never just a count
    // agreeing on the low bit.
    const bool Inverse = Ctx.op(Gate) == SymOp::Not;
    if (Inverse)
      Gate = Ctx.operand(Gate, 0);
    if (Ctx.op(Gate) != (Inverse ? SymOp::And : SymOp::Or) ||
        Ctx.numOperands(Gate) != 2)
      continue;
    const auto A = Inverse ? Y : X, B = Inverse ? X : Y;
    auto P = Ctx.operand(Gate, 0), Q = Ctx.operand(Gate, 1);
    if (A != P)
      std::swap(P, Q);
    if (A != P || !isDirectComplement(Ctx, B, Q))
      continue;
    auto Masked = [&](SymRef V) {
      return Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
             Ctx.isConst(Ctx.operand(V, 0)) && Ctx.isVar(Ctx.operand(V, 1));
    };
    if (!Ctx.isVar(X) && !Masked(X))
      continue;
    const bool Bit =
        (Ctx.op(Y) == SymOp::ZExt && Ctx.width(Ctx.operand(Y, 0)) == 1 &&
         Ctx.isVar(Ctx.operand(Y, 0))) ||
        (Ctx.op(Y) == SymOp::LShr && Ctx.isVar(Ctx.operand(Y, 0)) &&
         Ctx.isConst(Ctx.operand(Y, 1)) &&
         Ctx.constWords(Ctx.operand(Y, 1)).front() == Width - 1);
    if (!Bit && !Ctx.isVar(Y) && !Masked(Y))
      continue;

    // Only low count bits can shift less than a word. For a multi-limb
    // data mask use the word width as a conservative live-bit bound.
    const uint64_t Live =
        Width <= 64 && Masked(X)
            ? std::bit_width(Ctx.constWords(Ctx.operand(X, 0)).front())
            : Width;
    const uint64_t Possible = Bit ? 1
                              : Masked(Y)
                                  ? Ctx.constWords(Ctx.operand(Y, 0)).front()
                                  : UINT64_MAX;
    if (Possible & (std::bit_ceil(Live) - 1) & ~uint64_t(1))
      continue;
    const auto Peer = Ctx.operand(Root, 1 - I);
    if (Ctx.numOperands(Peer) > limits::kMaxSliceProductFactors)
      continue;
    // Two root alignments, two gate edges, two scalar mask views,
    // the count, shift and subtraction. Include the peer edge checks
    // and reserve limb passes for the masks and the signed addition.
    const size_t Words = llvm::APInt::getNumWords(Width);
    const size_t Work = 32 + 12 * Words;
    if (Work > Bytes / sizeof(uint64_t) || !Budget.canConsume(Work))
      return {};
    Budget.consume(Work);
    SymRef Reduced = Shift;
    if (Possible & 1) {
      auto Keep = X;
      if (!Bit && (Width > 64 || Possible != 1)) {
        const auto High =
            Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Width - 1));
        Keep = Ctx.mkOr(X, High);
      }
      Reduced = Ctx.mkLShr(X, Ctx.mkAnd(Y, Keep));
    }
    auto Result = Ctx.mkSub(Peer, Reduced);
    if (readingCost(Ctx, Result) >= readingCost(Ctx, Root))
      continue;

    // Do not close over a nested product or opaque peer. A larger
    // allowance may still revisit the surviving scalar fields.
    auto Scalar = [&](SymRef V) {
      return Ctx.isVar(V) || Ctx.isConst(V) ||
             (Ctx.numOperands(V) <= 2 && simpleWord(Ctx, V));
    };
    auto Direct = [&](SymRef V) {
      return Scalar(V) ||
             ((isBitwise(Ctx.op(V)) || Ctx.op(V) == SymOp::LShr ||
               Ctx.op(V) == SymOp::AShr) &&
              Ctx.numOperands(V) == 2 && llvm::all_of(Ctx.operands(V), Scalar));
    };
    if (Budget.available() / kFactorPasses <
            limits::kStructuralFactorMaxEdges &&
        (Direct(Peer) ||
         (Ctx.op(Peer) == SymOp::Mul && Ctx.numOperands(Peer) == 2 &&
          llvm::all_of(Ctx.operands(Peer), Direct))))
      Status = ProductFold::Local;
    return Result;
  }
  return {};
}

// Compare the two words before optimizing their individual masks.
// A split can hide the entire common factor, even on both sides.
SymRef joinPartitionedProducts(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                               size_t Bytes, ProductFold &Status,
                               SymRef &LowProduct) {
  const auto L = Ctx.operand(Root, 0), H = Ctx.operand(Root, 1);
  if (Ctx.op(L) != SymOp::Mul || Ctx.op(H) != SymOp::Mul ||
      Ctx.numOperands(L) != 2 || Ctx.numOperands(H) != 2)
    return Root;
  const auto A = Ctx.operands(L), B = Ctx.operands(H);
  const PartitionedWord X[] = {partitionWord(Ctx, A[0]),
                               partitionWord(Ctx, A[1])};
  const PartitionedWord Y[] = {partitionWord(Ctx, B[0]),
                               partitionWord(Ctx, B[1])};
  // Prefer an exact factor on either axis before retaining a
  // correction. Never use a partial match to hide an exact one.
  unsigned I = 0, J = 0;
  auto Find = [&](bool Correct) -> SymRef {
    for (I = 0; I < 2; ++I) {
      auto W = X[I].match(A[I], Correct);
      for (J = 0; J < 2; ++J) {
        if (W != Y[J].match(B[J], Correct) || (A[I] == W && B[J] == W) ||
            Ctx.isConst(W) || Ctx.op(W) == SymOp::Mul)
          continue;
        if (Correct) {
          if (bool(X[I].Difference) == bool(Y[J].Difference) ||
              Ctx.op(W) != SymOp::Xor || !directGate(Ctx, W) || W == A[1 - I] ||
              W == B[1 - J])
            continue;
          const auto &Part = X[I].Difference ? X[I] : Y[J];
          if (Part.Selector == Part.Difference)
            continue;
        }
        return W;
      }
    }
    return {};
  };
  auto Common = Find(false);
  const bool Correct = !Common;
  if (Correct) {
    if (auto Covered = joinCoveredProduct(Ctx, A, B, Budget, Bytes, Status))
      return Covered;
    if (!X[0].Difference && !X[1].Difference && !Y[0].Difference &&
        !Y[1].Difference)
      return joinLowWordViews(Ctx, Root, L, H, Budget, Bytes, Status,
                              LowProduct);
    Common = Find(true);
    if (!Common)
      return Root;
  }
  const auto U = A[1 - I], V = B[1 - J];
  llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Terms;
  bool Independent = true;
  if (!collectUnscaledSum(Ctx, U, V, Terms, &Independent))
    return Root;
  // The sum, two products, four possible partitions and final
  // product have at most 32 fixed edges. Include comparisons.
  auto Work = 32 + Terms.size() * (Terms.size() + 1);
  const bool Left = bool(X[I].Difference);
  const auto &Part = Left ? X[I] : Y[J];
  if (Correct) {
    // Keep the two products. Both gates are maskless plain pairs
    // (SymExprLogic): a variable or scale with a second literal,
    // then that result with the unmasked XOR. No wide accumulator.
    for (auto R : Ctx.operands(Common))
      if (R == Part.Selector || R == Part.Difference)
        Independent = false;
    Work += 8;
  }
  if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work))
    return Root;
  Budget.consume(Work);
  SymRef Result;
  if (Correct) {
    auto F = Part.rebuild(Ctx);
    auto Adjusted = Ctx.mkMul(F, Left ? U : V);
    Result = Ctx.mkAdd(Adjusted, Ctx.mkMul(Common, Left ? V : U));
  } else
    Result = Ctx.mkMul(Common, Ctx.mkAdd(U, V));
  if (readingCost(Ctx, Result) >= readingCost(Ctx, Root))
    return Root;
  auto Direct = [&](SymRef F) { return directGate(Ctx, F); };
  if (Independent && !Budget.unlimited() && Direct(Common) &&
      llvm::all_of(Terms, [&](SymRef F) {
        if (Ctx.op(F) != SymOp::Mul)
          return Direct(F);
        return Ctx.numOperands(F) == 2 && llvm::all_of(Ctx.operands(F), Direct);
      }))
    Status = ProductFold::Complete;
  else if (!Correct && !Budget.unlimited() && Ctx.width(Result) <= 64) {
    if (auto Short = readShiftedProduct(Ctx, Result, Budget,
                                        Bytes - Work * sizeof(SymRef))) {
      Status = ProductFold::Local;
      return Short;
    }
  }
  return Result;
}

// When two products remain after cancellation their common word
// can be kept verbatim. Only open two factors per term. The bases
// in the new sum must stay distinct and must not need a mask merge.
SymRef addSurvivors(SymContext &Ctx, SymRef A, SymRef B, WorkBudget &Budget,
                    size_t Bytes) {
  auto Left = Ctx.operands(A), Right = Ctx.operands(B);
  auto Scale = [&](auto &Ops) {
    if (!Ctx.isConst(Ops.front()))
      return SymRef();
    auto K = Ops.front();
    Ops = Ops.drop_front();
    return K;
  };
  auto K = Scale(Left), J = Scale(Right);
  auto Simple = [&](SymRef V) {
    // Scaling a logical shift may recover a mask over its entire
    // source; its peer can also turn it into a rotation.
    return Ctx.op(V) != SymOp::Add && Ctx.op(V) != SymOp::Or &&
           Ctx.op(V) != SymOp::LShr &&
           !(Ctx.op(V) == SymOp::And && Ctx.isConst(Ctx.operand(V, 0)));
  };
  // Four alignments, at most two scales, one sum and one product.
  constexpr size_t Work = 12;
  if (Left.size() == 2 && Right.size() == 2 && Bytes / sizeof(SymRef) >= Work &&
      Budget.canConsume(Work)) {
    for (unsigned I = 0; I < 2; ++I)
      for (unsigned N = 0; N < 2; ++N) {
        const auto C = Left[I], X = Left[1 - I], Y = Right[1 - N];
        if (C != Right[N] || X == Y)
          continue;
        if (!Simple(X) || !Simple(Y)) {
          if (K || J)
            continue;
          llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Both;
          if (!collectUnscaledSum(Ctx, X, Y, Both))
            continue;
          const auto Charge = Work + Both.size() * (Both.size() - 1) / 2;
          if (!Budget.canConsume(Charge) || Charge > Bytes / sizeof(SymRef))
            continue;
          Budget.consume(Charge);
          return Ctx.mkMul(C, Ctx.mkAdd(Both));
        }
        Budget.consume(Work);
        auto U = K ? Ctx.mkMul(K, X) : X;
        auto V = J ? Ctx.mkMul(J, Y) : Y;
        return Ctx.mkMul(C, Ctx.mkAdd(U, V));
      }
  }
  return Ctx.mkAdd(A, B);
}

// On the four assignments to a pair of *words*, a bitwise gate
// acts on each bit independently. Never split an arithmetic input.
struct WeightedColumns {
  const SymContext &Ctx;
  enum class Join { None, Cancel, Carry, Factor, Opposite, Disjoint, Transfer };
  unsigned Missing = 0;
  SymRef X{}, Y{}, Union{};
  size_t Extra = 0;

  // Low to high: neither input, X, Y, both.
  static constexpr unsigned First = 0b1010, Second = 0b1100, All = 0b1111;

  SymRef body(SymRef V) const {
    return Ctx.op(V) == SymOp::Not ? Ctx.operand(V, 0) : V;
  }

  unsigned input(SymRef V) const {
    if (V == X)
      return First;
    if (V == Y)
      return Second;
    if (isDirectComplement(Ctx, V, X))
      return First ^ All;
    if (isDirectComplement(Ctx, V, Y))
      return Second ^ All;
    return 0;
  }

  // One input may have merged into a like gate. Both lists are
  // canonical. Removing one occurrence must recover the complete
  // input, not just a matching prefix.
  std::pair<SymRef, SymRef> split(SymRef Gate) {
    const auto Ops = Ctx.operands(Gate);
    if (Ops.size() == 2)
      return {Ops.front(), Ops.back()};
    for (auto V : {body(X), body(Y)}) {
      if (Ctx.op(V) != Ctx.op(Gate) || Ctx.numOperands(V) + 1 != Ops.size())
        continue;
      const auto Terms = Ctx.operands(V);
      Extra += Ops.size();
      const size_t N =
          std::mismatch(Terms.begin(), Terms.end(), Ops.begin()).second -
          Ops.begin();
      if (Terms.drop_front(N) == Ops.drop_front(N + 1) && input(Ops[N]))
        return {V, Ops[N]};
    }
    return {};
  }

  std::optional<unsigned> column(SymRef V) {
    const auto G = body(V);
    const auto Op = Ctx.op(G);
    if (!isBitwise(Op) || Ctx.numOperands(G) < 2 ||
        Ctx.numOperands(G) > limits::kMaxSliceProductFactors)
      return std::nullopt;
    auto [U, T] = split(G);
    if (!U)
      return std::nullopt;
    const auto A = input(U), B = input(T);
    if (!A || !B)
      return std::nullopt;
    const unsigned Bits = Op == SymOp::Xor  ? A ^ B
                          : Op == SymOp::Or ? A | B
                                            : A & B;
    return V == G ? Bits : Bits ^ All;
  }

  Join classify(SymRef L, SymRef R, bool Subtract) {
    for (auto G : {body(L), body(R)}) {
      if (!isBitwise(Ctx.op(G)) || Ctx.numOperands(G) != 2)
        continue;
      X = Ctx.operand(G, 0);
      Y = Ctx.operand(G, 1);
      const auto A = column(L), B = column(R);
      if (!A || !B) {
        // A literal toggled into a parity/carry pair is live. Share
        // only the outer product, not a conjectured sum.
        if (!Subtract && Ctx.width(L) <= 64 && Ctx.op(L) == SymOp::Xor &&
            Ctx.op(R) == SymOp::Xor && Ctx.numOperands(R) == 2 &&
            Ctx.isConst(Ctx.operand(R, 0)) &&
            Ctx.op(Ctx.operand(R, 1)) == SymOp::And &&
            Ctx.operands(L) == Ctx.operands(Ctx.operand(R, 1)))
          return Join::Factor;
        continue;
      }
      if ((*A ^ *B) == All)
        return Join::Opposite;
      if (!Subtract) {
        if (*A != (First ^ Second))
          continue;
        if (*B == (First & Second))
          return Join::Carry;
        // A directional half of the parity is not a carry. Share
        // the outer factor but keep both columns and the scale.
        if (Ctx.width(L) <= 64 && (*A & *B) == *B && std::has_single_bit(*B))
          return Join::Factor;
        continue;
      }
      if (*A == *B)
        return Join::Cancel;
      if ((*A & *B) == *B) {
        Missing = *A ^ *B;
        return Join::Transfer;
      }
      if ((*A & *B) || Ctx.width(L) > 64)
        continue;
      const auto Cover = *A | *B;
      // A partial cover can be one of the original words. Only
      // expose a single literal here, not a new sum or mask merger.
      auto Word = Cover == First ? X : Cover == Second ? Y : SymRef{};
      if (Word && (Ctx.isVar(Word) || Ctx.op(Word) == SymOp::Not)) {
        Union = Word;
        return Join::Disjoint;
      }
    }
    return Join::None;
  }
};

// For a product mixing extracted fields and data-dependent shifts,
// keep one reading per (word, observed prefix) for this request only.
// A fixed extract shortens its immediate input's live prefix, never
// a different use of that input. Colliding keys are simply revisited.
struct ShiftedProduct {
  SymContext &Ctx;
  using Children = llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors>;
  struct Reading {
    SymRef Node, Result;
    unsigned Live = 0;
  };
  using Readings = std::array<Reading, limits::kMaxBooleanBoundaryNodes>;
  Readings Seen;
  size_t Remaining, Available, Work = 0;
  bool Field = false, Shift = false, PolarityOnly = false;

  // Only operations whose output prefix is independent of higher
  // input bits may propagate a short reading. The count of a shift
  // and the source of a right shift always retain their full width.
  unsigned prefix(SymRef Parent, SymRef V, unsigned Live) const {
    const auto Op = Ctx.op(Parent);
    auto W = Ctx.width(V);
    if (Op == SymOp::Extract)
      return Ctx.node(Parent).Aux + Live;
    if (Op == SymOp::And && Ctx.isConst(Ctx.operand(Parent, 0))) {
      auto Word = Ctx.constWords(Ctx.operand(Parent, 0)).front();
      if (Word)
        Live = std::min(Live, static_cast<unsigned>(std::bit_width(Word)));
    }
    if (isBitwise(Op) || Op == SymOp::Mul || Op == SymOp::Add ||
        Op == SymOp::ZExt || Op == SymOp::SExt)
      return std::min(W, Live);
    return W;
  }

  bool terminal(SymRef V) const {
    return !Ctx.numOperands(V) ||
           (Ctx.op(V) == SymOp::Not && Ctx.isVar(Ctx.operand(V, 0)));
  }

  SymRef inverted(SymRef V, unsigned Live) {
    if (Ctx.op(V) == SymOp::Not)
      return Ctx.operand(V, 0);
    if (Ctx.op(V) != SymOp::Xor ||
        Ctx.numOperands(V) > limits::kMaxSliceProductFactors)
      return {};
    Children Ops(Ctx.operands(V));
    for (auto &X : Ops) {
      if (Ctx.op(X) == SymOp::Not) {
        X = Ctx.operand(X, 0);
        return Ctx.mkXor(Ops);
      }
      // A complemented source still complements all observed bits
      // of a logical right shift only below its first zero-fill bit.
      if (Ctx.op(X) != SymOp::LShr)
        continue;
      auto Y = Ctx.operand(X, 0), N = Ctx.operand(X, 1);
      if (Ctx.op(Y) == SymOp::Not && Ctx.isConst(N) &&
          Ctx.constWords(N).front() <= Ctx.width(X) - Live) {
        X = Ctx.mkLShr(Ctx.operand(Y, 0), N);
        return Ctx.mkXor(Ops);
      }
    }
    return {};
  }

  // A nested parity/carry pair may itself be the input to the
  // shift. Check the original words, not just the operator names.
  SymRef innerPair(SymRef A, SymRef B, uint64_t K) {
    if (Ctx.op(A) == SymOp::And && K == 1)
      std::swap(A, B);
    if (Ctx.op(B) != SymOp::And || Ctx.numOperands(B) != 2 ||
        Ctx.operands(A) != Ctx.operands(B))
      return {};
    const auto Op = Ctx.op(A);
    auto X = Ctx.operand(B, 0), Y = Ctx.operand(B, 1);
    if ((Op == SymOp::Or && K == 1) || (Op == SymOp::Xor && K == 2))
      return Ctx.mkAdd(X, Y);
    if (Op == SymOp::Xor && K == 1)
      return Ctx.mkOr(X, Y);
    return {};
  }

  SymRef sum(SymRef R, SymRef A, SymRef B, unsigned Live) {
    const auto W = Ctx.width(R);
    const auto Mask = llvm::maskTrailingOnes<uint64_t>(Live);
    if (scaledAtom(Ctx, A))
      std::swap(A, B);
    uint64_t K = 1;
    if (scaledAtom(Ctx, B)) {
      K = Ctx.constWords(Ctx.operand(B, 0)).front() & Mask;
      B = Ctx.operand(B, 1);
      if (!K)
        return A;
    }
    if (auto Joined = innerPair(A, B, K))
      return Joined;
    const bool Invert = Ctx.op(A) == SymOp::Not;
    const auto X = Invert ? Ctx.operand(A, 0) : A;
    // ~X - ~Y = Y - X. In one bit addition has the same residue.
    if (Invert && K == Mask && (Live > 1 || Ctx.op(B) == SymOp::Not))
      if (auto D = inverted(B, Live))
        return Ctx.mkSub(D, X);
    // Collect X + k*(X+Y). If k reaches exactly the last live
    // bit, XOR may replace addition without changing that parity.
    if (Ctx.numOperands(B) != 2 ||
        (Ctx.op(B) != SymOp::Add &&
         !(Ctx.op(B) == SymOp::Xor && K == (uint64_t(1) << (Live - 1)))))
      return R;
    for (unsigned I = 0; I < 2; ++I) {
      if (Ctx.operand(B, I) != X)
        continue;
      auto Y = Ctx.operand(B, 1 - I);
      auto Bias = Invert ? Mask : uint64_t{0};
      // In the last observed bit, inverting the second word
      // toggles exactly one bit of the bias.
      if (Invert && K == (uint64_t(1) << (Live - 1)) &&
          Ctx.op(Y) == SymOp::Not) {
        Y = Ctx.operand(Y, 0);
        Bias ^= K;
      }
      auto U = Ctx.mkMul(Ctx.mkConst(W, (Invert ? K - 1 : K + 1) & Mask), X);
      auto V = Ctx.mkMul(K == Mask ? Ctx.mkOnes(W) : Ctx.mkConst(W, K), Y);
      if (!Bias)
        return Ctx.mkAdd(U, V);
      return Ctx.mkAdd(
          {Bias == Mask ? Ctx.mkOnes(W) : Ctx.mkConst(W, Bias), U, V});
    }
    return R;
  }

  SymRef fold(SymRef R, unsigned Live) {
    const auto Op = Ctx.op(R);
    if (isLogicalSelfShift(Ctx, R))
      return Ctx.mkZero(Ctx.width(R));
    if (Op == SymOp::Not)
      if (auto A = inverted(Ctx.operand(R, 0), Live))
        return A;
    const auto N = Ctx.numOperands(R);
    if (Op == SymOp::Xor && N <= limits::kMaxSliceProductFactors) {
      Children Ops(Ctx.operands(R));
      SymRef *Pending = nullptr;
      bool Changed = false;
      for (auto &X : Ops)
        if (Ctx.op(X) == SymOp::Not) {
          if (!Pending) {
            Pending = &X;
            continue;
          }
          *Pending = Ctx.operand(*Pending, 0);
          X = Ctx.operand(X, 0);
          Pending = nullptr;
          Changed = true;
        }
      if (Changed)
        return Ctx.mkXor(Ops);
    }
    if (Op == SymOp::Add && N == 3 && Ctx.isConst(Ctx.operand(R, 0)) &&
        Ctx.constWords(Ctx.operand(R, 0)).front() == 1) {
      auto D = Ctx.mkSub(Ctx.operand(R, 1), Ctx.mkNot(Ctx.operand(R, 2)));
      if (readingScore(Ctx, D) < readingScore(Ctx, R))
        return D;
    }
    if (Op == SymOp::Add && N == 3)
      for (unsigned I = 0; I < 3; ++I) {
        auto A = Ctx.operand(R, I), B = Ctx.operand(R, (I + 1) % 3),
             T = Ctx.operand(R, (I + 2) % 3);
        if (isDirectComplement(Ctx, A, B))
          return Ctx.mkAdd(Ctx.mkOnes(Ctx.width(R)), T);
        if (!scaledAtom(Ctx, A) && !scaledAtom(Ctx, B))
          continue;
        if (auto D = sum(R, A, B, Live); D != R) {
          auto Out = Ctx.mkAdd(D, T);
          if (readingScore(Ctx, Out) < readingScore(Ctx, R))
            return Out;
        }
      }
    if (N != 2)
      return R;
    auto A = Ctx.operand(R, 0), B = Ctx.operand(R, 1);
    if (Op == SymOp::Add)
      return sum(R, A, B, Live);
    // Through two observed bits a square depends on parity alone.
    if (Op == SymOp::Mul && A == B && Live <= 2)
      return Live == 1 ? A : Ctx.mkAnd(A, Ctx.mkOne(Ctx.width(R)));
    if (Op == SymOp::And && Ctx.isConst(A) && Ctx.constWords(A).front() == 1 &&
        scaledAtom(Ctx, B)) {
      if (!(Ctx.constWords(Ctx.operand(B, 0)).front() & 1))
        return Ctx.mkZero(Ctx.width(R));
      return Ctx.mkZExt(Ctx.mkExtract(Ctx.operand(B, 1), 0, 1), Ctx.width(R));
    }
    if (Op == SymOp::And && Ctx.isConst(A) && Ctx.op(B) == SymOp::SExt) {
      auto K = Ctx.constWords(A).front();
      auto Bits = static_cast<unsigned>(std::bit_width(K));
      auto X = Ctx.operand(B, 0);
      if (Bits && Bits <= Ctx.width(X)) {
        auto Y = Ctx.mkZExt(Ctx.mkExtract(X, 0, Bits), Ctx.width(R));
        return llvm::isMask_64(K) ? Y : Ctx.mkAnd(A, Y);
      }
    }
    if (Op == SymOp::And || Op == SymOp::Or)
      if (auto X = inverted(A, Live))
        if (auto Y = inverted(B, Live))
          return Ctx.mkNot(Op == SymOp::And ? Ctx.mkOr(X, Y) : Ctx.mkAnd(X, Y));
    return R;
  }

  // Budget references once, a local fold on first use and a
  // rebuild only for nodes whose children have changed. Keep the
  // projected word private until its entire reading is available.
  SymRef visit(SymRef V, unsigned Live) {
    if (!Remaining || Work >= Available || Ctx.width(V) > 64 ||
        Ctx.numOperands(V) > limits::kMaxSliceProductFactors)
      return {};
    --Remaining;
    ++Work;
    if (terminal(V))
      return V;
    auto &Entry = Seen[V.index() % Seen.size()];
    if (Entry.Node == V && Entry.Live == Live)
      return Entry.Result;
    const auto Op = Ctx.op(V);
    const bool Fold = !PolarityOnly || Op == SymOp::Xor;
    if (Fold) {
      if (Work >= Available)
        return {};
      ++Work;
    }
    Field |= Op == SymOp::Extract;
    if ((Op == SymOp::Shl || Op == SymOp::LShr || Op == SymOp::AShr) &&
        !Ctx.isConst(Ctx.operand(V, 1))) {
      auto X = Ctx.operand(V, 0);
      if (Ctx.op(X) == SymOp::Not)
        X = Ctx.operand(X, 0);
      if (!Ctx.isVar(X) && (!isBitwise(Ctx.op(X)) || Ctx.numOperands(X) != 2))
        return {};
      Shift = true;
    }
    Children Ops(Ctx.operands(V));
    bool Changed = false;
    for (auto &X : Ops) {
      auto Y = visit(X, PolarityOnly ? Ctx.width(X) : prefix(V, X, Live));
      if (!Y)
        return {};
      Changed |= X != Y;
      X = Y;
    }
    if (Changed) {
      if (Work >= Available)
        return {};
      ++Work;
    }
    auto R = Changed ? Ctx.rebuild(V, Ops) : V;
    if (Fold)
      R = fold(R, Live);
    Entry = {V, R, Live};
    return R;
  }
};

SymRef readShiftedProduct(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                          size_t Bytes, bool Paired) {
  const auto Cost = readingCost(Ctx, Root);
  // Reopening the whole product can compare every pair of
  // edges. Prefer the full walk if it has both a structural pass
  // and that quadratic alignment available.
  if ((Ctx.op(Root) != SymOp::Mul && Ctx.op(Root) != SymOp::Add) ||
      Ctx.width(Root) > 64 ||
      // Two views share one index, but each has its own input edges.
      Cost > (Paired ? 2 : 1) * limits::kStructuralFactorMaxEdges ||
      (!Paired &&
       Budget.available() / kFactorPasses >=
           limits::kStructuralFactorMaxEdges &&
       Budget.available() >= Cost * Cost) ||
      sizeof(ShiftedProduct) > Bytes ||
      Cost > (Bytes - sizeof(ShiftedProduct)) /
                 (2 * sizeof(ShiftedProduct::Children)))
    return {};
  // Printed signs can hide a literal edge. Bound both recursion
  // and the storage of owned operand lists before building nodes.
  ShiftedProduct Pass{Ctx, {}, 2 * Cost, Budget.available()};
  // If even a flat read cannot fit, work only on XOR polarity.
  // Its answer is valid at full width, so all uses share a reading.
  Pass.PolarityOnly = !Budget.canConsume(Cost);
  auto R = Pass.visit(Root, Ctx.width(Root));
  Budget.consume(Pass.Work);
  if (!R || !Pass.Field || !Pass.Shift)
    return {};
  return readingScore(Ctx, R) < readingScore(Ctx, Root) ? R : Root;
}

// Like a collision of powers, a scalar coefficient join reads two
// contiguous rows and writes one. Charge the row cost separately
// from scratch, which still has to accommodate every native limb.
size_t gateRowWork(size_t Words) {
  return 3 * llvm::divideCeil(Words, limits::kWideMaskBlockLimbs);
}

// If a corrected scale would not fit, factor without changing the
// literal at all. Keep both additions on the distinct-base path in
// mkAdd. The first two limbs must already distinguish this scale
// from zero and one. No new constant is needed.
SymRef retainGateWeight(SymContext &Ctx, SymRef Common, SymRef Scale, SymRef L,
                        SymRef R, SymRef Tail) {
  auto Flat = [&](SymRef V) {
    const auto Op = Ctx.op(V);
    return Op != SymOp::Add && Op != SymOp::Or && Op != SymOp::Mul &&
           !Ctx.isConst(V) &&
           !(Op == SymOp::And && Ctx.isConst(Ctx.operand(V, 0)));
  };
  auto Words = Ctx.constWords(Scale);
  if (L == R || (Words.front() <= 1 && (Words.size() == 1 || !Words[1])) ||
      !Flat(L))
    return {};
  if (Tail && !Flat(Tail) &&
      (Ctx.op(Tail) != SymOp::Mul || Ctx.isConst(Ctx.operand(Tail, 0))))
    return {};
  auto D = Ctx.mkMul(Common, Ctx.mkAdd(L, Ctx.mkMul(Scale, R)));
  if (D == Tail)
    return {};
  return Tail ? Ctx.mkAdd(D, Tail) : D;
}

// Keep the first live pair as a fallback. A full cancellation or
// carry on a different pair must take precedence over merely moving
// a coefficient inside a product.
struct LiveColumns {
  using Join = WeightedColumns::Join;
  Join Form = Join::None;
  SymRef Product, Scaled, Common, L, R, Cover;

  SymRef fold(SymContext &Ctx, SymRef Root, WorkBudget &Budget, size_t Bytes,
              ProductFold &Status, bool Local, size_t Extra) const {
    if (Form == Join::None)
      return Root;
    // Unlike cancellation we will append another term, so bound
    // both surviving product suffixes even if just one survives.
    const auto Terms = Ctx.operands(Root);
    llvm::SmallVector<SymRef, 2> Keep;
    size_t Work = 24 + 4 * Terms.size() + Extra;
    for (auto T : Terms) {
      if (T == Product || T == Scaled)
        continue;
      if (Ctx.op(T) != SymOp::Mul ||
          Ctx.numOperands(T) > limits::kMaxSliceProductFactors)
        return Root;
      Keep.push_back(T);
      Work += Ctx.numOperands(T);
    }
    // The inner correction, the common product and the final sum.
    Work += 12;
    if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work))
      return Root;
    const auto W = Ctx.width(Root);
    auto K = Ctx.operand(Scaled, 0);
    auto Storage = Work;
    if (Form == Join::Opposite && W > 64) {
      const auto Words = Ctx.constWords(K).size();
      if (Work + 4 * Words > Bytes / sizeof(SymRef) ||
          !Budget.canConsume(Work + gateRowWork(Words))) {
        if (Keep.size() > 1)
          return Root;
        Budget.consume(Work);
        auto D = retainGateWeight(Ctx, Common, K, L, R,
                                  Keep.empty() ? SymRef{} : Keep[0]);
        if (!D || readingCost(Ctx, D) >= readingCost(Ctx, Root))
          return Root;
        Status = ProductFold::Local;
        return D;
      }
      Work += gateRowWork(Words);
      Storage += 4 * Words;
    }
    Budget.consume(Work);

    // For disjoint columns L-R = (L | R) - 2R. For a full
    // cover L=~R, so L+kR = ~((1-k)R) at any scale.
    auto Inner = [&] {
      if (Form == Join::Factor)
        return Ctx.mkAdd(L, Ctx.mkMul(Ctx.operand(Scaled, 0), R));
      if (Form == Join::Disjoint)
        return Ctx.mkAdd(Cover, Ctx.mkMul(Ctx.mkConst(W, ~uint64_t{1}), R));
      auto Delta = Ctx.constValue(K);
      Delta.negate();
      ++Delta;
      if (W <= 64 && Delta == 2 && readingCost(Ctx, L) < readingCost(Ctx, R))
        return Ctx.mkAdd(Ctx.mkOne(W), Ctx.mkMul(Ctx.mkConst(W, 2), L));
      return Ctx.mkNot(Ctx.mkMul(Ctx.mkConst(Delta), R));
    };
    auto Result = Ctx.mkMul(Common, Inner());
    if (!Keep.empty()) {
      auto Tail = Keep.size() == 1
                      ? Keep[0]
                      : addSurvivors(Ctx, Keep[0], Keep[1], Budget,
                                     Bytes - Storage * sizeof(SymRef));
      Result = Ctx.mkAdd(Tail, Result);
    }
    const auto Cost = readingCost(Ctx, Result);
    if (Cost >= readingCost(Ctx, Root))
      return Root;
    const auto Reach = Budget.available() / kFactorPasses;
    if (!Budget.unlimited() && (Local || Reach < Cost ||
                                (Reach < limits::kStructuralFactorMaxEdges &&
                                 Reach / (2 + Keep.size()) < Cost)))
      Status = ProductFold::Local;
    if (Status == ProductFold::Partial)
      if (auto Short = readShiftedProduct(Ctx, Result, Budget,
                                          Bytes - Storage * sizeof(SymRef))) {
        Status = ProductFold::Local;
        return Short;
      }
    return Result;
  }
};

// All interior limbs are zero, or all are ones. An OR (respectively
// AND) reduction preserves any offending bit in either half. Keep
// the final, possibly partial, limb out of the pairs.
template <class Read>
bool uniformHigh(size_t High, unsigned Width, bool Subtract, Read Word,
                 WorkBudget &Budget) {
  Budget.consume();
  const auto Top =
      Subtract ? llvm::maskTrailingOnes<uint64_t>((Width - 1) % 64 + 1) : 0;
  if (Word(High) != Top)
    return false;
  const uint64_t Fill = Subtract ? ~uint64_t{0} : 0;
  size_t I = 1;
  for (; I + 1 < High; I += 2) {
    Budget.consume();
    const auto Both =
        Subtract ? (Word(I) & Word(I + 1)) : (Word(I) | Word(I + 1));
    if (Both != Fill)
      return false;
  }
  if (I == High)
    return true;
  Budget.consume();
  return Word(I) == Fill;
}

// A shallow bitwise mix of direct fields, their products and shifted
// fields exposes no inner arithmetic sum to the local factor pass.
// Do not close the result permanently: a larger budget can still
// exploit interactions between the fields or shift ranges.
bool directFieldMix(const SymContext &Ctx, SymRef V) {

  auto Field = [&](SymRef R) {
    if (Ctx.op(R) != SymOp::ZExt && Ctx.op(R) != SymOp::SExt)
      return false;
    auto T = Ctx.operand(R, 0);
    return Ctx.op(T) == SymOp::Extract && Ctx.isVar(Ctx.operand(T, 0));
  };
  if (Ctx.op(V) == SymOp::Mul && Ctx.numOperands(V) == 2) {
    auto Pair = [&](SymRef Gate, bool Plain) {
      if (!isBitwise(Ctx.op(Gate)) || Ctx.numOperands(Gate) != 2)
        return false;
      if (llvm::all_of(Ctx.operands(Gate),
                       [&](SymRef X) { return Ctx.op(X) == SymOp::Not; }))
        return false;
      for (auto X : Ctx.operands(Gate)) {
        if (Ctx.op(X) == SymOp::Not)
          X = Ctx.operand(X, 0);
        if (!Field(X) && !(Plain && Ctx.isVar(X)))
          return false;
      }
      return true;
    };
    for (auto Gate : Ctx.operands(V)) {
      if (Pair(Gate, true))
        continue;
      if (Ctx.op(Gate) != SymOp::Add ||
          Ctx.numOperands(Gate) > limits::kMaxSliceProductFactors)
        return false;
      // Leave sums containing two gates open: an arithmetic carry
      // or a disjoint union can survive on precisely these operands.
      bool Seen = false, Scalar = false;
      for (auto Term : Ctx.operands(Gate)) {
        if (Field(Term))
          continue;
        if (Ctx.isVar(Term)) {
          Scalar = true;
          continue;
        }
        if (Seen || !Pair(Term, false))
          return false;
        Seen = true;
      }
      // X + (~X & Y), for example, can still become X | Y.
      if (Seen && Scalar)
        return false;
    }
    return true;
  }
  if (!isBitwise(Ctx.op(V)) || Ctx.numOperands(V) < 2 ||
      Ctx.numOperands(V) > limits::kMaxSliceProductFactors)
    return false;
  bool Product = false, Shift = false;
  for (auto X : Ctx.operands(V)) {
    if (Field(X))
      continue;
    const auto Op = Ctx.op(X);
    if (Op == SymOp::Mul && Ctx.numOperands(X) == 2 &&
        llvm::all_of(Ctx.operands(X), Field)) {
      Product = true;
      continue;
    }
    if (Op != SymOp::AShr && Op != SymOp::Shl && Op != SymOp::LShr)
      return false;
    auto Input = Ctx.operand(X, 0);
    if (!scaledAtom(Ctx, Input) || !Field(Ctx.operand(Input, 1)) ||
        !Field(Ctx.operand(X, 1)))
      return false;
    Shift = true;
  }
  return Product && Shift;
}

// A surviving field product can have paid for a wide unit offset.
// Bring the sign back into the spelling: X+Y+1 = X-~Y. This is
// independent of the two coefficients and their chosen polarity.
SymRef foldUnitTail(SymContext &Ctx, SymRef Tail, WorkBudget &Budget,
                    size_t Bytes) {
  auto Field = [&](SymRef V) {
    const auto Op = Ctx.op(V);
    return Op == SymOp::SExt || Op == SymOp::ZExt || Op == SymOp::Var;
  };
  for (unsigned I = 0; I < 2; ++I) {
    auto Sum = Ctx.operand(Tail, I);
    if (Ctx.op(Sum) != SymOp::Add)
      continue;
    if (Ctx.numOperands(Sum) == 2) {
      auto X = Ctx.operand(Sum, 0), Mask = Ctx.operand(Sum, 1);
      if (!Field(X))
        std::swap(X, Mask);
      if (!Field(X) || Ctx.op(Mask) != SymOp::And || Ctx.numOperands(Mask) != 2)
        continue;
      auto Y = Ctx.operand(Mask, 0), Z = Ctx.operand(Mask, 1);
      if (!Field(Y))
        std::swap(Y, Z);
      if (!Field(Y) || !isDirectComplement(Ctx, X, Z))
        continue;
      // X and (~X & Y) are disjoint; their union is X | Y.
      const size_t Words = llvm::APInt::getNumWords(Ctx.width(X));
      const size_t Work = 12 + gateRowWork(Words);
      if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work))
        continue;
      Budget.consume(Work);
      auto Other = Ctx.operand(Tail, 1 - I);
      return Ctx.mkMul(Ctx.mkOr(X, Y), Other);
    }
    if (Ctx.numOperands(Sum) != 3)
      continue;
    auto K = Ctx.operand(Sum, 0), X = Ctx.operand(Sum, 1),
         Y = Ctx.operand(Sum, 2);
    if (!Ctx.isConst(K) || !Field(X) || !Field(Y) ||
        Ctx.constWords(K).front() != 1)
      continue;
    const auto N = Ctx.constWords(K).size();
    const size_t Work = 12 + gateRowWork(N);
    if (N > Bytes / (4 * sizeof(uint64_t)) || !Budget.canConsume(Work))
      continue;
    Budget.consume(Work);
    if (!Ctx.constValue(K).isOne())
      continue;
    auto V = Ctx.operand(Tail, 1 - I);
    auto D = Ctx.mkSub(X, Ctx.mkNot(Y));
    auto Out = Ctx.mkMul(D, V);
    if (readingCost(Ctx, Out) < readingCost(Ctx, Tail))
      return Out;
  }
  return Tail;
}

// With only bit zero observable, XOR and addition coincide. Group
// (a+px)^(b+py) as (a^b)+p(x+y). Do not lift this through a
// smaller scale: the carry out of bit zero would then be live.
SymRef joinGateParity(SymContext &Ctx, SymRef L, WorkBudget &Budget,
                      size_t Bytes) {
  if (Ctx.op(L) != SymOp::Xor || Ctx.numOperands(L) != 2)
    return L;
  auto A = Ctx.operand(L, 0), B = Ctx.operand(L, 1);
  if (Ctx.op(A) != SymOp::Add || Ctx.numOperands(A) != 2 ||
      Ctx.op(B) != SymOp::Add || Ctx.numOperands(B) != 2)
    return L;
  auto Plain = [&](SymRef P) {
    return Ctx.op(P) == SymOp::Mul && Ctx.numOperands(P) == 2 &&
           !Ctx.isConst(Ctx.operand(P, 0));
  };
  auto Short = [&](SymRef V) {
    auto Op = Ctx.op(V);
    return !Ctx.isConst(V) && Op != SymOp::Mul && Op != SymOp::Add &&
           (Op != SymOp::Xor || Ctx.numOperands(V) == 2);
  };
  constexpr auto Work = 24;
  if (Bytes < Work * sizeof(SymRef) || !Budget.canConsume(Work))
    return L;
  for (unsigned I = 0; I < 2; ++I) {
    auto P = Ctx.operand(A, I), X = Ctx.operand(A, 1 - I);
    if (!Plain(P) || !Short(X))
      continue;
    for (unsigned J = 0; J < 2; ++J) {
      auto Q = Ctx.operand(B, J), Y = Ctx.operand(B, 1 - J);
      if (!Plain(Q) || !Short(Y) || X == Y)
        continue;
      for (unsigned M = 0; M < 2; ++M) {
        auto T = Ctx.operand(P, M), U = Ctx.operand(P, 1 - M);
        const auto N = Ctx.operand(Q, 0) == T ? 1u : 0u;
        auto V = Ctx.operand(Q, N);
        if (Ctx.operand(Q, 1 - N) != T || U == V || !Short(U) || !Short(V))
          continue;
        Budget.consume(Work);
        // U + ~U = -1. Under the outside sign-bit weight this is
        // exactly one, not the full-width negation of T.
        bool Unit = isDirectComplement(Ctx, U, V) && Short(T);
        auto Sum = Unit ? T : Ctx.mkMul(T, Ctx.mkAdd(U, V));
        auto Out = Ctx.mkAdd(Sum, Ctx.mkXor(X, Y));
        return readingCost(Ctx, Out) < readingCost(Ctx, L) ? Out : L;
      }
    }
  }
  return L;
}

// After joining the gate parity, do not solve the same low digit
// again as an unrestricted product. Stop only on a small forest of
// direct fields, shifts of those fields and factored sums. A second
// product in a sum is a reason to look for another common factor.
bool directParityForm(const SymContext &Ctx, SymRef Root, WorkBudget &Budget) {
  size_t Left = limits::kMaxBooleanBoundaryNodes;
  auto Read = [&](auto &Self, SymRef V) -> bool {
    if (!Left || Ctx.numOperands(V) > limits::kMaxSliceProductFactors)
      return false;
    --Left;
    if (Ctx.isConst(V) || Ctx.isVar(V))
      return true;
    auto Op = Ctx.op(V);
    if (Op == SymOp::Extract)
      return Ctx.isVar(Ctx.operand(V, 0));
    if (Op == SymOp::Add) {
      bool Product = false;
      for (auto X : Ctx.operands(V)) {
        if (Ctx.op(X) != SymOp::Mul)
          continue;
        if (Product)
          return false;
        Product = true;
      }
    } else if (Op == SymOp::Shl || Op == SymOp::LShr || Op == SymOp::AShr) {
      if (isLogicalSelfShift(Ctx, V))
        return false;
      for (auto X : Ctx.operands(V))
        if (Ctx.op(X) != SymOp::ZExt && !Ctx.isVar(X))
          return false;
    } else if (!isBitwise(Op) && Op != SymOp::Mul && Op != SymOp::ZExt)
      return false;
    return llvm::all_of(Ctx.operands(V),
                        [&](SymRef X) { return Self(Self, X); });
  };
  // A trailing product is checked separately from the reconstructed
  // product. Do not interpret their sum as a nested polynomial.
  if (!Budget.canConsume(Left))
    return false;
  auto Closed = Ctx.op(Root) == SymOp::Add
                    ? llvm::all_of(Ctx.operands(Root),
                                   [&](SymRef V) { return Read(Read, V); })
                    : Read(Read, Root);
  Budget.consume(limits::kMaxBooleanBoundaryNodes - Left);
  return Closed;
}

// Only bit zero is observed by a sign-bit scale. A scaled
// variable contributes itself for odd weights, zero otherwise.
// Limit reconstruction to a binary gate on two scalar leaves.
SymRef scaledGateBit(SymContext &Ctx, SymRef L, WorkBudget &Budget,
                     size_t Bytes) {
  const bool Inverted = Ctx.op(L) == SymOp::Not;
  auto Gate = Inverted ? Ctx.operand(L, 0) : L;
  if (!isBitwise(Ctx.op(Gate)) || Ctx.numOperands(Gate) != 2)
    return L;
  auto X = Ctx.operand(Gate, 0), Y = Ctx.operand(Gate, 1);
  auto Scalar = [&](SymRef A) {
    return Ctx.isVar(A) || (scaledAtom(Ctx, A) && Ctx.isVar(Ctx.operand(A, 1)));
  };
  if (!Scalar(X) || !Scalar(Y) || (Ctx.isVar(X) && Ctx.isVar(Y)))
    return L;
  const size_t Work = 12;
  if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work))
    return L;
  Budget.consume(Work);
  auto Low = [&](SymRef V) {
    if (Ctx.isVar(V))
      return V;
    return (Ctx.constWords(Ctx.operand(V, 0)).front() & 1)
               ? Ctx.operand(V, 1)
               : Ctx.mkZero(Ctx.width(V));
  };
  auto Out = Ctx.rebuild(Gate, {Low(X), Low(Y)});
  return Inverted ? Ctx.mkNot(Out) : Out;
}

// The shared word can have two explicit scales. If the gate columns
// coincide, only their sum survives. Complementary gates leave a
// difference and a bias instead. A nonzero low limb with
// a zero modular sum sends a carry through every complementary high
// limb. This lets us prove cancellation without building a wide zero.
SymRef combineGateScales(SymContext &Ctx, SymRef Root, SymRef A, SymRef B,
                         SymRef Tail, WeightedColumns &Gates,
                         WorkBudget &Budget, size_t Bytes,
                         ProductFold &Status) {
  // The two nonlinear factors are always last. A leading one
  // disappeared in the product builder; it is not a missing column.
  auto X = Ctx.operands(A).take_back(2), Y = Ctx.operands(B).take_back(2);
  const bool Unit = Ctx.numOperands(A) == 2;
  for (unsigned I = 0; I < 2; ++I)
    for (unsigned J = 0; J < 2; ++J) {
      auto Common = X[I], L = X[1 - I], R = Y[1 - J];
      if (Common != Y[J])
        continue;
      auto Form = Gates.classify(L, R, true);
      bool Opposite = Form == WeightedColumns::Join::Opposite;
      if (Form != WeightedColumns::Join::Cancel && (Unit || !Opposite))
        continue;
      const auto W = Ctx.width(Root);
      // Only equal gates with a native-width implicit coefficient
      // enter here. No literal allocation is needed to try the pair.
      auto K = Unit ? SymRef{} : Ctx.operand(A, 0);
      auto H = Ctx.numOperands(B) == 2 ? SymRef{} : Ctx.operand(B, 0);
      if (readingCost(Ctx, R) < readingCost(Ctx, L)) {
        std::swap(K, H);
        std::swap(L, R);
      }
      // A unit difference can expose a packed OR to literal
      // subtraction. Use the opposite gate instead; its coefficient
      // is then minus one and no extra mask is materialized.
      if (Opposite && Ctx.op(L) == SymOp::Or &&
          Ctx.isConst(Ctx.operand(L, 0)) &&
          Ctx.constWords(K).front() - Ctx.constWords(H).front() == 1) {
        std::swap(K, H);
        std::swap(L, R);
      }
      constexpr uint64_t One = 1;
      auto WordsOf = [&](SymRef C) {
        return C ? Ctx.constWords(C) : llvm::ArrayRef<uint64_t>(One);
      };
      auto U = WordsOf(K), V = WordsOf(H);
      const size_t Words = U.size(), High = Words - 1;
      size_t Work = 24 + 4 * Ctx.numOperands(Root) + Gates.Extra;
      auto Fits = [&](size_t Price) {
        return Budget.canConsume(Price) && Price <= Bytes / sizeof(SymRef);
      };
      if (!Fits(Work))
        return Root;
      // For an odd upper count the last interior word is compared
      // alone. The top limb always has its own width check.
      const bool CanCancel =
          !Opposite && Tail && High && U[0] && U[0] + V[0] == 0;
      // Prefer one addition to a cancellation scan followed by a
      // second pass. A full carry proof can still succeed without
      // enough scratch space for either of the two APInts.
      bool Parity = false, Digit = false;
      const auto Price = Work + (Opposite ? 2 : 1) * gateRowWork(Words);
      const bool SameScale = Opposite && K == H;
      const bool Flatten = SameScale && Tail && Ctx.op(Common) == SymOp::Add;
      const bool Project = SameScale && Ctx.op(Common) == SymOp::LShr;
      SymRef Out;
      const size_t Storage = Work + (Opposite ? 8 : 4) * Words;
      if (!Project &&
          (!Flatten ||
           Ctx.numOperands(Common) < limits::kMaxSliceProductFactors) &&
          Budget.canConsume(Price) && Storage <= Bytes / sizeof(SymRef)) {
        Budget.consume(Price);
        const auto Remaining = Bytes - Storage * sizeof(SymRef);
        llvm::APInt Delta(W, U), Other(W, V);
        if (Opposite)
          Other.negate();
        Delta += Other;
        // kL + h*~L = (k-h)*L - h. Even opposite coefficients
        // do not cancel here. Reuse the negative addend as the bias.
        if (Opposite) {
          if (Delta.isZero())
            Out = Ctx.mkMul(Common, Ctx.mkConst(Other));
          else {
            auto Base = Delta.isSignMask()
                            ? joinGateParity(Ctx, L, Budget, Remaining)
                            : L;
            Parity = Base != L;
            auto D = Ctx.mkMul(Ctx.mkConst(Delta), Base);
            Out = Ctx.mkMul(Common, Ctx.mkAdd(D, Ctx.mkConst(Other)));
          }
        } else if (Delta.isZero()) {
          if (!Budget.unlimited() &&
              Budget.available() / Words / kFactorPasses <
                  limits::kStructuralFactorMaxEdges)
            Status = ProductFold::Local;
          return Tail ? Tail : Ctx.mkConst(Delta);
        } else {
          // At the top bit, multiplication observes only the low
          // bit of each factor. An odd word is the identity there.
          Digit = !High && Delta.isSignMask() && Ctx.op(Common) == SymOp::Or &&
                  Ctx.isConst(Ctx.operand(Common, 0)) &&
                  (Ctx.constWords(Ctx.operand(Common, 0)).front() & 1);
          if (Digit)
            L = scaledGateBit(Ctx, L, Budget, Remaining);
          Out = Ctx.mkMul(Ctx.mkConst(Delta), L);
          if (!Digit)
            Out = Ctx.mkMul(Out, Common);
        }
      } else {
        if (CanCancel && Budget.canConsume(Work + 1 + High / 2) &&
            uniformHigh(
                High, W, true, [&](size_t N) { return U[N] ^ V[N]; }, Budget)) {
          Budget.consume(Work);
          if (!Budget.unlimited() &&
              Budget.available() / Words / kFactorPasses <
                  limits::kStructuralFactorMaxEdges)
            Status = ProductFold::Local;
          return Tail;
        }
        // Distinct gates retain the original coefficients. No
        // addition of literal words is required just to factor P.
        auto Simple = [](llvm::ArrayRef<uint64_t> X) {
          return X.front() > 1 || (X.size() > 1 && X[1]);
        };
        if (Unit || L == R || !Simple(U) || !Simple(V) || !Fits(Work + 8))
          return Root;
        Budget.consume(Work + 8);
        auto Left = Ctx.mkMul(K, L), Right = Ctx.mkMul(H, R);
        Out = Ctx.mkMul(Common, Ctx.mkAdd(Left, Right));
      }
      if (Tail) {
        if (!SameScale && Ctx.numOperands(Tail) == 2)
          Tail = foldUnitTail(Ctx, Tail, Budget, Bytes - Work * sizeof(SymRef));
        Out = Ctx.mkAdd(Tail, Out);
      }
      auto Cost = readingCost(Ctx, Out);
      if (Cost >= readingCost(Ctx, Root))
        return Root;
      if (!Budget.unlimited() &&
          (Budget.available() / Words / kFactorPasses <
               limits::kStructuralFactorMaxEdges ||
           (Parity && directParityForm(Ctx, Out, Budget)) ||
           (Digit && directGate(Ctx, Gates.body(L)) &&
            (!Tail || directFieldMix(Ctx, Tail)))))
        Status = ProductFold::Local;
      return Out;
    }
  return Root;
}

// The common product can repeat a shifted field many times. Reopening
// every copy as an independent word polynomial loses the benefit of
// joining the rows. Project explicit masks and aligned slices, and
// factor plain units. Keep variable shifts and their counts intact.
struct GateFields {
  static constexpr auto Max = limits::kMaxSliceProductFactors;
  using List = llvm::SmallVector<SymRef, Max + 1>;
  struct Entry {
    SymRef Input, Output;
  };
  SymContext &Ctx;
  WorkBudget &Budget;
  size_t Left;
  unsigned WidthLimit;
  size_t Parents = 0;
  bool Shifted = false;
  std::array<Entry, limits::kMaxBooleanBoundaryNodes> Seen{};

  static bool extension(const SymContext &Ctx, SymRef V) {
    return Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt;
  }
  static bool directField(const SymContext &Ctx, SymRef E) {
    if (!extension(Ctx, E))
      return false;
    auto X = Ctx.operand(E, 0);
    return Ctx.isVar(X) ||
           (Ctx.op(X) == SymOp::Extract && Ctx.isVar(Ctx.operand(X, 0)));
  }
  static bool variableShift(const SymContext &Ctx, SymRef V) {
    const auto Op = Ctx.op(V);
    return (Op == SymOp::Shl || Op == SymOp::LShr || Op == SymOp::AShr) &&
           !Ctx.isConst(Ctx.operand(V, 1));
  }

  // Two cancelled rows can leave a shifted field XORed with
  // another extended word. Visit the fields once without opening
  // unrelated arithmetic tails or their products.
  static bool shiftedFields(const SymContext &Ctx, SymRef V) {
    if (Ctx.op(V) != SymOp::Xor || Ctx.numOperands(V) != 2)
      return false;
    auto X = Ctx.operand(V, 0), Y = Ctx.operand(V, 1);
    if (!extension(Ctx, X))
      std::swap(X, Y);
    return extension(Ctx, X) && variableShift(Ctx, Y) &&
           directField(Ctx, Ctx.operand(Y, 0));
  }

  // A slice at L of (2^S * extend(x)) ^ extend(y) can
  // start inside x. Remove exactly L-S discarded bits, keeping
  // the original extension. A sign fill includes its sign bit.
  SymRef projectScale(SymRef V, bool Paired = false) {
    auto A = Ctx.operand(V, 0);
    const auto Width = Ctx.width(V);
    const auto Low = Ctx.node(V).Aux;
    if (!Low)
      return V;
    SymRef Fill;
    if (Ctx.op(A) == SymOp::Xor && Ctx.numOperands(A) == 2) {
      Fill = Ctx.operand(A, 0);
      A = Ctx.operand(A, 1);
      if (Ctx.op(A) != SymOp::Mul)
        std::swap(A, Fill);
      if (!directField(Ctx, Fill) ||
          Low < Ctx.width(Ctx.operand(Fill, 0)) - (Ctx.op(Fill) == SymOp::SExt))
        return V;
    }
    if (Ctx.op(A) != SymOp::Mul || Ctx.numOperands(A) != 2)
      return V;
    auto K = Ctx.operand(A, 0), Ext = Ctx.operand(A, 1);
    if (!Ctx.isConst(K) || !directField(Ctx, Ext))
      return V;
    auto X = Ctx.operand(Ext, 0);
    const auto Words = Ctx.constWords(K);
    // For a prebound pair the caller already reserves both extended
    // outputs. Only the scale needs a full scan; the two operands of
    // the XOR are built at the width of the extracted slice.
    const size_t Rows =
        Paired ? llvm::divideCeil(Words.size(), limits::kWideMaskBlockLimbs) +
                     2 * llvm::divideCeil(llvm::APInt::getNumWords(Width),
                                          limits::kWideMaskBlockLimbs)
               : gateRowWork(Words.size());
    const size_t Work = Rows + (Fill ? 6 : 3);
    if (!Budget.canConsume(Parents + Work))
      return V;
    Budget.consume(Work);
    // The multiplier must have one set bit over its entire width.
    size_t S = 0;
    bool Found = false;
    for (size_t I = 0; I < Words.size(); ++I) {
      if (!Words[I])
        continue;
      if (Found || !std::has_single_bit(Words[I]))
        return V;
      Found = true;
      S = 64 * I + std::countr_zero(Words[I]);
    }
    if (!Found || S > Low || Low - S >= Ctx.width(X))
      return V;
    const auto Skip = unsigned(Low - S);
    if (Ctx.width(X) - Skip > Width)
      return V;
    if (Skip)
      X = Ctx.mkExtract(X, Skip, Ctx.width(X) - Skip);
    auto R = Ctx.op(Ext) == SymOp::ZExt ? Ctx.mkZExt(X, Width)
                                        : Ctx.mkSExt(X, Width);
    if (Fill && Ctx.op(Fill) == SymOp::SExt) {
      auto Y = Ctx.operand(Fill, 0);
      auto Sign = Ctx.mkExtract(Y, Ctx.width(Y) - 1, 1);
      R = Ctx.mkXor(R, Ctx.mkSExt(Sign, Width));
    }
    return R;
  }

  SymRef simplify(SymRef V) {
    const auto N = Ctx.numOperands(V);
    if (Ctx.op(V) == SymOp::And && N == 2) {
      auto K = Ctx.operand(V, 0), A = Ctx.operand(V, 1);
      if (!Ctx.isConst(K) || Ctx.constWords(K).front() != 1 ||
          (Ctx.op(A) != SymOp::Add && Ctx.op(A) != SymOp::Mul))
        return V;
      const size_t Work =
          readingCost(Ctx, A) + gateRowWork(Ctx.constWords(K).size());
      if (!Budget.canConsume(Work + Parents))
        return V;
      Budget.consume(Work);
      if (!Ctx.constValue(K).isOne())
        return V;
      // Projection through arithmetic is valid modulo two. Extend
      // the observed bit back to the width of the original mask.
      return Ctx.mkZExt(Ctx.mkExtract(A, 0, 1), Ctx.width(V));
    }
    if (Ctx.op(V) != SymOp::Add || N > 3 ||
        llvm::any_of(Ctx.operands(V),
                     [&](SymRef X) { return Ctx.numOperands(X) > Max; }))
      return V;
    for (auto T : Ctx.operands(V)) {
      if (Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) != 2 ||
          Ctx.isConst(Ctx.operand(T, 0)))
        continue;
      for (auto X : Ctx.operands(T)) {
        if (!extension(Ctx, X))
          continue;
        auto Y = Ctx.operand(T, Ctx.operand(T, 0) == X ? 1 : 0);
        if (!extension(Ctx, Y))
          continue;
        SymRef Term, Scale;
        for (auto A : Ctx.operands(V)) {
          if (A == X) {
            Term = A;
            break;
          }
          if (scaledAtom(Ctx, A) && Ctx.operand(A, 1) == X) {
            Term = A;
            Scale = Ctx.operand(A, 0);
            break;
          }
        }
        if (!Term)
          continue;
        const auto Width = Ctx.width(V);
        const size_t Words = llvm::APInt::getNumWords(Width);
        // Even an interned scale with a zero low limb can require a
        // complete zero check when the builder reads it again.
        const size_t Check =
            !Scale ? gateRowWork(Words)
            : Ctx.constWords(Scale).front()
                ? 0
                : llvm::divideCeil(Words, limits::kWideMaskBlockLimbs);
        const size_t Work = 2 * N + Check;
        if (!Budget.canConsume(Work + Parents))
          return V;
        Budget.consume(Work);
        // C*X + X*Y = X*(C+Y), at the width inside the extension.
        // Reuse even a very wide coefficient without inspecting its value.
        List Rest(Ctx.operands(V));
        Rest.erase(llvm::find(Rest, Term));
        auto At = llvm::find(Rest, T);
        *At = Ctx.mkMul(X, Ctx.mkAdd(Scale ? Scale : Ctx.mkOne(Width), Y));
        return Rest.size() == 1 ? Rest.front() : Ctx.mkAdd(Rest);
      }
    }
    return V;
  }

  SymRef visit(SymRef V, unsigned Depth) {
    // Reserve one rebuild for each open parent, charging it only
    // if needed. On refusal retain this child, not the whole tree.
    if (!Depth || !Left || !Budget.canConsume(Parents + 3))
      return V;
    // The leading scalar is not a factor of the symbolic product.
    const auto Count = Ctx.numOperands(V);
    if (Count > Max && (Count != Max + 1 || Ctx.op(V) != SymOp::Mul ||
                        !Ctx.isConst(Ctx.operand(V, 0))))
      return V;
    --Left;
    Budget.consume();
    if (!Ctx.numOperands(V) || Ctx.width(V) > WidthLimit)
      return V;
    auto &Cell = Seen[V.index() % Seen.size()];
    if (Cell.Input == V)
      return Cell.Output;
    Budget.consume();
    auto Remember = [&](SymRef R) {
      Cell = {V, R};
      return R;
    };
    const auto Op = Ctx.op(V);
    // Direct variable fields are leaves of this pass, even when
    // several products observe the same input at different widths.
    if (directField(Ctx, V))
      return Remember(V);
    if (Op == SymOp::Extract) {
      auto R = projectScale(V);
      if (R != V && readingCost(Ctx, R) < readingCost(Ctx, V))
        return Remember(R);
    }
    if (Op == SymOp::And) {
      // extractWindow already projects the entire low arithmetic
      // cone. Do not pay again at every nested single-bit mask.
      auto Low = simplify(V);
      if (readingCost(Ctx, Low) < readingCost(Ctx, V))
        return Remember(Low);
    }
    if (variableShift(Ctx, V))
      Shifted = true;
    // A failed full-width mask check might have spent all
    // unreserved work. Do not descend against an empty allowance.
    if (!Budget.canConsume(Parents + 1))
      return Remember(V);
    ++Parents;
    List Ops(Ctx.operands(V));
    bool Changed = false;
    for (auto &A : Ops) {
      auto B = visit(A, Depth - 1);
      Changed |= A != B;
      A = B;
    }
    --Parents;
    if (Changed)
      Budget.consume();
    auto R = Changed ? Ctx.rebuild(V, Ops) : V;
    if (Ctx.op(R) == SymOp::Add) {
      auto S = simplify(R);
      if (readingCost(Ctx, S) < readingCost(Ctx, R))
        R = S;
    }
    return Remember(R);
  }

  // When both a scaled slice and an extended product sum survive
  // the join, bind them before flattening the axes. This avoids
  // walking every copy of the same expression in the rebuilt gate.
  struct Pair {
    Entry Slice, Sum;
    void field(const SymContext &Ctx, SymRef V) {
      if (!extension(Ctx, V))
        return;
      auto X = Ctx.operand(V, 0);
      if (Ctx.op(X) == SymOp::Extract &&
          Ctx.op(Ctx.operand(X, 0)) == SymOp::Xor)
        Slice.Input = V;
      if (Ctx.op(X) != SymOp::Add || Ctx.numOperands(X) > 3)
        return;
      // Competing products or compound residuals can profit from the
      // general descent. Do not commit to a single shared factor there.
      SymRef Product;
      for (auto T : Ctx.operands(X)) {
        if (directField(Ctx, T) ||
            (scaledAtom(Ctx, T) && directField(Ctx, Ctx.operand(T, 1))))
          continue;
        if (Product || Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) != 2 ||
            !directField(Ctx, Ctx.operand(T, 0)) ||
            !directField(Ctx, Ctx.operand(T, 1)))
          return;
        Product = T;
      }
      if (!Product)
        return;
      for (auto T : Ctx.operands(X)) {
        auto A = scaledAtom(Ctx, T) ? Ctx.operand(T, 1) : T;
        if (llvm::is_contained(Ctx.operands(Product), A)) {
          Sum.Input = V;
          return;
        }
      }
    }
    bool find(const SymContext &Ctx, llvm::ArrayRef<SymRef> Factors,
              SymRef Gate) {
      if (Ctx.numOperands(Gate) != 2)
        return false;
      for (auto T : Factors)
        field(Ctx, T);
      for (auto X : Ctx.operands(Gate)) {
        if (Ctx.op(X) == SymOp::Not)
          X = Ctx.operand(X, 0);
        if (Ctx.op(X) == SymOp::Add && Ctx.numOperands(X) == 2) {
          for (auto T : Ctx.operands(X)) {
            if (Ctx.numOperands(T) > Max)
              return false;
            field(Ctx, T);
          }
        } else
          field(Ctx, X);
      }
      return Slice.Input && Sum.Input;
    }
    bool fold(SymContext &Ctx, WorkBudget &Budget, size_t Bytes) {
      // Two extensions, two sums, two complements, a gate and its sign.
      constexpr size_t Rebuilds = 8;
      if (Bytes < sizeof(GateFields) + sizeof(List) ||
          !Budget.canConsume(Rebuilds))
        return false;
      GateFields Pass{Ctx, Budget, 0, Ctx.width(Sum.Input), Rebuilds};
      auto X = Ctx.operand(Slice.Input, 0), Y = Ctx.operand(Sum.Input, 0);
      auto A = Pass.projectScale(X, /*Paired=*/true);
      if (A == X)
        return false;
      auto B = Pass.simplify(Y);
      if (B == Y)
        return false;
      Budget.consume(Rebuilds);
      Slice.Output = Ctx.rebuild(Slice.Input, {A});
      Sum.Output = Ctx.rebuild(Sum.Input, {B});
      return readingCost(Ctx, Slice.Output) < readingCost(Ctx, Slice.Input) &&
             readingCost(Ctx, Sum.Output) < readingCost(Ctx, Sum.Input);
    }
    SymRef replace(SymRef T) const {
      return T == Slice.Input ? Slice.Output : T == Sum.Input ? Sum.Output : T;
    }
    SymRef axis(SymContext &Ctx, SymRef V) const {
      bool Inv = Ctx.op(V) == SymOp::Not;
      auto A = Inv ? Ctx.operand(V, 0) : V;
      auto Out = replace(A);
      if (Ctx.op(A) == SymOp::Add && Ctx.numOperands(A) == 2) {
        auto X = Ctx.operand(A, 0), Y = Ctx.operand(A, 1);
        if (replace(X) != X || replace(Y) != Y)
          Out = Ctx.mkAdd(replace(X), replace(Y));
      }
      return Out == A ? V : Inv ? Ctx.mkNot(Out) : Out;
    }
  };

  static SymRef finish(SymContext &Ctx, SymRef V, WorkBudget &Budget,
                       size_t Bytes, bool &Shifted) {
    const auto Cost = readingCost(Ctx, V);
    if (Cost > 2 * limits::kStructuralFactorMaxEdges ||
        Cost > Budget.available() / kFactorPasses)
      return V;
    const auto Depth = std::min(2 * Cost, limits::kMaxBooleanBoundaryNodes);
    const auto Storage = sizeof(GateFields) + Depth * sizeof(List);
    if (Storage > Bytes || Cost > (Bytes - Storage) / (2 * sizeof(SymRef)))
      return V;
    GateFields Pass{Ctx, Budget, 2 * Cost, Ctx.width(V)};
    auto R = Pass.visit(V, Depth);
    Shifted = Pass.Shifted;
    return readingCost(Ctx, R) < Cost ? R : V;
  }
};

// Remove exactly the common multiset from two equal-degree, sorted
// products. Repeated factors are separate occurrences, not a support set.
// This also recognizes a flattened XOR differing in a single literal.
std::pair<SymRef, SymRef> gateRemainders(llvm::ArrayRef<SymRef> A,
                                         llvm::ArrayRef<SymRef> B) {
  if (A.size() != B.size())
    return {};
  while (!A.empty() && A.front() == B.front()) {
    A = A.drop_front();
    B = B.drop_front();
  }
  while (!A.empty() && A.back() == B.back()) {
    A = A.drop_back();
    B = B.drop_back();
  }
  if (!A.empty()) {
    if (A.drop_front() == B.drop_back())
      return {A.front(), B.back()};
    if (B.drop_front() == A.drop_back())
      return {A.back(), B.front()};
  }
  return {};
}

// A pair of complementary cover terms can also survive as a
// free-standing addend. In (A|B) ^ (A&B), both shared bits vanish.
SymRef shortenGateTail(SymContext &Ctx, SymRef V, WorkBudget &Budget,
                       size_t Bytes) {
  if (!V || Ctx.numOperands(V) != 2)
    return V;
  if (Ctx.op(V) == SymOp::Mul)
    return foldUnitTail(Ctx, V, Budget, Bytes);
  if (Ctx.op(V) != SymOp::Xor)
    return V;
  auto A = Ctx.operand(V, 0), B = Ctx.operand(V, 1);
  if (Ctx.op(A) == SymOp::Or)
    std::swap(A, B);
  if (Ctx.op(A) != SymOp::And || Ctx.op(B) != SymOp::Or ||
      Ctx.numOperands(A) != 2 || !Ctx.operands(A).equals(Ctx.operands(B)))
    return V;
  auto X = Ctx.operand(A, 0), Y = Ctx.operand(A, 1);
  if (Ctx.numOperands(X) > limits::kMaxSliceProductFactors ||
      Ctx.numOperands(Y) > limits::kMaxSliceProductFactors)
    return V;
  const size_t Work = 8 + Ctx.numOperands(X) + Ctx.numOperands(Y);
  if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work))
    return V;
  Budget.consume(Work);
  auto R = Ctx.mkXor(X, Y);
  // XOR cancellation can expose an arbitrary sum. Adding it to
  // the retained products would flatten an unbudgeted operand list.
  return Ctx.op(R) == SymOp::Add || Ctx.op(R) == SymOp::Mul ? V : R;
}

// The two residual products may still carry the same column in
// different spellings. Move one occurrence through the sum, keeping
// their unrelated factors distinct. Do not guess among several gates.
using GateFactors =
    llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors + 1>;
void shareGateColumn(SymContext &Ctx, GateFactors &Common, GateFactors &X,
                     GateFactors &Y, WorkBudget &Budget) {
  if (X.size() < 2 || Y.size() < 2)
    return;
  if (Ctx.isConst(X.front()) && X.front() == Y.front()) {
    Common.push_back(X.front());
    X.erase(X.begin());
    Y.erase(Y.begin());
  }
  if (X.size() < 2 || Y.size() < 2)
    return;
  WeightedColumns Gates{Ctx};
  auto Find = [&](const GateFactors &Terms) {
    SymRef Column;
    for (auto T : Terms) {
      auto G = Gates.body(T);
      if (!isBitwise(Ctx.op(G)) || Ctx.numOperands(G) < 2 ||
          Ctx.numOperands(G) > limits::kMaxSliceProductFactors ||
          Ctx.isConst(Ctx.operand(G, 0)))
        continue;
      if (Column)
        return SymRef{};
      Column = T;
    }
    return Column;
  };
  auto U = Find(X), V = Find(Y);
  if (!U || !V)
    return;
  const auto Edges =
      Ctx.numOperands(Gates.body(U)) + Ctx.numOperands(Gates.body(V));
  if (!Budget.canConsume(6 * Edges))
    return;
  auto Form = Gates.classify(U, V, true);
  Budget.consume(2 * Edges + Gates.Extra);
  if (Form != WeightedColumns::Join::Cancel)
    return;
  Common.push_back(readingCost(Ctx, U) <= readingCost(Ctx, V) ? U : V);
  X.erase(llvm::find(X, U));
  Y.erase(llvm::find(Y, V));
}

// Merge the two ordered factor lists. Each occurrence can be
// removed once; the original scales stay with their own residuals.
SymRef factorGateRows(SymContext &Ctx, SymRef A, SymRef B, WorkBudget &Budget,
                      size_t Bytes) {
  using List = GateFactors;
  const size_t Edges = 2 * (Ctx.numOperands(A) + Ctx.numOperands(B));
  const auto Storage = 3 * sizeof(List) + Edges * sizeof(SymRef);
  const auto Words = llvm::APInt::getNumWords(Ctx.width(A));
  if (Storage > Bytes || Words > (Bytes - Storage) / (4 * sizeof(uint64_t)) ||
      !Budget.canConsume(Edges))
    return {};
  Budget.consume(Edges);
  List Common, X, Y;
  auto Split = [&](SymRef T, List &Only) {
    auto F = Ctx.operands(T);
    if (Ctx.isConst(F.front())) {
      Only.push_back(F.front());
      F = F.drop_front();
    }
    return F;
  };
  auto L = Split(A, X), R = Split(B, Y);
  while (!L.empty() && !R.empty()) {
    if (L.front() == R.front()) {
      Common.push_back(L.front());
      L = L.drop_front();
      R = R.drop_front();
    } else if (L.front() < R.front()) {
      X.push_back(L.front());
      L = L.drop_front();
    } else {
      Y.push_back(R.front());
      R = R.drop_front();
    }
  }
  X.append(L.begin(), L.end());
  Y.append(R.begin(), R.end());
  if (Common.empty() || X.empty() || Y.empty())
    return {};
  shareGateColumn(Ctx, Common, X, Y, Budget);
  auto Product = [&](const List &F) {
    return F.size() == 1 ? F.front() : Ctx.mkMul(F);
  };
  auto U = Product(X), V = Product(Y);
  // Keep each residual as one addend. Expanding a hidden sum
  // could expose an arbitrarily large product after cancellation.
  if (Ctx.op(U) == SymOp::Add || Ctx.op(V) == SymOp::Add)
    return {};
  auto Sum = Ctx.mkAdd(U, V);
  if (Ctx.op(Sum) == SymOp::Mul &&
      Ctx.numOperands(Sum) > limits::kMaxSliceProductFactors)
    return {};
  Common.push_back(Sum);
  return Ctx.mkMul(Common);
}

// The gates may have different cofactors, or a perturbed weight
// may remove one row entirely. Keep the independently shortened
// tail without reopening both products. With two products, also
// extract their exact multiset intersection. No division or
// cancellation through unknown factors is involved.
SymRef retainGateRows(SymContext &Ctx, SymRef Root, SymRef A, SymRef B,
                      SymRef Tail, WorkBudget &Budget, size_t Bytes,
                      ProductFold &Status) {
  if (!A || !Tail || Budget.unlimited())
    return {};
  const size_t Words = llvm::APInt::getNumWords(Ctx.width(Root));
  const size_t Work = 4 + gateRowWork(Words);
  if (Bytes < 4 * Words * sizeof(uint64_t) || !Budget.canConsume(Work))
    return {};
  auto Short =
      shortenGateTail(Ctx, Tail, Budget, Bytes - 4 * Words * sizeof(uint64_t));
  if (Tail == Short || !Budget.canConsume(Work))
    return {};
  Budget.consume(Work);
  auto Out = B ? Ctx.mkAdd({A, B, Short}) : Ctx.mkAdd(A, Short);
  if (B)
    if (auto Factored = factorGateRows(Ctx, A, B, Budget, Bytes)) {
      auto Candidate = Ctx.mkAdd(Short, Factored);
      if (readingCost(Ctx, Candidate) < readingCost(Ctx, Out))
        Out = Candidate;
    }
  const auto Cost = readingCost(Ctx, Root);
  if (readingCost(Ctx, Out) >= Cost)
    return {};
  Status = ProductFold::Local;
  return Out;
}

// The largest intermediate on a two-scale carry row is a sum,
// difference or doubled coefficient, possibly negated. Leave two
// sign bits free. Check every high limb, including a partial last one.
bool compactGateScale(const SymContext &Ctx, SymRef K) {
  auto A = Ctx.constWords(K);
  auto Fill = (A.front() >> 63) ? UINT64_MAX : uint64_t{0};
  auto Top = llvm::maskTrailingOnes<uint64_t>((Ctx.width(K) - 1) % 64 + 1);
  return A.back() == (Fill & Top) &&
         llvm::all_of(A.drop_front().drop_back(),
                      [=](uint64_t X) { return X == Fill; });
}

// Two high-degree products can differ by just one bitwise column.
// In P*(K*L + H*R), P need not be odd or independent of either gate.
// Never divide by it. Keep every occurrence and any third term intact.
SymRef joinGateRows(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                    size_t Bytes, ProductFold &Status) {
  constexpr size_t Max = limits::kMaxSliceProductFactors;
  using List = llvm::SmallVector<SymRef, Max>;
  using Join = WeightedColumns::Join;
  const auto W = Ctx.width(Root);
  if (W == 1 || Ctx.op(Root) != SymOp::Add || Ctx.numOperands(Root) > 3)
    return {};
  SymRef A, B, Tail;
  for (auto T : Ctx.operands(Root)) {
    if (Ctx.op(T) == SymOp::Mul) {
      const auto Degree = Ctx.numOperands(T) - Ctx.isConst(Ctx.operand(T, 0));
      if (Degree > Max || Degree == limits::kMaxCofactorSearchDegree)
        return {};
      if (Degree >= limits::kMinProductCofactorDegree) {
        if (B)
          return {};
        if (!A)
          A = T;
        else
          B = T;
        continue;
      }
    }
    if (Tail)
      return {};
    Tail = T;
  }
  size_t Held = 0;
  auto Retain = [&]() {
    return retainGateRows(Ctx, Root, A, B, Tail, Budget, Bytes - Held, Status);
  };
  if (!B)
    return Retain();
  auto Factors = [&](SymRef T, SymRef &Scale) {
    auto F = Ctx.operands(T);
    if (Ctx.isConst(F.front())) {
      Scale = F.front();
      return F.drop_front();
    }
    return F;
  };
  SymRef K, H;
  const auto P = Factors(A, K), Q = Factors(B, H);
  auto [L, R] = gateRemainders(P, Q);
  if (!L)
    return Retain();
  WeightedColumns Gates{Ctx};
  auto U = Gates.body(L), V = Gates.body(R);
  if (!isBitwise(Ctx.op(U)) || !isBitwise(Ctx.op(V)) ||
      Ctx.numOperands(U) > Max || Ctx.numOperands(V) > Max)
    return Retain();

  // A binary spelling can also supply the axes of a flattened gate.
  // If both XORs have flattened, work on the complete remaining lists.
  Join Form = isDirectComplement(Ctx, L, R) ? Join::Opposite
                                            : Gates.classify(L, R, true);
  if (Form != Join::Cancel && Form != Join::Opposite &&
      Ctx.op(U) == SymOp::Xor && Ctx.op(V) == SymOp::Xor) {
    auto [X, Y] = gateRemainders(Ctx.operands(U), Ctx.operands(V));
    if (X && isDirectComplement(Ctx, X, Y))
      Form = (L == U) == (R == V) ? Join::Opposite : Join::Cancel;
  }

  const auto Removed = L;
  const bool Same = Form == Join::Cancel, Inverse = Form == Join::Opposite;
  bool Carry = false, Negated = false;
  if (Same || Inverse) {
    if (readingCost(Ctx, R) < readingCost(Ctx, L)) {
      std::swap(K, H);
      std::swap(L, R);
    }
  } else {
    if (Ctx.op(L) == SymOp::And) {
      std::swap(K, H);
      std::swap(L, R);
    }
    if (Ctx.op(R) != SymOp::And || Ctx.numOperands(R) != 2 ||
        (Ctx.op(L) != SymOp::Xor && Ctx.op(L) != SymOp::Or))
      return Retain();
    Gates.X = Ctx.operand(R, 0);
    Gates.Y = Ctx.operand(R, 1);
    Carry = Ctx.op(L) == SymOp::Xor;
    const auto Expected =
        Carry ? WeightedColumns::First ^ WeightedColumns::Second
              : WeightedColumns::First | WeightedColumns::Second;
    const auto Column = Gates.column(L);
    Negated = Carry && Column == (Expected ^ WeightedColumns::All);
    if ((!Negated && Column != Expected) || (Carry && !H))
      return Retain();
  }

  GateFields::Pair Fields;
  const bool Coupled = !Budget.unlimited() && !Inverse &&
                       Fields.find(Ctx, P, Same ? Gates.body(L) : R);

  // Price the ordered scans and gate edges before reading the scales.
  // A missing literal is one. Every decision below is made on complete
  // words: in particular 2*K == H need not imply K == unsigned(H)/2.
  const size_t Words = llvm::APInt::getNumWords(W);
  const size_t Edges =
      12 + 4 * P.size() + Ctx.numOperands(U) + Ctx.numOperands(V) + Gates.Extra;
  size_t Slots = 2 * sizeof(List) + Edges * sizeof(SymRef);
  if (Slots > Bytes || Words > (Bytes - Slots) / (8 * sizeof(uint64_t)))
    return {};
  const size_t Blocks = llvm::divideCeil(Words, limits::kWideMaskBlockLimbs);
  bool Compact = false;
  auto Fits = [&](SymRef V) {
    return llvm::APInt(64, Ctx.constWords(V).front()).isSignedIntN(62);
  };
  if (Coupled && !Same && K && H && W > 64 && Fits(K) && Fits(H) &&
      Budget.canConsume(Edges + 3 * Blocks)) {
    // Read each coefficient once, rather than creating several wide
    // temporaries. A failed sign check still pays for both reads.
    Budget.consume(2 * Blocks);
    Compact = compactGateScale(Ctx, K) && compactGateScale(Ctx, H);
  }
  const size_t Work = Edges + (Compact ? Blocks
                                       : (Inverse || (!Same && K) ? 3 : 2) *
                                             gateRowWork(Words));
  if (!Budget.canConsume(Work))
    return {};
  Budget.consume(Work);
  Held = Slots + 3 * Words * sizeof(uint64_t);
  auto Scale = [&](SymRef C) {
    if (Compact)
      return llvm::APInt(64, Ctx.constWords(C).front());
    return C ? Ctx.constValue(C) : llvm::APInt(W, 1);
  };
  auto Literal = [&](const llvm::APInt &X) {
    return Compact ? Ctx.mkConst(X.sext(W)) : Ctx.mkConst(X);
  };
  auto Delta = Scale(K), Other = Scale(H);
  enum class Basis { Empty, Bias, Sum, Parity, Borrow, Union, Neither };
  Basis How = Basis::Empty;
  bool Scaled = false, Subtract = false;
  if (Same || Inverse) {
    // K*L + H*~L = (K-H)*L - H.
    if (Inverse) {
      Other.negate();
      How = Basis::Bias;
    }
    Delta += Other;
  } else if (Carry) {
    auto Twice = Delta + Delta;
    if (Negated)
      Twice.negate();
    if (Other == Twice) {
      How = Negated ? Basis::Borrow : Basis::Sum;
      Scaled = true;
    } else if (!Negated && Other == 2) {
      How = Basis::Sum;
      --Delta;
    } else {
      // XOR = OR - AND. Its complement is the disjoint sum of
      // the all-clear and all-set columns. Retain a unit residual.
      if (!K)
        return Retain();
      if (Negated)
        Other += Delta;
      else
        Other -= Delta;
      if (!Other.isOne() && !Other.isAllOnes())
        return Retain();
      How = Negated ? Basis::Neither : Basis::Union;
    }
  } else {
    // OR + AND = X+Y; OR - AND = XOR. Either use a shared
    // coefficient or keep the full excess on the original gate.
    if (Other == Delta || Other == -Delta) {
      How = Other == Delta ? Basis::Sum : Basis::Parity;
      Scaled = true;
    } else if (Other.isOne() || Other.isAllOnes()) {
      How = Other.isOne() ? Basis::Sum : Basis::Parity;
      --Delta;
    } else
      return Retain();
  }
  List Sum;
  if (!Same && !Inverse) {
    size_t Extra;
    if (How == Basis::Sum || How == Basis::Borrow) {
      if (!collectUnscaledSum(Ctx, Gates.X, Gates.Y, Sum))
        return Retain();
      Extra = Sum.size() * (Sum.size() + 1);
    } else {
      Extra = 0;
      for (auto X : {Gates.X, Gates.Y}) {
        const auto N = Ctx.numOperands(Gates.body(X));
        if (Ctx.isConst(X) || N > Max)
          return Retain();
        Extra += N;
      }
    }
    if (Extra >
            (Bytes - Slots - 8 * Words * sizeof(uint64_t)) / sizeof(SymRef) ||
        !Budget.canConsume(Extra))
      return {};
    Slots += Extra * sizeof(SymRef);
    Budget.consume(Extra);
  }
  // Own the operand list before any builder can relocate the pool.
  List Common(P);
  Common.erase(llvm::find(Common, Removed));
  // Only a sign-bit coefficient observes parity alone. A known
  // odd factor contributes one even when other factors are unknown.
  // Never remove it from a full-width correction or a bias.
  if (Same && Delta.isSignMask() && Budget.canConsume(3 * Common.size())) {
    Budget.consume(3 * Common.size());
    llvm::erase_if(Common, [&](SymRef V) {
      if (Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt)
        V = Ctx.operand(V, 0);
      return Ctx.op(V) == SymOp::Or && Ctx.isConst(Ctx.operand(V, 0)) &&
             (Ctx.constWords(Ctx.operand(V, 0)).front() & 1);
    });
  }
  bool Projected = false;
  if (Coupled &&
      ((Same && !Delta.isZero()) || Scaled || How == Basis::Union ||
       How == Basis::Neither) &&
      Fields.fold(Ctx, Budget, Bytes - Slots - 8 * Words * sizeof(uint64_t))) {
    for (auto &T : Common)
      T = Fields.replace(T);
    if (Same) {
      auto Gate = Gates.body(L);
      auto X = Ctx.operand(Gate, 0), Y = Ctx.operand(Gate, 1);
      auto First = Fields.axis(Ctx, X), Second = Fields.axis(Ctx, Y);
      auto Changed = Ctx.rebuild(Gate, {First, Second});
      L = Gate == L ? Changed : Ctx.mkNot(Changed);
    } else {
      const auto X = Gates.X, Y = Gates.Y;
      Gates.X = Fields.axis(Ctx, X);
      Gates.Y = Fields.axis(Ctx, Y);
      // A flattened sum exposes individual fields; a complement
      // keeps the rebuilt axis as one summand.
      for (auto &T : Sum)
        T = T == X ? Gates.X : T == Y ? Gates.Y : Fields.replace(T);
      if (How == Basis::Union || How == Basis::Neither)
        R = Ctx.mkAnd(Gates.X, Gates.Y);
    }
    Projected = true;
  }
  const auto OriginalTail = Tail;
  Tail = shortenGateTail(Ctx, Tail, Budget,
                         Bytes - Slots - 4 * Words * sizeof(uint64_t));
  SymRef Base;
  switch (How) {
  case Basis::Empty:
    break;
  case Basis::Bias:
    Base = Literal(Other);
    break;
  case Basis::Sum:
    Base = Ctx.mkAdd(Sum);
    break;
  case Basis::Parity:
    Base = Ctx.mkXor(Gates.X, Gates.Y);
    break;
  case Basis::Borrow: {
    // ~xor(X,Y) - 2*(X&Y) = ~(X+Y). For Y = ~Z this is Z-X.
    auto X = Gates.X, Y = Gates.Y;
    if (Ctx.op(Y) != SymOp::Not)
      std::swap(X, Y);
    if (Ctx.op(Y) == SymOp::Not && Ctx.numOperands(X) <= Max &&
        Ctx.numOperands(Ctx.operand(Y, 0)) <= Max) {
      auto Z = Ctx.operand(Y, 0);
      if (Delta.isAllOnes()) {
        std::swap(X, Z);
        K = {};
      }
      Base = Ctx.mkSub(Z, X);
    } else
      Base = Ctx.mkNot(Ctx.mkAdd(Sum));
    break;
  }
  case Basis::Union:
  case Basis::Neither: {
    // Move a common minus to the parent addition. Otherwise its
    // first negative term can still need a separate unary sign.
    auto Cost = Common.size() + gateRowWork(Words);
    if (Tail && Delta.isNegative() && !Delta.isSignMask() &&
        Other.isAllOnes() && Budget.canConsume(Cost)) {
      Budget.consume(Cost);
      Delta.negate();
      K = Literal(Delta);
      Other.negate();
      Subtract = true;
    }
    auto Gate = How == Basis::Union
                    ? Ctx.mkOr(Gates.X, Gates.Y)
                    : Ctx.mkAnd(Ctx.mkNot(Gates.X), Ctx.mkNot(Gates.Y));
    if ((Ctx.op(Gate) == SymOp::Mul || Ctx.op(Gate) == SymOp::Add) &&
        Ctx.numOperands(Gate) > Max)
      return {};
    auto Full = Ctx.mkMul(K, Gate);
    Base = Other.isOne() ? Ctx.mkAdd(Full, R) : Ctx.mkSub(Full, R);
    Delta.clearAllBits();
    break;
  }
  }
  if (Base && (Ctx.op(Base) == SymOp::Mul || Ctx.op(Base) == SymOp::Add) &&
      Ctx.numOperands(Base) > Max)
    return {};
  if (Scaled) {
    if (K)
      Base = Ctx.mkMul(K, Base);
  } else if (!Delta.isZero()) {
    auto Extra = Delta.isOne() ? L : Ctx.mkMul(Literal(Delta), L);
    Base = Base ? Ctx.mkAdd(Base, Extra) : Extra;
  }
  SymRef Out;
  if (Base) {
    Common.push_back(Base);
    Out = Common.size() == 1 ? Base : Ctx.mkMul(Common);
    if (Tail)
      Out = Subtract ? Ctx.mkSub(Tail, Out) : Ctx.mkAdd(Tail, Out);
  } else
    Out = Tail ? Tail : Ctx.mkZero(W);
  if (readingCost(Ctx, Out) >= readingCost(Ctx, Root))
    return {};
  if (Projected)
    Status = ProductFold::Local;
  else if (!Budget.unlimited()) {
    bool Shifted = false;
    if (Base ||
        (Tail == OriginalTail &&
         Budget.available() / kFactorPasses / Words >= readingCost(Ctx, Out) &&
         GateFields::shiftedFields(Ctx, Out)))
      Out = GateFields::finish(Ctx, Out, Budget,
                               Bytes - Slots - 8 * Words * sizeof(uint64_t),
                               Shifted);
    // An untouched tail still deserves its own search. Do not
    // reopen every occurrence of a factored, shifted field or
    // immediately search a unit offset just folded above.
    if (Shifted || Tail != OriginalTail || !Ctx.numOperands(Out) ||
        Budget.available() / kFactorPasses / Words < readingCost(Ctx, Out))
      Status = ProductFold::Local;
  }
  return Out;
}

// If R is contained in L there is no borrow in L-R. The missing
// column H=L^R can occur as the factor of another product. Match
// both full-width minus signs before removing P from that product:
//     P*L - P*R + (A-P)*H = A*H.
SymRef transferGate(SymContext &Ctx, SymRef Root, SymRef P, SymRef K,
                    SymRef Tail, WeightedColumns &Gates, WorkBudget &Budget,
                    size_t Bytes, ProductFold &Status) {
  auto Ops = Ctx.operands(Tail);
  for (unsigned I = 0; I < 2; ++I) {
    auto Rest = Ops[I], H = Ops[1 - I];
    if (Ctx.op(Rest) != SymOp::Add || Ctx.numOperands(Rest) != 2)
      continue;
    // A full inner walk can find a better spelling for a nested
    // field. If each edge of a native gate could reopen a Boolean
    // boundary and that walk no longer fits, transfer the gate first.
    const auto Words = Ctx.constWords(K).size();
    const bool Crowded =
        Words == 1 && Budget.available() / limits::kMaxBooleanBoundaryNodes <
                          readingCost(Ctx, H);
    if (!Crowded &&
        Budget.available() / kFactorPasses / Words >=
            limits::kStructuralFactorMaxEdges &&
        !directGate(Ctx, H))
      continue;
    auto Column = Gates.column(H);
    if (!Column || *Column != Gates.Missing)
      continue;
    for (unsigned J = 0; J < 2; ++J) {
      auto Negative = Ctx.operand(Rest, J), A = Ctx.operand(Rest, 1 - J);
      if (!scaledAtom(Ctx, Negative) || Ctx.operand(Negative, 1) != P ||
          Ctx.operand(Negative, 0) != K || Ctx.isConst(A) ||
          Ctx.op(A) == SymOp::Mul)
        continue;
      size_t Work = 36 + Gates.Extra;
      if (Work > Bytes / sizeof(SymRef) || !Budget.canConsume(Work + Words))
        return Root;
      Budget.consume(Work + Words);
      if (!Ctx.isConstOnes(K))
        return Root;
      auto Out = Ctx.mkMul(H, A);
      auto Cost = readingCost(Ctx, Out);
      if (Cost >= readingCost(Ctx, Root))
        return Root;
      // A compound multiplier can reopen the structural search at
      // each child. Keep the local product when that no longer fits.
      const auto Reach = Budget.available() / kFactorPasses / Words;
      if (!Budget.unlimited() &&
          (Crowded ? Reach / readingCost(Ctx, A) : Reach) <
              limits::kStructuralFactorMaxEdges)
        Status = ProductFold::Local;
      return Out;
    }
  }
  return {};
}

// Equality of the weighted columns is an integer identity at every
// bit, so multiplying by the same word preserves carries as well.
SymRef joinWeightedGates(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                         size_t Bytes, ProductFold &Status, bool Local) {
  const auto Terms = Ctx.operands(Root);
  const auto W = Ctx.width(Root);
  // After cancelling two products only a binary sum may remain.
  if (Terms.size() > 4 || W < 2)
    return Root;
  // Count merged lists even when an earlier pair did not match.
  WeightedColumns Gates{Ctx};
  LiveColumns Fallback;
  using Join = WeightedColumns::Join;
  llvm::SmallVector<SymRef, 4> Plain, Weighted;
  for (auto T : Terms) {
    if (Ctx.op(T) != SymOp::Mul)
      continue;
    if (Ctx.numOperands(T) == 3 && Ctx.isConst(Ctx.operand(T, 0)))
      Weighted.push_back(T);
    if (Ctx.numOperands(T) == 2 && !Ctx.isConst(Ctx.operand(T, 0)))
      Plain.push_back(T);
  }
  for (auto Scaled : Weighted) {
    const auto Scale = Ctx.operand(Scaled, 0);
    const auto Words = Ctx.constWords(Scale);
    const auto Weight = Words.front();
    const bool Subtract =
        Weight == llvm::maskTrailingOnes<uint64_t>(std::min(64u, W));
    for (auto Product : Plain) {
      for (unsigned I = 0; I < 2; ++I) {
        const auto Common = Ctx.operand(Product, I);
        const auto J = Ctx.operand(Scaled, 1) == Common ? 2u : 1u;
        if (Ctx.operand(Scaled, 3 - J) != Common)
          continue;
        const auto L = Ctx.operand(Product, 1 - I), R = Ctx.operand(Scaled, J);
        auto Form = Gates.classify(L, R, Subtract);
        if (Form == Join::None ||
            (!Subtract && Terms.size() != 2 && Form != Join::Opposite))
          continue;
        if (Form == Join::Transfer) {
          if (Plain.size() == 2 && Terms.size() == 3) {
            auto Tail = Plain[Plain[0] == Product ? 1 : 0];
            if (auto D = transferGate(Ctx, Root, Common, Scale, Tail, Gates,
                                      Budget, Bytes, Status))
              return D;
          }
          continue;
        }
        if (Form != Join::Carry && Form != Join::Cancel) {
          if (Fallback.Form == Join::None)
            Fallback = {Form, Product, Scaled, Common, L, R, Gates.Union};
          continue;
        }
        // Keep a cancellation local. If two products survive,
        // adding them can copy the factors under their coefficients.
        llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Keep;
        // Two checks per term, and two alignments per cross-list
        // pair. With at most four terms there are no more such pairs
        // than terms. Include both gates, complements and the join.
        size_t Work = 24 + 4 * Terms.size() + Gates.Extra;
        if (Subtract) {
          for (auto V : Terms)
            if (V != Product && V != Scaled)
              Keep.push_back(V);
          if (Keep.size() == 2)
            for (auto V : Keep) {
              if (Ctx.op(V) != SymOp::Mul ||
                  Ctx.numOperands(V) > limits::kMaxSliceProductFactors)
                return Root;
              Work += Ctx.numOperands(V);
            }
        } else {
          if (!collectUnscaledSum(Ctx, Gates.X, Gates.Y, Keep))
            return Root;
          Work += Keep.size() * (Keep.size() + 1);
        }
        // A mismatch in the low limb already proves that a
        // correction is needed. Otherwise reserve one comparison
        // per reduced pair, and one for the last limb, before reading.
        const size_t High = Words.size() - 1;
        bool Residual = !Subtract && Weight != 2;
        // When k=3 the correction is a bare gate. Prove the
        // remaining limbs zero before reusing that gate directly.
        const bool Bare = Weight == 3 && !Subtract && High &&
                          Keep.size() < limits::kMaxSliceProductFactors &&
                          !llvm::is_contained(Keep, R) &&
                          !Budget.canConsume(Work + 4 * Words.size());
        if (High && (!Residual || Bare)) {
          const size_t Tests = 1 + High / 2;
          if (!Budget.canConsume(Work + Tests) || Work > Bytes / sizeof(SymRef))
            return Root;
          Residual = !uniformHigh(
              High, W, Subtract, [&](size_t N) { return Words[N]; }, Budget);
          if (Bare && !Residual)
            Keep.push_back(R);
        }
        auto Storage = Work;
        if (High || Residual) {
          if (Residual && Subtract) {
            // Keep at most one other term. Account for any product
            // suffix that sum collection can open.
            if (Keep.size() > 1)
              return Root;
            if (!Keep.empty() && Ctx.op(Keep.front()) == SymOp::Mul) {
              const auto N = Ctx.numOperands(Keep.front());
              if (N > limits::kMaxSliceProductFactors)
                return Root;
              Work += N;
            }
          }
          if (Residual && !Subtract &&
              Keep.size() == limits::kMaxSliceProductFactors)
            return Root;
          // Reserve full-width temporary storage separately from
          // work. A cancellation residue is one coefficient-row sum;
          // rebuilding a carry can also merge flattened summands.
          const size_t Wide = 4 * Words.size();
          const auto Price = Subtract ? gateRowWork(Words.size()) : Wide;
          if (Residual && (!Budget.canConsume(Work + Price) ||
                           Work + Wide > Bytes / sizeof(SymRef))) {
            // Retain K in two binary products and at most two sums.
            Work += 8;
            if (!Budget.canConsume(Work) || Work > Bytes / sizeof(SymRef))
              return Root;
            Budget.consume(Work);
            auto Tail = Subtract && !Keep.empty() ? Keep.front() : SymRef{};
            auto Kept = retainGateWeight(Ctx, Common, Scale, L, R, Tail);
            if (!Kept || readingCost(Ctx, Kept) >= readingCost(Ctx, Root))
              return Root;
            Status = ProductFold::Local;
            return Kept;
          }
          // A live correction or a second join can need a pair of
          // word temporaries. Price the coefficient and its rebuild.
          const bool PlainPair = Keep.size() == 2 && Keep[0] != Keep[1] &&
                                 llvm::all_of(Keep, [&](SymRef V) {
                                   return Ctx.op(V) == SymOp::Mul &&
                                          Ctx.numOperands(V) == 2 &&
                                          !Ctx.isConst(Ctx.operand(V, 0));
                                 });
          Storage = Work;
          if (Residual || (Subtract && Keep.size() != 1 && !PlainPair)) {
            Storage += Wide;
            Work += Residual ? Price : Wide;
          }
        }
        if (!Budget.canConsume(Work) || Storage > Bytes / sizeof(SymRef))
          return Root;
        Budget.consume(Work);
        SymRef Out;
        if (Residual) {
          // For equal gates retain (k+1)*L. For a carry retain
          // (k-2)*R inside the sum. Both remainders are exact,
          // including at a partial high limb.
          if (Subtract) {
            auto K = Ctx.constValue(Scale);
            ++K;
            Out = Ctx.mkMul(Ctx.mkConst(K), Product);
            if (!Keep.empty())
              Out = Ctx.mkAdd(Keep[0], Out);
          } else {
            auto K = Ctx.constValue(Scale);
            K -= 2;
            Keep.push_back(Ctx.mkMul(Ctx.mkConst(K), R));
            Out = Ctx.mkMul(Common, Ctx.mkAdd(Keep));
          }
        } else if (!Subtract)
          Out = Ctx.mkMul(Common, Ctx.mkAdd(Keep));
        else if (Keep.empty())
          Out = Ctx.mkConst(W, 0);
        else
          Out = Keep.size() == 1
                    ? Keep[0]
                    : addSurvivors(Ctx, Keep[0], Keep[1], Budget,
                                   Bytes - Storage * sizeof(SymRef));
        const auto Cost = readingCost(Ctx, Out);
        if (Cost >= readingCost(Ctx, Root))
          return Root;
        if (Budget.unlimited())
          return Out;
        const auto Reach = Budget.available() / kFactorPasses;
        const auto Rows = Reach / (High + 1);
        // An original survivor still needs a nested search unless
        // it only mixes products and shifts of direct scalar fields.
        if (Subtract && !Residual && !Keep.empty() &&
            Rows < limits::kStructuralFactorMaxEdges &&
            directFieldMix(Ctx, Out)) {
          Status = ProductFold::Local;
          return Out;
        }
        // A gate hiding another product must be indexed at full
        // width for each surviving term. Simple words can still
        // benefit from the single pass, including polarity changes.
        const size_t Fanout = Residual && Subtract ? 2 : Keep.size();
        const bool Reopen =
            Rows >= limits::kStructuralFactorMaxEdges || !Fanout ||
            Rows / Fanout >= Cost || !isBitwise(Ctx.op(Common)) ||
            Ctx.numOperands(Common) > limits::kMaxSliceProductFactors ||
            llvm::none_of(Ctx.operands(Common), [&](SymRef V) {
              return Ctx.op(V) == SymOp::Mul && !Ctx.isConst(Ctx.operand(V, 0));
            });
        if (Residual && Subtract && !Keep.empty() &&
            (!Reopen || (High && !Rows))) {
          Status = ProductFold::Local;
          return Out;
        }
        if (Keep.size() > 1 && Ctx.op(Out) == SymOp::Mul) {
          for (auto F : Ctx.operands(Out))
            if (isLogicalSelfShift(Ctx, F)) {
              // The join itself may not have needed a wide literal.
              // Keep the exact product if the zero does not fit.
              if (High) {
                const auto Scratch = Bytes - Storage * sizeof(SymRef);
                if (High + 1 > Scratch / sizeof(uint64_t) ||
                    !Budget.canConsume(High + 1)) {
                  Status = ProductFold::Local;
                  return Out;
                }
                Budget.consume(High + 1);
              }
              return Ctx.mkZero(W);
            }
          if (Local || Reach < Cost || !Reopen) {
            Status = ProductFold::Local;
            return product::finishProduct(Ctx, Out, Budget,
                                          Bytes - Storage * sizeof(SymRef));
          }
        }
        if (auto Short = readShiftedProduct(Ctx, Out, Budget,
                                            Bytes - Storage * sizeof(SymRef))) {
          Status = ProductFold::Local;
          return Short;
        }
        return Out;
      }
    }
  }
  if (Fallback.Form == Join::None && Weighted.size() == 2 &&
      Terms.size() == 2 + Plain.size() && Plain.size() <= 1)
    return combineGateScales(Ctx, Root, Weighted[0], Weighted[1],
                             Plain.empty() ? SymRef{} : Plain[0], Gates, Budget,
                             Bytes, Status);
  // Look for equal columns with one or two implicit units after
  // the directional joins. A third term is a spectator, never
  // absorbed into the coefficient.
  if (Fallback.Form == Join::None && W <= 64 && Terms.size() <= 3 &&
      Weighted.size() <= 1 && Plain.size() + Weighted.size() == Terms.size()) {
    Plain.append(Weighted.begin(), Weighted.end());
    for (size_t I = 0; I < Plain.size(); ++I)
      for (size_t J = I + 1; J < Plain.size(); ++J) {
        auto Tail = Plain.size() == 3 ? Plain[3 - I - J] : SymRef{};
        auto V = combineGateScales(Ctx, Root, Plain[I], Plain[J], Tail, Gates,
                                   Budget, Bytes, Status);
        if (V != Root)
          return V;
      }
  }
  return Fallback.fold(Ctx, Root, Budget, Bytes, Status, Local, Gates.Extra);
}

bool isSliceFactor(const SymContext &Ctx, SymRef V) {
  const auto Op = Ctx.op(V);
  if (Op == SymOp::LShr || Op == SymOp::AShr)
    return Ctx.isConst(Ctx.operand(V, 1));
  return (Op == SymOp::And && Ctx.isConst(Ctx.operand(V, 0))) ||
         Op == SymOp::ZExt || Op == SymOp::SExt || Op == SymOp::Extract;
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
         llvm::any_of(Ops, [&](SymRef V) { return isSliceFactor(Ctx, V); });
}

// An equal weight can group several cells before multiplication by a
// common cofactor. Distribute only a single sum of unscaled products;
// never cross an extension, a truncation or a second sum.
SymRef sharedColumn(const SymContext &Ctx, SymRef Term) {
  if (Ctx.op(Term) != SymOp::Mul || Ctx.numOperands(Term) < 3 ||
      Ctx.numOperands(Term) > limits::kMaxSliceProductFactors ||
      !Ctx.isConst(Ctx.operand(Term, 0)))
    return {};
  SymRef Group;
  for (auto F : Ctx.operands(Term).drop_front()) {
    if (Ctx.op(F) != SymOp::Add)
      continue;
    if (Group || Ctx.numOperands(F) > limits::kMaxPolynomialCofactorTerms)
      return {};
    Group = F;
  }
  if (!Group)
    return {};
  for (auto V : Ctx.operands(Group))
    if (Ctx.op(V) != SymOp::Mul || Ctx.isConst(Ctx.operand(V, 0)) ||
        Ctx.numOperands(V) + Ctx.numOperands(Term) - 2 >
            limits::kMaxSliceProductFactors ||
        !mayHaveSlices(Ctx, V))
      return {};
  return Group;
}

bool directProduct(const SymContext &Ctx, SymRef R, bool Digits = false,
                   bool Projected = false) {
  auto Simple = [&](SymRef V) { return Ctx.isConst(V) || Ctx.isVar(V); };
  auto Word = [&](SymRef V) {
    if (Ctx.op(V) == SymOp::ZExt || Ctx.op(V) == SymOp::SExt) {
      auto Low = Ctx.operand(V, 0);
      if (Projected && isBitwise(Ctx.op(Low))) {
        std::array<unsigned, 2> Starts;
        if (projectedVariables(Ctx, Low, Ctx.width(V), &Starts)[0])
          return true;
      }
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
      return Product(Low) || ((Projected || Digits) && Digit(Low)) ||
             (Digits && Ctx.op(Low) == SymOp::Add &&
              Ctx.numOperands(Low) <= limits::kMaxPolynomialCofactorTerms &&
              llvm::all_of(Ctx.operands(Low), Product));
    }
    if (Projected) {
      auto Scaled = [&](SymRef F) {
        return scaledAtom(Ctx, F) && Ctx.isVar(Ctx.operand(F, 1));
      };
      if (Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
          Ctx.isConst(Ctx.operand(V, 0)) && Scaled(Ctx.operand(V, 1)))
        return true;
      const auto Shift = [&](SymRef F) {
        return (Ctx.op(F) == SymOp::LShr || Ctx.op(F) == SymOp::AShr) &&
               (Ctx.isVar(Ctx.operand(F, 0)) ||
                ((Ctx.op(V) == SymOp::Or || Ctx.op(V) == SymOp::Xor) &&
                 Scaled(Ctx.operand(F, 0)))) &&
               Ctx.isConst(Ctx.operand(F, 1));
      };
      if (Ctx.op(V) == SymOp::LShr || Ctx.op(V) == SymOp::AShr) {
        auto Source = Ctx.operand(V, 0);
        return Ctx.isConst(Ctx.operand(V, 1)) &&
               (Ctx.isVar(Source) || Scaled(Source) ||
                (isBitwise(Ctx.op(Source)) && simpleWord(Ctx, Source)));
      }
      if (isBitwise(Ctx.op(V)) && Ctx.numOperands(V) == 2)
        return llvm::all_of(Ctx.operands(V), [&](SymRef F) {
          return Simple(F) || Shift(F) ||
                 (isBitwise(Ctx.op(F)) && simpleWord(Ctx, F));
        });
    }
    return Simple(V) || simpleWord(Ctx, V);
  };
  return Ctx.op(R) == SymOp::Mul
             ? Ctx.numOperands(R) <= 1 + limits::kMaxSliceProductFactors &&
                   llvm::all_of(Ctx.operands(R), Word)
             : Word(R);
}

// Project a native masked multiple at its actual precision. In
// ((C*X) >> p) & M, a right shift within C's trailing zeros is exact
// below the sign fill. Move the other low zeros to the outer product.
// A low literal can be removed only if it cannot carry and M erases it.
SymRef projectMultiple(SymContext &Ctx, SymRef V, unsigned Live, uint64_t Mask,
                       WorkBudget &Budget, unsigned &Lift) {
  const unsigned Width = Ctx.width(V);
  Mask &= llvm::maskTrailingOnes<uint64_t>(Live);
  unsigned P = 0;
  uint64_t Extra = 0;
  auto Op = Ctx.op(V);
  if ((Op == SymOp::LShr || Op == SymOp::AShr) &&
      Ctx.isConst(Ctx.operand(V, 1))) {
    auto Amount = Ctx.constWords(Ctx.operand(V, 1)).front();
    if (Amount >= Width || std::bit_width(Mask) > Width - Amount)
      return {};
    P = unsigned(Amount);
    V = Ctx.operand(V, 0);
  } else if ((Op == SymOp::Add || Op == SymOp::Or || Op == SymOp::Xor) &&
             Ctx.numOperands(V) == 2 && Ctx.isConst(Ctx.operand(V, 0))) {
    Extra = Ctx.constWords(Ctx.operand(V, 0)).front();
    V = Ctx.operand(V, 1);
  }
  if (!scaledAtom(Ctx, V))
    return {};
  auto X = Ctx.operand(V, 1);
  if (!Ctx.isVar(X))
    return {};
  auto C = Ctx.constWords(Ctx.operand(V, 0)).front();
  const unsigned Z = std::countr_zero(C);
  if (!P && std::bit_width(Mask) <= Z && Budget.canConsume(1)) {
    Budget.consume(1);
    return Ctx.mkConst(Width, Extra & Mask);
  }
  if (P > Z || std::bit_width(Extra) > Z || (Extra & Mask))
    return {};
  const unsigned Shift = Z - P;
  auto Keep = Mask >> Shift;
  if (!Keep) {
    if (!Budget.canConsume(1))
      return {};
    Budget.consume(1);
    return Ctx.mkZero(Width);
  }
  auto U = (C >> Z) & llvm::maskTrailingOnes<uint64_t>(std::bit_width(Keep));
  if (!P && !Extra && U != 1)
    return {};
  const unsigned Cost = 2 + bool(P) + bool(Extra) + bool(Shift);
  if (!Budget.canConsume(Cost))
    return {};
  Budget.consume(Cost);
  Lift = Shift;
  auto Product = Ctx.mkMul(Ctx.mkConst(Width, U), X);
  if (Keep == llvm::maskTrailingOnes<uint64_t>(Live - Shift))
    return Product;
  return Ctx.mkAnd(Ctx.mkConst(Width, Keep), Product);
}

// A sign-mask product observes exactly one bit. Putting all
// projections in that same domain exposes common coordinates, even
// across sign extensions, different shifts and unequal digit sizes.
SymRef packParity(SymContext &Ctx, SymRef Root, WorkBudget &Budget) {
  const unsigned Width = Ctx.width(Root);
  const size_t N = Ctx.numOperands(Root);
  if (!Budget.canConsume(N * 4))
    return {};
  llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Bits;
  SymRef Other;
  for (size_t I = 1; I < N; ++I) {
    auto F = Ctx.operand(Root, I);
    Budget.consume(1);
    if (Ctx.isVar(F)) {
      Bits.push_back(Ctx.mkExtract(F, 0, 1));
      continue;
    }
    if (Ctx.op(F) == SymOp::Or && Ctx.isConst(Ctx.operand(F, 0)) &&
        (Ctx.constWords(Ctx.operand(F, 0)).front() & 1))
      continue;
    if (!Other && simpleWord(Ctx, F)) {
      Other = F;
      continue;
    }
    if (Ctx.op(F) != SymOp::SExt && Ctx.op(F) != SymOp::ZExt)
      return {};
    auto Low = Ctx.operand(F, 0);
    if (!isBitwise(Ctx.op(Low)))
      return {};
    std::array<unsigned, 2> Starts;
    auto Vars = projectedVariables(Ctx, Low, Width, &Starts);
    if (!Vars[0])
      return {};
    Budget.consume(2);
    for (unsigned J = 0; J < 2; ++J)
      Vars[J] = Ctx.mkExtract(Vars[J], Starts[J], 1);
    Bits.push_back(Ctx.rebuild(Low, Vars));
  }
  // The caller projected at least one binary digit.
  Budget.consume(N + 3);
  auto V = Ctx.mkAnd(Bits);
  if (Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2) {
    auto A = Ctx.operand(V, 0), B = Ctx.operand(V, 1);
    if (Ctx.op(B) == SymOp::Or)
      std::swap(A, B);
    if (Ctx.op(A) == SymOp::Or && Ctx.numOperands(A) == 2 &&
        Ctx.numOperands(B) == 2) {
      // (a|b)&(a^b) = a^b, (a|b)&(a|c) = a|(b&c).
      if (Ctx.op(B) == SymOp::Xor && Ctx.operands(A) == Ctx.operands(B))
        V = B;
      else if (Ctx.op(B) == SymOp::Or) {
        for (unsigned I = 0; I < 2; ++I) {
          auto X = Ctx.operand(A, I);
          unsigned J = Ctx.operand(B, 0) == X ? 0 : 1;
          if (Ctx.operand(B, J) == X) {
            V = Ctx.mkOr(
                X, Ctx.mkAnd(Ctx.operand(A, 1 - I), Ctx.operand(B, 1 - J)));
            break;
          }
        }
      }
    }
  }
  V = Ctx.mkZExt(V, Width);
  return Ctx.mkMul(Ctx.operand(Root, 0), Other ? Ctx.mkAnd(Other, V) : V);
}

// An outer scale makes a low extract and its extension redundant if
// every discarded bit is shifted out. Reuse the original coefficient
// and the other factors directly; no polynomial is needed for one term.
SymRef stripProductExtensions(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                              size_t Bytes, bool &Collapsed) {
  auto Ops = Ctx.operands(Root);
  if (Ops.size() > 1 + limits::kMaxSliceProductFactors ||
      Ops.size() * sizeof(SymRef) > Bytes)
    return Root;
  const auto Width = Ctx.width(Root);
  llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Args;
  bool Binary = false;
  const auto Limb = Ctx.constWords(Ops.front()).front();
  if (Limb & 1)
    return Root;
  unsigned Live = Limb ? Width - std::countr_zero(Limb) : 0;
  // Only scan high limbs if the low limb is zero and an operand
  // can actually benefit from the precision bound.
  auto ReadLive = [&] {
    if (Live)
      return true;
    auto Scale = Ctx.constWords(Ops.front());
    if (!Budget.canConsume(Scale.size()))
      return false;
    Budget.consume(Scale.size());
    Live = Width - SliceSum::Literal{Scale, 0}.trailingZeros();
    return true;
  };
  for (unsigned I = 1; I < Ops.size(); ++I) {
    auto V = Ops[I];
    SymRef Word;
    unsigned Lift = 0;
    // A masked right shift already supplies all low bits consumed by
    // the scale when the first run reaches the full live precision.
    if (Live <= 64 && Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
        Ctx.isConst(Ctx.operand(V, 0))) {
      Word = Ctx.operand(V, 1);
      const bool Shift =
          (Ctx.op(Word) == SymOp::LShr || Ctx.op(Word) == SymOp::AShr) &&
          Ctx.isConst(Ctx.operand(Word, 1));
      const bool Digit =
          (Ctx.op(Word) == SymOp::ZExt || Ctx.op(Word) == SymOp::SExt) &&
          Ctx.op(Ctx.operand(Word, 0)) == SymOp::Extract;
      // A scaled operand supplies its own low zeros. The mask only
      // needs to preserve the remaining live interval.
      const auto Mask = Ctx.constWords(Ctx.operand(V, 0)).front();
      uint64_t Keep = Mask;
      const bool Scaled = scaledAtom(Ctx, Word);
      if (Scaled) {
        auto K = Ctx.constWords(Ctx.operand(Word, 0)).front();
        Keep |= llvm::maskTrailingOnes<uint64_t>(std::countr_zero(K));
      }
      if (!(Shift || Digit || Scaled) && Width > 64)
        continue;
      if (!ReadLive())
        continue;
      const bool Covered =
          (Shift || Digit || Scaled) && unsigned(std::countr_one(Keep)) >= Live;
      if (Width <= 64 && (Mask & llvm::maskTrailingOnes<uint64_t>(Live)) == 0 &&
          Budget.canConsume(1)) {
        Budget.consume(1);
        return Ctx.mkZero(Width);
      }
      if (!Covered ||
          (Width <= 64 && Shift && scaledAtom(Ctx, Ctx.operand(Word, 0)))) {
        if (Width > 64)
          continue;
        if (auto Reduced =
                projectMultiple(Ctx, Word, Live, Mask, Budget, Lift)) {
          if (Ctx.isConstZero(Reduced))
            return Reduced;
          Word = Reduced;
          Ops = Ctx.operands(Root);
        } else if (!Covered)
          continue;
      }
    } else if (Width <= 64 &&
               (Ctx.op(V) == SymOp::Add || Ctx.op(V) == SymOp::Xor ||
                Ctx.op(V) == SymOp::Or) &&
               Ctx.numOperands(V) == 2 && Ctx.isConst(Ctx.operand(V, 0))) {
      Word = projectMultiple(Ctx, V, Live, ~uint64_t{0}, Budget, Lift);
      if (!Word)
        continue;
      if (Ctx.isConstZero(Word))
        return Word;
      Ops = Ctx.operands(Root);
    } else {
      if (Ctx.op(V) != SymOp::SExt && Ctx.op(V) != SymOp::ZExt)
        continue;
      auto Low = Ctx.operand(V, 0);
      if (Ctx.op(Low) == SymOp::Extract && !Ctx.node(Low).Aux) {
        Word = Ctx.operand(Low, 0);
        if (Ctx.width(Word) != Width)
          continue;
      } else if (!isBitwise(Ctx.op(Low)))
        continue;
      if (!ReadLive())
        continue;
      const bool Short = Ctx.width(Low) < Live;
      if (Short && (Word || Ctx.op(V) != SymOp::ZExt || Width > 64))
        continue;
      if (!Word) {
        std::array<unsigned, 2> Starts;
        auto Pair = projectedVariables(Ctx, Low, Width, &Starts);
        if (!Pair[0])
          continue;
        // Push each extract offset to its source. Equal offsets can
        // share one shift after the bitwise operation.
        const unsigned Common = Starts[0] == Starts[1] ? Starts[0] : 0;
        const unsigned Shifts =
            Common ? 1u : unsigned(Starts[0] != 0) + unsigned(Starts[1] != 0);
        if (Shifts && (Width > 64 || Short))
          continue;
        auto Work = 3 + 2 * Shifts + unsigned(Short);
        if (!Budget.canConsume(Work))
          continue;
        Budget.consume(Work);
        if (!Common)
          for (unsigned J = 0; J < 2; ++J)
            if (Starts[J])
              Pair[J] = Ctx.mkLShr(Pair[J], Ctx.mkConst(Width, Starts[J]));
        Word = Ctx.rebuild(Low, Pair);
        Binary = true;
        if (Common)
          Word = Ctx.mkLShr(Word, Ctx.mkConst(Width, Common));
        if (Short)
          Word = Ctx.mkAnd(Word, Ctx.mkConst(llvm::APInt::getLowBitsSet(
                                     Width, Ctx.width(Low))));
        // Rebuilding can move the operand pool.
        Ops = Ctx.operands(Root);
      }
    }
    if (Args.empty()) {
      if (!Budget.consume(Ops.size()))
        return Root;
      Args.assign(Ops.begin(), Ops.end());
    }
    if (Lift) {
      auto Scale = Ctx.constWords(Args.front()).front();
      Args.front() = Ctx.mkConst(Width, Scale << Lift);
      Live -= Lift;
      if (Ctx.isConstZero(Args.front()))
        return Args.front();
      Ops = Ctx.operands(Root);
    }
    Args[I] = Word;
  }
  if (Args.empty())
    return Root;
  // With just the sign bit live the product is a conjunction. The
  // Boolean builder can absorb repeated or implied packed operands.
  if (Live == 1 && (Args.size() > 3 || Binary)) {
    auto Factors = llvm::ArrayRef(Args).drop_front();
    size_t Count = 0;
    for (auto F : Factors) {
      if (!directProduct(Ctx, F, false, true))
        return Ctx.mkMul(Args);
      Count += std::max<size_t>(Ctx.numOperands(F), 1);
    }
    if (Count <= limits::kMaxSliceProductFactors &&
        Count * sizeof(SymRef) <= Bytes && Budget.canConsume(Count)) {
      Budget.consume(Count);
      Collapsed = true;
      auto Combined = Ctx.mkMul(Args.front(), Ctx.mkAnd(Factors));
      if (Binary && Args.front() == Ctx.operand(Root, 0) && Width <= 64 &&
          Bytes >= 2 * Args.size() * sizeof(SymRef)) {
        auto Packed = packParity(Ctx, Root, Budget);
        if (Packed && readingScore(Ctx, Packed) < readingScore(Ctx, Combined))
          return Packed;
      }
      return Combined;
    }
  }
  return Ctx.mkMul(Args);
}

// Match the two axes of a short multiplication directly when
// the full expansion would not fit or must retain a correction.
// Write A=L(A)+H(A), with H(A) a multiple of 2^D. If 2D >= W,
// H(A)*H(B) vanishes, so either full words or their projected low
// digits can multiply the high digits. If 2D = W-1 we must also
// restore the high-high bit. No modular division is required.
struct DigitPair {
  struct Row {
    SymRef Word, Other, Term, Shift;
    unsigned Offset, Bits;
    bool Signed;
  };
  SymContext &Ctx;
  SymRef Root;
  WorkBudget &Budget;
  size_t Bytes;
  unsigned Width = Ctx.width(Root);
  unsigned D = 0;
  std::array<Row, 2> Rows{};
  unsigned Count = 0;
  bool Padded = false;
  llvm::SmallVector<SymRef, limits::kMaxQuadraticRowTerms> Keep{};
  SymRef Base{};

  unsigned live() const { return Width - D; }
  uint64_t weight() const { return uint64_t{1} << D; }

  uint64_t value(SymRef C) const { return Ctx.constWords(C).front(); }
  bool mask(SymRef V) const {
    return Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
           Ctx.isConst(Ctx.operand(V, 0));
  }
  unsigned digit(SymRef X) const {
    if (Ctx.op(X) == SymOp::ZExt)
      return Ctx.width(Ctx.operand(X, 0));
    if (!mask(X))
      return 0;
    auto K = value(Ctx.operand(X, 0));
    return std::has_single_bit(K + 1) ? std::countr_one(K) : 0;
  }
  // The requested width is supplied by the enclosing product.
  // An extract of a bitwise expression may have been pushed down
  // to its leaves. Bind both leaves at a zero offset.
  bool projection(SymRef X, SymRef A) const {
    if (X == A)
      return true;
    if (Ctx.op(X) == SymOp::Extract)
      return !Ctx.node(X).Aux && Ctx.operand(X, 0) == A;
    if (!isBitwise(Ctx.op(A)) || Ctx.op(A) != Ctx.op(X) ||
        Ctx.numOperands(A) != 2)
      return false;
    const auto F = projectedVariables(Ctx, X, Width);
    auto P = Ctx.operands(A);
    return F[0] &&
           ((F[0] == P[0] && F[1] == P[1]) || (F[1] == P[0] && F[0] == P[1]));
  }
  bool low(SymRef X, SymRef A) const {
    if (mask(X))
      return Ctx.operand(X, 1) == A;
    return projection(Ctx.operand(X, 0), A);
  }
  bool row(SymRef T, SymRef X, SymRef Y, unsigned Bits, bool Signed) {
    if (Count >= Rows.size())
      return false;
    for (auto U : {X, Y}) {
      auto S = U;
      uint64_t Offset = 0;
      if (Ctx.op(S) == SymOp::Extract) {
        Offset = Ctx.node(S).Aux;
        S = Ctx.operand(S, 0);
      }
      SymRef Shift;
      if (!Offset && (Ctx.op(S) == SymOp::LShr || Ctx.op(S) == SymOp::AShr) &&
          Ctx.isConst(Ctx.operand(S, 1))) {
        Shift = S;
        Offset = value(Ctx.operand(S, 1));
        S = Ctx.operand(S, 0);
      }
      // Keep the original shift. Sign fill may be visible if
      // the source starts above the weighted column.
      if (!Offset || Offset >= Width || Ctx.width(S) != Width ||
          !directGate(Ctx, S))
        continue;
      Rows[Count++] = {S,    U == X ? Y : X, T, Shift, unsigned(Offset),
                       Bits, Signed};
      return true;
    }
    return false;
  }

  bool cross(SymRef T, bool Double = false) {
    auto M = T;
    const unsigned Shift = D + unsigned(Double), Live = Width - Shift;
    const auto K = uint64_t{1} << Shift;
    if (mask(M)) {
      // Scale forces bits below Shift to zero, whatever the
      // outer mask says there.
      if ((value(Ctx.operand(M, 0)) >> Shift) !=
          llvm::maskTrailingOnes<uint64_t>(Live))
        return false;
      Padded |= (value(Ctx.operand(M, 0)) & (K - 1)) != 0;
      M = Ctx.operand(M, 1);
    }
    if (Ctx.op(M) != SymOp::Mul || !Ctx.isConst(Ctx.operand(M, 0)) ||
        value(Ctx.operand(M, 0)) != K)
      return false;
    if (Ctx.numOperands(M) == 3)
      return row(T, Ctx.operand(M, 1), Ctx.operand(M, 2), Live, false);
    if (Ctx.numOperands(M) != 2)
      return false;
    auto A = Ctx.operand(M, 1);
    unsigned Bits = Live;
    const bool Signed = Ctx.op(A) == SymOp::SExt;
    if (Signed || Ctx.op(A) == SymOp::ZExt) {
      A = Ctx.operand(A, 0);
      Bits = Ctx.width(A);
    } else if (mask(A)) {
      auto Mask = value(Ctx.operand(A, 0));
      Padded |= (Mask >> Live) != 0;
      Bits = std::countr_one(Mask);
      A = Ctx.operand(A, 1);
    }
    // Extra input bits vanish after scaling. One missing bit
    // needs the carry-aware correction below.
    Padded |= Bits > Live;
    Bits = std::min(Bits, Live);
    if (!Bits || Bits < Live - 1)
      return false;
    auto product = [&](SymRef V) {
      return Ctx.op(V) == SymOp::Mul && Ctx.numOperands(V) == 2 &&
             row(T, Ctx.operand(V, 0), Ctx.operand(V, 1), Bits, Signed);
    };
    if (Ctx.op(A) != SymOp::Add)
      return product(A);
    return Ctx.numOperands(A) == 2 && product(Ctx.operand(A, 0)) &&
           product(Ctx.operand(A, 1));
  }

  bool reserve(size_t Extra, bool Square = false) {
    // Two passes, one binding per low digit and two per row,
    // then a multiply/add pair and the correction builders.
    const size_t Work = 2 * Ctx.numOperands(Root) + (Square ? 6 : 8) + Extra;
    return Bytes >= sizeof(DigitPair) + Work * sizeof(SymRef) &&
           Budget.canConsume(Work) && Budget.consume(Work);
  }

  SymRef lowWord(SymRef U) {
    return Ctx.mkAnd(U, Ctx.mkConst(Width, weight() - 1));
  }
  SymRef highWord(const Row &R) {
    return R.Shift ? R.Shift : Ctx.mkLShr(R.Word, Ctx.mkConst(Width, R.Offset));
  }
  bool whole(const Row &R) const { return R.Bits == live() && R.Offset == D; }
  SymRef result() { return Keep.size() == 1 ? Keep.front() : Ctx.mkAdd(Keep); }

  // One intact row restores a complete factor:
  // L(A)L(B) + H(A)B = A L(B).
  SymRef partial(SymRef X, SymRef Y, SymRef Residual) {
    auto A = Rows[0], B = Rows[1];
    const auto Live = live();
    if (D < Live || A.Term == B.Term)
      return {};
    auto Matches = [&](const Row &R) {
      return whole(R) && Ctx.width(R.Other) == Width &&
             directGate(Ctx, R.Other) &&
             ((low(X, R.Word) && low(Y, R.Other)) ||
              (low(Y, R.Word) && low(X, R.Other)));
    };
    if (!Matches(A)) {
      if (Residual || !Matches(B))
        return {};
      std::swap(A, B);
    }
    if (!Residual)
      Residual = B.Term;
    if (!low(X, A.Word) || !low(Y, A.Other))
      std::swap(X, Y);
    // If the other term also uses A, retain just its
    // coefficient difference or the masked-out product bits.
    auto T = Residual;
    SymRef Cut;
    if (scaledAtom(Ctx, T) && value(Ctx.operand(T, 0)) == weight() &&
        mask(Ctx.operand(T, 1))) {
      Cut = Ctx.operand(T, 1);
      T = Ctx.operand(Cut, 1);
    }
    SymRef V;
    const unsigned Off = Cut ? 0 : 1;
    if (Ctx.op(T) == SymOp::Mul && Ctx.numOperands(T) == Off + 2 &&
        (Cut || Ctx.isConst(Ctx.operand(T, 0)))) {
      if (Ctx.operand(T, Off) == A.Word)
        V = Ctx.operand(T, Off + 1);
      else if (Ctx.operand(T, Off + 1) == A.Word)
        V = Ctx.operand(T, Off);
    }
    if (V && (Ctx.op(V) == SymOp::AShr || Ctx.op(V) == SymOp::LShr) &&
        Ctx.operand(V, 0) == A.Other && Ctx.isConst(Ctx.operand(V, 1)) &&
        value(Ctx.operand(V, 1)) == D) {
      if (Cut) {
        if (!reserve(7))
          return {};
        auto Missing = ~value(Ctx.operand(Cut, 0)) &
                       llvm::maskTrailingOnes<uint64_t>(Live);
        auto Product = Missing == 1 ? Ctx.mkAnd(V, A.Word) : T;
        auto Loss = Ctx.mkAnd(Ctx.mkConst(Width, Missing), Product);
        Keep.push_back(Ctx.mkMul(A.Word, A.Other));
        Keep.push_back(Ctx.mkMul(Ctx.mkConst(Width, -weight()), Loss));
      } else {
        // Four builders (coefficient, product, sum, product);
        // there is no trailing add on a standalone pair.
        if (!reserve(Keep.empty() ? 2 : 3))
          return {};
        auto K = Ctx.mkConst(Width, value(Ctx.operand(T, 0)) - weight());
        auto Adjusted = Ctx.mkAdd(A.Other, Ctx.mkMul(K, V));
        Keep.push_back(Ctx.mkMul(A.Word, Adjusted));
      }
    } else {
      const bool Unrelated = Count == 2 && whole(B) &&
                             Ctx.width(B.Other) == Width &&
                             directGate(Ctx, B.Other);
      if (!reserve(Unrelated ? 6 : 3))
        return {};
      Keep.push_back(Ctx.mkMul(A.Word, mask(Y) ? Y : lowWord(A.Other)));
      if (Unrelated) {
        auto High = Ctx.mkAnd(B.Word, Ctx.mkConst(Width, -weight()));
        Residual = Ctx.mkMul(High, B.Other);
      }
      Keep.push_back(Residual);
    }
    return result();
  }

  SymRef displaced(const Row &A, const Row &B, SymRef X, SymRef Y,
                   bool Clipped) {
    if (!Clipped) {
      if (!reserve(6 * ((A.Offset != D) + (B.Offset != D))))
        return {};
      // Both high parts are multiples of 2^D. Their product is
      // still zero even if either source window is displaced.
      auto Axis = [&](const Row &R, SymRef L) {
        if (R.Offset == D)
          return R.Word;
        auto H = highWord(R);
        auto K = Ctx.mkConst(Width, weight());
        return Ctx.mkAdd(mask(L) ? L : lowWord(R.Word), Ctx.mkMul(K, H));
      };
      auto U = Axis(A, X), V = Axis(B, Y);
      Keep.push_back(Ctx.mkMul(U, V));
    } else if (mask(X) && mask(Y)) {
      if ((!isBitwise(Ctx.op(A.Word)) && !isBitwise(Ctx.op(B.Word))) ||
          !reserve(14))
        return {};
      // Compute the sum in one word and take its signed or
      // unsigned window only once. Shifting down after the scale
      // retains a carry between the two displaced products.
      auto U = Ctx.mkMul(highWord(A), B.Word);
      auto V = Ctx.mkMul(highWord(B), A.Word);
      auto Sum = Ctx.mkMul(Ctx.mkConst(Width, weight() << 1), Ctx.mkAdd(U, V));
      auto One = Ctx.mkConst(Width, 1);
      Keep.push_back(Base);
      Keep.push_back(A.Signed ? Ctx.mkAShr(Sum, One) : Ctx.mkLShr(Sum, One));
    } else {
      if (!reserve(6))
        return {};
      Keep.push_back(Ctx.mkMul(lowWord(A.Word), lowWord(B.Word)));
      Keep.push_back(A.Term);
    }

    return result();
  }

  SymRef separate(const Row &A, const Row &B, SymRef X) {
    const auto Live = live();
    const bool Both = B.Bits != Live;
    if (!reserve(Both ? 16 : Ctx.width(A.Other) < Width ? 8 : 3))
      return {};
    // Separate truncations lose their carries independently.
    // Drop a redundant shift inside the extraction, not the
    // extension around the product.
    auto Restore = [&](const Row &R, SymRef O) {
      if (!R.Shift || Ctx.width(R.Other) == Width)
        return R.Term;
      auto Body = Ctx.operand(R.Term, 1);
      if (Ctx.op(Body) != SymOp::ZExt && Ctx.op(Body) != SymOp::SExt)
        return R.Term;
      auto H = Ctx.mkExtract(R.Word, D, R.Bits);
      auto L = Ctx.mkExtract(O, 0, R.Bits);
      auto V = Ctx.rebuild(Body, {Ctx.mkMul(H, L)});
      return Ctx.mkMul(Ctx.operand(R.Term, 0), V);
    };
    Keep.push_back(Both ? Base
                        : Ctx.mkMul(mask(X) ? X : lowWord(A.Word), B.Word));
    Keep.push_back(Restore(A, B.Word));
    if (Both)
      Keep.push_back(Restore(B, A.Word));

    return result();
  }

  SymRef aligned(const Row &A, const Row &B, bool Clipped) {
    if (!reserve(Clipped ? 10 : 0))
      return {};
    auto P = Ctx.mkMul(A.Word, B.Word);
    Keep.push_back(P);
    if (Clipped) {
      // P-Base contains the cross sum including the internal
      // carry. For a signed cut, its next bit must be copied
      // to the top. Adding half the missing column toggles
      // the top bit exactly when the sign bit was set.
      auto Delta = Ctx.mkSub(P, Base);
      if (A.Signed)
        Delta =
            Ctx.mkAdd(Delta, Ctx.mkConst(Width, uint64_t{1} << (Width - 2)));
      auto Sign = Ctx.mkConst(Width, uint64_t{1} << (Width - 1));
      Keep.push_back(Ctx.mkAnd(Sign, Delta));
    }
    return result();
  }

  // With identical low digits, the two cross terms can be
  // collected into one product. Its weight doubles, so only
  // W-D-1 bits of either factor are visible. The high square
  // may still contribute the sign bit when 2D = W-1.
  SymRef square(SymRef X, SymRef Y, SymRef T) {
    const auto K = weight() << 1;
    const auto N = live() - 1;
    // A raw row has a word-sized shift. A wrapped row may
    // contain a narrow extract instead.
    const bool Raw = Ctx.op(T) == SymOp::Mul && Ctx.numOperands(T) == 3;
    const bool Adjust = Raw && value(Ctx.operand(T, 0)) != K;
    if (Adjust) {
      if (!row(T, Ctx.operand(T, 1), Ctx.operand(T, 2), N, false) ||
          !Rows.front().Shift)
        return {};
    } else if (!cross(T, true) || Count != 1)
      return {};
    const auto R = Rows.front();
    auto A = R.Word;
    if (!low(X, A) || !low(Y, A) || R.Offset != D || !projection(R.Other, A)) {
      // A shifted or foreign digit cannot complete the square.
      // Replacing the unshifted factor by its low digit is
      // nevertheless exact because 2^(2D+1) is zero.
      A = R.Other;
      if (Adjust || !Raw || !R.Shift || !directGate(Ctx, A) || !low(X, A) ||
          !low(Y, A) || !reserve(6, true))
        return {};
      auto L = mask(X) ? X : lowWord(A);
      auto H = Ctx.mkMul(Ctx.operand(T, 0), R.Shift);
      Keep.push_back(Ctx.mkMul(L, Ctx.mkAdd(L, H)));
    } else if (R.Bits < N) {
      // Preserve a narrower wrap. Only merge the low spellings.
      if ((mask(X) && mask(Y)) || !reserve(3, true))
        return {};
      auto L = mask(X) ? X : lowWord(A);
      Keep.push_back(Ctx.mkMul(L, L));
      Keep.push_back(T);
    } else {
      const bool Top = D < live();
      if (!reserve((Top ? 4 : 0) + (Adjust ? 2 : 0), true))
        return {};
      auto B = A;
      if (Adjust) {
        auto Delta = Ctx.mkConst(Width, value(Ctx.operand(T, 0)) - K);
        B = Ctx.mkAdd(A, Ctx.mkMul(Delta, R.Shift));
      }
      Keep.push_back(Ctx.mkMul(A, B));
      if (Top) {
        auto Bit = Ctx.mkConst(Width, weight());
        Keep.push_back(Ctx.mkMul(Bit, Ctx.mkAnd(A, Bit)));
      }
    }
    return result();
  }

  SymRef run() {
    auto Inputs = Ctx.operands(Root);
    if (Inputs.size() > limits::kMaxQuadraticRowTerms)
      return {};
    for (auto T : Inputs) {
      if (Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) != 2)
        continue;
      auto N = digit(Ctx.operand(T, 0));
      if (N + 1 < Width - N || Width - N < 2 || N != digit(Ctx.operand(T, 1)))
        continue;
      if (Base)
        return {};
      Base = T;
      D = N;
    }
    if (!Base)
      return {};
    SymRef Residual;
    for (auto T : Inputs) {
      if (T == Base)
        continue;
      const auto Seen = Count;
      if (cross(T))
        continue;
      if (Count != Seen)
        return {};
      if (Ctx.isVar(T) || Ctx.isConst(T) ||
          (scaledAtom(Ctx, T) && Ctx.isVar(Ctx.operand(T, 1)))) {
        Keep.push_back(T);
        continue;
      }
      // A residual is at most one scaled binary product. In
      // particular, don't flatten an unbounded tail in mkAdd.
      if (Residual ||
          (!mask(T) && (Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) > 3 ||
                        !Ctx.isConst(Ctx.operand(T, 0)))))
        return {};
      Residual = T;
    }
    auto X = Ctx.operand(Base, 0), Y = Ctx.operand(Base, 1);
    if (!Count && Residual)
      return square(X, Y, Residual);
    if (Count != (Residual ? 1u : 2u))
      return {};
    const auto Live = live();
    auto A = Rows[0], B = Rows[1];
    if (Residual || !projection(A.Other, B.Word) ||
        !projection(B.Other, A.Word))
      return partial(X, Y, Residual);
    if (!low(X, A.Word))
      std::swap(X, Y);
    if (!low(X, A.Word) || !low(Y, B.Word)) {
      if (D < Live || !whole(A) || !whole(B))
        return {};
      if (!low(X, A.Word)) {
        if (low(X, B.Word))
          std::swap(A, B);
        else if (low(Y, B.Word)) {
          std::swap(A, B);
          std::swap(X, Y);
        } else
          return {};
      }
      if (!reserve(8))
        return {};
      // Only one low coordinate matched. Correct its partner by
      // the exact difference; it need not be a projection at all.
      auto Delta = Ctx.mkSub(Y, lowWord(B.Word));
      Keep.push_back(Ctx.mkMul(A.Word, B.Word));
      Keep.push_back(Ctx.mkMul(mask(X) ? X : lowWord(A.Word), Delta));
      return result();
    }
    if (D < Live) {
      // When 2D=W-1 the two full cross products count the
      // high-high bit twice. Toggle exactly that one bit.
      if (!whole(A) || !whole(B) || !reserve(8))
        return {};
      auto V = Ctx.mkAnd(A.Word, B.Word);
      auto H = Ctx.mkAnd(V, Ctx.mkConst(Width, weight()));
      Keep.push_back(Ctx.mkMul(A.Word, B.Word));
      Keep.push_back(Ctx.mkMul(Ctx.mkConst(Width, weight()), H));
      return result();
    }
    const bool Clipped = A.Bits != Live || B.Bits != Live;
    const bool Moved = A.Offset != D || B.Offset != D;
    const bool Grouped = A.Term == B.Term;
    // Leave full, unpadded columns to the normal inner search
    // when it fits. Padding and very short rows can otherwise
    // trigger a projection before both cross terms are visible.
    if (!Moved && !Clipped && !Padded && Live > 2 &&
        Budget.available() / kFactorPasses / Inputs.size() >=
            readingCost(Ctx, Root))
      return {};
    if (Clipped && !Grouped) {
      if (Moved)
        return {};
      return A.Bits != Live ? separate(A, B, X) : separate(B, A, Y);
    }
    if (Moved)
      return displaced(A, B, X, Y, Clipped);
    return aligned(A, B, Clipped);
  }
};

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

// Independently expand the original coefficients, not unit corners.
// Subtract the proposed product with its operands left opaque. Partial
// alignments and unaccounted wraps cannot discharge a sample check.
bool proveBandProduct(SymContext &Ctx, SymRef Before, SymRef After,
                      const MBAOptions &Opts) {
  const unsigned Width = Ctx.width(Before);
  if (Opts.VerifySamples <= 1 || Ctx.width(After) != Width ||
      Ctx.op(Before) != SymOp::Add || Ctx.op(After) != SymOp::Mul ||
      Ctx.numOperands(Before) > limits::kStructuralFactorMaxTerms)
    return false;
  const size_t Words = llvm::APInt::getNumWords(Width);
  const size_t Nodes = readingCost(Ctx, Before) + readingCost(Ctx, After);
  WorkBudget Proof(llvm::SaturatingMultiply(
      Words * Nodes, static_cast<size_t>(Opts.VerifySamples - 1)));
  const auto Storage = Ctx.numOperands(Before) * sizeof(SymRef);
  // While projecting a field, the current mask and the next literal
  // can both be live alongside the coefficient table.
  const auto Scratch = 2 * Words * sizeof(uint64_t);
  if (Opts.MaxTableBytes < Storage + Scratch)
    return false;
  SliceSum Check{
      Ctx, Proof, Opts.MaxTableBytes - Storage - Scratch, Width, Words, {}, {}};
  Check.CheckingBands = true;
  auto Factors = Check.unscaled(After);
  if (Factors.size() > limits::kMaxSliceProductFactors)
    return false;
  for (auto F : Factors)
    Check.Key.emplace_back(F, 0);
  const auto K = Ctx.operand(After, 0);
  if (!Check.expand({},
                    Ctx.isConst(K) ? Ctx.constValue(K) : llvm::APInt(Width, 1),
                    0, 0, true))
    return false;
  Check.Key.clear();
  for (auto T : llvm::to_vector(Ctx.operands(Before)))
    if (Ctx.op(T) != SymOp::Mul || Check.unscaled(T).size() < 2 ||
        !Check.add(T) || !Check.Corrections.empty())
      return false;
  for (const auto &[Key, Scale] : Check.Coefficients) {
    if (!Proof.consume(Key.size() + Scale.Units.getNumWords()))
      return false;
    if (!Scale.Units.isZero() && !Scale.vanishes(Key, Width))
      return false;
  }
  return true;
}

// Check a small product identity over *independent* digits. Reopen the
// word on both sides without consulting the reconstructed coefficients.
// Either right shift reconstructs the high bits: the sign fill falls off
// after shifting back. Keep the digit nodes themselves opaque.
bool proveSplitProductIdentity(SymContext &Ctx, SymRef Before, SymRef After,
                               const MBAOptions &Opts) {
  const unsigned Width = Ctx.width(Before);
  if (Opts.VerifySamples <= 1 || Ctx.width(After) != Width ||
      Ctx.op(Before) != SymOp::Add ||
      Ctx.numOperands(Before) > limits::kMaxQuadraticRowTerms ||
      readingCost(Ctx, Before) > limits::kStructuralFactorMaxEdges ||
      readingCost(Ctx, After) > limits::kStructuralFactorMaxEdges)
    return false;
  SymRef Middle;
  for (auto T : Ctx.operands(Before)) {
    if (Ctx.op(T) != SymOp::Mul)
      continue;
    for (auto F : Ctx.operands(T))
      if (Ctx.op(F) == SymOp::ZExt &&
          Ctx.op(Ctx.operand(F, 0)) == SymOp::Extract &&
          Ctx.node(Ctx.operand(F, 0)).Aux)
        Middle = F;
  }
  if (!Middle)
    return false;
  auto E = Ctx.operand(Middle, 0), Word = Ctx.operand(E, 0);
  const unsigned A = Ctx.node(E).Aux, B = A + Ctx.width(E);
  if (Ctx.width(Word) != Width || B >= Width)
    return false;
  // Distribute both expressions into the same small table, without
  // interning expanded sums or substituting inside opaque coordinates.
  // Equal keys denote equal products, including repeated factors.
  using Factors = llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors>;
  struct Term {
    Factors Key;
    llvm::APInt Weight;
  };
  struct Partial {
    llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors + 1> Pending;
    Factors Key;
    SymRef Literal;
    unsigned Shift = 0;
  };
  const size_t Words = llvm::APInt::getNumWords(Width);
  const size_t Nodes = readingCost(Ctx, Before) + readingCost(Ctx, After);
  // Reserve one row per side, plus the digit masks, shifts and
  // temporary coefficient. Excess distribution goes to the sample check.
  constexpr size_t Capacity = 2 * limits::kMaxQuadraticRowTerms;
  const size_t Bytes = Capacity * (sizeof(Term) + sizeof(Partial)) +
                       (Capacity + 8) * Words * sizeof(uint64_t);
  if (Bytes > Opts.MaxTableBytes)
    return false;
  WorkBudget Proof(llvm::SaturatingMultiply(
      Words * Nodes, static_cast<size_t>(Opts.VerifySamples - 1)));
  const auto Low =
      Ctx.mkAnd(Word, Ctx.mkConst(llvm::APInt::getLowBitsSet(Width, A)));
  const auto Upper = Ctx.mkAnd(
      Word, Ctx.mkConst(llvm::APInt::getHighBitsSet(Width, Width - A)));
  const auto Shift = Ctx.mkConst(Width, B);
  const auto High = Ctx.mkLShr(Word, Shift);
  const auto Signed = Ctx.mkAShr(Word, Shift);
  const auto Fill = Ctx.mkAShr(Word, Ctx.mkConst(Width, Width - 1));
  llvm::SmallVector<Term, Capacity> Terms;
  llvm::SmallVector<Partial, Capacity> Open;
  auto Accumulate = [&](SymRef Root, bool Subtract) {
    Open.emplace_back().Pending.push_back(Root);
    while (!Open.empty()) {
      auto P = Open.pop_back_val();
      while (!P.Pending.empty() && P.Shift < Width) {
        if (!Proof.consume() || P.Key.size() == limits::kMaxSliceProductFactors)
          return false;
        auto F = P.Pending.pop_back_val();
        if (F == Word || F == Upper || F == Signed) {
          if (Open.size() + 2 > Capacity)
            return false;
          auto Branch = [&](SymRef Digit, unsigned Power) {
            if (Power >= Width - P.Shift)
              return;
            auto &Q = Open.emplace_back(P);
            Q.Key.push_back(Digit);
            Q.Shift += Power;
          };
          if (F == Signed) {
            // AShr = LShr + sign-mask * 2^(Width-B). Never identify
            // the two shifts on an unaligned term.
            Branch(Fill, Width - B);
            P.Key.push_back(High);
          } else {
            if (F == Word)
              Branch(Low, 0);
            Branch(High, B);
            P.Key.push_back(Middle);
            P.Shift += std::min(A, Width - P.Shift);
          }
        } else if (Ctx.op(F) == SymOp::Add) {
          auto Args = Ctx.operands(F);
          if (Args.size() > Capacity - Open.size())
            return false;
          for (auto V : Args.drop_front())
            Open.emplace_back(P).Pending.push_back(V);
          P.Pending.push_back(Args.front());
        } else if (Ctx.op(F) == SymOp::Mul) {
          auto Args = Ctx.operands(F);
          if (P.Pending.size() + Args.size() >
              limits::kMaxSliceProductFactors + 1)
            return false;
          P.Pending.append(Args.rbegin(), Args.rend());
        } else if (Ctx.isConst(F)) {
          // A second scale would require a full-width multiplication.
          if (P.Literal)
            return false;
          P.Literal = F;
        } else {
          P.Key.push_back(F);
        }
      }
      if (P.Shift == Width)
        continue;
      if (!Proof.consume(Words + Terms.size()))
        return false;
      auto K = P.Literal ? Ctx.constValue(P.Literal) : llvm::APInt(Width, 1);
      K <<= P.Shift;
      if (Subtract)
        K.negate();
      llvm::sort(P.Key);
      auto It =
          llvm::find_if(Terms, [&](const Term &T) { return T.Key == P.Key; });
      if (It != Terms.end())
        It->Weight += K;
      else if (Terms.size() == Capacity)
        return false;
      else
        Terms.push_back({std::move(P.Key), std::move(K)});
    }
    return true;
  };
  return Accumulate(Before, false) && Accumulate(After, true) &&
         llvm::all_of(Terms, [](const Term &T) { return T.Weight.isZero(); });
}

SymRef foldProductSlices(SymContext &Ctx, SymRef Root, const MBAOptions &Opts,
                         WorkBudget &Budget, ProductFold &Status) {
  if (Ctx.op(Root) == SymOp::Mul) {
    bool Collapsed = false;
    auto Candidate = stripProductExtensions(Ctx, Root, Budget,
                                            Opts.MaxTableBytes, Collapsed);
    if (Candidate == Root ||
        readingScore(Ctx, Candidate) >= readingScore(Ctx, Root)) {
      Collapsed = false;
      Candidate =
          product::restrictScaleFields(Ctx, Root, Budget, Opts.MaxTableBytes);
      if (Candidate == Root ||
          readingScore(Ctx, Candidate) >= readingScore(Ctx, Root)) {
        Candidate =
            product::joinPackedWindows(Ctx, Root, Budget, Opts.MaxTableBytes);
        // Joining two variable windows introduces only their bitwise
        // operation and the relative displacement. Classify any other
        // factors in the original coordinates before the join hides them.
        if (Candidate != Root && !Budget.unlimited())
          Collapsed = directProduct(Ctx, Root, false, true);
      }
      if (Candidate == Root ||
          readingScore(Ctx, Candidate) >= readingScore(Ctx, Root))
        return Root;
    }
    if (!Budget.unlimited() &&
        (Collapsed || directProduct(Ctx, Candidate, false, true)))
      Status = ProductFold::Complete;
    return product::finishProduct(Ctx, Candidate, Budget, Opts.MaxTableBytes);
  }
  // Recognize a complete pair before projecting either of the
  // products in isolation. At most two cross terms and a bounded
  // list of scalar addends participate. Both digits need at
  // least two bits and the masks must fit a native word.
  if (Ctx.width(Root) <= 64 && Ctx.width(Root) >= 4 && !Budget.unlimited()) {
    DigitPair Pair{Ctx, Root, Budget, Opts.MaxTableBytes};
    auto V = Pair.run();
    if (V) {
      const auto Score = readingScore(Ctx, V);
      if (Score.Nodes != std::numeric_limits<size_t>::max() &&
          Score < readingScore(Ctx, Root)) {
        Status = ProductFold::Local;
        return V;
      }
    }
  }
  SymRef LowProduct;
  if (Ctx.numOperands(Root) == 2) {
    auto Joined = joinPartitionedProducts(Ctx, Root, Budget, Opts.MaxTableBytes,
                                          Status, LowProduct);
    if (Joined != Root)
      return Joined;
    if (auto Shifted =
            absorbShiftWeight(Ctx, Root, Budget, Opts.MaxTableBytes, Status))
      return Shifted;
  }
  if (auto Joined = joinGateRows(Ctx, Root, Budget, Opts.MaxTableBytes, Status))
    return Joined;
  if (auto Joined =
          joinTopPowers(Ctx, Root, Budget, Opts.MaxTableBytes, Status))
    return Joined;
  auto Terms = Ctx.operands(Root);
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
    if (mayHaveSlices(Ctx, T) ||
        (Terms.size() == 2 && Ctx.width(T) <= 64 && Ctx.op(T) == SymOp::Mul &&
         Ctx.isConst(Ctx.operand(T, 0)) && Ctx.numOperands(T) >= 4 &&
         Ctx.numOperands(T) <= limits::kMaxSliceProductFactors + 1 &&
         Ctx.constWords(Ctx.operand(T, 0)).front() ==
             (uint64_t{1} << (Ctx.width(T) - 1)))) {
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
  // If the common multiplier is itself a window, the two gates
  // still satisfy the same integer identity. Test it before a
  // projection pushes their shared value into different columns.
  if (Terms.size() == 2 && Partial.any() && !HasIsolated) {
    auto Joined =
        joinWeightedGates(Ctx, Root, Budget, Opts.MaxTableBytes, Status, false);
    if (Joined != Root)
      return Joined;
    Terms = Ctx.operands(Root);
  }
  if (SharedScale &&
      (Partial.count() < 2 || !llvm::all_of(Terms, [&](SymRef T) {
         return Ctx.op(T) == SymOp::Mul && Ctx.operand(T, 0) == SharedScale;
       })))
    ProjectOnly = true;
  if ((!ProjectOnly && Partial.count() < 2) ||
      (ProjectOnly && Budget.unlimited())) {
    if (!HasIsolated && (Partial.none() || Terms.size() > 2))
      return joinWeightedGates(Ctx, Root, Budget, Opts.MaxTableBytes, Status,
                               /*Local=*/false);
    if (Partial.count() == 1 && !HasIsolated && !Wrapped &&
        !Budget.unlimited() && Terms.size() == 2 && Ctx.width(Root) <= 64) {
      auto F =
          product::shareProductDigit(Ctx, Root, Budget, Opts.MaxTableBytes);
      if (F != Root) {
        Status = ProductFold::Complete;
        return product::finishProduct(Ctx, F, Budget, Opts.MaxTableBytes);
      }
    }
    return Root;
  }
  const auto MaxBytes = Opts.MaxTableBytes;
  const size_t Storage = 2 * Terms.size() * sizeof(SymRef);
  if (MaxBytes < Storage)
    return Root;
  const unsigned Width = Ctx.width(Root);
  const auto Words = llvm::APInt::getNumWords(Width);
  SliceSum Sum{Ctx, Budget, MaxBytes - Storage, Width, Words, {}, {}};
  Sum.Coupled = Coupled;
  Sum.HasWrap = Wrapped;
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
    if (Wrapped || LowProduct)
      return Budget.available() / 2 >= Cost;
    if (Budget.available() / kFactorPasses >= Cost)
      return true;
    return CanRevisit() && !hasLiveSignFill(Ctx, Originals, Width);
  };
  auto Better = [&](SymRef F, SymRef V) {
    return readingScore(Ctx, F) < readingScore(Ctx, V);
  };
  auto Finish = [&](SymRef Candidate) {
    if (!Better(Candidate, Root)) {
      // Only after the existing slice and factor paths failed. Re-read
      // the original rows, not an incomplete or projected expansion.
      if (Width > 64 || Budget.unlimited() || Wrapped || HasIsolated ||
          Ctx.numOperands(Root) != 2 || Partial.count() != 2)
        return Root;
      const auto A = Ctx.operand(Root, 0), B = Ctx.operand(Root, 1);
      if (Ctx.op(A) != SymOp::Mul || Ctx.op(B) != SymOp::Mul)
        return Root;
      const bool Direct = directProduct(Ctx, A, false, true) &&
                          directProduct(Ctx, B, false, true);
      if (Direct) {
        Candidate = Sum.shareDisplaced(A, B);
        if (!Candidate)
          Candidate = Sum.shareDisplaced(B, A);
      }
      if (!Candidate || readingCost(Ctx, Candidate) >= Cost)
        Candidate = Sum.projectPeer(A, B, !Direct);
      if (!Candidate || readingCost(Ctx, Candidate) >= Cost)
        Candidate = Sum.projectPeer(B, A, !Direct);
      if (Direct && (!Candidate || readingCost(Ctx, Candidate) >= Cost)) {
        Candidate = Sum.joinDigits(A, B, true);
        if (!Candidate || readingCost(Ctx, Candidate) >= Cost)
          Candidate = Sum.joinDigits(B, A, true);
      }
      if (!Candidate || readingCost(Ctx, Candidate) >= Cost)
        return Root;
    }
    Status = ProductFold::Complete;
    return product::finishProduct(Ctx, Candidate, Budget, Sum.Bytes);
  };
  const bool Local = !CanSolve();
  // Two surviving products can share a slice. Keep the local
  // product finish when the whole slice group cannot be revisited.
  if (!HasIsolated && Originals.size() > 2) {
    auto Joined =
        joinWeightedGates(Ctx, Root, Budget, Sum.Bytes, Status, Local);
    if (Joined != Root)
      return Joined;
    Terms = Ctx.operands(Root);
  }
  // A full structural pass will reconsider wide coordinates itself.
  // Without room for that pass, compact the digit inside its wrap.
  Sum.ProjectScales =
      Wrapped && Width <= 64 && Budget.available() / kFactorPasses < Cost;
  auto FactorOriginal = [&] {
    return Sum.factorOriginal(Originals, Local && Width <= 64);
  };
  if (!Wrapped && !HasIsolated && !Budget.unlimited() &&
      Terms.size() <= limits::kStructuralFactorMaxTerms) {
    // A diagonal inside a higher power is not necessarily a separate
    // square. Try a complete reconstruction before factoring a subrow.
    const bool AllPartial = Partial.count() == Originals.size();
    const bool SeveralFields =
        AllPartial && Terms.size() <= limits::kMaxQuadraticRowTerms &&
        Ctx.op(Originals.front()) == SymOp::Mul &&
        llvm::count_if(Sum.unscaled(Originals.front()),
                       [&](SymRef V) { return isSliceFactor(Ctx, V); }) > 2;
    auto Joined =
        SeveralFields ? SymRef{} : Sum.joinSquares(Originals, Cost, Local);
    if (!Joined && AllPartial) {
      auto Product = Sum.joinBands(Root, Originals);
      const bool Direct = Product && Ctx.op(Product) == SymOp::Mul;
      if (Product && Ctx.op(Product) == SymOp::Add) {
        Product = Sum.factor(Product, 0, true);
        // Loosening a low projection can hide sharing with the next
        // cell. Compare the original factors when no row disappeared.
        if (Product != Root && Ctx.op(Product) == SymOp::Add &&
            Ctx.numOperands(Product) >= Originals.size() &&
            Budget.canConsume(Cost)) {
          auto Other = Sum.factor(Root, 0, true);
          if (Better(Other, Product))
            Product = Other;
        }
      }
      if (Originals.size() == 2 &&
          (!Product || (Product != Root && !Better(Product, Root)))) {
        // A displaced pair can share a scalar even when it has no
        // common unscaled coordinate.
        const auto K = Ctx.operand(Originals.front(), 0);
        if (Ctx.isConst(K) && K == Ctx.operand(Originals.back(), 0))
          Product = Sum.factor(Root, 0, true);
      }
      if (Originals.size() == 2 && Width <= 64 &&
          Ctx.op(Originals[0]) == SymOp::Mul &&
          Ctx.op(Originals[1]) == SymOp::Mul) {
        auto F = Sum.joinDigits(Originals.front(), Originals.back());
        if (!F)
          F = Sum.joinDigits(Originals.back(), Originals.front());
        if (F && Better(F, Root) && (!Product || Better(F, Product))) {
          if (Direct)
            return Finish(F);
          Product = F;
        }
      }
      const bool Reduced = Product && Better(Product, Root);
      if (Originals.size() == 2 && !Direct) {
        auto Pair = Sum.projectPair(Originals, Reduced);
        if (Pair && Better(Pair, Root) && (!Product || Better(Pair, Product)))
          return Finish(Pair);
      }
      if (Reduced) {
        Status = Direct ? ProductFold::Bands : ProductFold::Complete;
        return product::finishProduct(Ctx, Product, Budget, Sum.Bytes);
      }
      if (Originals.size() == 2) {
        auto Clips = Sum.clipShifts(Originals);
        if (Clips && Better(Clips, Root))
          return Finish(Clips);
      }
    }
    if (SeveralFields)
      Joined = Sum.joinSquares(Originals, Cost, Local);
    if (!Joined && Local && Width <= 64)
      Joined = Sum.joinColumns(Originals, false);
    if (Joined && Better(Joined, Root))
      return Finish(Joined);
  }
  if (Wrapped && Local && Width <= 64 && !CanExpand()) {
    if (auto Joined = Sum.joinColumns(Originals, true);
        Joined && Better(Joined, Root))
      return Finish(Joined);
  }
  if (ProjectOnly || (HasIsolated && Local) || !CanExpand())
    return Finish(Wrapped || HasIsolated ? Sum.projectTerms(Root, Originals)
                                         : FactorOriginal());
  // A failed expansion must not lose the independent projection that
  // was available before alignment. Re-read the original wraps: the
  // partial table and its corrections are not a proof of any rewrite.
  auto FinishExpanded = [&](SymRef Candidate) {
    const auto Best = Finish(Candidate);
    if (Best != Root || !Wrapped || Width > 64 ||
        Budget.canConsume(kFactorPasses * limits::kStructuralFactorMaxEdges) ||
        !Budget.canConsume(Originals.size()))
      return Best;
    Budget.consume(Originals.size());
    llvm::copy(Ctx.operands(Root), Originals.begin());
    return Finish(Sum.projectTerms(Root, Originals));
  };
  bool Tightened = false;
  for (auto [I, T] : llvm::enumerate(Originals)) {
    if (!Partial[I]) {
      if (auto Group = sharedColumn(Ctx, T)) {
        auto Shared = llvm::to_vector(Sum.unscaled(T));
        Shared.erase(llvm::find(Shared, Group));
        const size_t Scratch =
            (Shared.size() + Ctx.numOperands(Group)) * sizeof(SymRef) +
            Words * sizeof(uint64_t);
        if (Sum.Bytes < Scratch || !Budget.consume(Words + Shared.size()))
          return Root;
        Sum.Bytes -= Scratch;
        const auto K = Ctx.constValue(Ctx.operand(T, 0));
        for (auto V : llvm::to_vector(Ctx.operands(Group)))
          if (!Sum.add(V, 0, &K, false, Shared))
            return Root;
        Sum.Bytes += Scratch;
        continue;
      }
    }
    if (!Partial[I] ||
        (Local && T != LowProduct && hasOpaqueCoordinate(Ctx, T))) {
      Result.push_back(T);
      continue;
    }
    const auto Count = Sum.Corrections.size();
    if (!Sum.add(T))
      return FinishExpanded(!CanSolve() ? FactorOriginal() : Root);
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
    return FinishExpanded(Root);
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
    const auto Less = [](const auto &A, const auto &B) {
      return A.Zeros < B.Zeros;
    };
    if (Sum.Corrections.size() == 2) {
      if (!Budget.consume())
        return Root;
      auto &A = Sum.Corrections.front();
      auto &B = Sum.Corrections.back();
      if (Less(B, A))
        std::swap(A, B);
    } else {
      if (!Budget.consume(Sum.Corrections.size()))
        return Root;
      llvm::sort(Sum.Corrections, Less);
    }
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
    if (!Budget.consume(Scale.Units.getNumWords() +
                        (Scale.Live ? 0 : Key.size())))
      return Root;
    if (Scale.Units.isZero())
      continue;
    // Expansion already counted every suffix start. The independent
    // band check still recomputes the bound directly from the key.
    const bool Dead =
        Scale.Live
            ? uint64_t(Scale.Shift) + Scale.Units.countr_zero() >= Scale.Live
            : Scale.vanishes(Key, Width);
    assert(Dead == Scale.vanishes(Key, Width));
    if (Dead)
      Scale.Units.clearAllBits();
    else if (++Kept > Sum.Products)
      return FinishExpanded(Direct || (!Budget.unlimited() && !HasCorrections)
                                ? FactorOriginal()
                                : Root);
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
    auto Other = Tightened ? Ctx.mkAdd(Originals) : Root;
    // Under a small budget try the shorter reading first. If the
    // second pass cannot fit, keep the first result without expanding it.
    if (Local && Better(Candidate, Other))
      std::swap(Candidate, Other);
    Other = Sum.factor(Other, 0, true);
    if (Local && Sum.scalesCannotWin(Candidate, Other))
      return FinishExpanded(Other);
    Candidate = Sum.factor(Candidate, 0, true);
    if (Better(Other, Candidate))
      Candidate = Other;
    return FinishExpanded(Candidate);
  }
  // When alignment does not reduce the term count, try sharing
  // factors on the original digits too. Even without enough work for
  // that pass, the compacted digits are an available alternative.
  if (Direct && Several) {
    if (Local && Tightened) {
      auto Compact = Ctx.mkAdd(Originals);
      if (Better(Compact, Candidate))
        return FinishExpanded(Sum.factor(Compact));
    }
    Candidate = Sum.factor(Candidate);
    if (Kept + Sum.Corrections.size() >= Originals.size() ||
        readingCost(Ctx, Candidate) >= Cost) {
      auto Other = CanRevisit() || (!Tightened && !Better(Candidate, Root))
                       ? FactorOriginal()
                       : Ctx.mkAdd(Originals);
      if (Better(Other, Candidate))
        Candidate = Other;
    }
    return FinishExpanded(Candidate);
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
      return FinishExpanded(FactorOriginal());
    return FinishExpanded(Root);
  }
  const bool Complete =
      !Budget.unlimited() && llvm::all_of(Result, [&](SymRef R) {
        return directProduct(Ctx, R, HasCorrections);
      });
  if (Complete)
    Status = ProductFold::Complete;
  if (!Complete && !CanSolve()) {
    Candidate = Sum.factor(Candidate);
    if (Several && Kept + Sum.Corrections.size() >= Sum.Products &&
        CanRevisit()) {
      auto Other = FactorOriginal();
      if (Better(Other, Candidate))
        Candidate = Other;
    }
    return Finish(Candidate);
  }
  if (Complete && HasCorrections)
    return Sum.factor(Candidate);
  if (Complete && Width <= 64 && Ctx.op(Candidate) == SymOp::Add) {
    // A single exposed pair may already have a shared factor. Do
    // not spend the remaining work on a full polynomial table first.
    if (!Wrapped && Originals.size() == 2)
      if (auto F =
              product::shareProductDigit(Ctx, Candidate, Budget, Sum.Bytes);
          F != Candidate)
        return F;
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
