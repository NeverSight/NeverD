//===- ComputedBranchScalars.h - Numeric dispatch operands ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Preserve the numeric coordinate of certified computed-code dispatches.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_COMPUTEDBRANCHSCALARS_H
#define NEVERD_LIB_IR_MED_LOWER_COMPUTEDBRANCHSCALARS_H

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct MedFunc;
struct MedOp;

/// Numeric selector arithmetic must be defined for every input value.
bool hasTotalBranchScalarShape(const MedOp &Operation);

/// When the slot-to-label mapping is not stable, compare the actual load
/// against the admitted label offsets. Keep the unsafe branch on failure.
void bindAArch64KernelOffsets(MedFunc &Function, const LowFunc &Low,
                              const BinaryImage &Image);

/// A physical-target selector compares original machine address bits. Its
/// closed arithmetic producers cannot use relocated function/block identities.
/// Reject an escaping code value instead of changing an observable pointer.
bool preserveComputedBranchScalars(MedFunc &Function, const BinaryImage &Image);

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_LOWER_COMPUTEDBRANCHSCALARS_H
