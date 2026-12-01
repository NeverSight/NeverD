//===- IndexedCallCopy.h - Static byte transport through a call -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check byte transport through an actual local callee.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SAFETY_INDEXEDCALLCOPY_H
#define NEVERD_LIB_SAFETY_INDEXEDCALLCOPY_H

#include "IndexedReadOutput.h"

#include "neverd/safety/AllocLifetime.h"

#include "llvm/ADT/DenseMap.h"

#include <array>
#include <cstddef>
#include <optional>

namespace neverd::safety::detail {

/// Recover the last full physical writes to the three ABI argument registers.
std::optional<std::array<MedVar, 3>> indexedCallArguments(const MedBlock &Block,
                                                          int At, Arch Target);

bool indexedCallHasLocalContinuation(const LowBlock &Block, va_t Address,
                                     va_t Target, Arch A);
bool indexedCallHasTailReturn(const LowFunc &Caller, const LowBlock &Block,
                              va_t Address, va_t Target, Arch A);

/// Cache the distinct native LOAD origins of bodies used by completed proofs.
using IndexedCallLoadCounts =
    llvm::DenseMap<const LowFunc *, std::optional<std::size_t>>;

/// An engaged result proves byte transport. Cases are published only when all
/// visited functions also have a complete inventory of native LOAD origins.
/// Tail callers can additionally request equality of the callee result and
/// destination.
std::optional<IndexedCallContext> proveIndexedCallCopy(
    const llvm::DenseMap<va_t, const LowFunc *> &Bodies, const LowFunc &Callee,
    Arch Target, IndexedReadBlock::Range SourceFromDestination,
    const SafetyBudgets &Budgets, IndexedCallLoadCounts &Counts,
    unsigned Bytes = 1, bool CallerLinkSlot = false,
    bool *ReturnsDestination = nullptr);

} // namespace neverd::safety::detail

#endif
