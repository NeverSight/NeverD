//===- SymMBAProductDetail.h - Product field helpers -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal predicates and precision rules shared by the product slice and
/// field rewrites. Both use the caller's work and storage limits.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SYMBOLIC_MBA_SYMMBAPRODUCTDETAIL_H
#define NEVERD_SYMBOLIC_MBA_SYMMBAPRODUCTDETAIL_H

#include "Limits.h"

#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace neverd::symbolic::detail {

class WorkBudget;

namespace product {

inline bool scaledAtom(const SymContext &Ctx, SymRef T) {
  return Ctx.op(T) == SymOp::Mul && Ctx.numOperands(T) == 2 &&
         Ctx.isConst(Ctx.operand(T, 0));
}

inline bool simpleWord(const SymContext &Ctx, SymRef V) {
  return (isBitwise(Ctx.op(V)) || Ctx.op(V) == SymOp::Add) &&
         Ctx.numOperands(V) <= limits::kMaxSliceProductFactors &&
         llvm::all_of(Ctx.operands(V),
                      [&](SymRef X) { return Ctx.isConst(X) || Ctx.isVar(X); });
}

// On disjoint pieces, only the lowest Live - ctz(M) bits of
// the weight matter. Retain the weight of the earliest live bit:
// it fixes every later one, including any overlap or sign bit.
struct MaskWeight {
  uint64_t Mask = 0, Unit = 0;
  unsigned Live;

  explicit MaskWeight(unsigned Live) : Live(Live) {}

  bool add(uint64_t M, uint64_t K) {
    const unsigned Z = std::countr_zero(M);
    if (Z + std::countr_zero(K) >= Live)
      return true;
    const unsigned First = std::countr_zero(Mask);
    if (Mask && ((Unit ^ K) &
                 llvm::maskTrailingOnes<uint64_t>(Live - std::max(Z, First))))
      return false;
    if (Z < First)
      Unit = K;
    Mask |= M;
    return true;
  }
};

// In a product scaled by the sign mask, every contributing
// companion has low bit one. A binary sum and XOR have identical
// parity: require both input variables to be odd and it vanishes.
inline SymRef conditionedBit(SymContext &Ctx, SymRef X,
                             llvm::ArrayRef<SymRef> Others) {
  const unsigned Width = Ctx.width(X);
  if ((Ctx.op(X) != SymOp::Xor && Ctx.op(X) != SymOp::Add &&
       (Width > 64 || Ctx.op(X) != SymOp::Or)) ||
      Ctx.numOperands(X) != 2)
    return X;
  auto A = Ctx.operand(X, 0), B = Ctx.operand(X, 1);
  if (!Ctx.isVar(A) || !Ctx.isVar(B))
    return X;
  const bool OddA = llvm::is_contained(Others, A),
             OddB = llvm::is_contained(Others, B);
  if (Ctx.op(X) == SymOp::Or)
    return OddA || OddB ? Ctx.mkOne(Width) : X;
  if (OddA && OddB)
    return Ctx.mkZero(Width);
  return OddA || OddB ? Ctx.mkNot(OddA ? B : A) : X;
}

// Only the low Bits of a coefficient can affect these terms.
// Use subtraction for an observable -1, except at one bit where
// that residue is already the multiplicative identity.
inline void trimWeight(llvm::APInt &K, unsigned Bits) {
  if (Bits == K.getBitWidth())
    return;
  if (Bits > 1 && K.countr_one() >= Bits)
    K.setAllBits();
  else
    K.clearBits(Bits, K.getBitWidth());
}

SymRef restrictScaleFields(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                           size_t Bytes);

SymRef joinPackedWindows(SymContext &Ctx, SymRef Root, WorkBudget &Budget,
                         size_t Bytes);

SymRef shareProductDigit(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                         size_t Bytes);

SymRef finishProduct(SymContext &Ctx, SymRef T, WorkBudget &Budget,
                     size_t Bytes);

} // namespace product
} // namespace neverd::symbolic::detail

#endif // NEVERD_SYMBOLIC_MBA_SYMMBAPRODUCTDETAIL_H
