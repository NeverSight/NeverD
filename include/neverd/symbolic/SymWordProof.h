//===- SymWordProof.h - Full-width coefficient proofs -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Budgeted algebraic equality checks for fixed-width symbolic expressions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SYMBOLIC_SYMWORDPROOF_H
#define NEVERD_SYMBOLIC_SYMWORDPROOF_H

#include <cstddef>

namespace neverd::symbolic {
class SymContext;
class SymRef;

/// Keep the shared carrier of a masked union when a factored expression
/// would duplicate its source definition. Returns E if the proof cannot finish.
SymRef recoverMaskedUnionDifference(SymContext &Ctx, SymRef E, size_t MaxWork,
                                    size_t MaxBytes);

/// Try a full-width coefficient proof before encoding a word inequality.
/// The caller supplies valid, equal-width expressions. False is inconclusive.
bool proveWordIdentity(SymContext &Ctx, SymRef A, SymRef B, size_t MaxWork,
                       size_t MaxBytes);
} // namespace neverd::symbolic

#endif // NEVERD_SYMBOLIC_SYMWORDPROOF_H
