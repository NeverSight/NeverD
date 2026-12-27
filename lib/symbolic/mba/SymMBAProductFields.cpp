//===- SymMBAProductFields.cpp - Project native product fields
//-------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Restrict native fields and combine digits exposed by product factoring,
/// accounting for shifts supplied by the scale and the other factors.
///
//===----------------------------------------------------------------------===//

#include "Limits.h"
#include "SymMBADetail.h"
#include "SymMBAProductDetail.h"

#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace neverd::symbolic::detail::product {
namespace {

// One masked factor in its observable coordinates:
//    Bias + ((((C * X + D) >> P) & Select) ^ Toggle).
// Below the first variable bit only D and the literal gates matter.
// Every higher bit of the multiple can vary independently, since
// multiplication by an odd word permutes residues of every width.
struct ScaleField {
  SymRef X;
  uint64_t C = 1, D = 0, Select, Toggle = 0, Bias = 0;
  unsigned P = 0, Low = 0, Zeros = 0, End = 0;
  bool Sign = false;
  static uint64_t bits(unsigned N) {
    return llvm::maskTrailingOnes<uint64_t>(N);
  }

  bool read(const SymContext &Ctx, SymRef V, unsigned Width) {
    Select = bits(Width);
    // Keep addition after a gate separate: its carries must not be
    // projected as if the bias were part of the input multiple.
    if (Ctx.op(V) == SymOp::Add && Ctx.numOperands(V) == 2 &&
        Ctx.isConst(Ctx.operand(V, 0)) &&
        isBitwise(Ctx.op(Ctx.operand(V, 1)))) {
      Bias = Ctx.constWords(Ctx.operand(V, 0)).front();
      V = Ctx.operand(V, 1);
    }
    // Compose literal bit gates from outside in. A forced bit is
    // no longer affected by the expression inside it.
    for (size_t I = 0; I < limits::kMaxSliceProductFactors; ++I) {
      const auto Op = Ctx.op(V);
      if (Op == SymOp::Not) {
        Toggle ^= Select;
        V = Ctx.operand(V, 0);
        continue;
      }
      if (!isBitwise(Op) || Ctx.numOperands(V) != 2 ||
          !Ctx.isConst(Ctx.operand(V, 0)))
        break;
      const auto M = Ctx.constWords(Ctx.operand(V, 0)).front();
      if (Op == SymOp::And)
        Select &= M;
      else if (Op == SymOp::Or) {
        Toggle ^= M & Select;
        Select &= ~M;
      } else if (Op == SymOp::Xor)
        Toggle ^= M & Select;
      else
        return false;
      V = Ctx.operand(V, 1);
    }
    if (Ctx.op(V) == SymOp::LShr || Ctx.op(V) == SymOp::AShr) {
      if (!Ctx.isConst(Ctx.operand(V, 1)))
        return false;
      P = Ctx.constWords(Ctx.operand(V, 1)).front();
      Sign = Ctx.op(V) == SymOp::AShr;
      if (!Sign)
        Select &= bits(Width - P);
      V = Ctx.operand(V, 0);
    }
    // A sign-extended low slice carries its own sign position.
    // Arithmetic shifts on either side of that extension compose,
    // saturating at the top bit of the slice, not the outer width.
    End = Width;
    if (Ctx.op(V) == SymOp::SExt && (!P || Sign)) {
      V = Ctx.operand(V, 0);
      End = Ctx.width(V);
      Sign = true;
      if (Ctx.op(V) == SymOp::AShr && Ctx.isConst(Ctx.operand(V, 1))) {
        P += Ctx.constWords(Ctx.operand(V, 1)).front();
        V = Ctx.operand(V, 0);
      }
      P = std::min(P, End - 1);
    }
    if (Ctx.op(V) == SymOp::Add && Ctx.numOperands(V) == 2 &&
        Ctx.isConst(Ctx.operand(V, 0))) {
      D = Ctx.constWords(Ctx.operand(V, 0)).front();
      V = Ctx.operand(V, 1);
    }
    if (scaledAtom(Ctx, V)) {
      C = Ctx.constWords(Ctx.operand(V, 0)).front();
      V = Ctx.operand(V, 1);
    }
    // A low projection of a sum or product distributes in the
    // builder. Only undo that projection at the variable, not a cut
    // through an unrelated word or a free-standing narrow variable.
    if (End != Width) {
      if (Ctx.op(V) != SymOp::Extract || Ctx.node(V).Aux)
        return false;
      V = Ctx.operand(V, 0);
    }
    if (!Ctx.isVar(V) || Ctx.width(V) != Width)
      return false;
    X = V;
    const unsigned L = std::countr_zero(C);
    Low = L - std::min(L, P);
    Toggle ^= (D >> P) & bits(Low) & Select;
    Select &= ~bits(Low);
    Zeros = std::countr_zero(Select | Toggle | Bias);
    return true;
  }

  // Only the first Live bits of this factor can reach the result.
  // Keep every bit feeding a live carry, including those below P.
  SymRef restrictTo(SymContext &Ctx, unsigned Width, unsigned Live,
                    uint64_t &Scale, SymRef Old) const {
    const auto M = bits(Live);
    const auto Keep = Select & M, Flip = Toggle & M;
    if (!Keep)
      return Ctx.mkConst(Width, Flip);
    const auto High = std::bit_width(Keep);
    // A single selected bit and a mask covering only sign copies
    // both expose one source bit. Keep the entire weight of the mask,
    // including any gaps. The column at P+High-1 may still get a carry.
    if ((P || End != Width) && (!Flip || Flip == Keep) &&
        (std::has_single_bit(Keep) || !(Keep & bits(End - P - 1)))) {
      const unsigned At = std::min<unsigned>(End, P + High) - 1;
      Scale = (Scale * Keep) & bits(Width);
      // Factor only guaranteed zeros. Keep every lower bit that
      // can carry into the selected position, even for a single bit.
      const unsigned Z = std::countr_zero(C);
      const unsigned J = At - Z;
      const auto U = (C >> Z) & bits(J + 1);
      const auto V = (D >> Z) & bits(J);
      const bool Invert = bool(Flip) ^ bool((D >> At) & 1);
      auto Word = X;
      // -X + (2^J-1) differs from ~X in bit J exactly; its Jth
      // bit is therefore X's. Otherwise retain all carries below J.
      if (U != bits(J + 1) || V != bits(J)) {
        if (U == bits(J + 1))
          Word = Ctx.mkNeg(X);
        else if (U != 1)
          Word = Ctx.mkMul(Ctx.mkConst(Width, U), X);
        if (V)
          Word = Ctx.mkAdd(Ctx.mkConst(Width, V), Word);
      }
      if (!J && unsigned(std::countr_zero(Keep)) + 1 == Live)
        return Invert ? Ctx.mkNot(X) : X;
      if (unsigned(std::countr_zero(Scale)) >= J) {
        Scale >>= J;
        if (Scale != 1 && Scale == bits(Width - J))
          Scale = bits(Width);
        return Ctx.mkAnd(Invert ? Ctx.mkNot(Word) : Word,
                         Ctx.mkConst(Width, uint64_t(1) << J));
      }
      auto Bit = Ctx.mkExtract(Word, J, 1);
      return Ctx.mkZExt(Invert ? Ctx.mkNot(Bit) : Bit, Width);
    }
    if (Sign && P + High > End)
      return Old;
    const unsigned Drop = std::min(Low, Zeros);
    const unsigned Base = std::min<unsigned>(P, std::countr_zero(C));
    const auto Data = bits(unsigned(High) + P);
    uint64_t A = (C & Data) >> (Base + Drop);
    uint64_t B = (D & Data) >> (Base + Drop);
    B &= ~bits(Low - Drop);
    const unsigned Right = P - Base;
    uint64_t V = Flip >> Drop;
    const uint64_t Mask = Keep >> Drop, All = bits(Live - Drop);
    if (!Right && Keep == (M & ~bits(Low)) &&
        (!(Keep & Flip) || (Keep & Flip) == Keep)) {
      // Complementing the whole variable prefix negates its slope.
      // Independently forced low bits cannot carry into that prefix.
      if (Keep & Flip) {
        A = (-A) & All;
        B = ((~B) & Mask);
      }
      B |= V & ~Mask;
      V = 0;
    } else if ((A != 1 || B) && P && !Sign && !Flip &&
               Keep == (M & bits(Width - P)) && Ctx.op(Old) == SymOp::And &&
               Ctx.op(Ctx.operand(Old, 1)) == SymOp::LShr)
      return Ctx.operand(Old, 1);
    Scale <<= Drop;
    if (!Right && B == A && !V && Keep == (M & ~bits(Low)))
      return Ctx.mkMul(Ctx.mkConst(Width, -A), Ctx.mkNot(X));
    if (A != 1 && A == (Data >> (Base + Drop))) {
      A = bits(Width);
      if (B == (Data >> (Base + Drop)))
        B = A;
    }
    auto Val = A == 1 ? X : Ctx.mkMul(Ctx.mkConst(Width, A), X);
    if (B)
      Val = Ctx.mkAdd(Val, Ctx.mkConst(Width, B));
    if (Right)
      Val = Ctx.mkLShr(Val, Ctx.mkConst(Width, Right));
    if (Keep != (M & ~bits(Low)) && ((V & Mask) || ((V | Mask) != All)))
      Val = Ctx.mkAnd(Val, Ctx.mkConst(Width, Mask));
    if (V)
      Val = (V & Mask) ? Ctx.mkXor(Val, Ctx.mkConst(Width, V))
                       : Ctx.mkOr(Val, Ctx.mkConst(Width, V));
    return Val;
  }
};

struct Line {
  SymRef X;
  uint64_t Slope = 0, Bias = 0;
};

Line readLine(const SymContext &Ctx, SymRef V) {
  if (Ctx.op(V) != SymOp::Add || Ctx.numOperands(V) != 2 ||
      !Ctx.isConst(Ctx.operand(V, 0)))
    return {};
  auto X = Ctx.operand(V, 1);
  uint64_t A = 1;
  if (scaledAtom(Ctx, X)) {
    A = Ctx.constWords(Ctx.operand(X, 0)).front();
    X = Ctx.operand(X, 1);
  }
  if (!Ctx.isVar(X))
    return {};
  return {X, A, Ctx.constWords(Ctx.operand(V, 0)).front()};
}

} // namespace

// A zero contributed by one operand also hides high bits of every
// other operand. Compute all the precisions before rebuilding any of them.
SymRef restrictScaleFields(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                           size_t Bytes) {
  constexpr auto N = limits::kMaxSliceProductFactors;
  const auto Width = Ctx.width(Root);
  const auto Ops = Ctx.operands(Root);
  if (Width > 64 || Ops.size() > 1 + N || Ops.size() < 3 ||
      !Ctx.isConst(Ops.front()) ||
      (Ops.size() - 1) * (sizeof(ScaleField) + sizeof(SymRef)) +
              sizeof(SymRef) >
          Bytes)
    return Root;
  auto K = Ctx.constWords(Ops.front()).front();
  if (K & 1)
    return Root;
  auto Body = Ops.drop_front();
  if (llvm::all_of(Body, [&](SymRef X) { return Ctx.isVar(X); }))
    return Root;
  const auto Cost = readingCost(Ctx, Root);
  if (!Budget.canConsume(Cost))
    return Root;
  unsigned Live = Width - std::countr_zero(K);
  llvm::SmallVector<ScaleField, N> Fields;
  Fields.resize(Body.size());
  bool HasWord = false;
  for (auto [I, F] : llvm::enumerate(Body)) {
    auto &Field = Fields[I];
    if (!Field.read(Ctx, F, Width)) {
      if (!simpleWord(Ctx, F))
        return Root;
      continue;
    }
    if (Field.Zeros >= Live) {
      Budget.consume(Cost);
      return Ctx.mkZero(Width);
    }
    Live -= Field.Zeros;
    HasWord |= !Ctx.isVar(F);
  }
  if (!HasWord)
    return Root;
  Budget.consume(Cost);
  llvm::SmallVector<SymRef, 1 + N> Values(Ops);
  for (auto [I, F] : llvm::enumerate(Fields)) {
    if (!F.X)
      continue;
    auto &V = Values[I + 1];
    const auto Limit = Live + F.Zeros;
    if (F.Bias & (F.Toggle | F.Select) & ScaleField::bits(Limit - 1)) {
      // Reattach the inner multiplier before adding the visible bias.
      uint64_t Inner = 1;
      V = F.restrictTo(Ctx, Width, Limit, Inner, Ctx.operand(V, 1));
      if (Inner != 1)
        V = Ctx.mkMul(Ctx.mkConst(Width, Inner), V);
      V = Ctx.mkAdd(Ctx.mkConst(Width, F.Bias & ScaleField::bits(Limit)), V);
    } else {
      // Addition cannot carry into a surviving bit. The last live
      // bit can toggle even when both operands contribute to it.
      F.Toggle ^= F.Bias;
      V = F.restrictTo(Ctx, Width, Limit, K, V);
    }
  }
  Values[0] = Ctx.mkConst(Width, K);
  auto Result = Ctx.mkMul(Values);
  if (Ctx.op(Result) != SymOp::Mul)
    return Result;
  // Materializing a constant factor may expose an outer coefficient
  // that was not present before projection. Read the canonical product.
  auto Terms = Ctx.operands(Result);
  if (!Ctx.isConst(Terms.front()) || Terms.size() > N + 1)
    return Result;
  K = Ctx.constWords(Terms.front()).front();
  const size_t Retry = 4 + Terms.size() - 1;
  if (!Budget.canConsume(Retry))
    return Result;
  for (size_t I = 1; I < Terms.size(); ++I) {
    auto F = readLine(Ctx, Terms[I]);
    if (!F.X || F.Slope == 1)
      continue;
    Budget.consume(Retry);
    Values.assign(Terms.begin(), Terms.end());
    Values[I] = Ctx.mkAdd(Ctx.mkMul(Ctx.mkConst(Width, F.Slope * K), F.X),
                          Ctx.mkConst(Width, F.Bias * K));
    auto Other = Ctx.mkMul(llvm::ArrayRef(Values).drop_front());
    if (readingScore(Ctx, Other) <= readingScore(Ctx, Result))
      return Other;
    break;
  }
  return Result;
}

// Identical source windows commute with a bitwise operation. Even
// when a narrow field has live padding, extract it once, after the join.
// For an unsigned field an available power of two can put it back at
// either source offset, leaving at most one relative shift.
SymRef joinPackedWindows(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                         size_t Bytes) {
  const unsigned W = Ctx.width(Root), Count = Ctx.numOperands(Root);
  constexpr auto Limit = 1 + limits::kMaxSliceProductFactors;
  if (W > 64 || Count > Limit || !Ctx.isConst(Ctx.operand(Root, 0)) ||
      Bytes < (Count + 2) * sizeof(SymRef) + 2 * sizeof(unsigned))
    return Root;
  auto K = Ctx.constWords(Ctx.operand(Root, 0)).front();
  if (K & 1)
    return Root;
  llvm::SmallVector<SymRef, Limit> Args;
  for (unsigned I = 1; I < Count; ++I) {
    const auto V = Ctx.operand(Root, I);
    const bool Signed = Ctx.op(V) == SymOp::SExt;
    if (!Signed && Ctx.op(V) != SymOp::ZExt)
      continue;
    const auto Low = Ctx.operand(V, 0);
    if (!isBitwise(Ctx.op(Low)))
      continue;
    std::array<unsigned, 2> Starts;
    auto Pair = projectedVariables(Ctx, Low, W, &Starts);
    if (!Pair[0])
      continue;
    auto &[P, Q] = Starts;
    const auto Bits = Ctx.width(Low);
    if (P != Q) {
      // Pay for a relative shift only if we can remove the scale.
      if (Signed || K == 1 || !std::has_single_bit(K))
        continue;
      if (K == (uint64_t(1) << Q)) {
        std::swap(P, Q);
        std::swap(Pair[0], Pair[1]);
      }
      if (K != (uint64_t(1) << P))
        continue;
    } else if (!P)
      continue;
    const size_t Work = (Args.empty() ? Count : 0) + 5 + 2 * (P != Q);
    if (!Budget.canConsume(Work))
      break;
    Budget.consume(Work);
    if (Args.empty()) {
      auto Ops = Ctx.operands(Root);
      Args.assign(Ops.begin(), Ops.end());
    }
    if (P != Q) {
      const auto D = Ctx.mkConst(W, P < Q ? Q - P : P - Q);
      Pair[1] = P < Q ? Ctx.mkLShr(Pair[1], D) : Ctx.mkShl(Pair[1], D);
    }
    auto Joined = Ctx.rebuild(Low, Pair);
    if (!Signed && unsigned(std::countr_zero(K)) >= P) {
      // Restore only the selected interval. Bits above it can still
      // reach the product when this was a zero-extended interior field.
      auto M = llvm::maskTrailingOnes<uint64_t>(Bits) << P;
      Args[I] = Ctx.mkAnd(Joined, Ctx.mkConst(W, M));
      K >>= P;
    } else if (P + Bits == W) {
      auto Shift = Ctx.mkConst(W, P);
      Args[I] = Signed ? Ctx.mkAShr(Joined, Shift) : Ctx.mkLShr(Joined, Shift);
    } else {
      auto Field = Ctx.mkExtract(Joined, P, Bits);
      Args[I] = Signed ? Ctx.mkSExt(Field, W) : Ctx.mkZExt(Field, W);
    }
  }
  if (Args.empty())
    return Root;
  Args.front() = Ctx.mkConst(W, K);
  return Ctx.mkMul(Args);
}

// Projection may have turned a masked input into a literal, or made
// the mixed term of two affine factors a multiple of 2^W. In either
// case the remaining coefficients can be formed directly.
static SymRef contractAffine(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                             size_t Bytes) {
  if (Ctx.op(T) != SymOp::Mul || Ctx.width(T) > 64 || Ctx.numOperands(T) != 2 ||
      Bytes < 6 * sizeof(SymRef))
    return T;
  const unsigned W = Ctx.width(T);
  const auto All = llvm::maskTrailingOnes<uint64_t>(W);
  auto A = Ctx.operand(T, 0), B = Ctx.operand(T, 1);
  auto Scale = Ctx.isConst(A);
  auto Literal = [&](SymRef X) { return Ctx.constWords(X).front(); };
  auto K = [&](uint64_t C) { return Ctx.mkConst(W, C); };
  if (Scale && Ctx.op(B) == SymOp::Or && Ctx.numOperands(B) == 2 &&
      Ctx.isConst(Ctx.operand(B, 0)) && Literal(Ctx.operand(B, 0)) == 1) {
    auto F = Ctx.operand(B, 1);
    if (Ctx.op(F) == SymOp::And && Ctx.numOperands(F) == 2 &&
        Ctx.isConst(Ctx.operand(F, 0)) && !(Literal(Ctx.operand(F, 0)) & 1)) {
      auto X = Ctx.operand(F, 1);
      if ((Ctx.isVar(X) ||
           (scaledAtom(Ctx, X) && Ctx.isVar(Ctx.operand(X, 1)))) &&
          Budget.canConsume(5)) {
        Budget.consume(5);
        return Ctx.mkMul(K(-Literal(A)), Ctx.mkNot(F));
      }
    }
    return T;
  }
  auto R = readLine(Ctx, B);
  if (!R.X || R.Slope == 1)
    return T;
  if (Scale) {
    if (!Budget.canConsume(5))
      return T;
    Budget.consume(5);
    auto C = Literal(A);
    return Ctx.mkAdd(K(C * R.Bias), Ctx.mkMul(K(C * R.Slope), R.X));
  }
  auto L = readLine(Ctx, A);
  if (!L.X || L.Slope == 1 || (L.Slope * R.Slope & All) ||
      !Budget.canConsume(10))
    return T;
  Budget.consume(10);
  auto X = L.Slope * R.Bias & All, Y = R.Slope * L.Bias & All;
  auto Body = X == Y ? Ctx.mkMul(K(X), Ctx.mkAdd(L.X, R.X))
                     : Ctx.mkAdd(Ctx.mkMul(K(X), L.X), Ctx.mkMul(K(Y), R.X));
  return Ctx.mkAdd(K(L.Bias * R.Bias), Body);
}

// Revisit the two coordinates exposed by factoring a product. Moving
// the *outer* coefficient inside can pay a shift that neither row could
// pay on its own.
static SymRef joinProductDigits(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                                size_t Bytes) {
  const unsigned W = Ctx.width(T);
  if (W > 64 || Ctx.op(T) != SymOp::Mul ||
      Ctx.numOperands(T) > 1 + limits::kMaxSliceProductFactors)
    return T;
  auto Ops = Ctx.operands(T);
  const bool Scaled = Ctx.isConst(Ops.front());
  const auto All = llvm::maskTrailingOnes<uint64_t>(W);
  const auto Outer = Scaled ? Ctx.constWords(Ops.front()).front() : uint64_t(1);
  if (Ops.size() - Scaled > limits::kMaxSliceProductFactors)
    return T;
  for (auto Sum : Ops.drop_front(Scaled)) {
    if (Ctx.op(Sum) != SymOp::Add || Ctx.numOperands(Sum) != 2)
      continue;
    struct Digit {
      SymRef Word;
      uint64_t Mask = 0, Unit = 0, Sign = 0;
      unsigned P = 0;
    };
    auto Read = [&](SymRef V) -> Digit {
      Digit D;
      D.Unit = Outer;
      D.Mask = All;
      if (scaledAtom(Ctx, V)) {
        D.Unit = D.Unit * Ctx.constWords(Ctx.operand(V, 0)).front() & All;
        V = Ctx.operand(V, 1);
      }
      auto Op = Ctx.op(V);
      if (Op == SymOp::And && Ctx.numOperands(V) == 2 &&
          Ctx.isConst(Ctx.operand(V, 0))) {
        D.Mask = Ctx.constWords(Ctx.operand(V, 0)).front();
        V = Ctx.operand(V, 1);
      } else if ((Op == SymOp::LShr || Op == SymOp::AShr) &&
                 Ctx.isConst(Ctx.operand(V, 1))) {
        D.P = Ctx.constWords(Ctx.operand(V, 1)).front();
        D.Mask &= ~llvm::maskTrailingOnes<uint64_t>(D.P);
        if (Op == SymOp::AShr)
          D.Sign = uint64_t(1) << (W - 1);
        V = Ctx.operand(V, 0);
      } else if (Op == SymOp::SExt || Op == SymOp::ZExt) {
        auto Low = Ctx.operand(V, 0);
        if (Ctx.op(Low) != SymOp::Extract)
          return {};
        V = Ctx.operand(Low, 0);
        if (Ctx.width(V) != W)
          return {};
        D.P = Ctx.node(Low).Aux;
        const unsigned N = Ctx.width(Low);
        D.Mask = llvm::maskTrailingOnes<uint64_t>(N) << D.P;
        if (Op == SymOp::SExt)
          D.Sign = uint64_t(1) << (N + D.P - 1);
      }
      if (Ctx.isVar(V) || simpleWord(Ctx, V) ||
          (Ctx.op(V) == SymOp::Mul && Ctx.numOperands(V) == 2 &&
           Ctx.isVar(Ctx.operand(V, 0)) && Ctx.isVar(Ctx.operand(V, 1))))
        D.Word = V;
      return D;
    };
    auto A = Read(Ctx.operand(Sum, 0)), B = Read(Ctx.operand(Sum, 1));
    unsigned Pad = 0;
    for (auto F : Ops.drop_front(Scaled))
      if (Ctx.op(F) == SymOp::And && Ctx.isConst(Ctx.operand(F, 0)))
        Pad += std::countr_zero(Ctx.constWords(Ctx.operand(F, 0)).front());
    if (Pad >= W)
      continue;
    const unsigned Live = W - Pad;
    if (!A.Word || A.Word != B.Word) {
      // A coefficient outside the surviving prefix cannot affect
      // this product even if its digit is opaque.
      if (!Pad)
        continue;
      auto Left = Ctx.operand(Sum, 0), Right = Ctx.operand(Sum, 1);
      auto Dead = [&](SymRef F) {
        return Ctx.op(F) == SymOp::Mul && Ctx.isConst(Ctx.operand(F, 0)) &&
               unsigned(std::countr_zero(
                   Ctx.constWords(Ctx.operand(F, 0)).front())) +
                       std::countr_zero(Outer) >=
                   Live;
      };
      if (!Dead(Left))
        std::swap(Left, Right);
      if (!Dead(Left))
        continue;
      if (Ctx.op(Right) == SymOp::Mul &&
          Ops.size() - Scaled - 1 + Ctx.numOperands(Right) -
                  Ctx.isConst(Ctx.operand(Right, 0)) >
              limits::kMaxSliceProductFactors)
        continue;
      const auto Work = Ops.size() + Ctx.numOperands(Right);
      if (!Budget.canConsume(Work) || Bytes < Work * sizeof(SymRef))
        return T;
      Budget.consume(Work);
      auto Values = llvm::to_vector(Ops);
      *llvm::find(Values, Sum) = Right;
      auto Result = Ctx.mkMul(Values);
      return readingScore(Ctx, Result) < readingScore(Ctx, T) ? Result : T;
    }
    // Remove a common displacement d only if every edge can supply
    // the difference. Mask positions are now relative to d.
    auto Need = [](const Digit &D) {
      return D.P - std::min<unsigned>(D.P, std::countr_zero(D.Unit));
    };
    unsigned Shift = std::max(Need(A), Need(B));
    if (unsigned(std::countr_zero(A.Mask | B.Mask)) < Shift)
      continue;
    for (auto *D : {&A, &B}) {
      D->Unit =
          D->P < Shift ? D->Unit << (Shift - D->P) : D->Unit >> (D->P - Shift);
      D->Mask >>= Shift;
      D->Sign >>= Shift;
    }
    const auto Full = llvm::maskTrailingOnes<uint64_t>(W - Shift);
    const auto Signs = A.Sign | B.Sign;
    const size_t Work = Ops.size() + 7;
    if (!Budget.canConsume(Work) ||
        Bytes < Ops.size() * sizeof(SymRef) + 2 * sizeof(Digit))
      return T;
    auto Merge = [&](uint64_t Base) -> SymRef {
      MaskWeight Pieces(Live);
      auto Add = [&](uint64_t M, uint64_t K) {
        return Pieces.add(M, K - Base);
      };
      auto Weight = [](const Digit &D, uint64_t M) {
        return !(M & D.Mask) ? 0 : (D.Sign & M) ? -D.Unit : D.Unit;
      };
      if (!Add(Full & ~(A.Mask | B.Mask), 0) ||
          !Add(A.Mask & ~B.Mask & ~Signs, A.Unit) ||
          !Add(B.Mask & ~A.Mask & ~Signs, B.Unit) ||
          !Add(A.Mask & B.Mask & ~Signs, A.Unit + B.Unit) ||
          !Add(A.Sign, Weight(A, A.Sign) + Weight(B, A.Sign)) ||
          !Add(B.Sign & ~A.Sign, Weight(A, B.Sign) + Weight(B, B.Sign)))
        return {};
      const auto Mask = Pieces.Mask, Unit = Pieces.Unit;
      Budget.consume(Work);
      if (!Shift && Base &&
          !((2 * Base + Unit) & llvm::maskTrailingOnes<uint64_t>(Live))) {
        // Base*X - 2*Base*(X&M) = Base*((X^M)-M).
        auto V = Ctx.mkXor(A.Word, Ctx.mkConst(W, Mask));
        return Ctx.mkAdd(Ctx.mkMul(Ctx.mkConst(W, Base), V),
                         Ctx.mkConst(W, -Base * Mask));
      }
      auto K = llvm::APInt(W, Unit & All);
      if (Mask)
        trimWeight(K, Live - std::countr_zero(Mask));
      auto X = A.Word;
      if (Shift)
        X = Ctx.mkLShr(X, Ctx.mkConst(W, Shift));
      auto V = Ctx.mkZero(W);
      if (Mask) {
        auto M = Mask == Full ? X : Ctx.mkAnd(X, Ctx.mkConst(W, Mask));
        V = Ctx.mkMul(Ctx.mkConst(K), M);
      }
      if (Base) {
        auto Scale = llvm::APInt(W, Base & All);
        trimWeight(Scale, Live);
        V = Ctx.mkAdd(Ctx.mkMul(Ctx.mkConst(Scale), X), V);
      }
      return V;
    };
    // Save the outer operands before either spelling can intern nodes.
    auto Values = llvm::to_vector(Ops.drop_front(Scaled));
    auto V = Merge(0);
    // If a complete unshifted word is already present, using that
    // same baseline only reproduces the existing two terms.
    if (!V && A.Mask == Full && B.Mask != Full && (B.P || A.P || Pad))
      V = Merge(A.Unit + B.Unit);
    if (!V && B.Mask == Full && A.Mask != Full && (B.P || A.P || Pad))
      V = Merge(A.Unit + B.Unit);
    if (!V && (A.Mask != Full || A.P || B.P))
      V = Merge(A.Unit);
    if (!V && (B.Mask != Full || A.P || B.P))
      V = Merge(B.Unit);
    if (!V)
      return T;
    *llvm::find(Values, Sum) = V;
    if (Ctx.op(V) == SymOp::Mul && Values.size() - 1 + Ctx.numOperands(V) -
                                           Ctx.isConst(Ctx.operand(V, 0)) >
                                       limits::kMaxSliceProductFactors)
      return T;
    if (Values.size() == 2 && Ctx.isConst(V) && !Ctx.isConstZero(V)) {
      // A constant sum can leave an unrelated lone shift.
      auto F = Values.front() == V ? Values.back() : Values.front();
      if (Ctx.op(F) == SymOp::LShr) {
        auto X = Ctx.operand(F, 0);
        if (!Ctx.isVar(X) && !simpleWord(Ctx, X))
          return T;
      }
    }
    auto M = Ctx.mkMul(Values);
    return readingScore(Ctx, M) < readingScore(Ctx, T) ? M : T;
  }
  return T;
}

// When two rows have been projected independently, a shared
// coordinate can survive with different masks. Compare only the bits
// paid for by the coefficient and the OTHER factors in each row.
SymRef shareProductDigit(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                         size_t Bytes) {
  if (Ctx.op(T) != SymOp::Add || Ctx.numOperands(T) != 2 || Ctx.width(T) > 64)
    return T;
  auto A = Ctx.operand(T, 0), B = Ctx.operand(T, 1);
  if (Ctx.op(A) != SymOp::Mul || Ctx.op(B) != SymOp::Mul ||
      Ctx.numOperands(A) > 1 + limits::kMaxSliceProductFactors ||
      Ctx.numOperands(B) > 1 + limits::kMaxSliceProductFactors)
    return T;
  auto W = Ctx.width(T);
  const auto All = llvm::maskTrailingOnes<uint64_t>(W);
  auto Literal = [&](SymRef V) {
    return Ctx.constWords(Ctx.operand(V, 0)).front();
  };
  auto Masked = [&](SymRef V) {
    return Ctx.op(V) == SymOp::And && Ctx.numOperands(V) == 2 &&
           Ctx.isConst(Ctx.operand(V, 0));
  };
  auto Shift = [&](SymRef V) {
    return (Ctx.op(V) == SymOp::LShr || Ctx.op(V) == SymOp::AShr) &&
           Ctx.isConst(Ctx.operand(V, 1));
  };
  auto Base = [&](SymRef V) {
    if (Masked(V))
      return Ctx.operand(V, 1);
    if (Shift(V))
      return Ctx.operand(V, 0);
    return V;
  };
  auto Rest = [&](SymRef V) {
    return Ctx.operands(V).drop_front(Ctx.isConst(Ctx.operand(V, 0)));
  };
  auto L = Rest(A), R = Rest(B);
  if (L.size() < 2 || R.size() < 2 ||
      L.size() + R.size() > limits::kMaxSliceProductFactors)
    return T;
  auto Simple = [&](SymRef V) {
    auto X = Base(V);
    return Ctx.isVar(X) || simpleWord(Ctx, X);
  };
  if (!llvm::all_of(L, Simple) || !llvm::all_of(R, Simple))
    return T;
  struct Field {
    uint64_t M, K;
    unsigned Live, Pad;
  };
  auto Read = [&](SymRef V, SymRef F) -> Field {
    uint64_t K = Ctx.isConst(Ctx.operand(V, 0)) ? Literal(V) : 1;
    auto M = Masked(F) ? Literal(F) : All;
    if (Shift(F)) {
      // For a fully paid shift the signed and unsigned fill agree.
      const auto P = Ctx.constWords(Ctx.operand(F, 1)).front();
      if (P >= W || P > unsigned(std::countr_zero(K)))
        return {};
      K >>= P;
      M &= ~llvm::maskTrailingOnes<uint64_t>(P);
    }
    unsigned Pad = 0;
    for (auto X : Rest(V))
      if (Masked(X))
        Pad += std::countr_zero(Literal(X));
    if (Masked(F))
      Pad -= std::countr_zero(M);
    unsigned Z = std::countr_zero(K) + Pad;
    if (Z >= W)
      return {};
    return {M, K, W - Z, Pad};
  };
  for (auto U : L)
    for (auto V : R) {
      auto X = Base(U);
      if (X != Base(V))
        continue;
      if (L.size() > 2 && R.size() > 2 && llvm::count(L, U) > 1 &&
          llvm::count(R, V) > 1)
        continue;
      auto F = Read(A, U), G = Read(B, V);
      if (!F.Live || !G.Live ||
          ((F.M ^ G.M) &
           llvm::maskTrailingOnes<uint64_t>(std::min(F.Live, G.Live))))
        continue;
      auto M = F.Live >= G.Live ? F.M : G.M;
      const unsigned Bits = std::max(F.Live, G.Live);
      if (unsigned(std::countr_one(M)) >= Bits)
        M = All;
      auto Z = unsigned(std::countr_zero(M));
      if (F.Pad + Z >= W || G.Pad + Z >= W)
        continue;
      // Dropping one factor may expose either sum to flattening.
      auto Extra = [&](auto Factors, SymRef Removed) -> size_t {
        if (Factors.size() != 2)
          return 0;
        auto Other =
            Factors.front() == Removed ? Factors.back() : Factors.front();
        return Ctx.op(Other) == SymOp::Add ? Ctx.numOperands(Other) - 1 : 0;
      };
      const size_t Work = Ctx.numOperands(A) + Ctx.numOperands(B) + 4 +
                          Extra(L, U) + Extra(R, V);
      if (!Budget.canConsume(Work) || Bytes < Work * sizeof(SymRef))
        return T;
      Budget.consume(Work);
      // Own both rows across all builders, including constant creation.
      auto First = llvm::to_vector(L), Second = llvm::to_vector(R);
      auto Drop = [&](auto &Factors, SymRef Factor, Field D) {
        llvm::APInt K(W, D.K);
        trimWeight(K, W - Z - D.Pad);
        *llvm::find(Factors, Factor) = Ctx.mkConst(K);
        return Ctx.mkMul(Factors);
      };
      auto Left = Drop(First, U, F), Right = Drop(Second, V, G);
      auto Common = M == All ? X : Ctx.mkAnd(X, Ctx.mkConst(W, M));
      auto Out = Ctx.mkMul(Common, Ctx.mkAdd(Left, Right));
      return readingScore(Ctx, Out) < readingScore(Ctx, T) ? Out : T;
    }
  return T;
}

// A cancellation may leave a masked product with its original
// coefficient. Use the zeros actually present in the final row;
// projections that disappeared with a different row do not count.
static SymRef finishRow(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                        size_t Bytes) {
  if (Ctx.op(T) != SymOp::Mul || Ctx.width(T) > 64 || Ctx.numOperands(T) < 3 ||
      Ctx.numOperands(T) > 1 + limits::kMaxSliceProductFactors ||
      !Ctx.isConst(Ctx.operand(T, 0)))
    return T;
  const auto Terms = Ctx.operands(T);
  auto Factors = Terms.drop_front();
  const auto W = Ctx.width(T);
  auto Scale = Ctx.constValue(Terms.front());
  unsigned Z = 0;
  for (auto F : Factors)
    if (Ctx.op(F) == SymOp::And && Ctx.isConst(Ctx.operand(F, 0)))
      Z += std::countr_zero(Ctx.constWords(Ctx.operand(F, 0)).front());
  // If two words agree on k>=1 low bits, the difference
  // of their squares has at least k+1 zeros: the sum is even.
  if (Factors.size() == 2 && Factors[0] == Factors[1] &&
      Ctx.op(Factors[0]) == SymOp::And && Ctx.numOperands(Factors[0]) == 2 &&
      Ctx.isConst(Ctx.operand(Factors[0], 0))) {
    auto X = Ctx.operand(Factors[0], 1);
    const unsigned Bits =
        std::countr_one(Ctx.constWords(Ctx.operand(Factors[0], 0)).front());
    if (Bits && Bits + 1 + Scale.countr_zero() >= W &&
        (Ctx.isVar(X) || simpleWord(Ctx, X)) && Budget.canConsume(5) &&
        Bytes >= 5 * sizeof(SymRef)) {
      Budget.consume(5);
      return Ctx.mkMul({Terms.front(), X, X});
    }
  }
  if (Z) {
    if (!Budget.canConsume(Terms.size()) ||
        Bytes < Terms.size() * sizeof(SymRef))
      return T;
    if (Z + Scale.countr_zero() >= W) {
      Budget.consume(Terms.size());
      return Ctx.mkZero(W);
    }
    auto K = Scale;
    trimWeight(K, W - Z);
    if ((!K.isOne() && !K.isAllOnes()) || K == Scale)
      return T;
    Budget.consume(Terms.size());
    auto Values = llvm::to_vector(Terms);
    Values.front() = Ctx.mkConst(K);
    return Ctx.mkMul(Values);
  }
  // After lifting scales a product may newly observe parity alone.
  if (!Scale.isSignMask())
    return T;
  bool Match =
      std::adjacent_find(Factors.begin(), Factors.end()) != Factors.end();
  size_t Work = Terms.size();
  for (auto F : Factors) {
    if (Ctx.isVar(F))
      continue;
    if (!simpleWord(Ctx, F))
      return T;
    Work += Ctx.numOperands(F);
    Match |= llvm::any_of(Ctx.operands(F), [&](SymRef X) {
      return llvm::is_contained(Factors, X);
    });
  }
  if (!Match || !Budget.canConsume(Work) || Bytes < Work * sizeof(SymRef))
    return T;
  Budget.consume(Work);
  auto Values = llvm::to_vector(Factors);
  auto K = Terms.front();
  for (auto &F : Values)
    F = conditionedBit(Ctx, F, Values);
  llvm::erase_if(Values, [&](SymRef F) {
    return Ctx.isConst(F) && (Ctx.constWords(F).front() & 1);
  });
  auto Out = Values.empty() ? K : Ctx.mkMul(K, Ctx.mkAnd(Values));
  return readingScore(Ctx, Out) < readingScore(Ctx, T) ? Out : T;
}

// X*(X-1) and X*(1-X) both equal X&2 modulo four. Multiplying
// by an even mask of the same word leaves just their shared bit
// when only three product bits survive.
static SymRef collapseConsecutive(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                                  size_t Bytes) {
  auto Ops = Ctx.operands(T);
  const bool Scaled = Ctx.isConst(Ops.front());
  const auto W = Ctx.width(T);
  auto K = Scaled ? Ctx.constWords(Ops.front()).front() : uint64_t(1);
  if (Ops.size() - Scaled != 3 || unsigned(std::countr_zero(K)) + 3 != W ||
      !Budget.canConsume(8) || Bytes < 8 * sizeof(SymRef))
    return T;
  SymRef X, Field, Sum;
  for (auto F : Ops.drop_front(Scaled)) {
    if (Ctx.isVar(F))
      X = F;
    else if (Ctx.op(F) == SymOp::And && Ctx.numOperands(F) == 2 &&
             Ctx.isConst(Ctx.operand(F, 0)) &&
             (Ctx.constWords(Ctx.operand(F, 0)).front() & 3) == 2)
      Field = Ctx.operand(F, 1);
    else if (Ctx.op(F) == SymOp::Add && Ctx.numOperands(F) == 2 &&
             Ctx.isConst(Ctx.operand(F, 0)))
      Sum = F;
  }
  if (!X || !Sum || Field != X)
    return T;
  auto L = readLine(Ctx, Sum);
  if (L.X != X || !(L.Slope & 1) || ((L.Slope + L.Bias) & 3))
    return T;
  Budget.consume(8);
  return Ctx.mkMul(Ctx.mkConst(W, K * 2), Ctx.mkAnd(X, Ctx.mkConst(W, 2)));
}

// Two literal scales need only agree modulo the smaller observable
// prefix. Factor the full coefficient of the more precise row.
static SymRef shareRowScale(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                            size_t Bytes) {
  auto A = Ctx.operand(T, 0), B = Ctx.operand(T, 1);
  if (!Ctx.isConst(Ctx.operand(A, 0)) || !Ctx.isConst(Ctx.operand(B, 0)) ||
      Ctx.numOperands(A) < 3 || Ctx.numOperands(B) < 3)
    return T;
  auto Shift = [&](SymRef V) {
    unsigned Z = 0;
    for (auto X : Ctx.operands(V).drop_front())
      if (Ctx.op(X) == SymOp::And && Ctx.isConst(Ctx.operand(X, 0)))
        Z += std::countr_zero(Ctx.constWords(Ctx.operand(X, 0)).front());
    return Z;
  };
  unsigned P = Shift(A), Q = Shift(B);
  if (Q < P) {
    std::swap(A, B);
    std::swap(P, Q);
  }
  auto K = Ctx.operand(A, 0), L = Ctx.operand(B, 0);
  if (K == L || unsigned(std::countr_zero(Ctx.constWords(K).front() ^
                                          Ctx.constWords(L).front())) +
                        Q <
                    Ctx.width(T))
    return T;
  const size_t Work = 2 + Ctx.numOperands(A) + Ctx.numOperands(B);
  if (!Budget.canConsume(Work) || Bytes < Work * sizeof(SymRef))
    return T;
  Budget.consume(Work);
  auto U = Ctx.mkMul(Ctx.operands(A).drop_front());
  auto V = Ctx.mkMul(Ctx.operands(B).drop_front());
  auto Out = Ctx.mkMul(K, Ctx.mkAdd(U, V));
  return readingScore(Ctx, Out) < readingScore(Ctx, T) ? Out : T;
}

SymRef finishProduct(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                     size_t Bytes) {
  if (Ctx.width(T) > 64)
    return T;
  if (Ctx.op(T) == SymOp::Add && Ctx.numOperands(T) == 2) {
    auto Shared = shareProductDigit(Ctx, T, Budget, Bytes);
    if (Shared == T) {
      auto A = Ctx.operand(T, 0), B = Ctx.operand(T, 1);
      auto Short = [&](SymRef V) {
        return Ctx.op(V) == SymOp::Mul &&
               Ctx.numOperands(V) - Ctx.isConst(Ctx.operand(V, 0)) <=
                   limits::kMaxSliceProductFactors;
      };
      if (!Short(A) || !Short(B))
        return T;
      auto L = finishRow(Ctx, A, Budget, Bytes);
      auto R = finishRow(Ctx, B, Budget, Bytes);
      if (L != A || R != B) {
        if (Ctx.isConstZero(L))
          return R;
        if (Ctx.isConstZero(R))
          return L;
        // Sum collection may copy each unscaled product suffix,
        // including that of the row which did not change.
        auto Edges = [&](SymRef V) -> size_t {
          if (Ctx.op(V) == SymOp::Mul && Ctx.isConst(Ctx.operand(V, 0)))
            return Ctx.numOperands(V) - 1;
          return 1;
        };
        const auto Work = 2 + Edges(L) + Edges(R);
        if (!Budget.canConsume(Work) || Bytes < Work * sizeof(SymRef))
          return T;
        Budget.consume(Work);
        auto Out = Ctx.mkAdd(L, R);
        if (readingScore(Ctx, Out) < readingScore(Ctx, T))
          return Out;
      }
      return shareRowScale(Ctx, T, Budget, Bytes);
    }
    T = Shared;
  }
  if (auto V = contractAffine(Ctx, T, Budget, Bytes);
      V != T && readingScore(Ctx, V) < readingScore(Ctx, T))
    return V;
  T = joinProductDigits(Ctx, T, Budget, Bytes);
  if (Ctx.op(T) != SymOp::Mul)
    return T;
  auto U = collapseConsecutive(Ctx, T, Budget, Bytes);
  if (U != T && readingScore(Ctx, U) < readingScore(Ctx, T))
    return U;
  return finishRow(Ctx, T, Budget, Bytes);
}

} // namespace neverd::symbolic::detail::product
