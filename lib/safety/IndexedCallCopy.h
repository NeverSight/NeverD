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

#include "neverd/safety/AllocLifetime.h"

#include "llvm/ADT/DenseMap.h"

#include <cstddef>
#include <optional>

namespace neverd::safety::detail {

/// Match the recovered arguments to the last full writes to a0, a1 and a2.
bool indexedCallArgumentsMatch(const MedBlock &Block, const MedCallInfo &Call,
                               Arch Target);

/// A classic direct call whose delay slot preserves its encoded continuation.
bool indexedCallHasLocalContinuation(const LowBlock &Block, va_t Address,
                                     va_t Target);

/// Cache the distinct native LOAD origins of bodies used by completed proofs.
using IndexedCallLoadCounts =
    llvm::DenseMap<const LowFunc *, std::optional<std::size_t>>;

/// An engaged result proves byte transport. Cases are published only when all
/// visited functions also have a complete inventory of native LOAD origins.
std::optional<IndexedCallContext> proveIndexedCallCopy(
    const llvm::DenseMap<va_t, const LowFunc *> &Bodies, const LowFunc &Callee,
    Arch Target, IndexedReadBlock::Range SourceFromDestination,
    const SafetyBudgets &Budgets, IndexedCallLoadCounts &Counts);

} // namespace neverd::safety::detail

#endif
