//===- MIPSSourceAccumulators.h - Defined HI/LO source inputs ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Ordinary C signatures have no implicit incoming MIPS HI/LO state.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MIPS_MIPSSOURCEACCUMULATORS_H
#define NEVERD_IR_MED_MIPS_MIPSSOURCEACCUMULATORS_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {
struct MedFunc;

/// Check SSA inputs before propagation or return inference can hide an
/// unqualified entry/call accumulator read. The caller supplies MIPS MedIR.
void requireMIPSSourceAccumulators(const MedFunc &Function);

/// In a source view, state live halves of a word division as / and % when
/// an adjacent check traps on zero for exactly that divisor. Leaves dead
/// packed values for the caller's DCE.
bool recoverGuardedMIPSWordDivisions(MedFunc &Function, Arch Target,
                                     llvm::function_ref<int()> NewTempId);

} // namespace neverd

#endif // NEVERD_IR_MED_MIPS_MIPSSOURCEACCUMULATORS_H
