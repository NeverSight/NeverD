//===- MedTypePass.h - Type inference pass for MedIR --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares the type inference pass that annotates MedFunc with inferred
/// return type, parameter types, and local variable types.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDTYPEPASS_H
#define NEVERD_IR_MED_MEDTYPEPASS_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>
#include <set>
#include <utility>

namespace neverd {

/// Visit pointer-capable inputs of validated original memory instructions.
/// For a selected load this can include the entry value before a constant
/// field displacement. Defs indexes SSA definitions by id and version.
/// This is a type heuristic, not permission to replace address semantics.
/// Returns true for a recognized intrinsic, including a malformed one whose
/// operands must not contribute pointer evidence through another fallback.
bool visitOriginalMemoryPointerInputs(
    const MedOp &Op, const std::map<std::pair<int, int>, const MedOp *> &Defs,
    llvm::function_ref<void(const MedVar &)> Record);

/// Inferred source result of an AArch64 wrapper whose exits all forward
/// a declared W0 result. Its physical X0 still contains the zero extension.
TypeRef forwardedAArch64WordResult(const MedFunc &Func);

/// \p CalleeFloatReturns maps a call target to the bytes of the scalar float
/// it returns through the FP return register, for a call whose output that
/// register is (promoteFloatCallResult).
void inferMedTypes(
    MedFunc &Func, Arch TheArch,
    const std::map<va_t, uint16_t> *CalleeFloatReturns = nullptr);

/// Recheck an integer result against actual call widths. A call absent
/// from the map supplies no defined bytes. All exits must agree on the
/// low prefix, including bytes retained through sub-register writes.
uint16_t definedIntegerResultBytes(const MedFunc &Func, Arch TheArch,
                                   llvm::ArrayRef<MedVar> Exits,
                                   const std::map<va_t, uint16_t> &CalleeBytes);

/// Refresh inferred parameter types after call recovery changes the carrier
/// list. Preserve explicit source signatures and the return/local types.
void refreshInferredMedParameters(MedFunc &Func, Arch TheArch);

/// Refresh the parameters call-ABI recovery added to \p Funcs, code of
/// \p TheArch, and propagate a callee's proven pointer role through exact
/// entry-register forwarding calls to a fixed point.
void propagateForwardedPointerParams(std::vector<MedFunc> &Funcs, Arch TheArch);

/// As above, with the entries findFrameLocalLeafCallees proved on these
/// same bodies before call recovery. This is not a source prototype proof.
void propagateForwardedPointerParams(std::vector<MedFunc> &Funcs, Arch TheArch,
                                     const std::set<va_t> &FrameLocalLeaves);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDTYPEPASS_H
