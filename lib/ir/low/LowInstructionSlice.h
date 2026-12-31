//===- LowInstructionSlice.h - Execution-unit guard effects ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_LOWINSTRUCTIONSLICE_H
#define NEVERD_IR_LOW_LOWINSTRUCTIONSLICE_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <optional>

namespace neverd::detail {

/// A selected Linux alternative skips the original instruction. A faulting
/// load with an out-of-line handler skips its destination writeback.
inline bool isLinuxInstructionGuard(llvm::ArrayRef<LowOp> Ops) {
  if (Ops.size() < 4 || Ops[0].Opcode != NdOp::INTRINSIC || !Ops[0].NumInputs ||
      !Ops[0].Inputs[0].isConst())
    return false;
  switch (static_cast<Intrinsic>(Ops[0].Inputs[0].Offset)) {
  case Intrinsic::A64_LinuxAlternativeApplied:
    return Ops[0].NumInputs == 2 && Ops[1].Opcode == NdOp::INT_NOTEQUAL &&
           Ops[2].Opcode == NdOp::COND_BR;
  case Intrinsic::A64_LinuxFaultLoad:
    // An exclusive access may also restore its error register before
    // branching, from an immediate or a zero-extended W register.
    return Ops.size() >= 5 && Ops.size() <= 7 &&
           (Ops[0].NumInputs == 4 || Ops[0].NumInputs == 5) &&
           Ops[1].Opcode == NdOp::SUBBYTES &&
           Ops[2].Opcode == NdOp::INT_NOTEQUAL &&
           (Ops.size() < 7 || Ops[3].Opcode == NdOp::INT_ZEXT) &&
           (Ops.size() < 6 || Ops[Ops.size() - 3].Opcode == NdOp::SELECT) &&
           Ops[Ops.size() - 2].Opcode == NdOp::COND_BR &&
           Ops.back().Opcode == NdOp::SUBBYTES;
  default:
    return false;
  }
}

/// Recognize a guard that skips the remainder of an execution unit. Ordinary
/// ARM branches keep their existing CFG interpretation; delayed branches also
/// guard register-only slot effects and their final transfer.
inline bool hasInstructionGuard(llvm::ArrayRef<LowOp> Ops, va_t NextAddress,
                                bool Delayed) {
  if (isLinuxInstructionGuard(Ops))
    return true;
  std::optional<size_t> Guard;
  for (size_t I = 0; I < Ops.size(); ++I) {
    const auto &Op = Ops[I];
    if (Op.Opcode != NdOp::COND_BR)
      continue;
    if (Guard || Op.NumInputs < 2 || !Op.Inputs[0].isConst() ||
        Op.Inputs[0].Offset != NextAddress)
      return false;
    Guard = I;
  }
  if (!Guard)
    return false;
  bool HasEffect = false;
  for (size_t I = 0; I < Ops.size(); ++I) {
    bool Effect = false;
    switch (Ops[I].Opcode) {
    case NdOp::BRANCH:
      Effect = Delayed;
      break;
    case NdOp::LOAD:
    case NdOp::STORE:
    case NdOp::ATOMIC_XCHG:
    case NdOp::ATOMIC_ADD:
    case NdOp::ATOMIC_CMPXCHG:
    case NdOp::INTRINSIC:
    case NdOp::INDIR_BR:
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::RETURN:
      Effect = true;
      break;
    default:
      break;
    }
    if (!Effect)
      continue;
    if (I < *Guard) {
      // A normal conditional link executes its slot before guarding the call.
      if (!Delayed)
        return false;
    } else {
      HasEffect = true;
    }
  }
  return HasEffect;
}

} // namespace neverd::detail

#endif
