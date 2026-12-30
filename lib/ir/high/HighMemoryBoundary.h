//===- HighMemoryBoundary.h - Observable access sites -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Identify the access itself, independently of any operand traversal.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_HIGHMEMORYBOUNDARY_H
#define NEVERD_IR_HIGH_HIGHMEMORYBOUNDARY_H

#include "neverd/ir/high/HighIR.h"

namespace neverd::high_detail {

inline bool hasOwnMemoryBoundary(const HighExpr &Expr) {
  // A target address space is not itself an atomic ordering, but cleanup
  // must also preserve FS/GS boundaries instead of treating their numeric
  // offsets as ordinary address-space-zero memory.
  return Expr.SourceObservedLoad ||
         Expr.MemoryOrdering != NdMemoryOrdering::None ||
         Expr.MemoryAddressSpace != NdMemoryAddressSpace::Default;
}

} // namespace neverd::high_detail

#endif // NEVERD_IR_HIGH_HIGHMEMORYBOUNDARY_H
