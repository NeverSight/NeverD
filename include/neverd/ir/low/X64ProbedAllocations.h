//===- X64ProbedAllocations.h - Probed x64 PE stack allocations -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The stack allocations of an x64 PE function that follow an authenticated
/// page probe: each lowers the stack pointer by a size the probe has walked.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X64PROBEDALLOCATIONS_H
#define NEVERD_IR_LOW_X64PROBEDALLOCATIONS_H

#include "neverd/Common.h"

#include <cstddef>
#include <set>
#include <utility>

namespace neverd {

struct BinaryImage;
struct LowFunc;

/// One decoded operation: its instruction's address and its sequence there.
using LowOpSite = std::pair<va_t, int>;

namespace x64_stack_probe {

/// Each exact `sub rsp, reg` of \p Source that follows a byte-authenticated
/// probe CALL in the same block, with the size the probe checked unchanged
/// and no competing control flow, guard or exceptional entry in between.
/// Images other than x64 PE, and an exhausted budget, give none.
std::set<LowOpSite> probedAllocationSites(const LowFunc &Source,
                                          const BinaryImage &Image,
                                          size_t &Remaining);

} // namespace x64_stack_probe
} // namespace neverd

#endif // NEVERD_IR_LOW_X64PROBEDALLOCATIONS_H
