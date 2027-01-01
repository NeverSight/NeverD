//===- ARMInterworking.h - Resolve linked branch exchanges --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_ARMINTERWORKING_H
#define NEVERD_IR_LOW_ARMINTERWORKING_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/FunctionDiscovery.h"

#include "llvm/ADT/ArrayRef.h"

#include <optional>

namespace neverd {

/// Both explorers lift BX as a register branch. The actual LR write
/// remains on the preceding instruction when the pair proves a call.
inline std::optional<LowInstructionTargetMode>
refineARMExchange(const BinaryImage &Img, va_t Entry, va_t Addr,
                  llvm::MutableArrayRef<LowOp> Ops) {
  // The ARM lifter may materialize the architectural PC before BX.
  if (Ops.size() == 2 && Ops.front().Opcode == NdOp::COPY &&
      Ops.front().Output == NdVar::reg(armreg::PC, sizeof(uint32_t)))
    Ops = Ops.drop_front();
  if (Ops.size() != 1 || Ops[0].Opcode != NdOp::INDIR_BR ||
      Ops[0].NumInputs != 1 || !Ops[0].Inputs[0].isReg())
    return std::nullopt;
  if (Img.instructionModeAt(Addr) == InstructionMode::Thumb) {
    if (thumbPopsSavedLink(Img, Entry, Addr))
      Ops[0].Opcode = NdOp::RETURN;
    return std::nullopt;
  }
  if (const auto Target = armLinkedExchangeTarget(Img, Entry, Addr)) {
    LowOp &Jump = Ops[0];
    Jump.Opcode = NdOp::CALL;
    Jump.Output = NdVar::reg(armreg::R0, sizeof(uint32_t));
    Jump.Inputs[0] = NdVar::cst(*Target, sizeof(uint32_t));
    return Img.instructionModeAt(*Target) == InstructionMode::Thumb
               ? LowInstructionTargetMode::Thumb
               : LowInstructionTargetMode::ARM;
  }
  return std::nullopt;
}

} // namespace neverd

#endif // NEVERD_IR_LOW_ARMINTERWORKING_H
