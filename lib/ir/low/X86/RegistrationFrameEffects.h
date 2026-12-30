//===- RegistrationFrameEffects.h - PE32 frame effects ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Uses the common x86 intrinsic policy for PE32 integer-frame analysis.

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONFRAMEEFFECTS_H
#define NEVERD_IR_LOW_X86_REGISTRATIONFRAMEEFFECTS_H

#include "FrameEffects.h"

namespace neverd::registration_state {

/// DIV and IDIV read their dividend and divisor here. A memory operand is
/// a separate LowIR load. This says nothing about preserving import slots
/// after the process handles a divide fault.
inline bool isRegisterDivideCheck(const LowOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
         Op.Inputs[0] ==
             NdVar::cst(uint64_t(Intrinsic::X86RequireDivPrecondition), 2) &&
         intrinsicX86DivPreconditionShapeIsValid(
             Intrinsic::X86RequireDivPrecondition,
             x86DivPreconditionLowShape(Op, Arch::X86));
}

/// WAIT, FXAM, checked FP arithmetic and x87 constant/control values write no
/// integer registers or frame memory. Their FP state effects and traps remain
/// in LowIR. A memory arithmetic form reads its operand; it cannot grant
/// memory privacy or
/// arbitrary intrinsics.
inline bool isFramePreservingIntrinsic(const LowOp &Op) {
  return isX86FramePreservingIntrinsic(Op, Arch::X86);
}

} // namespace neverd::registration_state

#endif // NEVERD_IR_LOW_X86_REGISTRATIONFRAMEEFFECTS_H
