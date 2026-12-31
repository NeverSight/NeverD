//===- MIPSAccessChecks.h - Implied access checks ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognize checks implied by normal execution in a MIPS source block.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_LOWER_MIPSACCESSCHECKS_H
#define NEVERD_IR_HIGH_LOWER_MIPSACCESSCHECKS_H

#include "neverd/Common.h"

#include "llvm/ADT/SmallVector.h"

#include <cstddef>

namespace neverd {

struct MedBlock;

/// List redundant checks in execution order for one MIPS SSA block.
/// Keep the first fault at its original position. No fact crosses an edge
/// or depends on the contents of memory.
void findImpliedMIPSChecks(const MedBlock &Block, Arch Target,
                           llvm::SmallVectorImpl<size_t> &Omit);

} // namespace neverd

#endif // NEVERD_IR_HIGH_LOWER_MIPSACCESSCHECKS_H
