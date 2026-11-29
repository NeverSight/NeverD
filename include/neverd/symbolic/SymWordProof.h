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

/// Try a full-width coefficient proof before encoding a word inequality.
/// The caller supplies valid, equal-width expressions. False is inconclusive.
bool proveWordIdentity(SymContext &Ctx, SymRef A, SymRef B, size_t MaxWork,
                       size_t MaxBytes);
} // namespace neverd::symbolic

#endif // NEVERD_SYMBOLIC_SYMWORDPROOF_H
