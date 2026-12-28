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

#include <functional>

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
/// entire successful path. No other entry may target the nested arms.
bool flattenHighReturnGuards(HighFunc &Function);

/// Place trailing break tests at their latch once no other edge can
/// enter the test or its child.
bool recoverHighLoopLatches(HighFunc &Function,
                            const MovingBranchObserver &BeforeMove);

/// A final PHI transfer of a Boolean literal, followed immediately by an
/// identity read of the same local at the edge's return.
bool foldHighBooleanExit(const HighStmt &Copy, HighStmt &Return);

/// Coalesce pure nested decisions with a switch on the same integer input.
bool recoverHighReturnSwitch(HighFunc &Function);

/// Replace residual explicit jumps only when a complete plan covers the body.
bool recoverHighSourceRegions(HighFunc &Function,
                              const MovingBranchObserver &BeforeMove = {});

} // namespace neverd
#endif // NEVERD_IR_HIGH_STRUCTURE_HIGHSOURCEREGIONS_H
