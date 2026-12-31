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
#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {
struct RelocatedScalarOperand;
}

namespace neverd::m68k {

IntegerControl control(const cs_insn &I);
/// Value pushed by an absolute PEA whose extension matches the decoded
/// operand, including the sign extension of a short absolute address.
std::optional<uint32_t> absolutePush(const cs_insn &I);
void lift(const cs_insn &I, std::vector<LowOp> &Ops,
          LowInstructionUndefinedEffects *Undefined = nullptr,
          Core CPU = Core::M68000,
          llvm::ArrayRef<RelocatedScalarOperand> Scalars = {});

} // namespace neverd::m68k

#endif // NEVERD_LIFT_M68K_M68KLIFTER_H
