//===- HighExprUseCounts.h - Bounded use counts -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared use-counting support for HighIR copy and control-flow cleanup.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_HIGHEXPRUSECOUNTS_H
#define NEVERD_IR_HIGH_HIGHEXPRUSECOUNTS_H

#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/DenseMap.h"

#include <cstdint>
#include <utility>

namespace neverd {

/// The two DenseMap sentinel pairs must lie outside the range of VarKey.
/// Widen only the id and keep the same SSA and parameter identities.
using DenseVarKey = std::pair<int64_t, int>;
using HighVarCounts = llvm::SmallDenseMap<DenseVarKey, int, 8>;

using HighExprUseVisits = llvm::SmallDenseMap<const HighExpr *, uint8_t, 8>;

/// Count a shared expression once per use site, saturating at two. Reuse
/// Visits across read roots in the same immutable graph to bound the complete
/// walk by its nodes and edges without mistaking multiple uses for one.
void countExprVarUsesUpToTwo(const ExprPtr &E, HighVarCounts &Uses,
                             HighExprUseVisits &Visits);

} // namespace neverd

#endif // NEVERD_IR_HIGH_HIGHEXPRUSECOUNTS_H
