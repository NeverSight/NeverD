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

namespace neverd {

using HighExprUseVisits = llvm::SmallDenseMap<const HighExpr *, uint8_t, 8>;

/// Each root and child slot is walked once. Keep the owning edges intact
/// until the walk ends. The set records only identities needed to stop a
/// repeated visit, not all the expressions in the graph.
inline bool firstVisitThroughOwner(const ExprPtr &E, HighExprSet &Seen) {
  // Repeated paths or a reachable cycle first meet at a node with more
  // than one owning edge. A tree requires no hash table entries.
  return E && (E.use_count() == 1 || Seen.insert(E.get()).second);
}

/// Count a shared expression once per use site, saturating at two. Reuse
/// Visits across read roots in the same immutable graph to bound the complete
/// walk by its nodes and edges without mistaking multiple uses for one.
void countExprVarUsesUpToTwo(const ExprPtr &E, VarKeyMap<int> &Uses,
                             HighExprUseVisits &Visits);

} // namespace neverd

#endif // NEVERD_IR_HIGH_HIGHEXPRUSECOUNTS_H
