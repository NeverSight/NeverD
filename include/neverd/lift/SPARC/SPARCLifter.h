//===- SPARCLifter.h - SPARC integer semantics ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// SPARC V8 and V9 integer instructions, read from their encoded words.
/// The register windows are the hardware's renaming of registers between a
/// caller and its callee: within one function they are copies, `save`
/// giving the outgoing registers to the incoming ones and `restore` the
/// incoming ones back. Every transfer has a delay slot, which runs after
/// the transfer is decided and before it is taken; an annulled branch runs
/// it only where it is taken, and an annulled `ba` or `bn` never.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_SPARC_SPARCLIFTER_H
#define NEVERD_LIFT_SPARC_SPARCLIFTER_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/IntegerControl.h"

#include <capstone/capstone.h>
#include <cstdint>
#include <vector>

namespace neverd::sparc {
/// Whether the instruction \p Word is followed by a delay slot.
bool hasDelaySlot(uint32_t Word);
/// The transfer the instruction \p Insn decides, without its delay slot.
IntegerControl control(Arch Target, const cs_insn &Insn);
/// Lifts \p Insn, which decides no transfer. False where its semantics are
/// not modeled.
bool lift(Arch Target, const cs_insn &Insn, std::vector<LowOp> &Ops);
/// Lifts the transfer \p Head with the instruction \p Slot of its delay slot.
/// Throws UnliftedInstruction where either is not modeled.
LowDelaySlot liftUnit(Arch Target, const cs_insn &Head, const cs_insn &Slot,
                      std::vector<LowOp> &Ops);
} // namespace neverd::sparc

#endif // NEVERD_LIFT_SPARC_SPARCLIFTER_H
