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

#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/ARM/ARMRegs.h"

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

/// UD2 alone is not a no-return contract for callers.
inline bool isX86Ud2(llvm::ArrayRef<LowOp> Ops, unsigned Size) {
  return Size == 2 && Ops.size() == 1 && Ops[0].Opcode == NdOp::INTRINSIC &&
         !Ops[0].Output.Size && Ops[0].NumInputs == 1 &&
         Ops[0].Inputs[0].isConst() &&
         Ops[0].Inputs[0].Offset == unsigned(Intrinsic::Ud2);
}

/// Check the shape of an already non-resumable instruction. The image and
/// its ABI decide whether the builder may set that flag in the first place.
inline bool
isNoReturnBreakpoint(llvm::ArrayRef<LowOp> Ops,
                     InstructionMode Mode = InstructionMode::Default,
                     unsigned Size = 0) {
  if (Ops.empty() || Ops.size() > 2)
    return false;
  const LowOp &Op = Ops.back();
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs != 2 ||
      !Op.Inputs[0].isConst() || !Op.Inputs[1].isConst() || Op.Output.Size)
    return false;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  if (Op.Inputs[0].Offset != unsigned(Id) ||
      !canMarkTerminalTrap(Id, Op.Inputs[1].Offset))
    return false;
  if (Id == Intrinsic::Brk)
    return Ops.size() == 1;
  // The code is one of the state the instruction runs in.
  const uint64_t Code = Op.Inputs[1].Offset;
  const bool Thumb = Mode == InstructionMode::Thumb;
  if (Thumb ? Size != sizeof(uint16_t) ||
                  (Code != kWindowsARMFastFailCode &&
                   !isARMBuiltinTrapCode(Code, /*Thumb=*/true))
            : Mode != InstructionMode::ARM || Size != sizeof(uint32_t) ||
                  !isARMBuiltinTrapCode(Code, /*Thumb=*/false))
    return false;
  // Each ARM instruction first materializes its architectural PC.
  const auto &PC = Ops.front();
  return Ops.size() == 2 && PC.Addr == Op.Addr && PC.Opcode == NdOp::COPY &&
         PC.Output == NdVar::reg(armreg::PC, 4) && PC.NumInputs == 1 &&
         PC.Inputs[0] == NdVar::address(armreg::pcReadValue(Op.Addr, Mode), 4);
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
