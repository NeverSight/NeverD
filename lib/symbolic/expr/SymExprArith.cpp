//===- SymExprArith.cpp - Canonicalizing arithmetic builders --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements the sum, product, division and remainder builders.
///
/// Division and remainder behaviour follows SMT-LIB QF_BV rather than any one
/// machine's: `bvudiv x 0` is all-ones, `bvsdiv x 0` is -1 or 1 by the sign of
/// x, and the remainders by zero return x.
///
//===----------------------------------------------------------------------===//

#include "../SymFunnel.h"
#include "../SymWordProduct.h"
#include "SymExprCompare.h"
#include "SymExprMask.h"

#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cassert>
#include <optional>
#include <utility>

namespace neverd::symbolic {

SymRef SymContext::mkAdd(llvm::ArrayRef<SymRef> Ops) {
  assert(!Ops.empty() && "mkAdd needs at least one operand");
  uint32_t W = width(Ops[0]);

  auto Unscaled = [&](SymRef R) {
    const auto Factors = operands(R).drop_front();
    if (Factors.size() == 1)
      return Factors.front();
    // Dropping a leading coefficient leaves a flat, sorted product.
    // Own the suffix before interning can relocate the operand pool.
    llvm::SmallVector<SymRef, 16> Tail(Factors);
    return intern(SymOp::Mul, W, Tail, 0);
  };

  // A literal and one already-canonical term need no coefficient map.
  // Leave masked and packed words to the collector so it can recover
  // disjoint fields and no-borrow identities.
  if (Ops.size() == 2) {
    SymRef A = Ops[0], B = Ops[1];
    assert(width(B) == W && "mkAdd operands must share a width");
    if (const auto Rotated = detail::joinedRotation(*this, SymOp::Add, A, B))
      return Rotated;
    if (isConst(B))
      std::swap(A, B);
    if (isConst(A)) {
      if (isConst(B))
        return mkConst(constValue(A) + constValue(B));
      const auto Op = op(B);
      if (Op != SymOp::Add && Op != SymOp::And && Op != SymOp::Or &&
          (Op != SymOp::Mul || numOperands(B) == 2)) {
        if (isConstZero(A))
          return B;
        const SymRef Pair[] = {A, B};
        return intern(SymOp::Add, W, Pair, 0);
      }
    } else {
      // A sum of products is already sorted by unscaled base. Each
      // base was interned before the sum, so a later base cannot
      // combine with any earlier term and belongs at the end. Compare
      // bases, not products: scaling an old base also creates a new node.
      if (op(A) == SymOp::Add && op(B) == SymOp::Mul && A < B &&
          llvm::all_of(
              operands(A), [&](SymRef T) { return op(T) == SymOp::Mul; })) {
        const auto Base = isConst(operand(B, 0)) ? Unscaled(B) : B;
        if (A < Base) {
          auto Existing = operands(A);
          llvm::SmallVector<SymRef, 16> Terms;
          Terms.reserve(Existing.size() + 1);
          Terms.append(Existing.begin(), Existing.end());
          Terms.push_back(B);
          return intern(SymOp::Add, W, Terms, 0);
        }
      }
      // Distinct coefficient bases cannot combine. The collector would keep
      // each original term and order it by that base, without changing either
      // coefficient. Masks, unions and nested sums need the complete collector.
      auto BaseOf = [&](SymRef R) {
        const auto Op = op(R);
        if (Op == SymOp::Add || Op == SymOp::Or ||
            (Op == SymOp::And && isConst(operand(R, 0))))
          return SymRef();
        if (Op == SymOp::Mul && isConst(operand(R, 0)))
          return numOperands(R) == 2 ? operand(R, 1) : SymRef();
        return R;
      };
      const auto BaseA = BaseOf(A), BaseB = BaseOf(B);
      if (BaseA && BaseB && BaseA != BaseB) {
        if (BaseB < BaseA)
          std::swap(A, B);
        const SymRef Pair[] = {A, B};
        return intern(SymOp::Add, W, Pair, 0);
      }
    }
  }

  // Most sums of products have no constant term. Do not allocate
  // a zero word at the source width when only the bases are needed.
  std::optional<llvm::APInt> ConstTerm;
  auto AddLiteral = [&](SymRef R) {
    if (ConstTerm)
      *ConstTerm += constValue(R);
    else
      ConstTerm = constValue(R);
  };
  // Small sums need no separately allocated tree nodes. Sort the completed
  // entries by base index before rebuilding, preserving canonical order.
  struct Addend {
    SymRef Original, Scale;
    llvm::APInt Coefficient;
  };
  llvm::SmallMapVector<uint32_t, Addend, 8> Terms;
  auto collect = [&](SymRef R) {
    SymRef Base = R, Scale;
    if (op(R) == SymOp::Mul && isConst(operand(R, 0))) {
      Base = Unscaled(R);
      Scale = operand(R, 0);
    }
    auto [It, Added] = Terms.try_emplace(Base.index());
    auto &Entry = It->second;
    if (Added) {
      Entry.Original = R;
      Entry.Scale = Scale;
      return;
    }
    // A unique term keeps its interned coefficient, including an implicit
    // one. Allocate a full-width sum only when a second term shares its base.
    if (Entry.Original) {
      Entry.Coefficient =
          Entry.Scale ? constValue(Entry.Scale) : llvm::APInt(W, 1);
      Entry.Original = {};
    }
    if (Scale)
      Entry.Coefficient += constValue(Scale);
    else
      ++Entry.Coefficient;
  };

  llvm::SmallVector<SymRef, 8> Work(Ops.begin(), Ops.end());
  llvm::SmallVector<SymRef, 8> Masked;
  bool CollectedMasks = false;
  for (;;) {
    while (!Work.empty()) {
      SymRef R = Work.pop_back_val();
      assert(width(R) == W && "mkAdd operands must share a width");

      SymOp Op = op(R);
      if (Op == SymOp::Add) {
        llvm::ArrayRef<SymRef> Sub = operands(R);
        Work.append(Sub.begin(), Sub.end());
        continue;
      }
      if (Op == SymOp::Const) {
        AddLiteral(R);
        continue;
      }
      if (!CollectedMasks && Op == SymOp::And && isConst(operand(R, 0))) {
        Masked.push_back(R);
        continue;
      }

      collect(R);
    }
    if (Masked.empty())
      break;
    mergeMaskedOperands(Masked, /*RequireDisjoint=*/true);
    Work = std::move(Masked);
    Masked.clear();
    CollectedMasks = true;
  }

  llvm::SmallVector<SymRef, 8> Final;
  bool Recollect = false;
  if (ConstTerm && !ConstTerm->isZero())
    Final.push_back(mkConst(*ConstTerm));
  auto OrderedTerms = Terms.takeVector();
  llvm::sort(OrderedTerms, llvm::less_first());
  for (const auto &[BaseIdx, Entry] : OrderedTerms) {
    // A unique canonical addend already contains its nonzero coefficient.
    // Only merging like bases can cancel it or expose a different operation.
    if (Entry.Original) {
      Final.push_back(Entry.Original);
      continue;
    }
    const auto &Coeff = Entry.Coefficient;
    if (Coeff.isZero())
      continue;
    SymRef Term(BaseIdx);
    if (!Coeff.isOne()) {
      Term = mkMul(mkConst(Coeff), Term);
      Recollect |= op(Term) != SymOp::Mul;
    }
    Final.push_back(Term);
  }

  if (Recollect) {
    // Materializing a coefficient can recover a masked shift slice, exposing
    // a constant or a base already present in the sum. Collect those once.
    // A recovered nonconstant slice retains its mask, so the new base cannot
    // be a bare LShr and this collection cannot expose another such slice.
    OrderedTerms.clear();
    ConstTerm.reset();
    for (SymRef R : Final) {
      if (isConst(R)) {
        AddLiteral(R);
        continue;
      }
      collect(R);
    }
    Final.clear();
    if (ConstTerm && !ConstTerm->isZero())
      Final.push_back(mkConst(*ConstTerm));
    OrderedTerms = Terms.takeVector();
    llvm::sort(OrderedTerms, llvm::less_first());
    for (const auto &[BaseIdx, Entry] : OrderedTerms) {
      if (Entry.Original) {
        Final.push_back(Entry.Original);
        continue;
      }
      const auto &Coeff = Entry.Coefficient;
      if (!Coeff.isZero()) {
        SymRef Base(BaseIdx);
        Final.push_back(Coeff.isOne() ? Base : mkMul(mkConst(Coeff), Base));
      }
    }
  }

  if (Final.empty())
    return mkZero(W);
  if (Final.size() == 1)
    return Final[0];
  // A union already contains every bit of each included field. Subtracting
  // that complete field cannot borrow and is exactly XOR, even when the
  // other fields overlap it. Match canonical OR factors without expanding
  // the expressions that compute them; their operand lists are sorted with
  // the optional constant first.
  if (Final.size() == 2) {
    for (unsigned I = 0; I != 2; ++I) {
      const auto Packed = Final[I], Negative = Final[1 - I];
      if (op(Packed) != SymOp::Or || op(Negative) != SymOp::Mul ||
          numOperands(Negative) != 2 || !isConst(operand(Negative, 0)) ||
          !constValue(operand(Negative, 0)).isAllOnes())
        continue;
      const auto Removed = operand(Negative, 1);
      const auto Fields = operands(Packed);
      const auto Required = op(Removed) == SymOp::Or
                                ? operands(Removed)
                                : llvm::ArrayRef<SymRef>(Removed);
      if (std::includes(Fields.begin(), Fields.end(), Required.begin(),
                        Required.end(), [&](SymRef A, SymRef B) {
                          if (isConst(A) != isConst(B))
                            return isConst(A);
                          return A < B;
                        }))
        return mkXor(Packed, Removed);
    }
  }
  // Subtracting a subset of a word's forced set bits cannot borrow. Keep
  // this in the additive builder so canonical sums and substitution rebuilds
  // obtain the same result as an explicit subtraction.
  if (Final.size() == 2 && isConst(Final[0]) && op(Final[1]) == SymOp::Or &&
      isConst(operand(Final[1], 0))) {
    const llvm::APInt Removed = -constValue(Final[0]);
    const llvm::APInt Forced = constValue(operand(Final[1], 0));
    if ((Forced & Removed) == Removed) {
      const auto Factors = operands(Final[1]).drop_front();
      llvm::SmallVector<SymRef, 8> Sources(Factors.begin(), Factors.end());
      const auto Source = Sources.size() == 1 ? Sources.front() : mkOr(Sources);
      return mkOr(mkAnd(Source, mkConst(~Removed)), mkConst(Forced & ~Removed));
    }
  }
  return intern(SymOp::Add, W, Final, 0);
}

SymRef SymContext::mkSub(SymRef A, SymRef B) {
  assert(width(A) == width(B) && "subtraction operands must share a width");
  // A literal in bits excluded by a word mask is an additive offset. Two
  // views of the same masked word differ only by those offsets, even when
  // no-borrow normalization removed one of the OR nodes entirely.
  auto Offset = [&](SymRef Value, llvm::APInt &Literal) {
    if (op(Value) != SymOp::Or || numOperands(Value) != 2 ||
        !isConst(operand(Value, 0)))
      return Value;
    const auto Word = operand(Value, 1);
    if (op(Word) != SymOp::And || !isConst(operand(Word, 0)) ||
        !(constValue(operand(Value, 0)) & constValue(operand(Word, 0)))
             .isZero())
      return Value;
    Literal = constValue(operand(Value, 0));
    return Word;
  };
  llvm::APInt Left(width(A), 0), Right(width(B), 0);
  if (Offset(A, Left) == Offset(B, Right) && Left != Right)
    return mkConst(Left - Right);
  // Removing a subset of a word's set bits never borrows:
  // x - (x & mask) == x & ~mask. Retain the complete captured x.
  if (op(B) == SymOp::And) {
    llvm::SmallVector<SymRef, 8> Mask;
    bool ContainsA = false;
    for (SymRef Factor : operands(B)) {
      if (Factor == A)
        ContainsA = true;
      else
        Mask.push_back(Factor);
    }
    if (ContainsA)
      return mkAnd(A, mkNot(Mask.size() == 1 ? Mask.front() : mkAnd(Mask)));
  }
  if (auto Terms = detail::cancelCommonOperands(*this, A, B, SymOp::Add)) {
    for (SymRef Term : Terms->Right)
      Terms->Left.push_back(mkNeg(Term));
    return Terms->Left.empty() ? mkZero(width(A)) : mkAdd(Terms->Left);
  }
  return mkAdd(A, mkNeg(B));
}

SymRef SymContext::mkNeg(SymRef A) { return mkMul(mkOnes(width(A)), A); }

// A literal with complete low zero limbs bounds the precision required from
// every other factor. Use the largest such shift before multiplying the
// coefficients, independent of their original order in the product.
static llvm::APInt productCoefficient(const SymContext &Ctx, unsigned Width,
                                      llvm::ArrayRef<SymRef> Constants) {
  if (Constants.empty())
    return llvm::APInt(Width, 1);
  if (Constants.size() == 1)
    return Ctx.constValue(Constants.front());
  if (Width <= 64) {
    uint64_t Product = 1;
    for (auto R : Constants)
      Product *= Ctx.constWords(R).front();
    return llvm::APInt(Width, Product, /*isSigned=*/false,
                       /*implicitTrunc=*/true);
  }

  size_t ScaleIndex = 0;
  unsigned Shift = 0;
  for (const auto &[I, R] : llvm::enumerate(Constants)) {
    const auto Words = Ctx.constWords(R);
    if (Words.front())
      continue;
    const unsigned Zeros = llvm::APInt::tcLSB(Words.data(), Words.size());
    if (Zeros >= Width)
      return llvm::APInt(Width, 0);
    if (Zeros > Shift) {
      ScaleIndex = I;
      Shift = Zeros;
    }
  }
  const unsigned Bits = Width - Shift;
  const unsigned Words = llvm::APInt::getNumWords(Bits);
  auto Product = Ctx.constValue(Constants[ScaleIndex]);
  if (Shift)
    Product = Product.extractBits(Bits, Shift);
  for (const auto &[I, R] : llvm::enumerate(Constants)) {
    if (I == ScaleIndex)
      continue;
    const llvm::APInt Factor(Bits, Ctx.constWords(R).take_front(Words));
    Product = detail::multiplyWords(Factor, Product);
  }
  if (Shift)
    return Product.zext(Width).shl(Shift);
  return Product;
}

SymRef SymContext::mkMul(llvm::ArrayRef<SymRef> Ops) {
  assert(!Ops.empty() && "mkMul needs at least one operand");
  uint32_t W = width(Ops[0]);

  // Incrementally built products already have sorted nonconstant operands
  // and at most one leading coefficient. Insert the new atom directly instead
  // of flattening, multiplying the same coefficient and sorting that prefix
  // again. Keep an owned snapshot before interning can relocate the arena.
  if (Ops.size() == 2) {
    SymRef Product = Ops[0], Atom = Ops[1];
    if (op(Product) != SymOp::Mul)
      std::swap(Product, Atom);
    // Two nonproduct inputs need no flattening. Retain a lone coefficient
    // instead of multiplying it by a newly allocated wide one and interning
    // the same literal again. Shifts still use the matching-power fold below.
    if (op(Product) != SymOp::Mul) {
      assert(width(Atom) == W && width(Product) == W &&
             "mkMul operands must share a width");
      const bool ProductConstant = isConst(Product),
                 AtomConstant = isConst(Atom);
      if (!ProductConstant && !AtomConstant) {
        if (Atom < Product)
          std::swap(Product, Atom);
        const SymRef Factors[] = {Product, Atom};
        return intern(SymOp::Mul, W, Factors, 0);
      }
      if (ProductConstant && AtomConstant) {
        if (isConstOnes(Atom))
          return mkConst(-constValue(Product));
        return mkConst(productCoefficient(*this, W, {Product, Atom}));
      }
      if (ProductConstant != AtomConstant) {
        if (AtomConstant)
          std::swap(Product, Atom);
        if (op(Atom) != SymOp::LShr) {
          // Only zero and one need folding. Read the pooled literal in
          // place before interning the product can relocate its storage.
          const auto Digits = constWords(Product);
          if (Digits.front() <= 1 &&
              llvm::all_of(Digits.drop_front(), [](uint64_t V) { return !V; }))
            return Digits.front() ? Atom : Product;
          const SymRef Factors[] = {Product, Atom};
          return intern(SymOp::Mul, W, Factors, 0);
        }
      }
    }
    if (op(Product) == SymOp::Mul && op(Atom) != SymOp::Mul && !isConst(Atom)) {
      assert(width(Atom) == W && width(Product) == W &&
             "mkMul operands must share a width");
      auto Existing = operands(Product);
      llvm::SmallVector<SymRef, 16> Factors;
      Factors.reserve(Existing.size() + 1);
      Factors.append(Existing.begin(), Existing.end());
      auto Begin = Factors.begin() + unsigned(isConst(Factors.front()));
      Factors.insert(std::lower_bound(Begin, Factors.end(), Atom), Atom);
      return intern(SymOp::Mul, W, Factors, 0);
    }
    if (op(Product) == SymOp::Mul && isConst(Atom)) {
      auto Existing = operands(Product);
      const bool Scaled = isConst(Existing.front());
      auto Tail = Existing.drop_front(unsigned(Scaled));
      // Negating a scaled product changes only its leading coefficient.
      // A full-width multiply by an all-ones limb array is quadratic.
      if (W > 64 && Scaled && isConstOnes(Atom)) {
        auto Coefficient = -constValue(Existing.front());
        llvm::SmallVector<SymRef, 8> Factors(Tail);
        if (!Coefficient.isOne())
          Factors.insert(Factors.begin(), mkConst(Coefficient));
        return Factors.size() == 1 ? Factors.front() : mkMul(Factors);
      }
      // A single logical shift still needs the matching-power fold below.
      if (Tail.size() >= 2) {
        assert(width(Atom) == W && width(Product) == W &&
               "mkMul operands must share a width");
        llvm::APInt Coefficient =
            Scaled ? productCoefficient(*this, W, {Atom, Existing.front()})
                   : constValue(Atom);
        if (Coefficient.isZero())
          return mkZero(W);
        llvm::SmallVector<SymRef, 16> Factors;
        Factors.reserve(Tail.size() + 1);
        Factors.append(Tail.begin(), Tail.end());
        if (!Coefficient.isOne())
          Factors.insert(Factors.begin(), mkConst(Coefficient));
        return intern(SymOp::Mul, W, Factors, 0);
      }
    }
  }
  // Arithmetic normalization and sum coefficient collection often hand back
  // an already canonical flat product. Verify that order before reusing it;
  // zero/unit coefficients and unary shift products retain ordinary folding.
  if (Ops.size() >= 3 && !isConst(Ops.back())) {
    const bool Scaled = isConst(Ops.front());
    bool Canonical = !Scaled || (!isConstZero(Ops.front()) &&
                                 !constValue(Ops.front()).isOne());
    SymRef Previous;
    for (SymRef Factor : Ops.drop_front(unsigned(Scaled))) {
      assert(width(Factor) == W && "mkMul operands must share a width");
      if (isConst(Factor) || op(Factor) == SymOp::Mul ||
          (Previous.isValid() && Factor < Previous)) {
        Canonical = false;
        break;
      }
      Previous = Factor;
    }
    if (Canonical) {
      llvm::SmallVector<SymRef, 16> Factors(Ops);
      return intern(SymOp::Mul, W, Factors, 0);
    }
  }

  llvm::SmallVector<SymRef, 4> Constants;
  llvm::SmallVector<SymRef, 8> Rest;

  llvm::SmallVector<SymRef, 8> Work(Ops.begin(), Ops.end());
  while (!Work.empty()) {
    SymRef R = Work.pop_back_val();
    assert(width(R) == W && "mkMul operands must share a width");
    if (op(R) == SymOp::Mul) {
      llvm::ArrayRef<SymRef> Sub = operands(R);
      Work.append(Sub.begin(), Sub.end());
      continue;
    }
    if (isConst(R))
      Constants.push_back(R);
    else
      Rest.push_back(R);
  }

  const auto ConstFactor = productCoefficient(*this, W, Constants);
  if (ConstFactor.isZero())
    return mkZero(W);
  if (Rest.empty())
    return mkConst(ConstFactor);

  std::sort(Rest.begin(), Rest.end());

  if (Rest.size() == 1 && op(Rest[0]) == SymOp::LShr) {
    SymRef Source = operand(Rest[0], 0);
    SymRef Count = operand(Rest[0], 1);
    if (auto K = detail::matchingShiftPower(*this, Count, ConstFactor))
      return mkAnd(Source, mkConst(~llvm::APInt::getLowBitsSet(W, *K)));
  }

  if (ConstFactor.isOne()) {
    if (Rest.size() == 1)
      return Rest[0];
    return intern(SymOp::Mul, W, Rest, 0);
  }

  llvm::SmallVector<SymRef, 8> Final;
  Final.push_back(mkConst(ConstFactor));
  Final.append(Rest.begin(), Rest.end());
  return intern(SymOp::Mul, W, Final, 0);
}

SymRef SymContext::mkUDiv(SymRef A, SymRef B) {
  uint32_t W = width(A);
  if (isConst(A) && isConst(B)) {
    llvm::APInt D = constValue(B);
    return mkConst(D.isZero() ? llvm::APInt::getAllOnes(W)
                              : constValue(A).udiv(D));
  }
  if (isConst(B) && constValue(B).isOne())
    return A;
  return intern(SymOp::UDiv, W, {A, B}, 0);
}

SymRef SymContext::mkSDiv(SymRef A, SymRef B) {
  uint32_t W = width(A);
  if (isConst(A) && isConst(B)) {
    llvm::APInt N = constValue(A), D = constValue(B);
    if (D.isZero())
      return mkConst(N.isNonNegative() ? llvm::APInt::getAllOnes(W)
                                       : llvm::APInt(W, 1));
    // The single overflowing case, INT_MIN / -1, wraps back to INT_MIN.
    if (N.isMinSignedValue() && D.isAllOnes())
      return mkConst(N);
    return mkConst(N.sdiv(D));
  }
  if (isConst(B) && constValue(B).isOne())
    return A;
  return intern(SymOp::SDiv, W, {A, B}, 0);
}

SymRef SymContext::mkURem(SymRef A, SymRef B) {
  uint32_t W = width(A);
  if (isConst(A) && isConst(B)) {
    llvm::APInt D = constValue(B);
    return mkConst(D.isZero() ? constValue(A) : constValue(A).urem(D));
  }
  if (isConst(B) && constValue(B).isOne())
    return mkZero(W);
  if (op(A) == SymOp::ZExt && op(B) == SymOp::ZExt) {
    const auto X = operand(A, 0), Y = operand(B, 0);
    const auto Narrow = std::max(width(X), width(Y));
    // Both unsigned inputs fit this width. The remainder does too, including
    // the total bitvector case x % 0 == x. Division by zero instead produces
    // all ones at its original width and cannot use this extension rule.
    return mkZExt(mkURem(mkZExt(X, Narrow), mkZExt(Y, Narrow)), W);
  }
  return intern(SymOp::URem, W, {A, B}, 0);
}

SymRef SymContext::mkSRem(SymRef A, SymRef B) {
  uint32_t W = width(A);
  if (isConst(A) && isConst(B)) {
    llvm::APInt N = constValue(A), D = constValue(B);
    if (D.isZero())
      return mkConst(N);
    if (N.isMinSignedValue() && D.isAllOnes())
      return mkZero(W);
    return mkConst(N.srem(D));
  }
  if (isConst(B) && constValue(B).isOne())
    return mkZero(W);
  return intern(SymOp::SRem, W, {A, B}, 0);
}

} // namespace neverd::symbolic
