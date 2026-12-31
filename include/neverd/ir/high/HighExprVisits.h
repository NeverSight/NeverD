//===- HighExprVisits.h - Fixed expression graph walks ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Visit each expression once through the pointers that own it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_HIGHEXPRVISITS_H
#define NEVERD_IR_HIGH_HIGHEXPRVISITS_H

#include "neverd/ir/high/HighIR.h"

namespace neverd {

/// Use when visiting each root and each child slot once. Keep owning edges
/// intact until the walk ends. Seen records only shared nodes, so callers
/// must not use it to enumerate the expressions visited.
inline bool firstVisitThroughOwner(const ExprPtr &E, HighExprSet &Seen) {
  // Repeated paths or a reachable cycle first meet at a node with more
  // than one owning edge. A tree requires no hash table entries.
  return E && (E.use_count() == 1 || Seen.insert(E.get()).second);
}

} // namespace neverd

#endif // NEVERD_IR_HIGH_HIGHEXPRVISITS_H
