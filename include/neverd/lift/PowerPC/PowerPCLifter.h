//===- PowerPCLifter.h - Classic PowerPC integer lifting --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Scalar instructions in either guest byte order.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_POWERPC_POWERPCLIFTER_H
#define NEVERD_LIFT_POWERPC_POWERPCLIFTER_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowUndefinedEffects.h"
#include "neverd/lift/IntegerControl.h"

#include "llvm/ADT/ArrayRef.h"

#include <capstone/capstone.h>
#include <vector>

namespace neverd {
struct RelocatedAddressOperand;
}

namespace neverd::ppc {
IntegerControl control(Arch Target, const cs_insn &Insn);
/// Lifts \p Insn. Where \p UndefinedEffects is given, it is set on success:
/// complete for a form whose architecturally undefined output bits the lift
/// names, and missing, with no effects, for every other form. \p Relocs says
/// of which address the instruction holds a half.
void lift(Arch Target, const cs_insn &Insn, std::vector<LowOp> &Ops,
          LowInstructionUndefinedEffects *UndefinedEffects = nullptr,
          llvm::ArrayRef<RelocatedAddressOperand> Relocs = {});
} // namespace neverd::ppc
#endif // NEVERD_LIFT_POWERPC_POWERPCLIFTER_H
