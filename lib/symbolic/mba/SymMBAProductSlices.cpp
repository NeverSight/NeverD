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
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cstddef>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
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

// Reconstruct the bits used by a product independently from the
// interval decoder. Undo the actual operations on a bit mask. Reject
// any live sign padding or disconnected selection.
Slice checkedField(const SymContext &Ctx, SymRef V, WorkBudget &Budget) {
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
  llvm::APInt Mask = llvm::APInt::getAllOnes(Width);
  unsigned Right = 0;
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
      if (W == Width && Mask.isShiftedMask())
        Whole = {V, Mask.countr_zero(), Mask.getActiveBits(), Right, false};
      Mask = Mask.trunc(Narrow);
    } else if (Op == SymOp::Extract) {
      const auto Offset = Ctx.node(V).Aux;
      const auto Wide = Ctx.width(Ctx.operand(V, 0));
      if (Wide > Width)
        break;
      Mask = Mask.zext(Wide);
      Mask <<= Offset;
      Right += Offset;
    } else if ((Op == SymOp::LShr || Op == SymOp::AShr) &&
               Ctx.isConst(Ctx.operand(V, 1))) {
      const unsigned N = Ctx.constWords(Ctx.operand(V, 1)).front();
      if (Op == SymOp::AShr && W < Width && Mask.countl_zero() < N)
        break;
      Mask <<= N;
      Right += N;
    } else
      break;
    V = Ctx.operand(V, 0);
  }
  if (Ctx.width(V) != Width)
    return Whole;
  if (!Mask.isShiftedMask())
    return {};
  return {V, Mask.countr_zero(), Mask.getActiveBits(), Right, false};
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

  bool vanishes(const Product &Key, unsigned Width) const {
    for (const auto &F : Key)
      Width -= F.second;
    return Shift + Units.countr_zero() >= Width;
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
  bool CheckingBands = false;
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
    uint32_t lowPart(unsigned Start) const {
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
    // Position locates the corner in the source words. Only the bits actually
    // shifted out of the operands have to be restored by the coefficient.
    uint64_t Position = 0, Shift = 0;
    unsigned Copies = 1;

    // A field kept in place contributes low zero bits to the product.
    // Only the remaining coefficient bits can affect the result.
    unsigned coefficientBits(unsigned Width) const {
      return Width - unsigned(Position - Shift);
    }

    // Verify K * Copies << Shift across every observable limb. Use a single
    // reusable row only when the multiplier cannot be folded into Shift.
    bool matches(Literal K, Literal C, size_t Words, uint64_t Last,
                 llvm::SmallVectorImpl<uint64_t> &Scaled) const {
      constexpr auto Block = limits::kWideMaskBlockLimbs;
      Literal Scale = K;
      unsigned Power = Shift;
      if (std::has_single_bit(Copies)) {
        Power += std::countr_zero(Copies);
      } else if (K.Data.empty()) {
        Scale.Unit = Copies;
      } else {
        Scaled.resize_for_overwrite(Words);
        llvm::APInt::tcMultiplyPart(Scaled.data(), K.Data.data(), Copies, 0,
                                    Words, Words, false);
        Scale.Data = Scaled;
      }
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

    bool addCorners(llvm::ArrayRef<SymRef> Axes, llvm::ArrayRef<Run> Runs,
                    unsigned Live, Counts &Balance, WorkBudget &Budget) const {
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
        Balance[Key] += Sign;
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
      return Add(Add, 0, Position, Copies);
    }
  };

  // When different words are split at unrelated boundaries, every
  // aligned product covers a box of bit positions. With a common scale
  // K, expand its endpoints with signed counts instead of a full-width
  // coefficient at every corner. Neighbouring boxes need not use the
  // same cuts in the other coordinates.
  SymRef joinBands(llvm::ArrayRef<SymRef> Terms) {
    constexpr size_t Degree = Band::Degree;
    llvm::SmallVector<Band, 4> Bands;
    llvm::SmallVector<SymRef, Degree + 1> Axes;
    SymRef Origin;
    constexpr auto Block = limits::kWideMaskBlockLimbs;
    const size_t Blocks = llvm::divideCeil(Words, Block);
    size_t Work = Terms.size() * (1 + Blocks);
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
    const size_t Storage = Terms.size() * sizeof(Band) + sizeof(RunsByMask) +
                           sizeof(ViewsByOperand);
    if (Bytes < Storage || !Budget.canConsume(Work))
      return {};
    auto Masked = [&](SymRef V) {
      return Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
             Ctx.isConst(Ctx.operand(V, 0));
    };
    auto Shifted = [&](SymRef V) {
      return (Ctx.op(V) == SymOp::LShr || Ctx.op(V) == SymOp::AShr) &&
             Ctx.isConst(Ctx.operand(V, 1));
    };
    auto ReadMask = [&](SymRef V, Slice &F) {
      auto Mask = Ctx.operand(V, 0);
      auto &Run = RunsByMask[Mask.index() % RunsByMask.size()];
      if (Run.Bits != Mask) {
        Work += Blocks;
        unsigned Begin, End;
        if (!Budget.canConsume(Work) ||
            !maskInterval(Ctx.constWords(Mask), Begin, End))
          return false;
        Run = {Mask, Begin, End};
      }
      F.Begin = std::max(F.Begin, Run.Begin);
      F.End = std::min(F.End, Run.End);
      return true;
    };
    // Walk from the product to the source. [Begin, End) stays in
    // the current operand's coordinates; Right records only discarded
    // low bits. A mask can clip either end at any stage.
    auto Read = [&](SymRef V) -> Slice {
      auto &Hit = ViewsByOperand[V.index() % ViewsByOperand.size()];
      if (Hit.Value == V)
        return Hit.Field;
      // The first mask/shift or extend/extract pair is one field read.
      // Bound deeper chains even when they repeatedly change width.
      if (!Budget.canConsume(++Work))
        return {};
      Slice F{V, 0, Width, 0, false};
      Slice Whole = F;
      unsigned Depth = 0;
      while (true) {
        auto Node = F.Word;
        auto Op = Ctx.op(Node);
        if (Masked(Node)) {
          if (!ReadMask(Node, F)) {
            if (Ctx.width(Node) == Width || !Budget.canConsume(Work))
              return {};
            break;
          }
        } else if (Op == SymOp::ZExt || Op == SymOp::SExt) {
          const auto Source = Ctx.operand(Node, 0);
          const auto W = Ctx.width(Source);
          if (Op == SymOp::SExt && F.End > W)
            break;
          // A plain extension of a narrow input is itself a valid
          // product axis. Keep it if no full-width source emerges.
          if (Ctx.width(Node) == Width)
            Whole = F;
          F.End = std::min(F.End, W);
        } else if (Op == SymOp::Extract) {
          if (Ctx.width(Ctx.operand(Node, 0)) > Width)
            break;
          const auto Offset = Ctx.node(Node).Aux;
          F.Begin += Offset;
          F.End += Offset;
          F.Right += Offset;
        } else if (Shifted(Node)) {
          const auto W = Ctx.width(Node);
          const unsigned N = Ctx.constWords(Ctx.operand(Node, 1)).front();
          // Restoring this shift puts sign fill outside the result
          // only at full width. Narrow sign bits can still be live.
          if (Op == SymOp::AShr && W < Width && F.End > W - N)
            break;
          if (F.Begin >= W - N)
            return {};
          F.Begin += N;
          F.End = std::min(F.End, W - N) + N;
          F.Right += N;
        } else
          break;
        if (F.Begin >= F.End || (++Depth > 2 && !Budget.canConsume(++Work)))
          return {};
        F.Word = Ctx.operand(Node, Op == SymOp::And ? 1 : 0);
      }
      if (Ctx.width(F.Word) != Width)
        F = Whole;
      Hit = {V, F};
      return F;
    };
    size_t Corners = 0, MaxFields = 0;
    unsigned LastCut = 0;
    bool CoversTop = false, InPlace = false;
    // Read an identical leading run of whole operands as one block.
    // If it differs, classify those operands normally for this row.
    llvm::ArrayRef<SymRef> Prefix;
    Bands.reserve(Terms.size());
    for (auto T : Terms) {
      if (Ctx.op(T) != SymOp::Mul || unscaled(T).size() > Degree)
        return {};
      llvm::SmallVector<Slice, Degree> Fields;
      auto Factors = unscaled(T);
      if (!Prefix.empty() && Factors.take_front(Prefix.size()).equals(Prefix)) {
        ++Work;
        for (auto V : Prefix)
          Fields.push_back({V, 0, Width, 0, false});
        Factors = Factors.drop_front(Prefix.size());
      }
      SymRef Previous;
      size_t Partial = 0;
      for (auto V : Factors) {
        if (V == Previous) {
          Fields.push_back(Fields.back());
        } else {
          auto F = Read(V);
          if (!F.Word || F.Begin >= F.End)
            return {};
          Fields.push_back(F);
          Previous = V;
        }
        Partial += Fields.back().Word != V;
      }
      if (Bands.empty()) {
        size_t N = 0;
        while (N < Fields.size() && Fields[N].Word == Factors[N])
          ++N;
        Prefix = Factors.take_front(N);
      }
      MaxFields = std::max(Partial, MaxFields);
      Corners += size_t(1) << Partial;
      // Unsplit factors are full-width intervals. Another cell may
      // partition the very same word, even within a repeated power.
      llvm::sort(Fields, [](const Slice &A, const Slice &B) {
        return A.Word < B.Word;
      });
      if (Bands.empty()) {
        for (auto F : Fields)
          Axes.push_back(F.Word);
      } else if (Fields.size() != Axes.size())
        return {};
      auto &B = Bands.emplace_back();
      bool Top = true;
      for (auto [I, F] : llvm::enumerate(Fields)) {
        if (F.Word != Axes[I] || Ctx.width(F.Word) != Width)
          return {};
        B.Begin[I] = F.Begin;
        B.End[I] = F.End;
        B.Position += F.Begin;
        B.Shift += F.Right;
        if (F.End != Width) {
          Top = false;
          LastCut = std::max(LastCut, F.End);
        }
      }
      CoversTop |= Top;
      InPlace |= B.Position != B.Shift;
      if (!B.Position) {
        if (Origin)
          return {};
        Origin = T;
      }
    }
    if (!Origin || MaxFields < 2)
      return {};
    // A product of repeated words has no distinguished order within
    // each run. A compiler can therefore collect several permutations
    // of one cell, even if other cells use unrelated cuts.
    llvm::SmallVector<Band::Run, Degree / 2> Runs;
    unsigned Permutations = 1;
    for (unsigned I = 0, J; I < Axes.size(); I = J) {
      for (J = I + 1; J < Axes.size() && Axes[J] == Axes[I]; ++J)
        Permutations *= J - I + 1;
      if (J > I + 1)
        Runs.emplace_back(I, J);
    }
    Band::Counts Balance;
    constexpr size_t Entry =
        sizeof(decltype(Balance)::value_type) + 4 * sizeof(void *);
    if (Corners > (Bytes - Storage) / Entry ||
        !Budget.canConsume(Work + Terms.size()))
      return {};
    const auto K = coefficient(Origin);
    const unsigned Zeros = K.trailingZeros();
    const unsigned Live = Width - Zeros;
    // At the last cut in every word, only a cell reaching the top on
    // every axis can contribute. If that point is live but uncovered,
    // leave the budget for partial factoring rather than expanding it.
    if (!CoversTop && uint64_t(LastCut) * Axes.size() < Live)
      return {};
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
    bool Scratch = false;
    for (auto [I, T] : llvm::enumerate(Terms)) {
      auto &B = Bands[I];
      const auto C = coefficient(T);
      if (B.Position >= Live) {
        // A complete grid may retain dead high cells. Check the actual
        // scale, not the one predicted by an assumed reconstruction.
        if (B.Position - B.Shift + C.trailingZeros() < Width)
          return {};
        continue;
      }
      const unsigned S = B.Shift;
      if (!Runs.empty()) {
        B.Copies = (C.lowPart(S + Zeros) * Inverse) &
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
      const auto J = S / 64;
      const auto Mask = llvm::maskTrailingOnes<uint64_t>(
          std::min(64u, B.coefficientBits(Width) - 64 * J));
      if (((C.limb(J) ^ (K.shifted(J, S) * B.Copies)) & Mask) != 0)
        return {};
    }
    if (InPlace &&
        (Residue & llvm::maskTrailingOnes<uint64_t>(std::min(64u, Live))))
      return {};
    if ((Scratch &&
         Words * sizeof(uint64_t) > Bytes - Storage - Corners * Entry) ||
        !Budget.canConsume(Work + Terms.size()))
      return {};
    Budget.consume(Work);
    llvm::SmallVector<uint64_t, 4> Scaled;
    Balance[Band::Point{}] = -1;
    for (auto [I, T] : llvm::enumerate(Terms)) {
      auto &B = Bands[I];
      if (B.Position >= Live)
        continue;
      if (T != Origin) {
        const unsigned Bits = B.coefficientBits(Width);
        const auto N = llvm::APInt::getNumWords(Bits);
        const auto Last = llvm::maskTrailingOnes<uint64_t>(Bits - 64 * (N - 1));
        if (!B.matches(K, coefficient(T), N, Last, Scaled))
          return {};
      }
      if (!B.addCorners(Axes, Runs, Live, Balance, Budget))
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
    if (Ctx.isConst(Ctx.operand(Origin, 0)))
      Axes.push_back(Ctx.operand(Origin, 0));
    return Ctx.mkMul(Axes);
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
                                    const SquareProducts &Row, SymRef MaskedLow,
                                    size_t Work, size_t Space, bool IsSigned) {
    const auto MaskWords = MaskedLow ? Ctx.constWords(Ctx.operand(MaskedLow, 0))
                                     : llvm::ArrayRef<uint64_t>{};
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
      if (!MaskWords.empty()) {
        const unsigned Count =
            64 * I < A ? std::min<size_t>(64, A - 64 * I) : 0;
        if (MaskWords[I] != llvm::maskTrailingOnes<uint64_t>(Count))
          return false;
      }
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
        (!MaskWords.empty() && A / 64 != Words - 1 &&
         !Matches(A / 64, UINT64_MAX)))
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

  // With Y = L + S and S = 2^a M + 2^b H, start with K*Y^2.
  // The M^2 diagonal fixes the remaining weight of S^2. Only M^2
  // contributes to that upper square when a+b reaches the width.
  // Read the two mixed coefficients directly, including any imbalance,
  // instead of expanding the entire sum into products of suffixes.
  SymRef joinSquares(llvm::ArrayRef<SymRef> Terms, bool &SignedMiddle) {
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
      if (Width <= 64 && !Even)
        continue;
      for (size_t I = Width <= 64 ? 2 : 1; I < Ops.size(); ++I) {
        auto V = Ops[I];
        if (V != Ops[I - 1])
          continue;
        // A repeated masked field can be read directly. Its mask
        // still has to match every limb in the coefficient pass.
        if (Width > 64 && Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
            Ctx.isConst(Ctx.operand(V, 0))) {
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
    if (!Middle)
      return {};
    auto E = Ctx.operand(Middle, 0), Word = Ctx.operand(E, 0);
    const unsigned A = Ctx.node(E).Aux, B = A + Ctx.width(E);
    const bool IsSigned = Ctx.op(Middle) == SymOp::SExt;
    if ((IsSigned && Width > 64) || Ctx.width(Word) != Width ||
        A >= Width - A || (IsSigned && B < Width - A) || B == Width)
      return {};
    // Pay for the operand index and one streamed row. When the low
    // mask is not already available it needs a separate construction.
    // The signed case additionally builds three suffixes and weights.
    if (MaskedLow && (SeveralMasks || Ctx.operand(MaskedLow, 1) != Word))
      MaskedLow = {};
    const size_t Passes = IsSigned ? 10 : 1 + size_t(!MaskedLow);
    const size_t Work = Edges + Terms.size() + Passes * Words;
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
    SymRef High;
    llvm::SmallVector<SymRef, 8> Rest;
    auto IsHigh = [&](SymRef V) {
      if ((Ctx.op(V) != SymOp::AShr && Ctx.op(V) != SymOp::LShr) ||
          Ctx.operand(V, 0) != Word)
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
            if (!Row.LowHigh && IsHigh(Other)) {
              Row.LowHigh = T;
              High = Other;
              continue;
            }
          }
        }
      }
      Rest.push_back(T);
    }
    auto Residual = Row.LowSquare && (Row.LowMiddle || !IsSigned)
                        ? squareRow(A, B, Row, MaskedLow, Work, Space, IsSigned)
                        : std::nullopt;
    if (!Residual) {
      // An incomplete row can still share its literal factors. Prefer
      // that reading when the general expansion cannot even budget one
      // coefficient per node. A missing common diagonal needs separate
      // factor passes; a live high square opens the full triangle.
      if (Width > 64 || Row.HighSquare) {
        auto Sum = Ctx.mkAdd(Terms);
        const size_t Visits = Row.LowSquare ? std::max(Words, kFactorPasses)
                                            : Words * kFactorPasses;
        if (Budget.available() / Visits < readingCost(Ctx, Sum))
          return factor(Sum);
      }
      return {};
    }
    const auto &[U, V, Aligned, UnequalSquares] = *Residual;
    if (!High)
      High = Ctx.mkAShr(Word, Ctx.mkConst(Width, B));
    auto Scale = Ctx.operand(Row.LowSquare, 0);
    if (!Ctx.isConst(Scale))
      Scale = Ctx.mkOne(Width);
    SignedMiddle = IsSigned;
    if (IsSigned) {
      if (auto Full =
              signedSquare(Word, Low, A, B, Ctx.constValue(Scale), U, V))
        return joinSquareTail(Common, Rest, Full, Low, Ctx.mkZero(Width));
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
      // When there is no L*M term, keep the two squares apart and
      // retain L*H verbatim, even when its sign fill is observable.
      if (!Row.LowMiddle) {
        auto L = Ctx.mkMul(Scale, Low);
        if (Row.LowHigh) {
          auto D = Ctx.operand(Row.LowHigh, 0);
          L = Ctx.mkAdd(L, Ctx.isConst(D) ? Ctx.mkMul(D, High) : High);
        }
        Full =
            Ctx.mkAdd(Ctx.mkMul(L, Low), Square(Diagonal.ashr(2 * A), Upper));
        return joinSquareTail(Common, Rest, Full, Low, Ctx.mkZero(Width));
      }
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
    return joinSquareTail(Common, Rest, Full, Low, R);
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
        for (auto T : llvm::to_vector(Ctx.operands(R))) {
          Common.push_back(T);
          Shared.push_back(Ctx.mkMul(Common));
          Common.pop_back();
        }
        Common.push_back(Full);
        return Ctx.mkAdd(Ctx.mkMul(Common),
                         Ctx.mkMul(Low, factor(Ctx.mkAdd(Shared))));
      }
      if (Shared.size() > 1) {
        auto Factors = llvm::to_vector(Common);
        Factors.push_back(R);
        Common.push_back(Full);
        auto Folded = Ctx.mkAdd(Ctx.mkMul(Factors), factor(Ctx.mkAdd(Shared)));
        Other.push_back(Ctx.mkMul(Low, Folded));
        Other.push_back(Ctx.mkMul(Common));
        return Ctx.mkAdd(Other);
      }
    }
    auto Inner = Ctx.mkAdd(Full, Ctx.mkMul(Low, R));
    if (auto Scale = outerScale(Full); Scale && Scale == outerScale(R))
      Inner = factor(Inner, 0, true);
    Common.push_back(Inner);
    auto Body = Ctx.mkMul(Common);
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
    if (!F.Word || F.Begin != D || F.Right != D || F.End != Width)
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
        if (!Field.Word || Field.Begin != Field.Right ||
            Field.End != Field.Begin + Width - D ||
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
    for (auto T : Terms) {
      if (Ctx.op(T) != SymOp::Mul)
        return {};
      auto Ops = unscaled(T);
      if (Wrapped && Ops.size() == 1) {
        auto Ext = Ops.front();
        if (Ctx.op(Ext) != SymOp::ZExt && Ctx.op(Ext) != SymOp::SExt)
          return {};
        auto P = Ctx.operand(Ext, 0);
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
      }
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
      if (!F.Word || F.Begin || F.Signed || F.Right || F.End == Width ||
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
    uint64_t Seen = 0, Repeated = 0;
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
        const auto Bit = uint64_t(1) << (V.index() % 64);
        Repeated |= Seen & Bit;
        Seen |= Bit;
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
    if (!Budget.canConsume(Edges + 2) || Bytes < Storage)
      return E;

    // Equal factors sort by their run length. The first run gives the
    // largest exponent that can be taken from every selected product.
    llvm::sort(Keys, [](Run A, Run B) {
      return std::pair(A.Value, A.Copies) < std::pair(B.Value, B.Copies);
    });
    using Group = llvm::ArrayRef<Run>;
    llvm::SmallVector<Group, 1 + limits::kMaxSliceProductFactors> Divisor;
    Group Best;
    Group Pending(Keys);
    while (!Pending.empty()) {
      auto V = Pending.front().Value;
      auto Matches = Pending.take_while([V](Run K) { return K.Value == V; });
      Pending = Pending.drop_front(Matches.size());
      if (Matches.size() < 2)
        continue;
      if (Matches.size() == ProductCount)
        Divisor.push_back(Matches);
      if (Matches.size() > Best.size() ||
          (Matches.size() == Best.size() &&
           readingCost(Ctx, V) > readingCost(Ctx, Best.front().Value)))
        Best = Matches;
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
    if (Divisor.empty())
      Divisor.push_back(Best);
    llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Factors;
    for (auto G : Divisor) {
      const unsigned N = G.front().Copies;
      Factors.append(N, G.front().Value);
      for (auto K : G)
        Remove[K.Index] |= Bits(N) << K.Offset;
    }
    size_t Work = Edges;
    for (auto K : Best)
      Work +=
          std::max<size_t>(1, Ctx.numOperands(Terms[K.Index]) - Factors.size());
    if (!Budget.canConsume(Work))
      return E;
    Budget.consume(Work);
    Bytes -= Storage;
    llvm::SmallVector<SymRef, 8> Rest, Quotients;
    auto Original = llvm::to_vector(Terms);
    for (auto [I, T] : llvm::enumerate(Original)) {
      if (!Remove[I]) {
        Rest.push_back(T);
        continue;
      }
      auto Ops = Ctx.operands(T);
      llvm::SmallVector<SymRef, 1 + limits::kMaxSliceProductFactors> Q;
      for (unsigned Keep = Bits(Ops.size()) & ~Remove[I]; Keep;
           Keep &= Keep - 1)
        Q.push_back(Ops[std::countr_zero(Keep)]);
      Quotients.push_back(Q.empty() ? Ctx.mkOne(Ctx.width(E)) : Ctx.mkMul(Q));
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

  // Read a shifted window from the original source, but never cross
  // the boundary into padding or replicated sign bits. An inner power
  // of two is removable only if the window also misses its low zeros.
  SymRef projectDigit(SymRef E) {
    if (Ctx.op(E) != SymOp::Extract)
      return E;
    auto Word = Ctx.operand(E, 0);
    const unsigned Len = Ctx.width(E);
    unsigned Low = Ctx.node(E).Aux;
    if ((Ctx.op(Word) == SymOp::LShr || Ctx.op(Word) == SymOp::AShr) &&
        Ctx.isConst(Ctx.operand(Word, 1))) {
      const unsigned N = Ctx.constWords(Ctx.operand(Word, 1)).front();
      if (N > Ctx.width(Word) - Low - Len)
        return E;
      Low += N;
      Word = Ctx.operand(Word, 0);
    } else if (!Low || !scaledAtom(Ctx, Word))
      return E;
    if (scaledAtom(Ctx, Word)) {
      auto Units = llvm::APInt::getNumWords(Ctx.width(Word));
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
    auto Product = projectFactors(Body, false);
    return Product == Body ? Ext : Ctx.rebuild(Ext, {Product});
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
        if (!Budget.canConsume(N))
          return Body;
        Budget.consume(N);
        Bytes -= N * sizeof(SymRef);
        auto Ops = Ctx.operands(Body);
        Values.assign(Ops.begin(), Ops.end());
      }
      Values[I] = Individual ? Ctx.rebuild(F, {D}) : D;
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
    return Ctx.mkMul(Values);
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
      if (Budget.canConsume(Words + Ctx.numOperands(T))) {
        Budget.consume(Words + Ctx.numOperands(T));
        auto Live = Width - Ctx.constValue(Scale).countr_zero();
        if (Live <= 2)
          T = reducePowers(T, Live);
      }
    }
    return factor(Ctx.mkAdd(Terms), 0, IncludeScales);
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
              unsigned Power, unsigned Zeros, bool Negative,
              unsigned Copies = 1) {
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
    unsigned Right = 0;
    llvm::SmallVector<SymRef, limits::kMaxSliceProductFactors> Combined;
    if (!Shared.empty()) {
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
        Views.try_emplace(V.index(), F);
      }
      if (F.Right >= Width - Right)
        return false;
      Right += F.Right;
      Split |= F.Begin != 0;
      Fields.push_back(F);
    }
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
    auto Candidate =
        stripProductExtensions(Ctx, Root, Budget, Opts.MaxTableBytes);
    if (Candidate == Root ||
        readingScore(Ctx, Candidate) >= readingScore(Ctx, Root))
      return Root;
    if (!Budget.unlimited() && directProduct(Ctx, Candidate))
      Status = ProductFold::Complete;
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
    Status = ProductFold::Complete;
    return Candidate;
  };
  const bool Local = !CanSolve();
  auto FactorOriginal = [&] {
    return Sum.factorOriginal(Originals, Local && Width <= 64);
  };
  if (!Wrapped && !HasIsolated && !Budget.unlimited() &&
      Terms.size() <= limits::kStructuralFactorMaxTerms) {
    // A diagonal inside a higher power is not necessarily a separate
    // square. Try a complete reconstruction before factoring a subrow.
    bool SignedMiddle = false;
    const bool AllPartial = Partial.count() == Originals.size();
    const bool SeveralFields =
        AllPartial && Terms.size() <= limits::kMaxQuadraticRowTerms &&
        Ctx.op(Originals.front()) == SymOp::Mul &&
        llvm::count_if(Sum.unscaled(Originals.front()),
                       [&](SymRef V) { return isSliceFactor(Ctx, V); }) > 2;
    auto Joined =
        SeveralFields ? SymRef{} : Sum.joinSquares(Originals, SignedMiddle);
    if (!Joined && AllPartial) {
      auto Product = Sum.joinBands(Originals);
      if (Product && Better(Product, Root)) {
        Status = ProductFold::Bands;
        return Product;
      }
    }
    if (SeveralFields)
      Joined = Sum.joinSquares(Originals, SignedMiddle);
    // Exposing a signed borrow may cost more than sharing a common
    // low digit. Compare the two while there is room for another scan.
    if (Joined && SignedMiddle &&
        readingCost(Ctx, Joined) >=
            llvm::divideCeil(Cost, limits::kSignedSquareRevisitCostDivisor) &&
        (!Local || Budget.available() >= Cost)) {
      auto Original = llvm::to_vector(Originals);
      auto Folded = Sum.factorOriginal(Original, false, !Local);
      if (Better(Folded, Joined))
        Joined = Folded;
    }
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
    if (!Partial[I] || (Local && hasOpaqueCoordinate(Ctx, T))) {
      Result.push_back(T);
      continue;
    }
    const auto Count = Sum.Corrections.size();
    if (!Sum.add(T))
      return !CanSolve() ? Finish(FactorOriginal()) : Root;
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
    if (Scale.vanishes(Key, Width))
      Scale.Units.clearAllBits();
    else if (++Kept > Sum.Products)
      return Direct || (!Budget.unlimited() && !HasCorrections)
                 ? Finish(FactorOriginal())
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
    if (Local && Tightened) {
      auto Compact = Ctx.mkAdd(Originals);
      if (Better(Compact, Candidate))
        return Finish(Sum.factor(Compact));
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
      return Finish(FactorOriginal());
    return Root;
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
