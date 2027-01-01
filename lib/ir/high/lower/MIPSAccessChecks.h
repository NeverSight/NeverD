//===- MIPSAccessChecks.h - Implied access checks ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognize checks implied by normal execution in MIPS source.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_LOWER_MIPSACCESSCHECKS_H
#define NEVERD_IR_HIGH_LOWER_MIPSACCESSCHECKS_H

#include "neverd/Common.h"

#include "llvm/ADT/SmallPtrSet.h"

namespace neverd {

struct MedFunc;
struct MedOp;

/// Collect redundant checks in MIPS SSA. Share a successful check only
/// within its block. At joins, prove word operands from all incoming values.
void findImpliedMIPSChecks(const MedFunc &Func, Arch Target,
                           llvm::SmallPtrSetImpl<const MedOp *> &Omit);

} // namespace neverd

#endif // NEVERD_IR_HIGH_LOWER_MIPSACCESSCHECKS_H
