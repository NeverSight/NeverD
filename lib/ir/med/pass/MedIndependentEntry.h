//===- MedIndependentEntry.h - Independent block entries -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recognize entries that can bypass the predecessors of a machine block.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_PASS_MEDINDEPENDENTENTRY_H
#define NEVERD_IR_MED_PASS_MEDINDEPENDENTENTRY_H

#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"

namespace neverd::detail {

inline bool hasIndependentEntry(const MedFunc &Func, const MedBlock &Block,
                                const BinaryImage &Image) {
  auto Within = [&](va_t VA) {
    return VA == Block.StartAddr ||
           (VA > Block.StartAddr && VA < Block.EndAddr);
  };
  auto ContainsEntry = [&](const auto &Entries) {
    const auto It = Entries.lower_bound(Block.StartAddr);
    return It != Entries.end() && Within(*It);
  };
  return Within(Func.Entry) || ContainsEntry(Func.ModuleAnalysisRoots) ||
         ContainsEntry(Image.CodeRefTargets);
}

} // namespace neverd::detail

#endif // NEVERD_IR_MED_PASS_MEDINDEPENDENTENTRY_H
