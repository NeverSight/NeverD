//===- MedMIPSAllocatedResult.h - Returned allocation origins ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Trace v0 before a procedure's physical result has been projected away.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_PASS_MIPS_MEDMIPSALLOCATEDRESULT_H
#define NEVERD_IR_MED_PASS_MIPS_MEDMIPSALLOCATEDRESULT_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>

namespace neverd {
class MedDefSiteIndex;
struct MedBlock;
struct MedFunc;
struct MedOp;
struct MedVar;
namespace safety::detail {
class ExactPhiGraph;
}

namespace mips {
/// Check local control flow and effects. The caller verifies memory accesses
/// or the origins of result and branch values separately.
bool isClosedLeafBlock(const MedFunc &Function, const MedBlock &B, Arch Target,
                       const safety::detail::ExactPhiGraph &Graph);

/// An unprojected leaf must account for every returned v0 and every
/// branch predicate selecting it. Independent checks their input origins.
bool returnsLeafWord(const MedFunc &Function, Arch Target,
                     const safety::detail::ExactPhiGraph &Graph,
                     llvm::function_ref<bool(const MedVar &)> Independent,
                     size_t &Remaining);

/// Every exit supplies the result of a bound allocator, zero, or a register
/// argument. The caller must independently prove all its physical arguments.
bool returnsAllocation(const MedFunc &Function, Arch Target,
                       MedDefSiteIndex &Definitions,
                       const safety::detail::ExactPhiGraph &Graph,
                       llvm::function_ref<bool(const MedOp &)> Allocates,
                       size_t &Remaining);
} // namespace mips
} // namespace neverd

#endif // NEVERD_IR_MED_PASS_MIPS_MEDMIPSALLOCATEDRESULT_H
