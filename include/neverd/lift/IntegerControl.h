//===- IntegerControl.h - Integer instruction control flow ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Physical branch identity used by the lifter and function discovery.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_INTEGERCONTROL_H
#define NEVERD_LIFT_INTEGERCONTROL_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"

namespace neverd {
struct IntegerControl {
  NdOp Opcode = NdOp::NOP;
  // Direct destination, or the fallthrough of a conditional indirect branch
  // or return. Indirect calls have no static destination.
  va_t Target = InvalidVA;

  bool hasReturnFallthrough() const {
    return Opcode == NdOp::RETURN && Target != InvalidVA;
  }

  bool terminates() const {
    // An intrinsic in the control record denotes an unconditional escape
    // to an architectural exception. Conditional guards have no such record.
    return Opcode == NdOp::INTRINSIC || Opcode == NdOp::BRANCH ||
           ((Opcode == NdOp::RETURN || Opcode == NdOp::INDIR_BR) &&
            Target == InvalidVA);
  }
};
} // namespace neverd
#endif // NEVERD_LIFT_INTEGERCONTROL_H
