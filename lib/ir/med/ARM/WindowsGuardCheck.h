//===- WindowsGuardCheck.h - ARM32 checked calls ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A Windows ARM32 CFGuard_Check consumes the target in R0, returns void,
/// and need not preserve any of R0-R3. Model the check independently of
/// the call whose arguments are set up after it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_ARM_WINDOWSGUARDCHECK_H
#define NEVERD_LIB_IR_MED_ARM_WINDOWSGUARDCHECK_H

#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace neverd::arm_guard {

inline const FixedIntegerCallArguments &arguments() {
  static const FixedIntegerCallArguments Args{
      {{SourceABICarrierKind::IntegerRegister, armreg::R0, 0, 4}}};
  return Args;
}

inline bool isCheckSlot(const BinaryImage &Image, va_t Slot) {
  return Image.Arch == Arch::ARM && Image.Format == BinaryFormat::COFF &&
         Image.hasRuntimeCallablePointerSlotAt(
             Slot, RuntimeCallablePointerSlotKind::GuardCFCheck);
}

/// Match the copy that puts a saved target in R0. No instruction
/// between that copy and the guard may change the saved value.
inline bool checkedTarget(const LowBlock &Block, size_t Check,
                          const NdVar &Target) {
  if (!Target.isReg() || Target.Size != 4 || Target.Offset < armreg::R4 ||
      Target.Offset > armreg::R11 || Target.Offset % 4)
    return false;
  for (size_t J = Check; J > 0; --J) {
    const auto &Before = Block.Ops[J - 1];
    if (Before.Output == NdVar::reg(armreg::R0, 4))
      return Before.Opcode == NdOp::COPY && Before.NumInputs == 1 &&
             Before.Inputs[0] == Target;
    if ((Before.Output.isReg() && (Before.Output.Offset == Target.Offset ||
                                   Before.Output.Offset == armreg::R0)) ||
        (Before.Opcode != NdOp::COPY && Before.Opcode != NdOp::LOAD &&
         Before.Opcode != NdOp::INT_ADD))
      return false;
  }
  return false;
}

/// The check address in R3 could otherwise appear as a fourth argument.
/// Require independent setup of all three preceding argument registers.
/// Stop at the first transfer in the same straight-line sequence.
inline bool hasCheckedCall(const LowBlock &Block, size_t Check) {
  const auto &Op = Block.Ops[Check];
  if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1 ||
      Op.Inputs[0] != NdVar::reg(armreg::R3, 4))
    return false;
  std::array<bool, 3> Set{};
  for (size_t I = Check + 1; I < Block.Ops.size(); ++I) {
    const auto &Step = Block.Ops[I];
    if (Step.Opcode == NdOp::INDIR_CALL)
      return Step.NumInputs == 1 && Set[0] && Set[1] && Set[2] &&
             checkedTarget(Block, Check, Step.Inputs[0]);
    if (Step.Opcode != NdOp::COPY && Step.Opcode != NdOp::LOAD &&
        Step.Opcode != NdOp::INT_ADD && Step.Opcode != NdOp::INT_SLESS &&
        Step.Opcode != NdOp::INT_EQUAL)
      return false;
    for (unsigned K = 0; K < Step.NumInputs; ++K) {
      const auto &Arg = Step.Inputs[K];
      if (!Arg.isReg())
        continue;
      if (Arg.Offset == armreg::R12 || Arg.Offset == armreg::LR ||
          (Arg.Offset <= armreg::R3 &&
           (Arg.Size != 4 || Arg.Offset % 4 || Arg.Offset == armreg::R3 ||
            !Set[Arg.Offset / 4])))
        return false;
    }
    if (Step.Output.isReg() && Step.Output.Offset <= armreg::SP) {
      if (Step.Output.Size != 4 || Step.Output.Offset % 4 ||
          Step.Output.Offset > armreg::R2)
        return false;
      Set[Step.Output.Offset / 4] = true;
    }
  }
  return false;
}

} // namespace neverd::arm_guard

#endif // NEVERD_LIB_IR_MED_ARM_WINDOWSGUARDCHECK_H
