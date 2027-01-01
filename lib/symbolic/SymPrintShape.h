//===- SymPrintShape.h - Shared expression spelling decisions --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SYMBOLIC_SYMPRINTSHAPE_H
#define NEVERD_SYMBOLIC_SYMPRINTSHAPE_H

#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"

#include <cstdint>

namespace neverd::symbolic::print_detail {

/// A negative magnitude can follow a minus sign except at the signed
/// minimum. Only that exact top word needs a scan of the lower words.
/// Read the literal in place: selecting a leading term should not allocate
/// a copy of a wide coefficient.
inline bool hasSignedMagnitude(unsigned Width, llvm::ArrayRef<uint64_t> Words) {
  if (Width <= 1)
    return false;
  const auto Sign = uint64_t{1}
                    << ((Width - 1) % llvm::APInt::APINT_BITS_PER_WORD);
  if (Words.back() != Sign)
    return Words.back() > Sign;
  for (auto Word : Words.drop_back())
    if (Word)
      return true;
  return false;
}

inline bool hasSignedMagnitude(const llvm::APInt &Value) {
  return hasSignedMagnitude(Value.getBitWidth(),
                            {Value.getRawData(), Value.getNumWords()});
}

/// Whether a term can put its sign on a subtraction in a surrounding sum.
inline bool hasLeadingMinus(const SymContext &Ctx, SymRef R) {
  if (Ctx.op(R) == SymOp::Mul)
    R = Ctx.operand(R, 0);
  return Ctx.isConst(R) && hasSignedMagnitude(Ctx.width(R), Ctx.constWords(R));
}

/// A unit negative coefficient prints as unary negation, without a literal.
inline bool hasUnaryMinus(const SymContext &Ctx, SymRef R) {
  return Ctx.op(R) == SymOp::Mul && Ctx.width(R) > 1 &&
         Ctx.isConstOnes(Ctx.operand(R, 0));
}

inline unsigned leadingAddOperand(const SymContext &Ctx,
                                  llvm::ArrayRef<SymRef> Ops) {
  // Literal prefixes retain their ordering. Otherwise a positive term can
  // absorb a preceding product's unary sign into binary subtraction.
  if (!Ctx.isConst(Ops[0]) && hasLeadingMinus(Ctx, Ops[0]))
    for (unsigned I = 1; I < Ops.size(); ++I)
      if (!hasLeadingMinus(Ctx, Ops[I]))
        return I;
  return 0;
}

} // namespace neverd::symbolic::print_detail

#endif // NEVERD_SYMBOLIC_SYMPRINTSHAPE_H
