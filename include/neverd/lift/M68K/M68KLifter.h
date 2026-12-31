//===- M68KLifter.h - Motorola 68000 instruction lifting -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Classify transfers and lower physical 68000 instructions to LowIR.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_M68K_M68KLIFTER_H
#define NEVERD_LIFT_M68K_M68KLIFTER_H

#include "neverd/decode/M68K/Core.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowUndefinedEffects.h"
#include "neverd/lift/IntegerControl.h"

#include "capstone/capstone.h"

#include <vector>

namespace neverd::m68k {

IntegerControl control(const cs_insn &I);
void lift(const cs_insn &I, std::vector<LowOp> &Ops,
          LowInstructionUndefinedEffects *Undefined = nullptr,
          Core CPU = Core::M68000);

} // namespace neverd::m68k

#endif // NEVERD_LIFT_M68K_M68KLIFTER_H
