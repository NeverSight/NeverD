//===- LowInstructionOperations.h - Execution unit operations ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match operations to their original physical instructions in a recovered
/// unit.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_LOWINSTRUCTIONOPERATIONS_H
#define NEVERD_IR_LOW_LOWINSTRUCTIONOPERATIONS_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <optional>

namespace neverd {

/// Check only the supplied operation slice. Complete block coverage, control
/// semantics and instruction modes require validateLowInstructionBoundaries.
inline std::optional<llvm::ArrayRef<LowOp>>
checkedInstructionOperations(const LowBlock &Block,
                             const LowInstructionBoundary &Instruction) {
  if (Instruction.FirstOp > Block.Ops.size() ||
      Instruction.OpCount > Block.Ops.size() - Instruction.FirstOp)
    return std::nullopt;
  const auto Ops = llvm::ArrayRef<LowOp>(Block.Ops).slice(Instruction.FirstOp,
                                                          Instruction.OpCount);
  if (const auto &Slot = Instruction.DelaySlot) {
    const bool Lengths =
        Instruction.Mode == InstructionMode::MIPS16
            ? (Slot->Offset == 2 || Slot->Offset == 4) && Slot->Size == 2
        : Instruction.Mode == InstructionMode::MicroMIPS
            ? (Slot->Offset == 2 || Slot->Offset == 4) &&
                  (Slot->Size == 2 || Slot->Size == 4)
            : Slot->Offset == 4 && Slot->Size == 4;
    if (!Lengths || Instruction.Size != Slot->Offset + Slot->Size ||
        Slot->FirstOp > Ops.size() ||
        Slot->OpCount > Ops.size() - Slot->FirstOp)
      return std::nullopt;
  }
  for (size_t I = 0; I < Ops.size(); ++I) {
    va_t Address = Instruction.Address;
    if (const auto &Slot = Instruction.DelaySlot;
        Slot && I >= Slot->FirstOp && I - Slot->FirstOp < Slot->OpCount)
      Address += Slot->Offset;
    if (Ops[I].Addr != Address)
      return std::nullopt;
  }
  return Ops;
}

/// Whether \p Ops, the operations of one instruction, are an AArch64 BRK
/// alone. Such an opaque terminator that no handler resumes after ends its
/// path: the CFG builder flags its boundary NoReturn, the boundary validator
/// admits that flag on nothing else, and a replay of the decoder derives it
/// the same way.
inline bool isNoReturnBreakpoint(llvm::ArrayRef<LowOp> Ops) {
  if (Ops.size() != 1)
    return false;
  const LowOp &Op = Ops.front();
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
         Op.Inputs[0].isConst() &&
         Op.Inputs[0].Offset == unsigned(Intrinsic::Brk) &&
         Op.Inputs[1].isConst() && Op.Inputs[1].Offset <= UINT16_MAX &&
         Op.Output.Size == 0;
}

/// A tail-call stub at another function's entry owns no original bytes.
inline bool isSyntheticTailCall(const LowBlock &Block,
                                const LowInstructionBoundary &Instruction) {
  if (Instruction.Control != LowInstructionControl::TailCall ||
      !Instruction.OpCount || Instruction.FirstOp > Block.Ops.size() ||
      Instruction.OpCount > Block.Ops.size() - Instruction.FirstOp)
    return false;
  const auto Ops =
      llvm::ArrayRef(Block.Ops).slice(Instruction.FirstOp, Instruction.OpCount);
  return std::all_of(Ops.begin(), Ops.end(),
                     [](const LowOp &Op) { return Op.Seq < 0; });
}

} // namespace neverd

#endif // NEVERD_IR_LOW_LOWINSTRUCTIONOPERATIONS_H
