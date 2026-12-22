//===- XtensaLifter.h - Xtensa integer semantics ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Xtensa core integer instructions, of three bytes and the density
/// option's two. Under the windowed ABI a call rotates the register window
/// by eight: the callee's `entry` gives its a0-a7 the caller's a8-a15, and
/// its `retw` gives them back, so within one function the rotation is
/// copies, as SPARC's `save` and `restore` are. Under the CALL0 ABI the
/// registers stay put.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_XTENSA_XTENSALIFTER_H
#define NEVERD_LIFT_XTENSA_XTENSALIFTER_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/IntegerControl.h"

#include <capstone/capstone.h>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::xtensa {
/// The transfer \p Insn decides.
IntegerControl control(Arch Target, const cs_insn &Insn);
/// The zero-overhead loop a LOOP, LOOPNEZ or LOOPGTZ sets up: the address
/// of its first instruction and the address past its last.
std::optional<std::pair<va_t, va_t>> loopBounds(const cs_insn &Insn);
/// Lifts \p Insn. False where its semantics are not modeled. With
/// \p LoopBegin, \p Insn is the last instruction of the zero-overhead loop
/// that starts there, and goes back to it while LCOUNT is not zero.
bool lift(Arch Target, const cs_insn &Insn, std::vector<LowOp> &Ops,
          std::optional<va_t> LoopBegin = std::nullopt);
} // namespace neverd::xtensa

#endif // NEVERD_LIFT_XTENSA_XTENSALIFTER_H
