//===- MedBoundCallStackArguments.h - Bound stack arguments ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The stack arguments of a call whose integer contract binds them before SSA
/// (MedOp::IntegerCallSignature), and those a format names
/// (MedOp::ExactArguments), are loads of the caller's outgoing slots at the
/// call.  Where the block itself stored a slot last, the call passes the
/// stored value, as a call whose arguments ABI recovery collects from that
/// store does.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDBOUNDCALLSTACKARGUMENTS_H
#define NEVERD_IR_MED_MEDBOUNDCALLSTACKARGUMENTS_H

#include "neverd/ir/med/MedIR.h"

#include <set>

namespace neverd {

struct BinaryImage;

/// Which stores of its block a bound call's stack operand is taken from.
enum class BoundStackStores {
  /// Every store the block proves the load reads.
  Proven,
  /// Only a store through the stack pointer value the load itself reads, as
  /// the block computes it in the native address width. A word pushed before
  /// that value, or stored through a widened address or a stack pointer kept
  /// in a temporary, keeps its load.
  SameStackPointer,
};

/// Replace each stack operand of a bound integer call that loads the slot the
/// same block last stored, at the same byte address and width, with the
/// stored value. Consecutive pushes can have distinct SSA versions of SP
/// separated by fixed adjustments. Only operations that write no memory may lie
/// between the store and the load: register operations, a store to a
/// disjoint slot of the same stack pointer value, and an intrinsic that writes
/// no register and no memory (preservesCallSetup).  Returns whether any
/// operand changed.
///
/// The x86 Linux call binders match the remaining loads after ABI recovery
/// and bind the stored words themselves (X86LinuxCall, X86LinuxVariadic):
/// their images forward BoundStackStores::SameStackPointer only.
bool forwardBoundCallStackArguments(
    MedFunc &Func, BoundStackStores Stores = BoundStackStores::Proven);

/// After ABI recovery a register argument can still be a reload of a
/// spilled byte count. Preserve the load, but pass its known value to
/// the source call if every intervening write misses the spill.
void recoverSpilledTransferCounts(MedFunc &Func, const BinaryImage &Image,
                                  const std::set<va_t> &UserPrototypes);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDBOUNDCALLSTACKARGUMENTS_H
