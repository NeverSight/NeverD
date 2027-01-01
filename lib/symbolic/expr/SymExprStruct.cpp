//===- SymExprStruct.cpp - Structural and predicate builders --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements the width-changing builders — extract, concatenate, widen and
/// select — together with the width-1 comparisons.
///
/// The extract/concatenate pair carries more weight than its size suggests.  A
/// byte-addressed machine state takes a word apart on every write and puts it
/// back on every read, so without the slicing and merging laws here every
/// expression such a state produced would drag a concatenation of extracts
/// around the value it actually means.
///
//===----------------------------------------------------------------------===//

#include "../SymFunnel.h"
#include "SymExprCompare.h"

#include "neverd/symbolic/Limits.h"
#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/DenseMap.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <optional>
#include <utility>

namespace neverd::symbolic {

namespace {

// Reassemble a Boolean data bit from the corresponding bit of each word.
// The caller takes only bit zero, so all other bits of the representative
// are free. A comparison, a different slice, or an unrelated width is a
// boundary. Bound the speculative walk even for a shared or very deep DAG.
SymRef packedBitWord(SymContext &Ctx, SymRef Bit, uint32_t Width,
                     unsigned &Remaining) {
  if (!Remaining)
    return {};
  --Remaining;
  const auto Op = Ctx.op(Bit);
  if (Op == SymOp::Extract && Ctx.node(Bit).Aux == 0) {
    const auto Word = Ctx.operand(Bit, 0);
    return Ctx.width(Word) == Width ? Word : SymRef{};
  }
  if (!isBitwise(Op))
    return {};
  const unsigned N = Ctx.numOperands(Bit);
  // Keep n-ary chains projected. Their printed binary prefixes can fold
  // differently when parsed again at full word width.
  if (N > 2 || N > Remaining)
    return {};
  llvm::SmallVector<SymRef, 4> Words;
  for (unsigned I = 0; I < N; ++I) {
    const auto Word = packedBitWord(Ctx, Ctx.operand(Bit, I), Width, Remaining);
    if (!Word)
      return {};
    Words.push_back(Word);
  }
  return Ctx.rebuild(Bit, Words);
}

uint64_t lowWordProjectionKey(SymRef Source, uint32_t Width) {
  return (uint64_t(Width) << 32) | Source.index();
}

size_t lowWordProjectionSlot(uint64_t Key, size_t Size) {
  assert(Size && (Size & (Size - 1)) == 0);
  // Mix both halves of the complete key before selecting a power-of-two slot.
  return llvm::DenseMapInfo<uint64_t>::getHashValue(Key) & (Size - 1);
}

// Compare a constant with the largest value of a zero extension. Bound this
// optional inspection before copying the APInt, and never inspect the source
// expression: its width alone establishes the unsigned range.
std::optional<int> compareConstantWithZExtMaximum(const SymContext &Ctx,
                                                  SymRef Extension,
                                                  SymRef Constant) {
  if (Ctx.op(Extension) != SymOp::ZExt || !Ctx.isConst(Constant) ||
      (Ctx.width(Constant) - 1) / 64 + 1 >
          ::neverd::limits::symbolic::kSymExprExtensionCompareMaxWords)
    return std::nullopt;
  const unsigned Narrow = Ctx.width(Ctx.operand(Extension, 0));
  const llvm::APInt Value = Ctx.constValue(Constant);
  if (Value.getActiveBits() > Narrow)
    return 1;
  return Value.isMask(Narrow) ? 0 : -1;
}

// Read only the limbs covered by a field, including an unaligned last limb.
llvm::APInt literalField(llvm::ArrayRef<uint64_t> Digits, unsigned From,
                         unsigned Bits) {
  const unsigned First = From / 64, Skip = From % 64;
  if (Bits <= 64) {
    auto Word = Digits[First] >> Skip;
    if (Bits > 64 - Skip)
      Word |= Digits[First + 1] << (64 - Skip);
    // The last limb can also contain bits above this field.
    return llvm::APInt(Bits, Word, /*isSigned=*/false, /*implicitTrunc=*/true);
  }
  return llvm::APInt(Bits + Skip,
                     Digits.slice(First, llvm::APInt::getNumWords(Bits + Skip)))
      .extractBits(Bits, Skip);
}

// For a masked addition, a pair of zero mask bits kills a carry and a
// pair of set bits can generate one. A differing pair can only propagate.
// The highest equal mask bits below the field decide whether a carry can
// enter it. OR and XOR need only the bits inside the field.
template <typename Extract>
std::optional<detail::WordWindow>
projectMaskedPair(SymContext &Ctx, SymRef Join, uint64_t At, unsigned Size,
                  unsigned &RemainingSplits, Extract Read) {
  if (At + Size > Ctx.width(Join) || Size == Ctx.width(Join))
    return std::nullopt;
  auto L = Ctx.operand(Join, 0), R = Ctx.operand(Join, 1);
  if (Ctx.numOperands(L) != 2 || Ctx.numOperands(R) != 2 ||
      !Ctx.isConst(Ctx.operand(L, 0)) || !Ctx.isConst(Ctx.operand(R, 0)))
    return std::nullopt;
  auto Live = Ctx.constWords(Ctx.operand(L, 0));
  auto Other = Ctx.constWords(Ctx.operand(R, 0));
  const unsigned First = At / 64, Last = (At + Size - 1) / 64;
  const unsigned Low = At % 64, High = (At + Size - 1) % 64;
  if (!(Live[First] & (uint64_t{1} << Low))) {
    std::swap(L, R);
    std::swap(Live, Other);
  }
  constexpr auto Limit = ::neverd::limits::symbolic::
      kSymExprStructSymContextConstantWindowRemaining;
  const unsigned Words = Last - First + 1;
  if (Words > Limit / 2)
    return std::nullopt;
  bool LiveFull = true, OtherZero = true;
  for (unsigned I = First; I <= Last; ++I) {
    uint64_t Field = I == First ? ~uint64_t{0} << Low : ~uint64_t{0};
    if (I == Last)
      Field &= ~uint64_t{0} >> (63 - High);
    LiveFull &= !(~Live[I] & Field);
    OtherZero &= !(Other[I] & Field);
  }
  auto SliceMasks = [&](unsigned From, unsigned Bits) {
    return std::pair{literalField(Live, From, Bits),
                     literalField(Other, From, Bits)};
  };
  const auto Op = Ctx.op(Join);
  unsigned From = At;
  if (Op == SymOp::Add) {
    // Below the most recent kill a carry cannot survive. Above it bits
    // preceding the first possible generate also have zero carry-in.
    unsigned Remaining = Limit / 2 - Words;
    for (unsigned End = At; End;) {
      if (!Remaining)
        return std::nullopt;
      --Remaining;
      const unsigned I = (End - 1) / 64;
      const auto Below = ~uint64_t{0} >> (63 - (End - 1) % 64);
      auto Generate = (Live[I] & Other[I]) & Below;
      const auto Kill = ~(Live[I] | Other[I]) & Below;
      if (Kill)
        Generate &= ~(std::bit_floor(Kill) - 1);
      if (Generate)
        From = 64 * I + std::countr_zero(Generate);
      if (Kill)
        break;
      End = 64 * I;
    }
  }
  if (From == At && LiveFull && OtherZero)
    return detail::WordWindow{Ctx.operand(L, 1), At};
  const unsigned Span = At + Size - From;
  if (Span == Ctx.width(Join))
    return std::nullopt;
  if (!RemainingSplits)
    return std::nullopt;
  --RemainingSplits;
  // Own both masks before interning. Two differently masked arms can read
  // exactly the same window of a shared subexpression.
  auto [LM, RM] = SliceMasks(From, Span);
  SymRef LastSource, Field;
  auto Slice = [&](SymRef Arm, const llvm::APInt &Mask) {
    if (Mask.isZero())
      return Ctx.mkZero(Span);
    const auto Source = Ctx.operand(Arm, 1);
    if (Source != LastSource) {
      Field = Read(Source, From, Span);
      LastSource = Source;
    }
    return Mask.isAllOnes() ? Field : Ctx.mkAnd(Field, Ctx.mkConst(Mask));
  };
  const auto X = Slice(L, LM), Y = Slice(R, RM);
  if (Op == SymOp::Add) {
    const auto Sum = Ctx.mkAdd(X, Y);
    return detail::WordWindow{From == At ? Sum : Read(Sum, At - From, Size), 0};
  }
  return detail::WordWindow{Op == SymOp::Or ? Ctx.mkOr(X, Y) : Ctx.mkXor(X, Y),
                            0};
}

// OR and XOR have no carries between bit positions. Slice each masked
// operand separately so masks differing outside the field share the same
// narrow expression. Count the whole fan-out against the current request.
template <typename Extract>
std::optional<detail::WordWindow>
projectMaskedBitwise(SymContext &Ctx, SymRef Join, uint64_t At, unsigned Size,
                     unsigned &RemainingSplits, Extract Read) {
  const unsigned Width = Ctx.width(Join);
  const unsigned N = Ctx.numOperands(Join);
  if (Size == Width || N - 1 > RemainingSplits)
    return std::nullopt;
  // The low end of a rotated field comes from At. A field crossing bit
  // zero takes its more significant bits from the word's low prefix.
  const unsigned Suffix = std::min<unsigned>(Size, Width - At);
  const unsigned Prefix = Size - Suffix;
  const auto Words =
      (At + Suffix - 1) / 64 - At / 64 + 1 + llvm::APInt::getNumWords(Prefix);
  constexpr auto Limit = ::neverd::limits::symbolic::
      kSymExprStructSymContextConstantWindowRemaining;
  if (N > Limit / Words)
    return std::nullopt;
  // If the masks already contain just the requested field, distributing
  // the extract can duplicate a single physical shift across all its arms.
  bool AlreadyNarrow = N <= Limit / llvm::APInt::getNumWords(Width);
  for (const auto Term : Ctx.operands(Join)) {
    if (!Ctx.isConst(Term) &&
        (Ctx.op(Term) != SymOp::And || Ctx.numOperands(Term) != 2 ||
         !Ctx.isConst(Ctx.operand(Term, 0))))
      return std::nullopt;
    if (AlreadyNarrow) {
      const auto Digits =
          Ctx.constWords(Ctx.isConst(Term) ? Term : Ctx.operand(Term, 0));
      AlreadyNarrow =
          Prefix ? detail::zeroBitWindow(Digits, Prefix, At)
                 : (!At || detail::zeroBitWindow(Digits, 0, At)) &&
                       (At + Size == Width ||
                        detail::zeroBitWindow(Digits, At + Size, Width));
    }
  }
  if (AlreadyNarrow)
    return std::nullopt;

  RemainingSplits -= N - 1;
  const auto Turn = Prefix ? Ctx.mkConst(Width, At) : SymRef{};
  llvm::SmallVector<SymRef, 8> Parts;
  for (unsigned I = 0; I < N; ++I) {
    // Interning a slice can move both operands and literals in the arena.
    const auto Term = Ctx.operand(Join, I);
    const bool Constant = Ctx.isConst(Term);
    const auto Literal = Constant ? Term : Ctx.operand(Term, 0);
    const auto Digits = Ctx.constWords(Literal);
    auto Mask = literalField(Digits, At, Suffix);
    if (Prefix)
      Mask = literalField(Digits, 0, Prefix).concat(Mask);
    if (Mask.isZero())
      continue;
    if (Constant) {
      Parts.push_back(Ctx.mkConst(Mask));
      continue;
    }
    const auto Source = Ctx.operand(Term, 1);
    const auto Field = Prefix ? Read(Ctx.mkRor(Source, Turn), 0, Size)
                              : Read(Source, At, Size);
    Parts.push_back(Mask.isAllOnes() ? Field
                                     : Ctx.mkAnd(Field, Ctx.mkConst(Mask)));
  }
  if (Parts.empty())
    return detail::WordWindow{Ctx.mkZero(Size), 0};
  return detail::WordWindow{
      Ctx.op(Join) == SymOp::Or ? Ctx.mkOr(Parts) : Ctx.mkXor(Parts), 0};
}

// One right shift can supply the low prefix of an n-ary join. Even for an
// addition, no carry enters the window if all other terms vanish below End.
std::optional<detail::WordWindow> projectShiftedPrefix(const SymContext &Ctx,
                                                       SymRef Join, uint64_t At,
                                                       unsigned Size) {
  const auto Width = Ctx.width(Join);
  const uint64_t End = At + Size;
  if (End > Width)
    return std::nullopt;
  constexpr auto InspectionWork = ::neverd::limits::symbolic::
      kSymExprStructSymContextConstantWindowRemaining;
  unsigned Remaining = InspectionWork;
  if (Ctx.numOperands(Join) > Remaining)
    return std::nullopt;
  SymRef Right;
  for (SymRef Term : Ctx.operands(Join)) {
    const auto Op = Ctx.op(Term);
    if (Op == SymOp::LShr || Op == SymOp::AShr) {
      if (Right || !Ctx.isConst(Ctx.operand(Term, 1)))
        return std::nullopt;
      Right = Term;
      continue;
    }
    if (Op == SymOp::And || Op == SymOp::Mul)
      Term = Ctx.operand(Term, 0);
    // A sum may carry from below the window. A multiplier's zero
    // bits only bound the product up to its first set bit, even for OR/XOR.
    const unsigned Begin =
        Ctx.op(Join) == SymOp::Add || Op == SymOp::Mul ? 0 : At;
    const unsigned Work = 2 + (End - 1) / 64 - Begin / 64;
    if (!Ctx.isConst(Term) || Work > Remaining ||
        !detail::zeroBitWindow(Ctx.constWords(Term), Begin, End))
      return std::nullopt;
    Remaining -= Work;
  }
  if (!Right)
    return std::nullopt;
  return detail::projectRightShift(Ctx, Right, At, Size);
}

// A product of unsigned narrow values can be computed before their carrier
// extension. Powers of two inside an extension may move out only when the
// inner multiplication cannot wrap. Keep the complete narrow product: a high
// window can observe carries from every bit below it.
SymRef narrowUnsignedProductSlice(SymContext &Ctx, SymRef Product, uint32_t Low,
                                  uint32_t Width) {
  if (Ctx.op(Product) != SymOp::Mul)
    return {};
  const auto Carrier = Ctx.width(Product);
  uint32_t Shift = 0, Required = 0;
  llvm::SmallVector<std::pair<SymRef, uint32_t>, 4> Sources;
  for (SymRef Factor : Ctx.operands(Product)) {
    if (Ctx.isConst(Factor)) {
      const auto &Coefficient = Ctx.constValue(Factor);
      if (!Coefficient.isPowerOf2())
        return {};
      const auto Amount = Coefficient.countr_zero();
      if (Amount > Low - Shift)
        return {};
      Shift += Amount;
      continue;
    }
    if (Ctx.op(Factor) != SymOp::ZExt)
      return {};
    auto Source = Ctx.operand(Factor, 0);
    if (Ctx.op(Source) == SymOp::Mul && Ctx.operands(Source).size() == 2) {
      const auto Coefficient = Ctx.operand(Source, 0);
      const auto Extended = Ctx.operand(Source, 1);
      if (Ctx.isConst(Coefficient) &&
          Ctx.constValue(Coefficient).isPowerOf2() &&
          Ctx.op(Extended) == SymOp::ZExt) {
        const auto Amount = Ctx.constValue(Coefficient).countr_zero();
        const auto Inner = Ctx.operand(Extended, 0);
        if (Ctx.width(Inner) <= Ctx.width(Source) - Amount) {
          if (Amount > Low - Shift)
            return {};
          Source = Inner;
          Shift += Amount;
        }
      }
    }
    uint32_t DropLow = 0;
    if (Ctx.op(Source) == SymOp::Concat) {
      const auto Tail = Ctx.operands(Source).back();
      if (Ctx.isConst(Tail) && Ctx.constValue(Tail).isZero()) {
        DropLow = Ctx.width(Tail);
        if (DropLow > Low - Shift)
          return {};
        Shift += DropLow;
      }
    }
    if (Ctx.width(Source) - DropLow >= Carrier - Required)
      return {};
    Required += Ctx.width(Source) - DropLow;
    Sources.emplace_back(Source, DropLow);
  }
  if (Sources.empty())
    return {};
  const auto Begin = Low - Shift;
  if (Begin >= Required)
    return Ctx.mkZero(Width);
  // No builder is called while the original operand arena is being read.
  llvm::SmallVector<SymRef, 4> Factors;
  for (auto [Source, DropLow] : Sources)
    Factors.push_back(Ctx.mkZExt(
        Ctx.mkExtract(Source, DropLow, Ctx.width(Source) - DropLow), Required));
  auto Narrow = Ctx.mkMul(Factors);
  return Ctx.mkZExt(
      Ctx.mkExtract(Narrow, Begin, std::min(Width, Required - Begin)), Width);
}

// Prove only a constant window, without constructing projected expressions.
// Windows are at most one APInt word. Copying a source constant costs its
// complete word count; repeated DAG visits (including depth-limited ones) and
// inspected concatenation operands also consume the shared work limit.
std::optional<llvm::APInt> constantBitSlice(const SymContext &Ctx, SymRef A,
                                            uint32_t Low, uint32_t Width,
                                            unsigned &Remaining,
                                            unsigned Depth = 0) {
  if (!Remaining)
    return std::nullopt;
  --Remaining;
  if (Depth >=
      ::neverd::limits::symbolic::kSymExprStructConstantBitSliceDepthLimit)
    return std::nullopt;
  if (Ctx.isConst(A)) {
    const uint32_t Words = (Ctx.width(A) - 1) / 64 + 1;
    if (Words > Remaining)
      return std::nullopt;
    Remaining -= Words;
    return Ctx.constValue(A).extractBits(Width, Low);
  }
  const auto Op = Ctx.op(A);
  if (Op == SymOp::Extract)
    return constantBitSlice(Ctx, Ctx.operand(A, 0), Low + Ctx.node(A).Aux,
                            Width, Remaining, Depth + 1);
  if (Op == SymOp::Concat) {
    uint32_t End = Ctx.width(A);
    for (SymRef Child : Ctx.operands(A)) {
      if (!Remaining)
        return std::nullopt;
      --Remaining;
      const uint32_t Start = End - Ctx.width(Child);
      if (Low >= Start && Low < End && Width <= End - Low)
        return constantBitSlice(Ctx, Child, Low - Start, Width, Remaining,
                                Depth + 1);
      End = Start;
    }
    return std::nullopt;
  }
  if (Op == SymOp::ZExt) {
    const SymRef Inner = Ctx.operand(A, 0);
    if (Low >= Ctx.width(Inner))
      return llvm::APInt(Width, 0);
    if (Width <= Ctx.width(Inner) - Low)
      return constantBitSlice(Ctx, Inner, Low, Width, Remaining, Depth + 1);
    return std::nullopt;
  }
  if (Op == SymOp::Ite) {
    // A window common to both arms is independent of the condition. Do not
    // spend the bounded query on a predicate whose value cannot affect it.
    auto Taken = constantBitSlice(Ctx, Ctx.operand(A, 1), Low, Width, Remaining,
                                  Depth + 1);
    if (!Taken)
      return std::nullopt;
    auto Other = constantBitSlice(Ctx, Ctx.operand(A, 2), Low, Width, Remaining,
                                  Depth + 1);
    return Other && *Other == *Taken ? Taken : std::nullopt;
  }
  if (Op == SymOp::Not) {
    auto Value = constantBitSlice(Ctx, Ctx.operand(A, 0), Low, Width, Remaining,
                                  Depth + 1);
    return Value ? std::optional<llvm::APInt>(~*Value) : std::nullopt;
  }
  if (Op != SymOp::And && Op != SymOp::Or && Op != SymOp::Xor)
    return std::nullopt;
  llvm::APInt Value =
      Op == SymOp::And ? llvm::APInt::getAllOnes(Width) : llvm::APInt(Width, 0);
  bool Unknown = false;
  for (SymRef Child : Ctx.operands(A)) {
    if (!Remaining)
      return std::nullopt;
    auto Part = constantBitSlice(Ctx, Child, Low, Width, Remaining, Depth + 1);
    if (!Part) {
      Unknown = true;
      continue;
    }
    if (Op == SymOp::And)
      Value &= *Part;
    else if (Op == SymOp::Or)
      Value |= *Part;
    else
      Value ^= *Part;
    // Absorbing values prove the whole window independently of unknown
    // operands. XOR has no such rule: every operand must be established.
    if ((Op == SymOp::And && Value.isZero()) ||
        (Op == SymOp::Or && Value.isAllOnes()))
      return Value;
  }
  return Unknown ? std::nullopt : std::optional<llvm::APInt>(Value);
}

} // namespace

std::optional<llvm::APInt> SymContext::constantWindow(SymRef A, uint32_t Low,
                                                      uint32_t Width) const {
  unsigned Remaining = ::neverd::limits::symbolic::
      kSymExprStructSymContextConstantWindowRemaining;
  return constantWindow(A, Low, Width, Remaining);
}

std::optional<llvm::APInt>
SymContext::constantWindow(SymRef A, uint32_t Low, uint32_t Width,
                           unsigned &WorkBudget) const {
  if (!A || A.index() >= Nodes.size() || !Width || Width > 64 ||
      Low > width(A) || Width > width(A) - Low)
    return std::nullopt;
  const unsigned Available =
      std::min(WorkBudget,
               ::neverd::limits::symbolic::
                   kSymExprStructSymContextConstantWindowAvailableMinArgument2);
  unsigned Remaining = Available;
  auto Result = constantBitSlice(*this, A, Low, Width, Remaining);
  WorkBudget -= Available - Remaining;
  return Result;
}

//===----------------------------------------------------------------------===//
// Structural
//===----------------------------------------------------------------------===//

SymRef SymContext::findLowWordProjection(SymRef Source, uint32_t Width) const {
  // A moved-from context can retain the scalar insertion count, but an empty
  // table never authorizes a lookup. Index zero is a valid completed image.
  if (LowWordProjections.empty())
    return {};
  const uint64_t Key = lowWordProjectionKey(Source, Width);
  const auto &Entry =
      LowWordProjections[lowWordProjectionSlot(Key, LowWordProjections.size())];
  return Entry.Image && Entry.Key == Key ? Entry.Image : SymRef{};
}

void SymContext::retainLowWordProjection(SymRef Source, uint32_t Width,
                                         SymRef Image) {
  assert(Image && Width < width(Source));
  if (LowWordProjections.empty() ||
      (LowWordProjections.size() <
           ::neverd::limits::symbolic::kSymExprStructMaximum &&
       LowWordProjectionInsertions >= LowWordProjections.size())) {
    const size_t Next =
        LowWordProjections.empty()
            ? 32
            : std::min(::neverd::limits::symbolic::kSymExprStructMaximum,
                       2 * LowWordProjections.size());
    std::vector<LowWordProjectionEntry> New(Next);
    for (auto Entry : LowWordProjections)
      if (Entry.Image)
        New[lowWordProjectionSlot(Entry.Key, Next)] = Entry;
    LowWordProjections.swap(New);
    LowWordProjectionInsertions = 0;
    // Growth retains at most 2048 old and 4096 new entries at the same time.
  }
  const uint64_t Key = lowWordProjectionKey(Source, Width);
  auto &Entry =
      LowWordProjections[lowWordProjectionSlot(Key, LowWordProjections.size())];
  assert((!Entry.Image || Entry.Key != Key || Entry.Image == Image) &&
         "completed low-word projection changed in an immutable context");
  if ((!Entry.Image || Entry.Key != Key) &&
      LowWordProjections.size() <
          ::neverd::limits::symbolic::kSymExprStructMaximum)
    ++LowWordProjectionInsertions;
  Entry = {Key, Image};
}

SymRef SymContext::projectMaskedBitwiseField(SymRef Join, uint32_t Low,
                                             uint32_t Width) {
  assert(Width && Width <= width(Join) && Low < width(Join));
  const auto N = numOperands(Join);
  if ((op(Join) != SymOp::Or && op(Join) != SymOp::Xor) || N <= 2)
    return {};
  unsigned Splits =
      std::min(N - 1, ::neverd::limits::symbolic::kSymExprMaskedFieldMaxSplits);
  auto Read = [&](SymRef Source, unsigned At, unsigned Bits) {
    return extractWindow(Source, At, Bits, Splits);
  };
  if (auto Field = projectMaskedBitwise(*this, Join, Low, Width, Splits, Read))
    return Field->Word;
  return {};
}

SymRef SymContext::mkExtract(SymRef A, uint32_t Low, uint32_t Width) {
  unsigned RemainingSplits =
      ::neverd::limits::symbolic::kSymExprMaskedFieldMaxSplits;
  return extractWindow(A, Low, Width, RemainingSplits);
}

SymRef SymContext::extractWindow(SymRef A, uint32_t Low, uint32_t Width,
                                 unsigned &RemainingSplits) {
  auto Read = [&](SymRef Source, unsigned From, unsigned Bits) {
    return extractWindow(Source, From, Bits, RemainingSplits);
  };
  assert(Width > 0 && Low + Width <= width(A) && "extract out of range");

  // A field contained in one side of a two-word funnel need not retain
  // the other word. Fold rotations on either side of the extraction so
  // repeated fields share a source even when their packing offsets differ.
  for (;;) {
    const auto Outer = op(A);
    if (Outer == SymOp::Var)
      return Width == width(A) ? A : intern(SymOp::Extract, Width, {A}, Low);
    // Every bit of a field inside the original word survives either extension.
    if ((Outer == SymOp::ZExt || Outer == SymOp::SExt) &&
        uint64_t(Low) + Width <= width(operand(A, 0))) {
      A = operand(A, 0);
      continue;
    }
    const bool Turn = Outer == SymOp::Rol || Outer == SymOp::Ror;
    const auto Packed = Turn ? operand(A, 0) : A;
    const auto Shifts = detail::FunnelShifts::match(*this, Packed);
    const auto Op = op(Packed);
    if (!Turn && Low && (Op == SymOp::Or || Op == SymOp::Xor) &&
        numOperands(Packed) == 2) {
      auto L = operand(Packed, 0), H = operand(Packed, 1);
      if (op(L) != SymOp::ZExt)
        std::swap(L, H);
      if (op(L) == SymOp::ZExt && width(operand(L, 0)) <= Low) {
        A = H;
        continue;
      }
    }
    const bool Multi =
        numOperands(Packed) > 2 &&
        (Op == SymOp::Add || Op == SymOp::Or || Op == SymOp::Xor);
    const bool Masked =
        (Op == SymOp::Or || Op == SymOp::Xor || Op == SymOp::Add) &&
        numOperands(Packed) == 2 && op(operand(Packed, 0)) == SymOp::And &&
        op(operand(Packed, 1)) == SymOp::And;
    if (!Turn && !Shifts && !Multi && !Masked)
      break;
    const unsigned Have = width(Packed);
    uint64_t At = Low;
    if (Turn) {
      const auto Start = node(A).Aux;
      if (!Start || Width == Have)
        break;
      At = (At + Start) % Have;
      if (At + Width <= Have) {
        A = Packed;
        Low = At;
        continue;
      }
    }
    std::optional<detail::WordWindow> Selected;
    if (Shifts)
      Selected = Shifts->project(*this, At, Width);
    else if (Masked)
      Selected =
          projectMaskedPair(*this, Packed, At, Width, RemainingSplits, Read);
    else if (Multi) {
      Selected = projectShiftedPrefix(*this, Packed, At, Width);
      if (!Selected && (Op == SymOp::Or || Op == SymOp::Xor))
        Selected = projectMaskedBitwise(*this, Packed, At, Width,
                                        RemainingSplits, Read);
    }
    if (!Selected) {
      // A crossing slice starts at the same source bit even if the
      // original rotation placed its low end in the middle of the word.
      if (Turn && Low) {
        A = mkRor(Packed, mkConst(Have, At));
        Low = 0;
      }
      break;
    }
    A = Selected->Word;
    Low = Selected->Offset;
    if (width(A) < Have) {
      assert(width(A) == Width && Low == 0);
      return A;
    }
    const auto Motion = op(A);
    if ((Motion == SymOp::Rol || Motion == SymOp::Ror) &&
        isConst(operand(A, 1))) {
      At = (uint64_t(Low) + node(A).Aux) % Have;
      A = operand(A, 0);
      Low = At;
    }
    // The source of a lowered rotation can wrap across its own word boundary.
    if (uint64_t(Low) + Width > Have) {
      A = mkRor(A, mkConst(Have, Low));
      Low = 0;
    }
  }

  if (Low == 0 && Width == width(A))
    return A;
  if (isConst(A))
    return mkConst(constValue(A).extractBits(Width, Low));
  if (Width == 1 && Low == width(A) - 1)
    if (SymRef Predicate = detail::recoverSignComparison(*this, A))
      return Predicate;
  if (op(A) == SymOp::Ite)
    if (auto Constant = constantWindow(A, Low, Width))
      return mkConst(*Constant);
  // extract(extract(x, l1), l2) == extract(x, l1 + l2)
  if (op(A) == SymOp::Extract)
    return Read(operand(A, 0), static_cast<uint32_t>(node(A).Aux) + Low, Width);
  // A narrowed constant shift reads a contiguous source slice, with zero or
  // sign padding where the window crosses the source. Keep those coordinates
  // explicit for byte windows of byte shifts, so byte-wise transports can
  // reconstruct the captured word. Other narrowed shifts keep their count:
  // control-bit discovery and LLVM scalar decisions read it, and
  // trunc(lshr(x & m, 6)) must stay a shift for an exact loop decision.
  if ((op(A) == SymOp::Shl || op(A) == SymOp::LShr || op(A) == SymOp::AShr) &&
      isConst(operand(A, 1)) && Width % 8 == 0 && width(A) % 8 == 0 &&
      constValue(operand(A, 1)).getLimitedValue(width(A)) % 8 == 0 &&
      Low % 8 == 0) {
    const auto Source = operand(A, 0);
    const unsigned Have = width(Source);
    const unsigned Shift = constValue(operand(A, 1)).getLimitedValue(Have);
    if (op(A) == SymOp::Shl) {
      if (Low + Width <= Shift)
        return mkZero(Width);
      if (Low >= Shift)
        return Read(Source, Low - Shift, Width);
      const unsigned Padding = Shift - Low;
      return mkConcat(Read(Source, 0, Width - Padding), mkZero(Padding));
    }
    const unsigned Begin = std::min(Have, Low + Shift);
    if (Begin == Have)
      return op(A) == SymOp::AShr ? mkSExt(Read(Source, Have - 1, 1), Width)
                                  : mkZero(Width);
    const auto Slice = Read(Source, Begin, std::min(Width, Have - Begin));
    return op(A) == SymOp::AShr ? mkSExt(Slice, Width) : mkZExt(Slice, Width);
  }

  // Projection to the low word is a homomorphism for modular arithmetic and
  // bitwise operations. In particular, the low product of widened operands
  // needs neither their high bits nor the high half of the multiplication.
  // Other slices can observe carries from below; shifts and division can
  // observe bits above the result window. Keep those boundaries intact.
  auto Projects = [](SymOp Op) {
    return Op == SymOp::Add || Op == SymOp::Mul || isBitwise(Op);
  };
  if (Low == 0 && Projects(op(A))) {
    if (SymRef Image = findLowWordProjection(A, Width))
      return Image;
    // A lifted expression can be deep and can share subexpressions. Project
    // each node once, bottom-up, without recursion through the arithmetic DAG.
    llvm::DenseMap<uint32_t, SymRef> Done;
    llvm::SmallVector<std::pair<SymRef, bool>, 32> Work{{A, false}};
    while (!Work.empty()) {
      auto [Current, Expanded] = Work.pop_back_val();
      if (Done.contains(Current.index()))
        continue;
      if (width(Current) == Width) {
        Done[Current.index()] = Current;
        continue;
      }
      const SymOp Op = op(Current);
      // Only arithmetic/bitwise nodes have the same projection at this walk
      // position and at its root. In particular, widening nodes do not.
      if (Projects(Op)) {
        if (SymRef Image = findLowWordProjection(Current, Width)) {
          Done[Current.index()] = Image;
          continue;
        }
      }
      const bool Widen = Op == SymOp::ZExt || Op == SymOp::SExt;
      if (Widen && width(operand(Current, 0)) < Width) {
        SymRef Inner = operand(Current, 0);
        Done[Current.index()] =
            Op == SymOp::ZExt ? mkZExt(Inner, Width) : mkSExt(Inner, Width);
        continue;
      }
      if (!Projects(Op) && !Widen) {
        Done[Current.index()] = Read(Current, 0, Width);
        continue;
      }
      if (!Expanded) {
        Work.emplace_back(Current, true);
        for (SymRef Child : operands(Current))
          if (!Done.contains(Child.index()))
            Work.emplace_back(Child, false);
        continue;
      }
      // Copy handles before interning; builders can grow the operand arena.
      llvm::SmallVector<SymRef, 8> Children;
      for (SymRef Child : operands(Current))
        Children.push_back(Done.lookup(Child.index()));
      SymRef Result;
      switch (Op) {
      case SymOp::Add:
        Result = mkAdd(Children);
        break;
      case SymOp::Mul:
        Result = mkMul(Children);
        break;
      case SymOp::And:
        Result = mkAnd(Children);
        break;
      case SymOp::Or:
        Result = mkOr(Children);
        break;
      case SymOp::Xor:
        Result = mkXor(Children);
        break;
      case SymOp::Not:
        Result = mkNot(Children.front());
        break;
      case SymOp::ZExt:
      case SymOp::SExt:
        Result = Children.front();
        break;
      default:
        llvm_unreachable("unexpected low-word projection operator");
      }
      Done[Current.index()] = Result;
      if (Projects(Op))
        retainLowWordProjection(Current, Width, Result);
    }
    return Done.lookup(A.index());
  }

  if (SymRef Narrow = narrowUnsignedProductSlice(*this, A, Low, Width))
    return Narrow;

  // A slice of a concatenation is a slice of whichever parts it reaches.  This
  // is the companion to the merging mkConcat does, and the pair of them is
  // what lets a byte-addressed machine state exist: without it, reading a wide
  // register and then using a narrow view of it — which is most of what x86
  // does — would leave the whole concatenation behind under an extract.
  if (op(A) == SymOp::Concat) {
    // Operands are stored most significant first; walking from the low end
    // makes the bit range of each one a running total.
    llvm::SmallVector<SymRef, 8> Parts(operands(A).begin(), operands(A).end());
    llvm::SmallVector<SymRef, 8> Kept;
    uint32_t PartLow = 0;
    for (auto It = Parts.rbegin(); It != Parts.rend(); ++It) {
      const uint32_t PartHigh = PartLow + width(*It);
      const uint32_t OverlapLow = std::max(Low, PartLow);
      const uint32_t OverlapHigh = std::min(Low + Width, PartHigh);
      if (OverlapLow < OverlapHigh)
        Kept.push_back(
            Read(*It, OverlapLow - PartLow, OverlapHigh - OverlapLow));
      PartLow = PartHigh;
    }
    if (!Kept.empty()) {
      std::reverse(Kept.begin(), Kept.end());
      return mkConcat(Kept);
    }
  }

  return intern(SymOp::Extract, Width, {A}, Low);
}

SymRef SymContext::mkConcat(llvm::ArrayRef<SymRef> Ops) {
  assert(!Ops.empty());
  if (Ops.size() == 1)
    return Ops[0];

  // Concatenation is associative but not commutative, so flatten in order.
  // Copy handles before materializing zero prefixes: callers may pass a view
  // into the operand arena, which interning can grow.
  llvm::SmallVector<SymRef, 8> Inputs(Ops.begin(), Ops.end());
  llvm::SmallVector<SymRef, 8> Flat;
  for (SymRef R : Inputs) {
    if (op(R) == SymOp::ZExt) {
      const auto Inner = operand(R, 0);
      Flat.push_back(mkZero(width(R) - width(Inner)));
      R = Inner;
    }
    if (op(R) == SymOp::Concat) {
      llvm::ArrayRef<SymRef> Sub = operands(R);
      Flat.append(Sub.begin(), Sub.end());
    } else {
      Flat.push_back(R);
    }
  }

  llvm::SmallVector<SymRef, 8> Merged;
  for (SymRef R : Flat) {
    if (!Merged.empty()) {
      SymRef Prev = Merged.back();

      // A word merged byte by byte still makes one captured choice. Join
      // adjacent selected slices only when both arms themselves collapse;
      // unrelated data-valued lanes keep their original concatenation.
      if (op(Prev) == SymOp::Ite && op(R) == SymOp::Ite &&
          operand(Prev, 0) == operand(R, 0)) {
        const auto Condition = operand(Prev, 0);
        const SymRef Yes[]{operand(Prev, 1), operand(R, 1)};
        const SymRef No[]{operand(Prev, 2), operand(R, 2)};
        const auto Upper = mkConcat(Yes), Lower = mkConcat(No);
        if (op(Upper) != SymOp::Concat && op(Lower) != SymOp::Concat) {
          Merged.back() = mkIte(Condition, Upper, Lower);
          continue;
        }
      }

      // Fold runs of adjacent literals, which is how a byte-wise memory
      // model's reads of a known region collapse back into one word.
      if (isConst(Prev) && isConst(R)) {
        llvm::APInt Hi = constValue(Prev);
        llvm::APInt Lo = constValue(R);
        uint32_t NW = Hi.getBitWidth() + Lo.getBitWidth();
        Merged.back() =
            mkConst(Hi.zext(NW).shl(Lo.getBitWidth()) | Lo.zext(NW));
        continue;
      }

      // Adjacent slices of one value are that value's wider slice.  This is
      // what makes a byte-addressed machine state usable: such a state takes a
      // word apart on every write and puts it back on every read, and without
      // this every expression it produced would carry eight extracts and a
      // concatenation around the value it actually means.  Operands run most
      // significant first, so the previous one is the upper slice.
      //
      // Anything can be read as a slice of itself, which is how a value that
      // needed no extract still lines up with one that did.
      auto sliceOf = [&](SymRef N, SymRef &Base, uint32_t &Low,
                         uint32_t &Bits) {
        if (op(N) == SymOp::Extract) {
          Base = operand(N, 0);
          Low = static_cast<uint32_t>(node(N).Aux);
        } else {
          Base = N;
          Low = 0;
        }
        Bits = width(N);
      };

      SymRef UpperBase, LowerBase;
      uint32_t UpperLow = 0, UpperBits = 0, LowerLow = 0, LowerBits = 0;
      sliceOf(Prev, UpperBase, UpperLow, UpperBits);
      sliceOf(R, LowerBase, LowerLow, LowerBits);

      // The two can be slices of one value and still not say so, because
      // taking the low bits of a widening cast is rewritten to take them from
      // what was cast — correct on its own, and enough to stop the halves of a
      // word from recognising each other.  Line them back up.
      if (UpperBase != LowerBase) {
        auto isWideningOf = [&](SymRef Wide, SymRef Narrow) {
          return (op(Wide) == SymOp::ZExt || op(Wide) == SymOp::SExt) &&
                 operand(Wide, 0) == Narrow;
        };
        if (isWideningOf(UpperBase, LowerBase) &&
            LowerLow + LowerBits <= width(LowerBase))
          LowerBase = UpperBase;
        else if (UpperLow == LowerBits && LowerBits < width(UpperBase) &&
                 R == mkExtract(UpperBase, 0, LowerBits)) {
          // A whole low prefix can fold to a literal or change its base.
          // Retain that identity as well as projected nonzero windows.
          LowerBase = UpperBase;
          LowerLow = 0;
        } else if (UpperLow == LowerLow + LowerBits &&
                   width(LowerBase) < width(UpperBase) &&
                   LowerBase == mkExtract(UpperBase, 0, width(LowerBase))) {
          // A modular low-word projection can change the base of any later
          // byte slice, not just the least significant one. Recognize its
          // complete prefix before joining the still-adjacent windows.
          LowerBase = UpperBase;
        } else if (isWideningOf(LowerBase, UpperBase) &&
                   UpperLow + UpperBits <= width(UpperBase))
          UpperBase = LowerBase;
        else if (UpperLow == LowerLow + LowerBits &&
                 width(UpperBase) < width(LowerBase) &&
                 UpperBase == mkExtract(LowerBase, 0, width(UpperBase)))
          UpperBase = LowerBase;
      }

      if (UpperBase == LowerBase && UpperLow == LowerLow + LowerBits) {
        // mkExtract collapses a slice that covers the whole value back to the
        // value, so a full round trip leaves nothing behind at all.
        Merged.back() = mkExtract(UpperBase, LowerLow, LowerBits + UpperBits);
        continue;
      }
    }
    Merged.push_back(R);
  }

  if (Merged.size() == 1)
    return Merged[0];

  uint32_t W = 0;
  for (SymRef R : Merged)
    W += width(R);
  // Byte stores can explicitly clear a word's upper bytes. Reconstruct the
  // same value as a zero extension, including after concatenation grouping,
  // so consumers do not depend on how those zero bits were written.
  if (isConst(Merged.front()) && constValue(Merged.front()).isZero())
    return mkZExt(mkConcat(llvm::ArrayRef<SymRef>(Merged).drop_front()), W);
  // A Boolean sign column above a literal often reads more cheaply as one
  // slice of a word than as a bitwise operation on several separate slices.
  if (Merged.size() == 2 && width(Merged.front()) == 1 &&
      isBitwise(op(Merged.front())) && isConst(Merged.back())) {
    unsigned Remaining = ::neverd::limits::symbolic::kSymExprPackedBitNodes;
    const auto Bit = Merged.front();
    if (const auto Word = packedBitWord(*this, Bit, W, Remaining)) {
      const auto Direct = readabilityCost(Word),
                 Projected = readabilityCost(Bit);
      if (Projected > Direct && Projected - Direct > 1)
        Merged.front() = intern(SymOp::Extract, 1, {Word}, 0);
    }
  }
  return intern(SymOp::Concat, W, Merged, 0);
}

SymRef SymContext::mkZExt(SymRef A, uint32_t Width) {
  assert(Width >= width(A) && "zext must not narrow");
  if (Width == width(A))
    return A;
  if (isConst(A))
    return mkConst(constValue(A).zext(Width));
  if (op(A) == SymOp::ZExt)
    return mkZExt(operand(A, 0), Width);
  if (op(A) == SymOp::Extract && node(A).Aux == 0) {
    const auto Source = operand(A, 0);
    if (op(Source) == SymOp::UDiv && isConst(operand(Source, 1)) &&
        !constValue(operand(Source, 1)).isZero()) {
      // A reciprocal-product window may have lost only a quotient's known
      // zero high bits. Restore the same unsigned division after widening.
      const auto Maximum = llvm::APInt::getAllOnes(width(Source))
                               .udiv(constValue(operand(Source, 1)));
      if (Maximum.getActiveBits() <= width(A))
        return Width < width(Source) ? mkExtract(Source, 0, Width)
                                     : mkZExt(Source, Width);
    }
  }
  return intern(SymOp::ZExt, Width, {A}, 0);
}

SymRef SymContext::mkSExt(SymRef A, uint32_t Width) {
  assert(Width >= width(A) && "sext must not narrow");
  if (Width == width(A))
    return A;
  if (isConst(A))
    return mkConst(constValue(A).sext(Width));
  if (op(A) == SymOp::SExt)
    return mkSExt(operand(A, 0), Width);
  if (op(A) == SymOp::Ite && isConst(operand(A, 1)) && isConst(operand(A, 2)) &&
      !constValue(operand(A, 1)).isNegative() &&
      !constValue(operand(A, 2)).isNegative())
    return mkZExt(A, Width);
  return intern(SymOp::SExt, Width, {A}, 0);
}

SymRef SymContext::mkZExtOrTrunc(SymRef A, uint32_t Width) {
  if (Width == width(A))
    return A;
  if (Width < width(A))
    return mkExtract(A, 0, Width);
  return mkZExt(A, Width);
}

SymRef SymContext::mkIte(SymRef C, SymRef T, SymRef E) {
  assert(width(C) == 1 && "an ite condition must be a single bit");
  assert(width(T) == width(E) && "ite arms must share a width");
  if (isConst(C))
    return constValue(C).isZero() ? E : T;
  if (T == E)
    return T;
  // Scalar 0/1 selections and zero-extended predicates are the same carrier.
  // Keep that identity across word-sized flag saves and byte-sized SETccs.
  if (isConst(T) && isConst(E)) {
    if (constValue(T).isOne() && constValue(E).isZero())
      return mkZExt(C, width(T));
    if (constValue(T).isZero() && constValue(E).isOne())
      return mkZExt(mkNot(C), width(T));
  }
  // A one-bit selection with a constant arm is an ordinary Boolean gate.
  if (width(T) == 1) {
    if (isConst(T))
      return isConstZero(T) ? mkAnd(mkNot(C), E) : mkOr(C, E);
    if (isConst(E))
      return isConstZero(E) ? mkAnd(C, T) : mkOr(mkNot(C), T);
  }
  // Keep the width of selected Boolean/subword carriers visible. Selecting
  // two equally zero-extended words (or a fitting constant) needs just one
  // extension, so later consumers see the exact common input range.
  if (op(T) == SymOp::ZExt || op(E) == SymOp::ZExt) {
    const auto Extended = op(T) == SymOp::ZExt ? T : E;
    const uint32_t NarrowWidth = width(operand(Extended, 0));
    auto Narrow = [&](SymRef R) -> SymRef {
      if (op(R) == SymOp::ZExt && width(operand(R, 0)) == NarrowWidth)
        return operand(R, 0);
      if (isConst(R) && constValue(R).getActiveBits() <= NarrowWidth)
        return mkConst(constValue(R).trunc(NarrowWidth));
      return {};
    };
    const auto Yes = Narrow(T), No = Narrow(E);
    if (Yes && No)
      return mkZExt(mkIte(C, Yes, No), width(T));
  }
  const auto Selection = intern(SymOp::Ite, width(T), {C, T, E}, 0);
  if (!FirstIte || Selection < FirstIte)
    FirstIte = Selection;
  return Selection;
}

//===----------------------------------------------------------------------===//
// Predicates
//===----------------------------------------------------------------------===//

SymRef SymContext::mkEq(SymRef A, SymRef B) {
  assert(width(A) == width(B) && "comparison operands must share a width");
  if (A == B)
    return mkTrue();
  if (isConst(A) && isConst(B))
    return constValue(A) == constValue(B) ? mkTrue() : mkFalse();
  // Extension is injective. Recover the original comparison so a byte guard
  // keeps the same identity after a register-width promotion. Inspect only
  // extension roots, never traverse their potentially large source DAGs.
  for (unsigned Step = 0;
       Step != ::neverd::limits::symbolic::kSymExprExtensionEqualityMaxSteps;
       ++Step) {
    if (isConst(A))
      std::swap(A, B);
    const auto Op = op(A);
    if (Op != SymOp::ZExt && Op != SymOp::SExt)
      break;
    const auto Inner = operand(A, 0);
    const unsigned Narrow = width(Inner);
    if (op(B) == Op && width(operand(B, 0)) == Narrow) {
      A = Inner;
      B = operand(B, 0);
      continue;
    }
    if (!isConst(B) ||
        (width(B) - 1) / 64 + 1 >
            ::neverd::limits::symbolic::kSymExprExtensionCompareMaxWords)
      break;
    const llvm::APInt Value = constValue(B);
    if (Op == SymOp::ZExt ? !Value.isIntN(Narrow) : !Value.isSignedIntN(Narrow))
      return mkFalse();
    A = Inner;
    B = mkConst(Value.trunc(Narrow));
  }
  if (A == B)
    return mkTrue();
  // A one-bit value is already its truth predicate. Extension peeling can
  // expose this case from a lifted byte-sized Boolean test against zero.
  if (width(A) == 1) {
    if (isConst(A))
      return isConstZero(A) ? mkNot(B) : B;
    if (isConst(B))
      return isConstZero(B) ? mkNot(A) : A;
  }
  // A comparison of two constant tags selects the original condition (or
  // its complement). Constants are interned at their exact width, so this
  // needs only node identities, even for wide tags or a large condition DAG.
  for (unsigned I = 0; I != 2; ++I) {
    const auto Selected = I ? B : A, Literal = I ? A : B;
    if (op(Selected) != SymOp::Ite || !isConst(Literal))
      continue;
    // Preserve the existing allocation-free two-tag case, even when the
    // condition is an arbitrarily large opaque expression.
    const auto Yes = operand(Selected, 1), No = operand(Selected, 2);
    if (isConst(Yes) && isConst(No)) {
      if (Literal == Yes)
        return operand(Selected, 0);
      if (Literal == No)
        return mkNot(operand(Selected, 0));
      return mkFalse();
    }
    struct Arm {
      SymRef Condition;
      bool ConstantThen, Matches;
    };
    llvm::SmallVector<Arm, 8> Arms;
    auto Tail = Selected;
    while (op(Tail) == SymOp::Ite &&
           Arms.size() !=
               ::neverd::limits::symbolic::kSymExprSelectionEqualityMaxSteps) {
      const auto T = operand(Tail, 1), E = operand(Tail, 2);
      const bool ConstantThen = isConst(T);
      if (!ConstantThen && !isConst(E))
        break;
      Arms.push_back(
          {operand(Tail, 0), ConstantThen, Literal == (ConstantThen ? T : E)});
      Tail = ConstantThen ? E : T;
    }
    if (Arms.empty())
      continue;
    auto Match = [&] {
      if (isConst(Tail))
        return Tail == Literal ? mkTrue() : mkFalse();
      // A retained selection tail has already consumed this query's work.
      // Do not recursively restart the same optional constructor rewrite.
      if (op(Tail) == SymOp::Ite) {
        auto Left = Tail, Right = Literal;
        if (Right < Left)
          std::swap(Left, Right);
        return intern(SymOp::Eq, 1, {Left, Right}, 0);
      }
      return mkEq(Tail, Literal);
    }();
    for (auto Arm = Arms.rbegin(); Arm != Arms.rend(); ++Arm) {
      const auto TakesLiteral =
          Arm->ConstantThen ? Arm->Condition : mkNot(Arm->Condition);
      Match = Arm->Matches ? mkOr(TakesLiteral, Match)
                           : mkAnd(mkNot(TakesLiteral), Match);
    }
    return Match;
  }
  // A captured status word need not be expanded when comparing it with an
  // XOR-adjusted copy. Only the terms that differ can affect equality. A
  // shared literal is no such word: it stays, so one selector keeps one
  // target against every value it is compared with.
  if (auto Terms = detail::cancelCommonOperands(*this, A, B, SymOp::Xor,
                                                /*WordsOnly=*/true)) {
    const uint32_t W = width(A);
    A = Terms->Left.empty() ? mkZero(W) : mkXor(Terms->Left);
    B = Terms->Right.empty() ? mkZero(W) : mkXor(Terms->Right);
    return mkEq(A, B);
  }
  // Adding the same word to both sides preserves equality modulo 2^Width.
  // Cancel before bitwise expansion can hide that shared word. In particular,
  // a packed state compared with itself plus an offset observes only the
  // offset.
  if (auto Terms = detail::cancelCommonOperands(*this, A, B, SymOp::Add,
                                                /*WordsOnly=*/true)) {
    const uint32_t W = width(A);
    A = Terms->Left.empty() ? mkZero(W) : mkAdd(Terms->Left);
    B = Terms->Right.empty() ? mkZero(W) : mkAdd(Terms->Right);
    return mkEq(A, B);
  }
  if (isConst(A))
    std::swap(A, B);
  // Complement and modular negation are bijections at the operand width.
  // Peel them at the observation, keeping the original word available to
  // other consumers. Exposing a packed-word equality lets its existing mask
  // rules discard unrelated flag lanes before deeper rewriting.
  while (isConst(B)) {
    if (op(A) == SymOp::Not) {
      A = operand(A, 0);
      B = mkConst(~constValue(B));
    } else if (op(A) == SymOp::Mul && numOperands(A) == 2 &&
               isConstOnes(operand(A, 0))) {
      A = operand(A, 1);
      B = mkConst(-constValue(B));
    } else if (op(A) == SymOp::And && numOperands(A) == 2 &&
               isConst(operand(A, 0)) && op(operand(A, 1)) == SymOp::Not) {
      const auto Mask = constValue(operand(A, 0));
      const auto Target = constValue(B);
      if (!(Target & ~Mask).isZero())
        return mkFalse();
      const auto Word = operand(operand(A, 1), 0);
      A = mkAnd(Word, mkConst(Mask));
      B = mkConst(~Target & Mask);
    } else {
      break;
    }
  }
  if (isConst(A) && isConst(B))
    return constValue(A) == constValue(B) ? mkTrue() : mkFalse();
  if (auto Predicate = detail::recoverPackedEquality(*this, A, B))
    return Predicate;
  // Forced OR bits must agree with a literal and do not constrain the input.
  // Keep only its other bits, so differently tagged words retain their common
  // masked-word condition.
  if (op(A) == SymOp::Or && isConst(operand(A, 0)) && isConst(B)) {
    const auto Forced = constValue(operand(A, 0));
    const auto Target = constValue(B);
    if ((Target & Forced) != Forced)
      return mkFalse();
    llvm::SmallVector<SymRef, 8> Terms(operands(A).begin() + 1,
                                       operands(A).end());
    const auto Word = Terms.size() == 1 ? Terms.front() : mkOr(Terms);
    return mkEq(mkAnd(Word, mkConst(~Forced)), mkConst(Target & ~Forced));
  }
  if (auto Predicate = detail::recoverDisjointFieldEquality(*this, A, B))
    return Predicate;
  // Equality is commutative, so order the operands for canonicity.
  if (B < A)
    std::swap(A, B);
  return intern(SymOp::Eq, 1, {A, B}, 0);
}

SymRef SymContext::mkNe(SymRef A, SymRef B) { return mkNot(mkEq(A, B)); }

SymRef SymContext::mkUlt(SymRef A, SymRef B) {
  assert(width(A) == width(B));
  if (A == B)
    return mkFalse();
  if (isConst(A) && isConst(B))
    return constValue(A).ult(constValue(B)) ? mkTrue() : mkFalse();
  // Nothing is below zero, and nothing is at or above the maximum.
  if (isConstZero(B))
    return mkFalse();
  if (isConstZero(A))
    return mkNe(B, A);
  if (auto Order = compareConstantWithZExtMaximum(*this, B, A))
    if (*Order >= 0)
      return mkFalse();
  if (auto Order = compareConstantWithZExtMaximum(*this, A, B))
    if (*Order > 0)
      return mkTrue();
  if (isConstOnes(B) && !isConst(A))
    return mkNe(A, B);
  return intern(SymOp::Ult, 1, {A, B}, 0);
}

SymRef SymContext::mkUle(SymRef A, SymRef B) {
  assert(width(A) == width(B));
  if (A == B)
    return mkTrue();
  if (isConst(A) && isConst(B))
    return constValue(A).ule(constValue(B)) ? mkTrue() : mkFalse();
  if (isConstZero(A))
    return mkTrue();
  if (isConstZero(B))
    return mkEq(A, B);
  if (auto Order = compareConstantWithZExtMaximum(*this, A, B))
    if (*Order >= 0)
      return mkTrue();
  if (auto Order = compareConstantWithZExtMaximum(*this, B, A))
    if (*Order > 0)
      return mkFalse();
  if (isConstOnes(B))
    return mkTrue();
  return intern(SymOp::Ule, 1, {A, B}, 0);
}

SymRef SymContext::mkSlt(SymRef A, SymRef B) {
  assert(width(A) == width(B));
  if (A == B)
    return mkFalse();
  if (isConst(A) && isConst(B))
    return constValue(A).slt(constValue(B)) ? mkTrue() : mkFalse();
  // A one-bit signed word orders one before zero.
  if (width(A) == 1)
    return isConstZero(B) ? A : mkUlt(B, A);
  if (isConstZero(B) && isBitwise(op(A))) {
    if (SymRef Predicate = detail::recoverSignComparison(*this, A))
      return Predicate;
  }
  return intern(SymOp::Slt, 1, {A, B}, 0);
}

SymRef SymContext::mkSle(SymRef A, SymRef B) {
  assert(width(A) == width(B));
  if (A == B)
    return mkTrue();
  if (isConst(A) && isConst(B))
    return constValue(A).sle(constValue(B)) ? mkTrue() : mkFalse();
  return intern(SymOp::Sle, 1, {A, B}, 0);
}

} // namespace neverd::symbolic
