//===- MedDCE.h - What the values of a function are read for ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which operations read their inputs for more than an output of their own,
/// and what a function leaves in its return registers.  A value none of them
/// is computed from is dead.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDDCE_H
#define NEVERD_IR_MED_MEDDCE_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {

struct TargetRegInfo;

/// Whether \p Op of \p Func reads its inputs even where nothing reads its
/// output: it stores, calls, branches or has another effect.  A return hands
/// its operand back only where that is the result
/// (TargetRegInfo::ReturnOperandIsValue), and not the address it goes to.
bool readsInputsForEffect(const MedFunc &Func, const TargetRegInfo &TRI,
                          const MedOp &Op);

/// Whether \p Func may return a floating result: its type is none that stands
/// in the integer registers, or not known.
bool mayReturnFloating(const MedFunc &Func);

/// Calls \p Visit with each value of \p Func that may stand in a register it
/// returns a result in and that no operand names: a floating or a divided
/// result, the second word of a pair, and the integer result itself where a
/// return's operand is the address it goes to.  The emitters find them there.
void visitReturnedRegisters(const MedFunc &Func, const TargetRegInfo &TRI,
                            llvm::function_ref<void(const MedVar &)> Visit);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDDCE_H
