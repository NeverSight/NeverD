//===- IndexedCallCopy.h - Static byte transport through a call -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the actual local n32 callee for a bounded one-byte copy.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SAFETY_INDEXEDCALLCOPY_H
#define NEVERD_LIB_SAFETY_INDEXEDCALLCOPY_H

#include "IndexedReadOutput.h"

#include "neverd/safety/SafetyTypes.h"

namespace neverd::safety::detail {

/// A classic direct call whose delay slot preserves its encoded continuation.
bool indexedCallHasLocalContinuation(const LowBlock &Block, va_t Address,
                                     va_t Target);

bool provesIndexedCallCopy(const llvm::DenseMap<va_t, const LowFunc *> &Bodies,
                           const LowFunc &Callee, Arch Target,
                           IndexedReadBlock::Range SourceFromDestination,
                           const SafetyBudgets &Budgets);

} // namespace neverd::safety::detail

#endif
