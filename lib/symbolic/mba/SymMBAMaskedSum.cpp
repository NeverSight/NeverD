//===- SymMBAMaskedSum.cpp - Weighted literal-mask sums -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Normalize and independently certify weighted bitwise views of opaque words.

#include "Limits.h"
#include "SymMBADetail.h"

#include "neverd/symbolic/SymWordProof.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>
#include <vector>

namespace neverd::symbolic::detail {
namespace {

bool smallCoefficientTable(unsigned Width) {
  const uint64_t Limbs = uint64_t(Width) * llvm::APInt::getNumWords(Width);
  return Limbs <= limits::kDenseMaskCoefficientBytes / sizeof(uint64_t);
}

class MaskResources {
  WorkBudget &Work;
  size_t Bytes;

public:
  MaskResources(WorkBudget &Work, size_t Bytes) : Work(Work), Bytes(Bytes) {}

  size_t remainingBytes() const { return Bytes; }

  bool charge(size_t Units, size_t Storage = 0) {
    if (Storage > Bytes || !Work.canConsume(Units))
      return false;
    Work.consume(Units);
    Bytes -= Storage;
    return true;
  }

  bool array(size_t Count, size_t ElementBytes) {
    return (!ElementBytes || Count <= Bytes / ElementBytes) &&
           charge(Count, Count * ElementBytes);
  }

  bool product(size_t A, size_t B) {
    return (!A || B <= std::numeric_limits<size_t>::max() / A) && charge(A * B);
  }

  std::optional<llvm::APInt> scaled(const llvm::APInt &Scale,
                                    const llvm::APInt &Value) {
    const size_t Words = Scale.getNumWords();
    if (smallCoefficientTable(Scale.getBitWidth()))
      return product(Words, Words) ? std::optional(Scale * Value)
                                   : std::nullopt;
    if (!charge(3 * Words))
      return std::nullopt;
    if (Scale.isAllOnes())
      return -Value;
    if (Scale.isIntN(64))
      return Value * Scale.getZExtValue();
    if (Value.isIntN(64))
      return Scale * Value.getZExtValue();
    // A sign-extended native coefficient still needs just one limb pass.
    // Take its magnitude in unsigned arithmetic, including INT64_MIN.
    if (Scale.isSignedIntN(64))
      return -(Value * -uint64_t(Scale.getSExtValue()));
    if (Value.isSignedIntN(64))
      return -(Scale * -uint64_t(Value.getSExtValue()));
    return product(Words, Words) ? std::optional(Scale * Value) : std::nullopt;
  }
};

// Visit each set position once, charging the scan and its word operations.
// APInt clears unused bits in its last word, including for non-native widths.
template <typename Fn>
bool visitMaskBits(const llvm::APInt &Mask, MaskResources &Resources,
                   size_t WorkPerBit, Fn Visit) {
  for (unsigned W = 0; W < Mask.getNumWords(); ++W) {
    uint64_t Bits = Mask.getRawData()[W];
    if (!Resources.charge(1 + std::popcount(Bits) * WorkPerBit))
      return false;
    while (Bits) {
      if (!Visit(64 * W + std::countr_zero(Bits)))
        return false;
      Bits &= Bits - 1;
    }
  }
  return true;
}

struct MaskTerm {
  SymRef Original;
  llvm::APInt Coefficient;
  llvm::APInt Mask;
};

struct CoefficientLess {
  bool operator()(const llvm::APInt &A, const llvm::APInt &B) const {
    return A.ult(B);
  }
};

bool isLiteralView(const SymContext &Ctx, SymRef R) {
  if (Ctx.op(R) == SymOp::Not)
    return true;
  return (Ctx.op(R) == SymOp::And || Ctx.op(R) == SymOp::Or ||
          Ctx.op(R) == SymOp::Xor) &&
         Ctx.numOperands(R) >= 2 && Ctx.isConst(Ctx.operand(R, 0));
}

struct BitwiseView {
  SymRef Carrier;
  llvm::APInt Zero, One;
};

// Compose unary literal maps from the outside in. The two words describe
// each output bit when the corresponding carrier bit is zero or one.
// Arithmetic inside the remaining carrier is opaque.
std::optional<BitwiseView> collectView(SymContext &Ctx, SymRef R,
                                       MaskResources &Resources) {
  const unsigned Width = Ctx.width(R);
  const size_t Words = (size_t(Width) + 63) / 64;
  BitwiseView View{R, llvm::APInt(Width, 0), llvm::APInt::getAllOnes(Width)};
  for (unsigned Depth = 0; isLiteralView(Ctx, View.Carrier); ++Depth) {
    if (Depth == ::neverd::symbolic::detail::limits::kMaxMaskedSumViewDepth ||
        !Resources.charge(1 + Words, 64 + 2 * Words * 8))
      return std::nullopt;
    const auto Op = Ctx.op(View.Carrier);
    if (Op == SymOp::Not) {
      std::swap(View.Zero, View.One);
      View.Carrier = Ctx.operand(View.Carrier, 0);
      continue;
    }
    const auto Ops = Ctx.operands(View.Carrier);
    if (!Resources.array(Ops.size(), 2 * sizeof(SymRef)))
      return std::nullopt;
    auto Literal = Ctx.constValue(Ops[0]);
    llvm::SmallVector<SymRef, 8> Inputs(Ops.begin() + 1, Ops.end());
    if (Op == SymOp::And) {
      View.One = (View.One & Literal) | (View.Zero & ~Literal);
      View.Carrier = Ctx.mkAnd(Inputs);
    } else if (Op == SymOp::Or) {
      View.Zero = (View.One & Literal) | (View.Zero & ~Literal);
      View.Carrier = Ctx.mkOr(Inputs);
    } else {
      auto Zero = (View.Zero & ~Literal) | (View.One & Literal);
      View.One = (View.One & ~Literal) | (View.Zero & Literal);
      View.Zero = std::move(Zero);
      View.Carrier = Ctx.mkXor(Inputs);
    }
  }
  return View;
}

// A constant left shift is stored as a product with a power of two.
unsigned maskCarrierShift(const SymContext &Ctx, SymRef Word,
                          MaskResources &Resources) {
  if (Ctx.op(Word) != SymOp::Mul || Ctx.numOperands(Word) != 2 ||
      !Ctx.isConst(Ctx.operand(Word, 0)))
    return 0;
  const auto Limbs = Ctx.constWords(Ctx.operand(Word, 0));
  const uint64_t Low = Limbs.front();
  if (Limbs.size() == 1 || (Low & (Low - 1)))
    return std::has_single_bit(Low) ? std::countr_zero(Low) : 0;
  if (!Resources.charge(Limbs.size() - 1))
    return 0;
  unsigned Shift = std::countr_zero(Low);
  bool Found = Low != 0;
  for (size_t I = 1; I < Limbs.size(); ++I) {
    if (!Limbs[I])
      continue;
    if (Found || !std::has_single_bit(Limbs[I]))
      return 0;
    Shift = 64 * I + std::countr_zero(Limbs[I]);
    Found = true;
  }
  return Found ? Shift : 0;
}

struct CheckedMaskView {
  llvm::APInt Zero, One;
  // Position in the output minus position in the input. Width is a constant.
  unsigned Shift;
};

// This checker does not use collectView or the candidate's coefficient table.
// Establish the pointwise grammar recursively, then evaluate its two Boolean
// assignments using full-width bitwise operations. Checking arbitrary
// arithmetic at zero/ones would not establish that grammar.
std::optional<CheckedMaskView> checkBitwiseView(const SymContext &Ctx, SymRef R,
                                                SymRef Carrier,
                                                MaskResources &Resources,
                                                unsigned Depth = 0) {
  const unsigned Width = Ctx.width(Carrier);
  const size_t Words = (size_t(Width) + 63) / 64;
  if (Depth == ::neverd::symbolic::detail::limits::kMaxMaskedSumViewDepth ||
      Ctx.width(R) != Width || !Resources.charge(1 + Words, 64 + 2 * Words * 8))
    return std::nullopt;
  if (R == Carrier)
    return CheckedMaskView{llvm::APInt(Width, 0),
                           llvm::APInt::getAllOnes(Width), 0};
  if (Ctx.isConst(R))
    return CheckedMaskView{Ctx.constValue(R), Ctx.constValue(R), Width};
  const auto Op = Ctx.op(R);
  if (Op == SymOp::Mul && Ctx.numOperands(R) == 2 &&
      Ctx.operand(R, 1) == Carrier) {
    if (unsigned Shift = maskCarrierShift(Ctx, R, Resources))
      return CheckedMaskView{llvm::APInt(Width, 0),
                             llvm::APInt::getHighBitsSet(Width, Width - Shift),
                             Shift};
  }
  if (Op == SymOp::Not) {
    auto Child =
        checkBitwiseView(Ctx, Ctx.operand(R, 0), Carrier, Resources, Depth + 1);
    if (!Child)
      return std::nullopt;
    return CheckedMaskView{~Child->Zero, ~Child->One, Child->Shift};
  }
  if (Op != SymOp::And && Op != SymOp::Or && Op != SymOp::Xor)
    return std::nullopt;
  auto Ops = Ctx.operands(R);
  if (!Resources.charge(Ops.size()))
    return std::nullopt;
  // Canonical n-ary construction flattens literal XOR/AND/OR around a carrier.
  if (Ctx.op(Carrier) == Op && Ctx.isConst(Ops[0]) &&
      Ops.drop_front() == Ctx.operands(Carrier)) {
    const auto &K = Ctx.constValue(Ops[0]);
    if (Op == SymOp::And)
      return CheckedMaskView{llvm::APInt(Width, 0), K, 0};
    if (Op == SymOp::Or)
      return CheckedMaskView{K, llvm::APInt::getAllOnes(Width), 0};
    return CheckedMaskView{K, ~K, 0};
  }
  auto Zero =
      Op == SymOp::And ? llvm::APInt::getAllOnes(Width) : llvm::APInt(Width, 0);
  auto One = Zero;
  unsigned Shift = Width;
  for (SymRef Child : Ops) {
    auto Value = checkBitwiseView(Ctx, Child, Carrier, Resources, Depth + 1);
    if (!Value)
      return std::nullopt;
    if (Value->Shift != Width) {
      if (Shift != Width && Shift != Value->Shift)
        return std::nullopt;
      Shift = Value->Shift;
    }
    if (Op == SymOp::And) {
      Zero &= Value->Zero;
      One &= Value->One;
    } else if (Op == SymOp::Or) {
      Zero |= Value->Zero;
      One |= Value->One;
    } else {
      Zero ^= Value->Zero;
      One ^= Value->One;
    }
  }
  return CheckedMaskView{std::move(Zero), std::move(One), Shift};
}

// Carry mask memberships through independent unsigned counts on the two
// sides of the equality, including any weight on the emitted expression.
std::optional<bool> equalMaskMultiplicities(llvm::ArrayRef<MaskTerm> Terms,
                                            unsigned Width,
                                            MaskResources &Resources) {
  if (Terms.size() <= 4 || Width <= 64)
    return std::nullopt;
  const size_t StorageWords = llvm::APInt::getNumWords(Width);
  if (!Resources.charge(StorageWords, StorageWords * sizeof(uint64_t)))
    return std::nullopt;
  const auto &Weight = Terms.front().Coefficient;
  const auto Opposite = -Weight;
  struct Input {
    const uint64_t *Mask;
    unsigned Shift;
    bool Negative;
    unsigned char End = 0;
  };
  llvm::SmallVector<Input, 16> Inputs;
  unsigned Trailing = Weight.countr_zero();
  size_t Depth = std::bit_width(Terms.size());
  if (llvm::all_of(Terms, [&](const MaskTerm &T) {
        return T.Coefficient == Weight || T.Coefficient == Opposite;
      })) {
    if (!Resources.array(Terms.size(), sizeof(Input)))
      return std::nullopt;
    for (const auto &T : Terms)
      Inputs.push_back({T.Mask.getRawData(), 0, T.Coefficient != Weight});
  } else {
    // Compare unsigned counts on the two sides of the actual emitted
    // equality. A common power of two lowers the observable precision;
    // the remaining signed coefficients need not share an odd factor.
    if (!Resources.product(StorageWords, Terms.size()))
      return std::nullopt;
    for (const auto &T : Terms)
      Trailing = std::min(Trailing, T.Coefficient.countr_zero());
    uint64_t MaxCount = 0;
    for (const auto &T : Terms) {
      const auto Scale = T.Coefficient.abs();
      if (Scale.isZero())
        continue;
      if (Scale.getActiveBits() - Trailing > 64)
        return std::nullopt;
      const auto Units = Scale.extractBitsAsZExtValue(
          std::min(64u, Width - Trailing), Trailing);
      if (Units > UINT64_MAX - MaxCount ||
          !Resources.array(std::popcount(Units), sizeof(Input)))
        return std::nullopt;
      MaxCount += Units;
      for (auto Bits = Units; Bits; Bits &= Bits - 1)
        Inputs.push_back({T.Mask.getRawData(), unsigned(std::countr_zero(Bits)),
                          T.Coefficient.isNegative()});
    }
    Depth = std::bit_width(MaxCount);
  }
  const unsigned Live = Width - Trailing;
  if (!Live)
    return true;
  const size_t Words = llvm::APInt::getNumWords(Live);
  using Counts = std::array<uint64_t, 2>;
  // Add low weights first. No carry can pass the sum of all weights
  // already admitted on that side. Count two plane passes (initialize
  // and compare), then the mask read and reachable carries of each input.
  if (Depth > std::bit_width(Terms.size()))
    llvm::sort(Inputs,
               [](const auto &A, const auto &B) { return A.Shift < B.Shift; });
  std::array<uint64_t, 2> Capacity{};
  size_t Visits = 2 * Depth;
  for (auto &Field : Inputs) {
    auto &Bound = Capacity[Field.Negative];
    Bound += uint64_t{1} << Field.Shift;
    Field.End = static_cast<unsigned char>(std::bit_width(Bound));
    Visits = llvm::SaturatingAdd(Visits, size_t(Field.End - Field.Shift + 1));
  }
  if (!Resources.product(Words, Visits) ||
      !Resources.array(Depth, sizeof(Counts)))
    return std::nullopt;
  size_t I = 0;
  // In these complete limbs, every bit observes every count plane. Keep
  // the scalar ripple for the high, partially observable columns and when
  // there is no room for a larger temporary table.
  using Block = std::array<uint64_t, limits::kMaskCountBlockLimbs>;
  using BlockCounts = std::array<Block, 2>;
  constexpr size_t Lanes = std::tuple_size_v<Block>;
  const size_t Complete = Live >= Depth ? (Live - Depth + 1) / 64 : 0;
  if (Complete >= Lanes && Depth * (sizeof(BlockCounts) - sizeof(Counts)) <=
                               Resources.remainingBytes()) {
    llvm::SmallVector<BlockCounts, 8> Planes(Depth);
    for (; I + Lanes <= Complete; I += Lanes) {
      llvm::fill(Planes, BlockCounts{});
      for (const auto &Field : Inputs) {
        Block Carry;
        std::copy_n(Field.Mask + I, Lanes, Carry.begin());
        for (unsigned J = Field.Shift; J < Field.End; ++J) {
          auto &Plane = Planes[J][Field.Negative];
          for (size_t Lane = 0; Lane < Lanes; ++Lane) {
            const uint64_t Next = Plane[Lane] & Carry[Lane];
            Plane[Lane] ^= Carry[Lane];
            Carry[Lane] = Next;
          }
        }
      }
      if (llvm::any_of(Planes,
                       [](const BlockCounts &P) { return P[0] != P[1]; }))
        return false;
    }
  }
  llvm::SmallVector<Counts, 8> Planes(Depth);
  for (; I != Words; ++I) {
    llvm::fill(Planes, Counts{});
    for (const auto &Field : Inputs) {
      uint64_t Carry = Field.Mask[I];
      for (size_t J = Field.Shift; Carry; ++J) {
        auto &Plane = Planes[J][Field.Negative];
        const uint64_t Next = Plane & Carry;
        Plane ^= Carry;
        Carry = Next;
      }
    }
    // At input bit B only the low Live-B count bits can affect the result.
    // This also handles equal counts modulo a partial top limb.
    const unsigned Left = Live - unsigned(64 * I);
    for (size_t J = 0; J != std::min<size_t>(Depth, Left); ++J) {
      const auto Bits = llvm::maskTrailingOnes<uint64_t>(
          std::min(64u, Left - static_cast<unsigned>(J)));
      if ((Planes[J][0] ^ Planes[J][1]) & Bits)
        return false;
    }
  }
  return true;
}

// Read a proposed equality independently of the coefficient-group builder.
// Sums, constant scaling and pointwise bitwise views of this exact carrier are
// affine in its individual bits. Other words must cancel by exact identity.
bool proveMaskIdentity(const SymContext &Ctx, SymRef Before, SymRef After,
                       SymRef Carrier, MaskResources &Resources) {
  const unsigned Width = Ctx.width(Carrier);
  const size_t Words = Width / 64 + (Width % 64 != 0);
  const size_t EntryBytes = 128 + 3 * Words * sizeof(uint64_t);
  struct Item {
    SymRef Expr;
    llvm::APInt Scale;
  };
  if (!Resources.array(2, EntryBytes))
    return false;
  std::vector<Item> Work{{Before, llvm::APInt(Width, 1)},
                         {After, llvm::APInt::getAllOnes(Width)}};
  std::vector<MaskTerm> Terms;
  std::map<uint32_t, llvm::APInt> Residuals;
  llvm::APInt Constant(Width, 0);
  auto append = [&](llvm::APInt Scale, llvm::APInt Mask) {
    if (!Resources.charge(Words, EntryBytes))
      return false;
    Terms.push_back({{}, std::move(Scale), std::move(Mask)});
    return true;
  };
  auto residual = [&](SymRef R, const llvm::APInt &Scale) {
    if (!Resources.charge(Words, EntryBytes))
      return false;
    auto [It, Added] = Residuals.try_emplace(R.index(), Width, 0);
    It->second += Scale;
    return true;
  };
  auto bitwise = [&](SymRef R, const llvm::APInt &Scale) {
    auto Value = checkBitwiseView(Ctx, R, Carrier, Resources);
    if (!Value)
      return residual(R, Scale);
    const auto &[Zero, One, Shift] = *Value;
    auto Offset = Resources.scaled(Scale, Zero);
    if (!Offset)
      return false;
    Constant += *Offset;
    auto Positive = One & ~Zero, Negative = Zero & ~One;
    auto appendBoth = [&](const llvm::APInt &Weight) {
      return (Positive.isZero() || append(Weight, std::move(Positive))) &&
             (Negative.isZero() || append(-Weight, std::move(Negative)));
    };
    if (Shift && Shift != Width) {
      if (!Resources.charge(3 * Words))
        return false;
      Positive.lshrInPlace(Shift);
      Negative.lshrInPlace(Shift);
      return appendBoth(Scale.shl(Shift));
    }
    return appendBoth(Scale);
  };
  while (!Work.empty()) {
    Item Current = std::move(Work.back());
    Work.pop_back();
    SymRef R = Current.Expr;
    if (!Resources.charge(1 + Words) || Ctx.width(R) != Width)
      return false;
    if (R == Carrier) {
      if (!append(Current.Scale, llvm::APInt::getAllOnes(Width)))
        return false;
      continue;
    }
    if (Ctx.isConst(R)) {
      auto Offset = Resources.scaled(Current.Scale, Ctx.constValue(R));
      if (!Offset)
        return false;
      Constant += *Offset;
      continue;
    }
    auto Ops = Ctx.operands(R);
    if (Ctx.op(R) == SymOp::Add) {
      if (!Resources.array(Ops.size(), EntryBytes))
        return false;
      for (SymRef Operand : Ops)
        Work.push_back({Operand, Current.Scale});
    } else if (Ctx.op(R) == SymOp::Mul && Ctx.isConst(Ops[0])) {
      // A top-level sum pushes a unit scale onto every term. Read a
      // literal multiplier directly instead of multiplying it by one.
      if (Ops.size() == 2 && Current.Scale.isOne()) {
        if (!Resources.charge(Words, EntryBytes))
          return false;
        Work.push_back({Ops[1], Ctx.constValue(Ops[0])});
        continue;
      }
      auto Scale = Resources.scaled(Current.Scale, Ctx.constValue(Ops[0]));
      if (!Scale)
        return false;
      if (Ops.size() == 2) {
        if (!Resources.charge(0, EntryBytes))
          return false;
        Work.push_back({Ops[1], std::move(*Scale)});
      } else {
        // The canonical builder flattens K * (x * y) into K * x * y.
        // Match all factors exactly; unrelated products remain unsupported.
        if (!Resources.charge(Ops.size()))
          return false;
        if (Ctx.op(Carrier) == SymOp::Mul &&
            Ops.drop_front() == Ctx.operands(Carrier)) {
          if (!append(*Scale, llvm::APInt::getAllOnes(Width)))
            return false;
        } else if (!residual(R, Current.Scale)) {
          return false;
        }
      }
    } else if (Ctx.op(R) == SymOp::And && Ops.size() >= 2 &&
               Ctx.isConst(Ops[0])) {
      auto Inputs = Ops.drop_front();
      if (!Resources.charge(Inputs.size()))
        return false;
      const bool SameCarrier =
          (Inputs.size() == 1 && Inputs[0] == Carrier) ||
          (Ctx.op(Carrier) == SymOp::And && Inputs == Ctx.operands(Carrier));
      // A literal shift moved inside an AND observes the original carrier
      // one position lower. Inspect both the actual mask and the full scalar.
      if (!SameCarrier && Inputs.size() == 1 &&
          Ctx.op(Inputs[0]) == SymOp::Mul && Ctx.numOperands(Inputs[0]) == 2 &&
          Ctx.operand(Inputs[0], 1) == Carrier &&
          Ctx.isConst(Ctx.operand(Inputs[0], 0))) {
        if (!Resources.charge(3 * Words))
          return false;
        const auto Factor = Ctx.constValue(Ctx.operand(Inputs[0], 0));
        if (Factor.isPowerOf2()) {
          const auto Shift = Factor.logBase2();
          if (!append(Current.Scale.shl(Shift),
                      Ctx.constValue(Ops[0]).lshr(Shift)))
            return false;
          continue;
        }
      }
      if (!(SameCarrier
                ? append(std::move(Current.Scale), Ctx.constValue(Ops[0]))
                : bitwise(R, Current.Scale)))
        return false;
    } else if (Ctx.op(R) == SymOp::Not || Ctx.op(R) == SymOp::Or ||
               Ctx.op(R) == SymOp::Xor) {
      if (!bitwise(R, Current.Scale))
        return false;
    } else if (!residual(R, Current.Scale)) {
      return false;
    }
  }
  if (!Constant.isZero())
    return false;
  for (const auto &[Index, Coefficient] : Residuals)
    if (!Resources.charge(Words) || !Coefficient.isZero())
      return false;
  if (auto Equal = equalMaskMultiplicities(Terms, Width, Resources))
    return *Equal;
  // A word is the sum of its one-bit basis vectors. The certified grammar
  // above distributes over that sum, even when arithmetic carries occur.
  // Check the actual shifted contribution, including its modular overflow,
  // instead of trusting the synthesizer's unshifted coefficient buckets.
  llvm::APInt Active(Width, 0);
  for (const auto &Term : Terms) {
    if (!Resources.charge(Words))
      return false;
    Active |= Term.Mask;
  }
  if (!smallCoefficientTable(Width) && Active.popcount() > Terms.size()) {
    // Bits with identical membership in every term have the same unshifted
    // difference D. If D * 2^First vanishes, it also vanishes at every higher
    // bit in that class, including disconnected runs and a partial top word.
    if (!Resources.charge(Words, 3 * Words * sizeof(uint64_t)))
      return false;
    while (!Active.isZero()) {
      if (!Resources.charge(3 * Words))
        return false;
      const unsigned First = Active.countr_zero();
      auto Same = Active;
      llvm::APInt Difference(Width, 0);
      for (const auto &Term : Terms) {
        if (!Resources.charge(1 + 2 * Words))
          return false;
        if (Term.Mask[First]) {
          Same &= Term.Mask;
          Difference += Term.Coefficient;
        } else {
          Same &= ~Term.Mask;
        }
      }
      if (Difference.countr_zero() < Width - First)
        return false;
      Active ^= Same;
    }
    return true;
  }
  return visitMaskBits(Active, Resources, Words, [&](unsigned Bit) {
    llvm::APInt Difference(Width, 0);
    for (const auto &Term : Terms) {
      if (!Resources.charge(1 + Words))
        return false;
      if (Term.Mask[Bit])
        Difference += Term.Coefficient.shl(Bit);
    }
    return Difference.isZero();
  });
}

// Independently inspect the generated missing bits. Interned operands can
// establish the full-width mask and inverse carrier without comparing limbs.
// A builder-folded spelling still needs its two bitwise truth values.
bool isMissingUnionBits(const SymContext &Ctx, SymRef Missing, SymRef Mask,
                        SymRef Word, MaskResources &Proof) {
  if (Ctx.op(Missing) == SymOp::And && Ctx.numOperands(Missing) == 2 &&
      Ctx.operand(Missing, 0) == Mask) {
    const auto Inverse = Ctx.operand(Missing, 1);
    if (Ctx.op(Inverse) == SymOp::Not && Ctx.operand(Inverse, 0) == Word)
      return Proof.charge(3);
  }
  auto View = checkBitwiseView(Ctx, Missing, Word, Proof);
  const auto Words = llvm::APInt::getNumWords(Ctx.width(Word));
  return View && (View->Shift == 0 || View->Shift == Ctx.width(Word)) &&
         Proof.charge(2 * Words) && View->Zero == Ctx.constValue(Mask) &&
         View->One.isZero();
}

using MaskDigit = llvm::SmallVector<uint64_t, 4>;

SymRef buildMaskDigits(SymContext &Ctx, SymRef E, SymRef Carrier,
                       const llvm::APInt &K, unsigned Live,
                       llvm::MutableArrayRef<MaskDigit> Digits,
                       MaskResources &Resources, WorkBudget &Budget,
                       MaskSumView *View, bool DisjointDigits) {
  const unsigned Width = Ctx.width(E);
  const size_t Words = llvm::APInt::getNumWords(Width);
  // A coefficient of two can also be read as the overlap of two unit
  // fields. Sharing those bits with an existing unit field removes a multiply.
  const bool Share =
      Digits.size() > 2 && K.isOne() && !Digits[0].empty() &&
      !Digits[2].empty() &&
      Budget.canConsume(
          Digits[2].size() +
          Words * llvm::count_if(Digits,
                                 [](const auto &D) { return !D.empty(); })) &&
      Resources.charge(Digits[2].size()) &&
      (DisjointDigits ||
       llvm::none_of(llvm::zip(Digits[0], Digits[2]), [](const auto &Pair) {
         return (std::get<0>(Pair) & std::get<1>(Pair)) != 0;
       }));
  if (Share) {
    if (Digits[0].size() < Digits[2].size())
      Digits[0].resize(Digits[2].size());
    for (size_t I = 0; I != Digits[2].size(); ++I)
      Digits[0][I] |= Digits[2][I];
  }

  llvm::SmallVector<SymRef, 4> Terms;
  for (unsigned D = 0; D != Digits.size(); ++D) {
    if (Digits[D].empty())
      continue;
    if (!Resources.charge(Words))
      return E;
    const llvm::APInt Mask(Width, Digits[D]);
    const unsigned Shift = Share && D == 2 ? 0 : D / 2;
    auto Field = Mask.isMask(Live - Shift)
                     ? Carrier
                     : Ctx.mkAnd(Carrier, Ctx.mkConst(Mask));
    const auto Weight = K.shl(Shift);
    Terms.push_back(Ctx.mkMul(Ctx.mkConst(D % 2 ? -Weight : Weight), Field));
  }
  auto Candidate = Terms.empty() ? Ctx.mkZero(Width) : Ctx.mkAdd(Terms);
  if (readingScore(Ctx, Candidate) >= readingScore(Ctx, E))
    return E;
  if (View)
    View->Carrier = Carrier;
  return Candidate;
}

// Fold two consecutive limbs together. Both halves share one set of field
// descriptors, one carry tree and one output-table extension per digit.
using MaskCountPair = std::array<uint64_t, 2>;

// A full adder consumes two masks and the low parity accumulated so far.
// Each emitted carry contributes twice as much as the input row.
template <typename Read, typename CarryTable>
auto reduceMaskPlane(size_t Count, Read ReadMask, CarryTable &Carries) {
  using Block = typename CarryTable::value_type;
  Block Parity = Count % 2 ? ReadMask(Count - 1) : Block{};
  for (size_t T = 0; T != Count / 2; ++T) {
    const auto A = ReadMask(2 * T), B = ReadMask(2 * T + 1);
    for (size_t Lane = 0; Lane != Parity.size(); ++Lane) {
      const auto Either = A[Lane] ^ B[Lane];
      Carries[T][Lane] = (A[Lane] & B[Lane]) | (Parity[Lane] & Either);
      Parity[Lane] ^= Either;
    }
  }
  return Parity;
}

struct CountedField {
  const uint64_t *Mask;
  SymRef Scale;
  int8_t Flip = 0;
};

struct MaskWeightRow {
  const uint64_t *Mask;
  unsigned Shift;
  int8_t Flip;
};

struct MaskWeightGroup {
  uint64_t Units;
  MaskDigit Positive, Negative;
};

// Positive and Negative initially contain the unassigned positions.
// Intersect with the bit planes of the two target counts in parallel.
template <typename Block>
void matchMaskGroup(const MaskWeightGroup &Field, uint64_t Offset,
                    llvm::ArrayRef<Block> Planes, unsigned Left,
                    Block &Positive, Block &Negative) {
  constexpr size_t Lanes = std::tuple_size_v<Block>;
  const unsigned Depth = Planes.size();
  const uint64_t Plus = Offset + Field.Units;
  const uint64_t Minus = Offset - Field.Units;
  // A target outside the count range must not match its truncated
  // residue on a fully observable column. Test unsigned wrap separately
  // because the count can occupy all 64 planes.
  if (Left > Depth) {
    if (Plus < Offset || !llvm::isUIntN(Depth, Plus))
      Positive.fill(0);
    if (Minus > Offset)
      Negative.fill(0);
  }
  // Only the final Depth-1 bits can match more than one count.
  // Save each of them at its last observable plane. They straddle
  // at most two limbs because the count fits in a native word.
  std::array<uint64_t, 2> ExtraPositive{}, ExtraNegative{};
  const bool Partial = Left < Lanes * 64 + Depth - 1;
  for (unsigned J = 0; J != Depth; ++J) {
    const uint64_t P = -((Plus >> J) & 1), N = -((Minus >> J) & 1);
    for (size_t Lane = 0; Lane != Lanes; ++Lane) {
      Positive[Lane] &= ~(Planes[J][Lane] ^ P);
      Negative[Lane] &= ~(Planes[J][Lane] ^ N);
    }
    if (Partial && J < Left && Left - J <= Lanes * 64) {
      const auto Bit = Left - J - 1;
      const auto Lane = Bit / 64;
      const auto Mask = uint64_t{1} << (Bit % 64);
      ExtraPositive[Lane % ExtraPositive.size()] |= Positive[Lane] & Mask;
      ExtraNegative[Lane % ExtraNegative.size()] |= Negative[Lane] & Mask;
    }
  }
  if (Partial) {
    const size_t CountWords =
        std::min<size_t>(Lanes, llvm::APInt::getNumWords(Left));
    // A residue may extend an existing sign. Do not open a new sign
    // (and pay for an XOR and bias) on a merely partial match.
    auto active = [](uint64_t V) { return V != 0; };
    const bool HasPositive =
        !Field.Positive.empty() || llvm::any_of(Positive, active);
    const bool HasNegative =
        !Field.Negative.empty() || llvm::any_of(Negative, active);
    for (size_t Lane = CountWords > 1 ? CountWords - 2 : 0; Lane < CountWords;
         ++Lane) {
      if (HasPositive)
        Positive[Lane] |= ExtraPositive[Lane % ExtraPositive.size()];
      if (HasNegative)
        Negative[Lane] |= ExtraNegative[Lane % ExtraNegative.size()];
      Negative[Lane] &= ~Positive[Lane];
    }
  }
}

template <size_t Lanes>
bool collectMaskGroups(llvm::ArrayRef<MaskWeightRow> Rows,
                       llvm::ArrayRef<size_t> Sizes, unsigned Live,
                       uint64_t Offset, size_t MaxGroups, size_t ExtraBytes,
                       MaskResources &Resources,
                       llvm::SmallVectorImpl<MaskWeightGroup> &Groups) {
  using Block = std::array<uint64_t, Lanes>;
  const size_t Words = llvm::APInt::getNumWords(Live);
  const unsigned Depth = Sizes.size();
  if (!Resources.product(llvm::divideCeil(Words, Lanes), Rows.size()) ||
      !Resources.charge(0, sizeof(Block) * (Depth + Rows.size() / 2)))
    return false;
  llvm::SmallVector<Block, 1> Carries(Rows.size() / 2), Planes(Depth);
  for (size_t I = 0; I < Words; I += Lanes) {
    const size_t CountWords = std::min(Lanes, Words - I);
    size_t Begin = 0, Incoming = 0;
    const unsigned Left = Live - unsigned(64 * I);
    Block Remaining{};
    for (unsigned J = 0; J < Depth; ++J) {
      const size_t Count = Incoming + Sizes[J];
      Planes[J] = reduceMaskPlane(
          Count,
          [&](size_t T) -> Block {
            if (T < Incoming)
              return Carries[T];
            const auto &F = Rows[Begin + (T - Incoming)];
            Block Values{};
            if (CountWords == Lanes)
              std::copy_n(F.Mask + I, Lanes, Values.begin());
            else
              std::copy_n(F.Mask + I, CountWords, Values.begin());
            for (auto &Value : Values)
              Value ^= uint64_t(F.Flip);
            return Values;
          },
          Carries);
      Begin += Sizes[J];
      Incoming = Count / 2;
      const uint64_t Zero = -((Offset >> J) & 1);
      // Count bit J is observable at b exactly when b+J < Live.
      // A column with no observable difference never needs a field.
      const unsigned Bits = Left > J ? Left - J : 0;
      const auto Whole = std::min<size_t>(Lanes, Bits / 64);
      for (size_t Lane = 0; Lane != Whole; ++Lane)
        Remaining[Lane] |= Planes[J][Lane] ^ Zero;
      if (Whole != Lanes && Bits % 64)
        Remaining[Whole] |= (Planes[J][Whole] ^ Zero) &
                            llvm::maskTrailingOnes<uint64_t>(Bits % 64);
    }

    // Infer the next magnitude from one unmatched position. Check the
    // complete counts at every other position before accepting either sign.
    for (size_t G = 0;; ++G) {
      auto It = llvm::find_if(Remaining, [](uint64_t V) { return V != 0; });
      if (It == Remaining.end())
        break;
      if (G && !Resources.charge(Depth))
        return false;
      if (G == Groups.size()) {
        if (G >= MaxGroups ||
            !Resources.charge(Depth, sizeof(MaskWeightGroup) +
                                         sizeof(MaskSumView::Field) +
                                         2 * sizeof(SymRef)))
          return false;
        const size_t Lane = It - Remaining.begin();
        const unsigned Bit = std::countr_zero(*It);
        uint64_t Count = 0;
        for (unsigned J = 0; J != Depth; ++J)
          Count |= ((Planes[J][Lane] >> Bit) & 1) << J;
        Groups.push_back(
            {Count < Offset ? Offset - Count : Count - Offset, {}, {}});
      }
      auto &Group = Groups[G];
      Block Positive = Remaining, Negative = Remaining;
      matchMaskGroup(Group, Offset, llvm::ArrayRef(Planes), Left, Positive,
                     Negative);
      auto store = [&](MaskDigit &Mask, uint64_t Bits, unsigned Lane) {
        if (!Bits)
          return true;
        if (Mask.empty()) {
          if ((G || !Group.Positive.empty() || !Group.Negative.empty()) &&
              !Resources.charge(Words, ExtraBytes))
            return false;
          Mask.resize(Words);
        }
        Mask[I + Lane] = Bits;
        return true;
      };
      for (unsigned Lane = 0; Lane != CountWords; ++Lane) {
        auto P = Positive[Lane], N = Negative[Lane];
        Remaining[Lane] &= ~(P | N);
        if (!store(Group.Positive, P, Lane) || !store(Group.Negative, N, Lane))
          return false;
      }
    }
  }
  return true;
}

// At each input bit the sum has a scalar coefficient. For multiples of K,
// insert each field at each occupied binary plane of its weight. Complementing
// the negative fields adds a fixed offset N. Read the surviving magnitudes
// from the counts themselves: the GCD of the inputs need not survive.
SymRef foldMixedMaskField(SymContext &Ctx, SymRef E, SymRef Carrier,
                          llvm::MutableArrayRef<CountedField> Fields,
                          MaskResources &Resources, MaskSumView *View) {
  const unsigned Width = Ctx.width(E);
  // The normalized mask can be short while the scalar and its absolute
  // value still occupy the full word width.
  if (!Resources.charge(0,
                        4 * sizeof(uint64_t) * llvm::APInt::getNumWords(Width)))
    return E;
  auto value = [&](SymRef S) {
    return S ? Ctx.constValue(S) : llvm::APInt(Width, 1);
  };
  llvm::sort(Fields,
             [](const auto &A, const auto &B) { return A.Scale < B.Scale; });
  llvm::APInt K = llvm::APInt::getAllOnes(Width);
  unsigned Zeros = Width;
  uint64_t CommonOdd = 0;
  bool SmallOddParts = true;
  for (size_t I = 0; I != Fields.size(); ++I) {
    if (I && Fields[I].Scale == Fields[I - 1].Scale)
      continue;
    auto Magnitude = value(Fields[I].Scale).abs();
    const unsigned T = Magnitude.countr_zero();
    Zeros = std::min(Zeros, T);
    if (Magnitude.getActiveBits() - T > 64)
      SmallOddParts = false;
    else if (SmallOddParts)
      CommonOdd = std::gcd(CommonOdd, Magnitude.extractBitsAsZExtValue(
                                          std::min(64u, Width - T), T));
    if (Magnitude.ult(K))
      K = std::move(Magnitude);
  }
  // The surviving unit need not occur in the input: oppositely signed
  // coefficients such as 3 and 2 can hide it. Keep full-width dyadic
  // multiples when their common odd part exceeds one native word.
  if (SmallOddParts)
    K = llvm::APInt(Width, CommonOdd).shl(Zeros);
  else
    Zeros = K.countr_zero();
  const unsigned Live = Width - Zeros;
  const size_t Words = llvm::APInt::getNumWords(Live);
  llvm::SmallVector<MaskWeightRow, 16> Rows;
  std::array<size_t, std::numeric_limits<uint64_t>::digits> Sizes{};
  uint64_t Total = 0, Offset = 0, Units = 0;
  int8_t Flip = 0;
  for (size_t I = 0; I < Fields.size(); ++I) {
    const auto &F = Fields[I];
    if (!I || F.Scale != Fields[I - 1].Scale) {
      const auto Coeff = value(F.Scale);
      const auto Magnitude = Coeff.abs();
      const unsigned Trailing = Magnitude.countr_zero();
      if (Trailing < Zeros)
        return E;
      const unsigned Shift = Trailing - Zeros;
      if (Shift >= std::numeric_limits<uint64_t>::digits)
        return E;
      uint64_t Odd = 1;
      if (SmallOddParts) {
        const auto Part = Magnitude.extractBitsAsZExtValue(
            std::min(64u, Width - Trailing), Trailing);
        Odd = Part / CommonOdd;
        if (Odd > (UINT64_MAX >> Shift))
          return E;
      } else if (K.shl(Shift) != Magnitude) {
        return E;
      }
      Units = Odd << Shift;
      Flip = Coeff.isNegative() ? -1 : 0;
    }
    const uint64_t Room = UINT64_MAX - Total;
    if (Units > Room)
      return E;
    uint64_t Same = Units, Opposed = 0;
    // A nearly full binary coefficient can use fewer rows as a power of
    // two minus its missing units (for example, 7 = 8 - 1). The offset
    // counts these actual rows, including the one with the reversed sign.
    const uint64_t Upper = llvm::NextPowerOf2(Units);
    const uint64_t Missing = Upper - Units;
    if (Upper && 1 + std::popcount(Missing) < std::popcount(Units) &&
        Upper <= Room && Missing <= Room - Upper) {
      Same = Upper;
      Opposed = Missing;
    }
    if (!Resources.array(std::popcount(Same) + std::popcount(Opposed),
                         sizeof(MaskWeightRow)))
      return E;
    Total += Same + Opposed;
    Offset += Flip ? Same : Opposed;
    auto append = [&](uint64_t Bits, int8_t Sign) {
      for (; Bits; Bits &= Bits - 1) {
        const unsigned Shift = std::countr_zero(Bits);
        ++Sizes[Shift];
        Rows.push_back({F.Mask, Shift, Sign});
      }
    };
    append(Same, Flip);
    append(Opposed, static_cast<int8_t>(~Flip));
  }
  llvm::sort(Rows,
             [](const auto &A, const auto &B) { return A.Shift < B.Shift; });
  // Counts that differ by a multiple of 2^Live have the same coefficient
  // everywhere. In particular, narrow input literals can already have
  // wrapped before their common divisor is known.
  const unsigned Depth = std::min<unsigned>(Live, std::bit_width(Total));
  if (Live == Depth)
    Offset &= llvm::maskTrailingOnes<uint64_t>(Live);
  if (!Resources.array(Fields.size(), sizeof(CountedField)) ||
      !Resources.array(Words, 2 * sizeof(uint64_t)) ||
      !Resources.charge(0, Depth * sizeof(size_t)))
    return E;
  llvm::SmallVector<MaskWeightGroup, 2> Groups;
  // Keep the small carry table for short masks and tight storage budgets.
  constexpr size_t Wide = limits::kWideMaskBlockLimbs;
  const size_t Blocks = Depth + Rows.size() / 2;
  const bool UseWide = Words >= Wide && Blocks <= Resources.remainingBytes() /
                                                      (Wide * sizeof(uint64_t));
  const auto Collect =
      UseWide ? collectMaskGroups<Wide>
              : collectMaskGroups<limits::kSynthesisMaskBlockLimbs>;
  if (!Collect(Rows, llvm::ArrayRef(Sizes).take_front(Depth), Live, Offset,
               Fields.size(), (Words + 2 * K.getNumWords()) * sizeof(uint64_t),
               Resources, Groups))
    return E;
  MaskSumView Signed;
  Signed.Carrier = Carrier;
  for (auto &Group : Groups) {
    const auto Magnitude = Group.Units == 1 ? K : K * Group.Units;
    const bool Negate = Group.Positive.empty();
    auto &Mask = Negate ? Group.Negative : Group.Positive;
    MaskSumView::Field Field;
    if (!Negate && !Group.Negative.empty()) {
      Field.NegativeBits = Ctx.mkConst(llvm::APInt(Width, Group.Negative));
      for (size_t I = 0; I != Words; ++I)
        Mask[I] |= Group.Negative[I];
    }
    const llvm::APInt Bits(Width, Mask);
    if (!Bits.isMask(Width - Magnitude.countr_zero()))
      Field.Mask = Ctx.mkConst(Bits);
    Field.Scale = Ctx.mkConst(Negate ? -Magnitude : Magnitude);
    Signed.Fields.push_back(Field);
  }
  // If two fields cover the word, expose the first scale on the whole
  // carrier and pay only the difference on the second field. Its mask is
  // disjoint from the first field's sign bits.
  if (Signed.Fields.size() == 2) {
    auto &A = Signed.Fields[0], &B = Signed.Fields[1];
    if (B.NegativeBits && !A.NegativeBits)
      std::swap(A, B);
    if (!B.NegativeBits && A.Mask && B.Mask && Resources.charge(Words) &&
        (Ctx.constValue(A.Mask) | Ctx.constValue(B.Mask)).isMask(Live)) {
      A.Mask = {};
      B.Scale = Ctx.mkConst(Ctx.constValue(B.Scale) - Ctx.constValue(A.Scale));
    }
  }
  const auto Candidate = Signed.apply(Ctx, Carrier);
  if (readingScore(Ctx, Candidate) >= readingScore(Ctx, E))
    return E;
  if (View)
    *View = std::move(Signed);
  return Candidate;
}

// Anchor the signed-column fold on an actual shifted literal view. The
// common flat case has at most an outer flip and a selection over the shift.
// Once anchored, collectView reads the complete literal map of every term.
SymRef foldAlignedMaskFields(SymContext &Ctx, SymRef E, WorkBudget &Budget,
                             size_t MaxBytes, MaskSumView *View) {
  const auto Ops = Ctx.operands(E);
  if (!Budget.canConsume(Ops.size()))
    return E;
  const unsigned Width = Ctx.width(E);
  const size_t Words = llvm::APInt::getNumWords(Width);
  MaskResources Resources(Budget, MaxBytes);
  auto unscale = [&](SymRef Term, SymRef &Scale) {
    if (Ctx.op(Term) == SymOp::Mul && Ctx.numOperands(Term) == 2 &&
        Ctx.isConst(Ctx.operand(Term, 0))) {
      Scale = Ctx.operand(Term, 0);
      return Ctx.operand(Term, 1);
    }
    return Term;
  };
  SymRef Carrier;
  for (SymRef Term : Ops) {
    SymRef Outer;
    auto R = unscale(Term, Outer);
    for (unsigned I = 0; I < 2 && isLiteralView(Ctx, R); ++I) {
      if (Ctx.op(R) == SymOp::Not)
        R = Ctx.operand(R, 0);
      else if (Ctx.numOperands(R) == 2)
        R = Ctx.operand(R, 1);
      else
        break;
      if (maskCarrierShift(Ctx, R, Resources)) {
        Carrier = Ctx.operand(R, 1);
        break;
      }
    }
    if (Carrier)
      break;
  }
  // Account for the fixed full-width scratch before creating the zero
  // assignment, the accumulated bias and the two directional masks.
  if (!Carrier || !Resources.array(Ops.size(), sizeof(SymRef)) ||
      !Resources.charge(0, 7 * Words * sizeof(uint64_t)))
    return E;
  // DAG construction may reallocate the operand pool. Gather mask words in
  // owned APInts, then expose their storage only after the list is complete.
  llvm::SmallVector<SymRef, 8> Summands(Ops);
  llvm::SmallVector<std::pair<llvm::APInt, SymRef>, 16> Rows;
  llvm::APInt Bias(Width, 0);
  auto append = [&](llvm::APInt Mask, const llvm::APInt &Coefficient) {
    if (Mask.isZero() || Coefficient.isZero())
      return true;
    if (!Resources.charge(Words, sizeof(CountedField) + sizeof(Rows[0]) +
                                     2 * Words * sizeof(uint64_t)))
      return false;
    Rows.emplace_back(std::move(Mask), Ctx.mkConst(Coefficient));
    return true;
  };
  for (auto Term : Summands) {
    if (Ctx.isConst(Term)) {
      if (!Resources.charge(Words))
        return E;
      Bias += Ctx.constValue(Term);
      continue;
    }
    SymRef Outer;
    auto R = unscale(Term, Outer);
    auto Map = collectView(Ctx, R, Resources);
    if (!Map)
      return E;
    unsigned Shift = 0;
    if (Map->Carrier != Carrier) {
      Shift = maskCarrierShift(Ctx, Map->Carrier, Resources);
      if (!Shift || Ctx.operand(Map->Carrier, 1) != Carrier)
        return E;
    }
    if (!Resources.charge(6 * Words))
      return E;
    auto Coefficient = Outer ? Ctx.constValue(Outer) : llvm::APInt(Width, 1);
    if (!Map->Zero.isZero()) {
      auto Offset = Resources.scaled(Coefficient, Map->Zero);
      if (!Offset)
        return E;
      Bias += *Offset;
    }
    Coefficient <<= Shift;
    if (!append((Map->One & ~Map->Zero).lshr(Shift), Coefficient) ||
        !append((Map->Zero & ~Map->One).lshr(Shift), -Coefficient))
      return E;
  }
  if (Rows.empty())
    return E;
  llvm::SmallVector<CountedField, 16> Fields;
  for (const auto &[Mask, Scale] : Rows)
    Fields.push_back({Mask.getRawData(), Scale});
  MaskSumView Result;
  auto Folded = foldMixedMaskField(Ctx, E, Carrier, Fields, Resources, &Result);
  if (Folded == E)
    return E;
  if (!Bias.isZero()) {
    Result.Bias = Ctx.mkConst(Bias);
    Folded = Ctx.mkAdd(Result.Bias, Folded);
    if (readingScore(Ctx, Folded) >= readingScore(Ctx, E))
      return E;
  }
  if (View)
    *View = std::move(Result);
  return Folded;
}

SymRef foldMaskCounts(SymContext &Ctx, SymRef E, WorkBudget &Budget,
                      size_t MaxBytes, MaskSumView *View) {
  const auto Ops = Ctx.operands(E);
  if (!Budget.canConsume(Ops.size()) ||
      Ops.size() > MaxBytes / (sizeof(CountedField) + sizeof(MaskCountPair)))
    return E;

  const unsigned Width = Ctx.width(E);
  const size_t Words = llvm::APInt::getNumWords(Width);
  llvm::SmallVector<CountedField, 8> Fields;
  SymRef Carrier, First, OtherScale;
  bool HasOther = false, MultipleScales = false;
  for (SymRef R : Ops) {
    SymRef Scale;
    if (Ctx.op(R) == SymOp::Mul && Ctx.numOperands(R) == 2 &&
        Ctx.isConst(Ctx.operand(R, 0))) {
      Scale = Ctx.operand(R, 0);
      R = Ctx.operand(R, 1);
    }
    if (Ctx.op(R) != SymOp::And || Ctx.numOperands(R) != 2 ||
        !Ctx.isConst(Ctx.operand(R, 0)))
      return E;
    const auto Word = Ctx.operand(R, 1);
    if (Fields.empty()) {
      Carrier = Word;
      First = Scale;
    }
    if (Word != Carrier)
      return E;
    if (Scale != First) {
      MultipleScales |= HasOther && Scale != OtherScale;
      OtherScale = Scale;
      HasOther = true;
    }
    Fields.push_back({Ctx.constWords(Ctx.operand(R, 0)).data(), Scale,
                      static_cast<int8_t>(Scale == First ? 0 : -1)});
  }
  if (!HasOther)
    return E;
  auto value = [&](SymRef Scale) {
    return Scale ? Ctx.constValue(Scale) : llvm::APInt(Width, 1);
  };
  MaskResources Resources(Budget, MaxBytes);
  if (MultipleScales)
    return foldMixedMaskField(Ctx, E, Carrier, Fields, Resources, View);
  auto K = value(First);
  if (-K != value(OtherScale))
    return foldMixedMaskField(Ctx, E, Carrier, Fields, Resources, View);
  if (K.isNegative()) {
    K.negate();
    for (auto &F : Fields)
      F.Flip = ~F.Flip;
  }
  const unsigned Negatives =
      llvm::count_if(Fields, [](const CountedField &F) { return F.Flip != 0; });
  const unsigned Live = Width - K.countr_zero();
  const size_t LiveWords = llvm::APInt::getNumWords(Live);
  const unsigned Depth = std::bit_width(static_cast<unsigned>(Fields.size()));
  // One field visit supplies both limbs to the same full adder. Charge the
  // scan before reading any mask words and reserve storage for emitted digits.
  if (!Resources.array(Fields.size(),
                       sizeof(CountedField) + sizeof(MaskCountPair)) ||
      !Resources.product(llvm::divideCeil(LiveWords, size_t(2)),
                         Fields.size()) ||
      !Resources.charge(0, (Depth * 2) * sizeof(MaskDigit)))
    return E;

  llvm::SmallVector<MaskCountPair, 8> Carries(Fields.size() / 2);
  llvm::SmallVector<MaskDigit, 8> Masks(2 * Depth);
  for (size_t I = 0; I < LiveWords; I += 2) {
    // At an odd tail the repeated limb is outside the live width and is
    // discarded below. This keeps both reads within the literal's storage.
    const size_t Next = std::min(I + 1, LiveWords - 1);
    auto readField = [&](size_t T) -> MaskCountPair {
      const auto &F = Fields[T];
      return {F.Mask[I] ^ F.Flip, F.Mask[Next] ^ F.Flip};
    };
    size_t Count = Fields.size();
    auto Parity = reduceMaskPlane(Count, readField, Carries);
    std::array<MaskCountPair, std::numeric_limits<unsigned>::digits> Difference;
    MaskCountPair Sign{};
    for (unsigned J = 0; J != Depth; ++J) {
      // Complementing each negative mask adds one at every position.
      // Subtract their count. The final borrow is the sign of each column.
      const bool Offset = (Negatives >> J) & 1;
      for (size_t Lane = 0; Lane != Parity.size(); ++Lane) {
        const auto P = Parity[Lane];
        Difference[J][Lane] = (Offset ? ~P : P) ^ Sign[Lane];
        Sign[Lane] = Offset ? ~P | Sign[Lane] : ~P & Sign[Lane];
      }
      Count /= 2;
      if (Count)
        Parity = reduceMaskPlane(
            Count, [&](size_t T) { return Carries[T]; }, Carries);
    }
    auto Carry = Sign;
    const unsigned BitsLeft = Live - unsigned(64 * I);
    for (unsigned J = 0; J != std::min(Depth, BitsLeft); ++J) {
      MaskCountPair Magnitude;
      for (unsigned Lane = 0; Lane != Magnitude.size(); ++Lane) {
        const auto Flipped = Difference[J][Lane] ^ Sign[Lane];
        const unsigned Left = BitsLeft - J;
        const unsigned Kept =
            Left > 64 * Lane ? std::min(64u, Left - 64 * Lane) : 0;
        Magnitude[Lane] =
            (Flipped ^ Carry[Lane]) & llvm::maskTrailingOnes<uint64_t>(Kept);
        Carry[Lane] &= Flipped;
      }
      if (!(Magnitude[0] | Magnitude[1]))
        continue;
      for (unsigned S = 0; S != 2; ++S) {
        const uint64_t Lo = Magnitude[0] & (S ? Sign[0] : ~Sign[0]);
        const uint64_t Hi = Magnitude[1] & (S ? Sign[1] : ~Sign[1]);
        if (!(Lo | Hi))
          continue;
        auto &Mask = Masks[2 * J + S];
        if (Mask.empty()) {
          if (!Resources.charge(0, 2 * Words * sizeof(uint64_t)))
            return E;
          Mask.reserve(LiveWords);
        }
        Mask.resize(I + 1 + (Hi != 0));
        Mask[I] = Lo;
        if (Hi)
          Mask[I + 1] = Hi;
      }
    }
  }
  return buildMaskDigits(Ctx, E, Carrier, K, Live, Masks, Resources, Budget,
                         View, false);
}

} // namespace

SymRef MaskSumView::apply(SymContext &Ctx, SymRef Word) const {
  llvm::SmallVector<SymRef, 4> Terms;
  for (const auto &[Mask, NegativeBits, Scale] : Fields) {
    // Flip before masking so a carrier XOR can absorb the literal.
    auto Value = NegativeBits ? Ctx.mkXor(Word, NegativeBits) : Word;
    if (Mask)
      Value = Ctx.mkAnd(Mask, Value);
    if (NegativeBits) {
      // Let the outer addition combine the signed offsets. Keep a single
      // wide field factored and never multiply two arbitrary wide literals.
      const auto K = Ctx.constValue(Scale);
      if ((Fields.size() > 1 || K.getBitWidth() <= 64) && K.isIntN(64))
        Terms.push_back(
            Ctx.mkConst(-(Ctx.constValue(NegativeBits) * K.getZExtValue())));
      else
        Value = Ctx.mkSub(Value, NegativeBits);
    }
    if (Scale)
      Value = Ctx.mkMul(Scale, Value);
    Terms.push_back(Value);
  }
  if (Bias)
    Terms.push_back(Bias);
  if (Terms.empty())
    return Ctx.mkZero(Ctx.width(Word));
  return Terms.size() == 1 ? Terms.front() : Ctx.mkAdd(Terms);
}

bool proveMaskedSumIdentity(const SymContext &Ctx, SymRef Before, SymRef After,
                            SymRef Carrier, WorkBudget &Budget,
                            size_t MaxBytes) {
  if (!Before.isValid() || !After.isValid() || !Carrier.isValid())
    return false;
  MaskResources Resources(Budget, MaxBytes);
  return proveMaskIdentity(Ctx, Before, After, Carrier, Resources);
}

SymRef foldBalancedMaskSum(SymContext &Ctx, SymRef E, WorkBudget &Budget,
                           size_t MaxBytes, MaskSumView *View) {
  if (Ctx.op(E) != SymOp::Add)
    return E;
  if (Ctx.numOperands(E) > 3) {
    if (auto Folded = foldMaskCounts(Ctx, E, Budget, MaxBytes, View);
        Folded != E)
      return Folded;
    return foldAlignedMaskFields(Ctx, E, Budget, MaxBytes, View);
  }
  if (Ctx.numOperands(E) < 2)
    return E;
  // Read K*(X&A) + K*(X&B) - L*(X&C), with L equal to K or 2*K.
  // An absent scale is the implicit unit in a bare masked term.
  const unsigned Count = Ctx.numOperands(E);
  std::array<SymRef, 3> Masks, Scales, Carriers;
  for (unsigned I = 0; I != Count; ++I) {
    auto Term = Ctx.operand(E, I);
    if (Ctx.op(Term) == SymOp::Mul && Ctx.numOperands(Term) == 2 &&
        Ctx.isConst(Ctx.operand(Term, 0))) {
      Scales[I] = Ctx.operand(Term, 0);
      Term = Ctx.operand(Term, 1);
    }
    if (Ctx.op(Term) != SymOp::And || Ctx.numOperands(Term) != 2 ||
        !Ctx.isConst(Ctx.operand(Term, 0)))
      return E;
    Masks[I] = Ctx.operand(Term, 0);
    Carriers[I] = Ctx.operand(Term, 1);
  }
  const unsigned Width = Ctx.width(E);
  const size_t Words = llvm::APInt::getNumWords(Width);
  MaskResources Resources(Budget, MaxBytes);
  unsigned Left = 0, Right = 1, Sub = Count - 1;
  const bool ShiftInside =
      !llvm::all_equal(llvm::ArrayRef(Carriers).take_front(Count));
  if (ShiftInside) {
    // The one different view must be (2*X)&M. Choose the two equal
    // carriers first, then read M one bit to the right in the limb loop.
    if (Count != 3)
      return E;
    if (Carriers[0] == Carriers[2])
      std::swap(Right, Sub);
    else if (Carriers[1] == Carriers[2])
      std::swap(Left, Sub);
    const auto Shift = Carriers[Sub];
    if (Carriers[Left] != Carriers[Right] || Scales[Left] != Scales[Right] ||
        Ctx.op(Shift) != SymOp::Mul || Ctx.numOperands(Shift) != 2 ||
        Ctx.operand(Shift, 1) != Carriers[Left] ||
        !Ctx.isConst(Ctx.operand(Shift, 0)))
      return E;
    const auto Factor = Ctx.constWords(Ctx.operand(Shift, 0));
    if (Factor.front() != 2 || !Resources.charge(Factor.size() - 1) ||
        !llvm::all_of(Factor.drop_front(),
                      [](uint64_t Limb) { return Limb == 0; }))
      return E;
  } else if (Count == 3 && Scales[Left] != Scales[Right]) {
    if (Scales[0] == Scales[2])
      std::swap(Right, Sub);
    else if (Scales[1] == Scales[2])
      std::swap(Left, Sub);
    else
      return E;
  }
  const auto Carrier = Carriers[Left];
  if (!ShiftInside && Scales[Left] == Scales[Sub])
    return E;
  if (!Resources.charge(Words, 3 * Words * sizeof(uint64_t)))
    return E;
  auto scale = [&](unsigned I) {
    return Scales[I] ? Ctx.constValue(Scales[I]) : llvm::APInt(Width, 1);
  };
  const llvm::APInt K = scale(Left);
  auto L = -scale(Sub);
  if (ShiftInside)
    L <<= 1;
  const bool Doubled = L != K;
  if (Doubled && (Count == 2 || L != K.shl(1)))
    return E;
  const unsigned Live = Width - K.countr_zero();
  const size_t LiveWords = llvm::APInt::getNumWords(Live);
  const unsigned LastBits = 1 + (Live - 1) % 64;
  if (!Resources.charge((Count + 1) * LiveWords))
    return E;
  // Each carrier bit has a signed coefficient in {-2,-1,0,1,2} times K.
  // Classify 64 independent positions at once. Addition of their weighted
  // contributions reconstructs the modular word, including arithmetic carries.
  // Store the masks for +K, -K, +2K and -2K in that order.
  std::array<MaskDigit, 4> Digits;
  const auto A = Ctx.constWords(Masks[Left]), B = Ctx.constWords(Masks[Right]),
             C = Ctx.constWords(Masks[Sub]);
  for (size_t I = 0; I != LiveWords; ++I) {
    const uint64_t Second = Count == 3 ? B[I] : 0;
    uint64_t Opposed = C[I];
    if (ShiftInside)
      Opposed = (Opposed >> 1) | (I + 1 < C.size() ? C[I + 1] << 63 : 0);
    const uint64_t Both = A[I] & Second, Once = A[I] ^ Second;
    const uint64_t Absent = Opposed & ~(A[I] | Second);
    const bool Last = I + 1 == LiveWords;
    const uint64_t Unit = Last ? UINT64_MAX >> (64 - LastBits) : UINT64_MAX;
    const uint64_t Twice = Last ? Unit >> 1 : Unit;
    const uint64_t Values[] = {
        ((Once & ~Opposed) | (Doubled ? 0 : Both & Opposed)) & Unit,
        (Doubled ? Once & Opposed : Absent) & Unit, (Both & ~Opposed) & Twice,
        Doubled ? Absent & Twice : 0};
    for (unsigned D = 0; D != Digits.size(); ++D) {
      if (!Values[D])
        continue;
      auto &Mask = Digits[D];
      if (Mask.empty()) {
        if (!Resources.charge(0, 2 * Words * sizeof(uint64_t)))
          return E;
        Mask.reserve(Words);
      }
      // Short coefficient fields do not need a zero-filled high suffix.
      if (!Resources.charge(I + 1 - Mask.size()))
        return E;
      Mask.resize(I);
      Mask.push_back(Values[D]);
    }
  }
  return buildMaskDigits(Ctx, E, Carrier, K, Live, Digits, Resources, Budget,
                         View, true);
}

SymRef factorShiftedMaskDifference(SymContext &Ctx, SymRef E,
                                   WorkBudget &Budget, size_t MaxBytes,
                                   bool RequireVariable) {
  if (Ctx.op(E) != SymOp::Add)
    return E;
  const auto Terms = Ctx.operands(E);
  if (Terms.size() != 2 && Terms.size() != 3)
    return E;
  // Read either (U & A) - (~U & B) or U + (U & A) - (U | B).
  // Each has exactly one positive mask, one negative term and, for the
  // union, the identical complete U. A different residual cannot cancel.
  SymRef Positive, Negative, Residual;
  for (SymRef Term : Terms) {
    if (Ctx.op(Term) == SymOp::And && Ctx.numOperands(Term) == 2 &&
        Ctx.isConst(Ctx.operand(Term, 0)))
      Positive = Term;
    else if (Ctx.op(Term) == SymOp::Mul && Ctx.numOperands(Term) == 2 &&
             Ctx.isConst(Ctx.operand(Term, 0)))
      Negative = Term;
    else
      Residual = Term;
  }
  if (!Positive || !Negative)
    return E;
  const SymRef U = Ctx.operand(Positive, 1);
  if (Ctx.op(U) != SymOp::LShr || !Ctx.isConst(Ctx.operand(U, 1)))
    return E;
  const SymRef X = Ctx.operand(U, 0), Count = Ctx.operand(U, 1);
  if (RequireVariable && !Ctx.isVar(X))
    return E;
  const SymRef View = Ctx.operand(Negative, 1);
  const bool Union = Terms.size() == 3;
  if (Ctx.op(View) != (Union ? SymOp::Or : SymOp::And) ||
      Ctx.numOperands(View) != 2 || !Ctx.isConst(Ctx.operand(View, 0)))
    return E;
  const SymRef Word = Ctx.operand(View, 1);
  if (Union ? Residual != U || Word != U
            : Ctx.op(Word) != SymOp::Not || Ctx.operand(Word, 0) != U)
    return E;

  const unsigned Width = Ctx.width(U);
  const size_t Words = llvm::APInt::getNumWords(Width);
  MaskResources Resources(Budget, MaxBytes);
  // Inspect both full-width literals, shift them, compare the overlap and
  // intern the retained masks. Keep failed range checks within the allowance.
  if (!Resources.charge(8 * Words + Terms.size(),
                        8 * Words * sizeof(uint64_t)) ||
      !Ctx.isConstOnes(Ctx.operand(Negative, 0)))
    return E;
  const unsigned Shift = Ctx.constValue(Count).getLimitedValue(Width);
  if (!Shift || Shift >= Width)
    return E;
  const SymRef A = Ctx.operand(Positive, 0), B = Ctx.operand(View, 0);
  const llvm::APInt MaskB = Ctx.constValue(B);
  const llvm::APInt Left = Ctx.constValue(A).shl(Shift);
  const llvm::APInt Right = MaskB.shl(Shift);
  SymRef Candidate;
  if (!Left.intersects(Right)) {
    // F + B is (U & A) + (U & B). Disjoint live bits merge by union.
    auto Masked = Ctx.mkAnd(X, Ctx.mkConst(Left | Right));
    Candidate = Ctx.mkSub(Ctx.mkLShr(Masked, Count), B);
  } else if (Left == Right) {
    // Doubling the same unsigned field cancels one bit of its shift.
    auto Masked = Ctx.mkAnd(X, Ctx.mkConst(Left));
    Candidate = Ctx.mkSub(Ctx.mkLShr(Masked, Ctx.mkConst(Width, Shift - 1)), B);
  } else if (!Left.isNegative() && !Right.isNegative() &&
             MaskB.getActiveBits() <= Width - Shift) {
    // Both lifted terms are nonnegative signed words divisible by 2^Shift.
    // Their exact difference fits the signed word, so AShr divides it without
    // wrapping. Bits above U in ~U are ones; dropping a selected one there
    // would lose a constant from the subtrahend.
    const auto P = Ctx.mkAnd(X, Ctx.mkConst(Left));
    const auto N = Ctx.mkAnd(Ctx.mkNot(X), Ctx.mkConst(Right));
    Candidate = Ctx.mkAShr(Ctx.mkSub(P, N), Count);
  } else {
    // Adding the two positive fields instead retains the full constant B
    // outside the shift. Their upper bounds must fit an unsigned word.
    const unsigned Live = Width - Shift;
    const unsigned LiveWords = llvm::APInt::getNumWords(Live);
    const auto AW = Ctx.constWords(A), BW = Ctx.constWords(B);
    bool CoversField = true;
    std::optional<bool> Wraps;
    // A+B wraps the live unsigned field iff A exceeds the live complement
    // of B. Compare the limbs most significant first. The same scan finds
    // whether their union covers every bit of U, including a partial limb.
    for (unsigned I = LiveWords; I; --I) {
      if (!Resources.charge(1))
        return E;
      const unsigned Bits = I == LiveWords ? 1 + (Live - 1) % 64 : 64;
      const uint64_t Valid = UINT64_MAX >> (64 - Bits);
      const uint64_t Digit = AW[I - 1] & Valid, Limit = ~BW[I - 1] & Valid;
      if (!Wraps.has_value() && Digit != Limit)
        Wraps = Digit > Limit;
      CoversField &= (Limit & ~Digit) == 0;
      if (Wraps.has_value() && !CoversField)
        break;
    }
    if (CoversField) {
      // The union contributes U once and the intersection contributes one
      // extra copy of its selected bits, even when their sum wraps the field.
      const auto Repeated = Ctx.mkAnd(U, Ctx.mkAnd(A, B));
      Candidate = Ctx.mkSub(Ctx.mkAdd(U, Repeated), B);
    } else if (!Wraps.value_or(false)) {
      const auto P = Ctx.mkAnd(X, Ctx.mkConst(Left));
      const auto Q = Ctx.mkAnd(X, Ctx.mkConst(Right));
      Candidate = Ctx.mkSub(Ctx.mkLShr(Ctx.mkAdd(P, Q), Count), B);
    } else if (Shift == 1) {
      // A bit present twice moves up one position, cancelling this shift
      // even when the unreduced sum would wrap before division.
      const auto Once = Ctx.mkAnd(X, Ctx.mkConst(Left ^ Right));
      const auto Twice = Ctx.mkAnd(X, Ctx.mkConst(Left & Right));
      Candidate = Ctx.mkSub(Ctx.mkAdd(Ctx.mkLShr(Once, Count), Twice), B);
    } else if (Union) {
      // Keep U when division would lose a carry. The original union adds
      // precisely the bits of B missing from U, so the complete U cancels.
      const auto Missing = Ctx.mkAnd(B, Ctx.mkNot(U));
      if (!isMissingUnionBits(Ctx, Missing, B, U, Resources))
        return E;
      Candidate = Ctx.mkSub(Positive, Missing);
    } else {
      return E;
    }
  }
  return readingScore(Ctx, Candidate) < readingScore(Ctx, E) ? Candidate : E;
}

SymRef contractMaskedUnionDifference(SymContext &Ctx, SymRef E,
                                     WorkBudget &Budget, size_t MaxBytes) {
  if (Ctx.op(E) != SymOp::Add)
    return E;
  const auto Terms = Ctx.operands(E);
  if (!Budget.canConsume(Terms.size()))
    return E;
  const size_t Words = llvm::APInt::getNumWords(Ctx.width(E));
  llvm::SmallDenseSet<uint32_t, 8> Present;
  for (SymRef Negative : Terms) {
    if (Ctx.op(Negative) != SymOp::Mul || Ctx.numOperands(Negative) != 2 ||
        !Ctx.isConst(Ctx.operand(Negative, 0)))
      continue;
    const auto Union = Ctx.operand(Negative, 1);
    if (Ctx.op(Union) != SymOp::Or || Ctx.numOperands(Union) != 2 ||
        !Ctx.isConst(Ctx.operand(Union, 0)))
      continue;
    if (!Budget.canConsume(Words))
      return E;
    if (!Ctx.isConstOnes(Ctx.operand(Negative, 0)))
      continue;
    Budget.consume(Words);
    if (Present.empty()) {
      constexpr size_t BytesPerTerm = 32;
      if (Terms.size() > MaxBytes / BytesPerTerm ||
          !Budget.consume(Terms.size()))
        return E;
      MaxBytes -= Terms.size() * BytesPerTerm;
      for (SymRef Term : Terms)
        Present.insert(Term.index());
    }
    const auto Word = Ctx.operand(Union, 1);
    if (!Present.contains(Word.index()))
      continue;
    const auto Mask = Ctx.operand(Union, 0);
    if (Words > MaxBytes / (3 * sizeof(uint64_t)) ||
        !Budget.consume(Terms.size() + Words))
      return E;
    // U | M is U plus the disjoint bits in M & ~U. Cancel the complete U,
    // retaining every unrelated addend. Own the list before interning nodes.
    llvm::SmallVector<SymRef, 8> Rest;
    for (SymRef Term : Terms)
      if (Term != Word && Term != Negative)
        Rest.push_back(Term);
    const auto Missing = Ctx.mkAnd(Mask, Ctx.mkNot(Word));
    Rest.push_back(Ctx.mkNeg(Missing));
    const auto Candidate = Ctx.mkAdd(Rest);
    if (readingScore(Ctx, Candidate) >= readingScore(Ctx, E))
      return E;
    // Check the generated subterm independently. For each carrier bit set to
    // zero it must supply exactly M, and for each one it must supply zero.
    // Therefore Word and Missing are disjoint and their sum equals the union.
    // Untouched summands cancel by construction, even for opaque residuals.
    MaskResources Proof(Budget, MaxBytes - 3 * Words * sizeof(uint64_t));
    return isMissingUnionBits(Ctx, Missing, Mask, Word, Proof) ? Candidate : E;
  }
  return E;
}

SymRef solveWeightedMasks(SymContext &Ctx, SymRef E, const MBAOptions &Opts,
                          WorkBudget &Budget, SolveReport &Rep) {
  if (Ctx.op(E) != SymOp::Add ||
      Opts.MaxTableBytes <
          ::neverd::symbolic::detail::limits::
              kSymMBAMaskedSumSolveWeightedMasksOptsMaxTableBytesLimit)
    return E;
  if (auto Balanced = foldBalancedMaskSum(Ctx, E, Budget, Opts.MaxTableBytes);
      Balanced != E) {
    Rep.Outcome = MBAOutcome::Rewritten;
    Rep.Evidence = MBAEvidence::Derivation;
    return Balanced;
  }
  if (auto Factored = factorShiftedMaskDifference(Ctx, E, Budget,
                                                  Opts.MaxTableBytes, false);
      Factored != E) {
    Rep.Outcome = MBAOutcome::Rewritten;
    Rep.Evidence = MBAEvidence::Derivation;
    return Factored;
  }
  if (auto Reduced =
          contractMaskedUnionDifference(Ctx, E, Budget, Opts.MaxTableBytes);
      Reduced != E) {
    Rep.Outcome = MBAOutcome::Rewritten;
    Rep.Evidence = MBAEvidence::Derivation;
    return Reduced;
  }
  const auto Summands = Ctx.operands(E);
  if (!Budget.canConsume(Summands.size()))
    return E;
  // A repeated underlying nonliteral operand suggests a shared carrier.
  // This allocation-free hint can have collisions; only the exact grouping
  // and proof below authorize a rewrite. Ordinary arithmetic pays no table
  // construction or coefficient work for an inapplicable reading.
  uint64_t Seen = 0;
  bool Plausible = false;
  for (SymRef Term : Summands) {
    if (Ctx.op(Term) == SymOp::Mul && Ctx.numOperands(Term) == 2 &&
        Ctx.isConst(Ctx.operand(Term, 0))) {
      Term = Ctx.operand(Term, 1);
      // Reassociation can put a common sign or scale around an additive group.
      if (Ctx.op(Term) == SymOp::Add) {
        Plausible = true;
        break;
      }
    }
    if (!isLiteralView(Ctx, Term))
      continue;
    for (unsigned Depth = 0;
         isLiteralView(Ctx, Term) &&
         Depth != ::neverd::symbolic::detail::limits::kMaxMaskedSumViewDepth;
         ++Depth) {
      if (!Budget.consume())
        return E;
      Term = Ctx.operand(Term, Ctx.op(Term) == SymOp::Not ? 0 : 1);
    }
    const uint64_t Bit = uint64_t(1) << (Term.index() % 64);
    if (Seen & Bit) {
      Plausible = true;
      break;
    }
    Seen |= Bit;
  }
  if (!Plausible)
    return E;
  const unsigned Width = Ctx.width(E);
  const size_t Words = Width / 64 + (Width % 64 != 0);
  const size_t EntryBytes = 192 + 4 * Words * sizeof(uint64_t);
  MaskResources Resources(Budget, Opts.MaxTableBytes);
  if (!Resources.array(Summands.size(), EntryBytes))
    return E;
  // Reconstructing a flattened carrier can grow the context's operand pool.
  // Keep no borrowed operand range across any DAG-building call.
  llvm::SmallVector<SymRef, 8> OwnedSummands(Summands.begin(), Summands.end());
  struct Item {
    SymRef Expr;
    llvm::APInt Scale;
  };
  std::vector<Item> Pending;
  for (SymRef Term : OwnedSummands)
    Pending.push_back({Term, llvm::APInt(Width, 1)});
  bool Expanded = false;
  struct ViewTerm {
    SymRef Original;
    llvm::APInt Coefficient, Zero, One;
    unsigned Shift;
  };
  std::map<uint32_t, std::vector<ViewTerm>> Groups;
  llvm::SmallVector<SymRef, 8> Kept;
  while (!Pending.empty()) {
    auto [Body, Scale] = std::move(Pending.back());
    Pending.pop_back();
    if (!Resources.charge(1 + Words))
      return E;
    if (Ctx.op(Body) == SymOp::Add) {
      auto Children = Ctx.operands(Body);
      if (!Resources.array(Children.size(), EntryBytes))
        return E;
      for (SymRef Child : Children)
        Pending.push_back({Child, Scale});
      Expanded = true;
      continue;
    }
    if (Ctx.op(Body) == SymOp::Mul && Ctx.numOperands(Body) == 2 &&
        Ctx.isConst(Ctx.operand(Body, 0))) {
      auto Product =
          Resources.scaled(Scale, Ctx.constValue(Ctx.operand(Body, 0)));
      if (!Product || !Resources.charge(0, EntryBytes))
        return E;
      Pending.push_back({Ctx.operand(Body, 1), std::move(*Product)});
      continue;
    }
    if (!isLiteralView(Ctx, Body)) {
      Kept.push_back(Scale.isOne() ? Body
                                   : Ctx.mkMul(Ctx.mkConst(Scale), Body));
      continue;
    }
    auto View = collectView(Ctx, Body, Resources);
    if (!View)
      return E;
    SymRef Original =
        Scale.isOne() ? Body : Ctx.mkMul(Ctx.mkConst(Scale), Body);
    const unsigned Shift = maskCarrierShift(Ctx, View->Carrier, Resources);
    const auto Origin = Shift ? Ctx.operand(View->Carrier, 1) : View->Carrier;
    Groups[Origin.index()].push_back({Original, std::move(Scale),
                                      std::move(View->Zero),
                                      std::move(View->One), Shift});
  }
  // Several words may share enclosing scales and subtractions. Preserve the
  // distributed input before changing any group: a separate arithmetic proof
  // will check it against E, including every scale and opaque residual.
  // Per-word bitwise proofs then compose by congruence over this exact sum.
  const bool Composed = Expanded && Groups.size() > 1;
  SymRef Distributed;
  if (Composed) {
    if (!Resources.array(Kept.size(), 64))
      return E;
    llvm::SmallVector<SymRef, 8> Originals(Kept);
    for (const auto &[Index, Terms] : Groups) {
      if (!Resources.array(Terms.size(), 64))
        return E;
      for (const auto &Term : Terms)
        Originals.push_back(Term.Original);
    }
    Distributed = Ctx.mkAdd(Originals);
  }

  SymRef GroupLiteral;
  if (Groups.size() == 1 &&
      llvm::any_of(Kept, [&](SymRef R) { return Ctx.isConst(R); })) {
    if (!Resources.array(Kept.size(), sizeof(SymRef)) ||
        !Resources.charge(1 + Words, 128 + 2 * Words * sizeof(uint64_t)))
      return E;
    llvm::SmallVector<SymRef, 4> Literals;
    for (SymRef R : Kept)
      if (Ctx.isConst(R))
        Literals.push_back(R);
    // Early word normalization may fold forced bits into a separate literal.
    // Let a single carrier choose its XOR orientation with that same offset.
    // Keep the original terms until their complete equality is proved below.
    GroupLiteral = Ctx.mkAdd(Literals);
  }

  bool Changed = false;
  for (auto &[Index, Terms] : Groups) {
    auto retain = [&] {
      for (const auto &Term : Terms)
        Kept.push_back(Term.Original);
    };
    if (Terms.size() < 2) {
      retain();
      continue;
    }
    llvm::APInt Constant =
        GroupLiteral ? Ctx.constValue(GroupLiteral) : llvm::APInt(Width, 0);
    std::map<llvm::APInt, llvm::APInt, CoefficientLess> Buckets;
    // Within a run where both Boolean views of every term are constant, one
    // coefficient describes every carrier bit. Bound the number of term
    // visits by the width; irregular masks keep the sparse set-bit collector.
    const bool Partition = !smallCoefficientTable(Width);
    if (Partition && !Resources.charge(0, 4 * Words * sizeof(uint64_t)))
      return E;
    llvm::APInt Changes(Width, 0);
    for (auto &Term : Terms) {
      auto Offset = Resources.scaled(Term.Coefficient, Term.Zero);
      if (!Offset)
        return E;
      Constant += *Offset;
      // The zero assignment fixes the entire constant, including any forced
      // low bits below the shift. Only the variable part changes coordinates.
      if (Term.Shift) {
        if (!Resources.charge(3 * Words))
          return E;
        Term.Coefficient <<= Term.Shift;
        Term.Zero.lshrInPlace(Term.Shift);
        Term.One.lshrInPlace(Term.Shift);
      }
      if (Partition) {
        if (!Resources.charge(6 * Words))
          return E;
        Changes |=
            (Term.One ^ Term.One.shl(1)) | (Term.Zero ^ Term.Zero.shl(1));
      }
    }
    Changes.clearBit(0);
    const size_t Runs = 1 + size_t(Changes.popcount());
    if (Partition && Runs <= Width / Terms.size()) {
      if (!Resources.array(Runs, 256 + 8 * Words * sizeof(uint64_t)))
        return E;
      unsigned First = 0;
      auto collectRun = [&](unsigned End) {
        llvm::APInt K(Width, 0);
        for (const auto &Term : Terms) {
          if (!Resources.charge(1 + Words))
            return false;
          if (Term.One[First] != Term.Zero[First]) {
            if (Term.One[First])
              K += Term.Coefficient;
            else
              K -= Term.Coefficient;
          }
        }
        const unsigned Limit = std::min(End, Width - K.countr_zero());
        if (First < Limit) {
          auto It = Buckets.try_emplace(K, Width, 0).first;
          It->second.setBits(First, Limit);
        }
        First = End;
        return true;
      };
      if (!visitMaskBits(Changes, Resources, 1 + Words, collectRun) ||
          !collectRun(Width))
        return E;
    } else {
      if (!Resources.array(Width, 256 + 8 * Words * sizeof(uint64_t)))
        return E;
      std::vector<llvm::APInt> Coefficients(Width, llvm::APInt(Width, 0));
      llvm::APInt Active(Width, 0);
      for (const auto &Term : Terms) {
        if (!Resources.charge(2 * Words))
          return E;
        // If both carrier assignments give the same bit, its contribution is
        // already in Constant. Visit only positions that can change.
        const auto Vary = Term.One ^ Term.Zero;
        Active |= Vary;
        if (!visitMaskBits(Vary, Resources, 1 + Words, [&](unsigned Bit) {
              if (Term.One[Bit])
                Coefficients[Bit] += Term.Coefficient;
              else
                Coefficients[Bit] -= Term.Coefficient;
              return true;
            }))
          return E;
      }
      if (!visitMaskBits(Active, Resources, 1 + Words, [&](unsigned Bit) {
            const auto &K = Coefficients[Bit];
            if (!K.shl(Bit).isZero()) {
              auto [It, Added] = Buckets.try_emplace(K, Width, 0);
              It->second.setBit(Bit);
            }
            return true;
          }))
        return E;
    }
    SymRef Carrier(Index);
    llvm::SmallVector<SymRef, 8> Parts, Originals;
    SymRef SingleScale, SingleWord;
    while (!Buckets.empty()) {
      auto K = Buckets.begin()->first;
      auto Mask = Buckets.begin()->second;
      Buckets.erase(Buckets.begin());
      llvm::APInt Flip(Width, 0);
      // Opposite coefficients are one masked XOR plus a constant correction.
      // Erasing the first bucket also handles the self-opposite top-bit scale.
      if (auto Opposite = Buckets.find(-K); Opposite != Buckets.end()) {
        Flip = Opposite->second;
        Buckets.erase(Opposite);
        auto Flipped = Resources.scaled(K, Flip);
        auto Unflipped = Resources.scaled(K, Mask);
        if (!Flipped || !Unflipped)
          return E;
        auto Forward = Constant - *Flipped;
        auto Reverse = Constant + *Unflipped;
        // Both XOR orientations are exact. Prefer the one that removes the
        // constant, including negative weights and narrow modular weights.
        if (Reverse.isZero() && !Forward.isZero()) {
          K = -K;
          std::swap(Mask, Flip);
          Constant = std::move(Reverse);
        } else {
          Constant = std::move(Forward);
        }
        Mask |= Flip;
      }
      // An even coefficient cannot observe its highest input bits. Restoring
      // those bits can eliminate a mask altogether without modular division.
      auto ExpandedMask =
          Mask | llvm::APInt::getHighBitsSet(Width, K.countr_zero());
      SingleScale = Ctx.mkConst(K);
      SingleWord = Ctx.mkAnd(Ctx.mkXor(Carrier, Ctx.mkConst(Flip)),
                             Ctx.mkConst(ExpandedMask));
      Parts.push_back(Ctx.mkMul(SingleScale, SingleWord));
    }
    if (Parts.size() == 1 && !Constant.isZero()) {
      if (!Resources.charge(1 + Words, 2 * Words * sizeof(uint64_t)))
        return E;
      if (Constant == Ctx.constValue(SingleScale)) {
        if (!Resources.charge(3, 384 + 2 * Words * sizeof(uint64_t)))
          return E;
        // K + K*word == -K*~word. Emit the compact group before adding
        // unrelated residuals, whose flat sum would hide this completion.
        Parts.front() =
            Ctx.mkMul(Ctx.mkConst(-Constant), Ctx.mkNot(SingleWord));
        Constant.clearAllBits();
      }
    }
    if (!Constant.isZero())
      Parts.push_back(Ctx.mkConst(Constant));
    for (const auto &Term : Terms)
      Originals.push_back(Term.Original);
    if (GroupLiteral)
      Originals.push_back(GroupLiteral);
    SymRef Before = Ctx.mkAdd(Originals);
    SymRef Candidate = Parts.empty() ? Ctx.mkZero(Width) : Ctx.mkAdd(Parts);
    if (readingScore(Ctx, Candidate) >= readingScore(Ctx, Before) ||
        ((!Expanded || Composed) &&
         !proveMaskIdentity(Ctx, Before, Candidate, Carrier, Resources))) {
      retain();
      continue;
    }
    if (GroupLiteral) {
      if (!Resources.charge(Kept.size()))
        return E;
      llvm::erase_if(Kept, [&](SymRef R) { return Ctx.isConst(R); });
    }
    Kept.push_back(Candidate);
    Changed = true;
  }
  if (!Changed)
    return E;
  SymRef Answer = Ctx.mkAdd(Kept);
  if (readingScore(Ctx, Answer) >= readingScore(Ctx, E) ||
      (Expanded && !Composed &&
       !proveMaskIdentity(Ctx, E, Answer, SymRef(Groups.begin()->first),
                          Resources)))
    return E;
  // No fresh allowance: distribution must fit what all group construction and
  // proofs left. Failure cannot publish even a partially proved composition.
  if (Composed && !proveArithmeticIdentity(Ctx, E, Distributed, Budget,
                                           Resources.remainingBytes()))
    return E;
  Rep.Outcome = MBAOutcome::Rewritten;
  Rep.Evidence = MBAEvidence::Derivation;
  return Answer;
}

} // namespace neverd::symbolic::detail

namespace neverd::symbolic {

SymRef recoverMaskedUnionDifference(SymContext &Ctx, SymRef E, size_t MaxWork,
                                    size_t MaxBytes) {
  detail::WorkBudget Budget(MaxWork);
  return detail::contractMaskedUnionDifference(Ctx, E, Budget, MaxBytes);
}

bool proveWordIdentity(SymContext &Ctx, SymRef A, SymRef B, size_t MaxWork,
                       size_t MaxBytes) {
  detail::WorkBudget Budget(MaxWork);
  SymRef Carrier;
  bool Distributed = false;
  for (SymRef Side : {A, B}) {
    const auto Terms = Ctx.op(Side) == SymOp::Add ? Ctx.operands(Side)
                                                  : llvm::ArrayRef(&Side, 1);
    if (!Budget.consume(Terms.size()))
      return false;
    for (SymRef Term : Terms) {
      if (Ctx.op(Term) != SymOp::Mul)
        continue;
      const auto Factors = Ctx.operands(Term);
      if (!Budget.consume(Factors.size()))
        return false;
      const auto Words =
          Ctx.isConst(Factors.front()) ? Factors.drop_front() : Factors;
      if (Words.size() == 1) {
        const auto Word = Words.front();
        if (Ctx.op(Word) == SymOp::Or && Ctx.numOperands(Word) == 2 &&
            Ctx.isConst(Ctx.operand(Word, 0)))
          Carrier = Ctx.operand(Word, 1);
      } else {
        for (SymRef Word : Words)
          Distributed |= Ctx.op(Word) == SymOp::Add;
      }
    }
  }
  // These shapes only choose a certificate to try. Each checker independently
  // reads both complete words and requires exact modular coefficient equality.
  if (Carrier.isValid() &&
      detail::proveMaskedSumIdentity(Ctx, A, B, Carrier, Budget, MaxBytes))
    return true;
  return Distributed &&
         detail::proveArithmeticIdentity(Ctx, A, B, Budget, MaxBytes, false);
}

} // namespace neverd::symbolic
