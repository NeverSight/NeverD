//===- HighSourceRegions.h - Residual source control ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal adapters for restructuring the final HighIR statement graph.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_STRUCTURE_HIGHSOURCEREGIONS_H
#define NEVERD_IR_HIGH_STRUCTURE_HIGHSOURCEREGIONS_H

#include "neverd/Common.h"

#include <functional>
#include <set>

namespace neverd {
struct HighStmt;
struct HighFunc;
struct HighSourceFlowGraph;
using MovingBranchObserver =
    std::function<void(const HighStmt &, const HighStmt &)>;

/// The statement graph before validation's guard refinement. Only for
/// recovering regions: an unproved indirect transfer stays a terminal trap.
HighSourceFlowGraph buildHighRegionGraph(const HighFunc &Function);

/// Let failed guards read the same plain return without indenting the
/// entire successful path. A deep body can benefit even from a short
/// guard chain. No other entry may target the nested arms.
bool flattenHighReturnGuards(HighFunc &Function, bool Deep);

/// A straight-line failure ending in a proven no-return call can guard
/// the successful path instead of enclosing it. Requires no other entries.
bool flattenHighFailureGuards(HighFunc &Function);

/// Place leading or trailing exits at the loop boundary once no other edge
/// can enter the test or its child. A sole terminal exit may follow the loop.
bool recoverHighLoopTests(HighFunc &Function,
                          const MovingBranchObserver &BeforeMove);

/// An addressless return without a call or memory read. The caller must
/// still prove that neither fallthrough nor another edge reaches it.
bool isUnanchoredValueReturn(const HighStmt &S);

/// Share the same incoming exception copy on adjacent exits without
/// moving the landing pad or the common cleanup.
bool shareLandingPadCopies(HighFunc &Function);

/// After all internal jumps are gone, return the selected value of a
/// final PHI transfer when the read observes exactly the bits written.
bool foldHighExitCopies(HighFunc &Function);

/// Coalesce pure nested decisions with a switch on the same integer input.
bool recoverHighReturnSwitch(HighFunc &Function);

/// Recover local guards and latches. Keep a jump-free body unless it
/// becomes shallower. With Itanium dispatch, only a separate, complete
/// ordinary prefix can be replaced; leave all implicit entries in place.
bool recoverHighSourceRegions(HighFunc &Function,
                              const MovingBranchObserver &BeforeMove = {},
                              const std::set<va_t> &Dispatchers = {});

} // namespace neverd
#endif // NEVERD_IR_HIGH_STRUCTURE_HIGHSOURCEREGIONS_H
