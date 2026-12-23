//===- MedCarryChains.h - Byte chains as one wider operation ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fold a chain of narrow additions, subtractions, comparisons or shifts
/// that carry or borrow from one piece to the next into the one operation on
/// the wide values the pieces make, where those values are there already,
/// and the pieces' simple forms: a zero high piece and a shift of a shift.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_PASS_MEDCARRYCHAINS_H
#define NEVERD_LIB_IR_MED_PASS_MEDCARRYCHAINS_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {

/// Rewrite \p Op in place where it ends such a chain: the concatenation of
/// an addition's or a subtraction's pieces, or the result of a chain of
/// comparisons. \p Def gives the operation that defines a value, or null.
/// True where \p Op changed.
bool foldCarryChain(MedOp &Op,
                    llvm::function_ref<const MedOp *(const MedVar &)> Def);

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_PASS_MEDCARRYCHAINS_H
