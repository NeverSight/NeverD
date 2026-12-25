//===- SEHCallStackRanges.h - Source handler stack bounds ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bound physical CALL writes without choosing an exception-entry SP value.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_SEHCALLSTACKRANGES_H
#define NEVERD_IR_MED_X86_SEHCALLSTACKRANGES_H

#include "neverd/ir/med/MedProvenStackOffsets.h"
#include "neverd/ir/med/MedStackAlignment.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <map>

namespace neverd {
struct BinaryImage;
struct LowFunc;

namespace x86_seh {
/// Ranges of the CALL stack pointers in \p Stacks that a handler's resumed SP
/// reaches, from every SP its protected scope can fault with. \p Allocations
/// bound those below a dynamic allocation, such as a probed one in the scope.
/// \p Lowering names every probed allocation: one that starts from the SP a
/// handler resumed with, as an `_alloca` between two scopes does, takes its
/// range once that handler has one, and so bounds the next scope's handler.
std::map<const MedOp *, EntryStackOffsetRange> sourceHandlerCallStackRanges(
    const MedFunc &Func, const LowFunc &Source, const BinaryImage &Image,
    const std::map<const MedOp *, MedVar> &Stacks,
    const std::map<int, MedVar> &BlockEntries,
    llvm::ArrayRef<ProvenStackOffsetRange> Allocations,
    llvm::ArrayRef<ProvenStackAllocation> Lowering, size_t &Remaining);
} // namespace x86_seh
} // namespace neverd

#endif // NEVERD_IR_MED_X86_SEHCALLSTACKRANGES_H
