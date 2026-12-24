//===- SEHRegionLayout.h - Table SEH regions as one C block ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A scope table guards address ranges, and the runtime reads nothing else:
/// the code of one `__try` may lie in several places, and ordinary code may
/// jump into any of them.  C has one block per `__try`, entered at its start.
/// These steps bring a body whose every jump is explicit into that shape
/// without changing what is guarded.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_STRUCTURE_SEHREGIONLAYOUT_H
#define NEVERD_IR_HIGH_STRUCTURE_SEHREGIONLAYOUT_H

#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <vector>

namespace neverd {

/// Puts the runs of \p Body's statements that \p Guarded accepts next to each
/// other, in their order, before the code that lies between them.  Control
/// that fell from one run into what followed it gets a jump there.  False,
/// changing nothing, when they are already together or a needed jump could
/// not name its target.
bool gatherGuardedRuns(std::vector<HighStmt> &Body,
                       llvm::function_ref<bool(const HighStmt &)> Guarded);

/// Calls \p Visit for each place \p S itself jumps to: where a `goto` goes, and
/// the handler of an `__except` clause without a body, which is a jump there.
void forEachJumpOf(const HighStmt &S, llvm::function_ref<void(va_t)> Visit);

/// Makes every jump of \p Outside into the middle of \p Region enter at
/// \p Entry, its start, with \p Selector saying where it goes on:
/// `selector = 1; goto entry;`, and first in the region
/// `if (selector == 1) { selector = 0; goto target; }`.  The selector is zero
/// at every other time, so an ordinary entry runs the region from its start.
/// The region stands before statement \p RegionAt of \p Outside.
void enterRegionAtItsStart(std::vector<HighStmt> &Outside, size_t &RegionAt,
                           std::vector<HighStmt> &Region, va_t Entry,
                           const MedVar &Selector);

/// How many jumps of \p Body enter an SEH try past its start.
size_t jumpsIntoTries(const std::vector<HighStmt> &Body);

/// Does the same for each SEH try of \p Body, wherever it stands and whatever
/// jumps into it.  A try's handler can lie in another try's range, which no
/// single region shows while the tries are still being made.
/// \p TakeSelector gives each try entered so a variable of its own.  A try
/// whose own address names another statement stays as it is.
void enterTriesAtTheirStart(std::vector<HighStmt> &Body,
                            llvm::function_ref<MedVar()> TakeSelector);

} // namespace neverd

#endif // NEVERD_IR_HIGH_STRUCTURE_SEHREGIONLAYOUT_H
