//===- InstructionConstants.h - What one instruction decides ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The 32-bit values the operations of one instruction work out from its own
/// fields and the PC alone, as the address a PC-relative load reads.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_INSTRUCTIONCONSTANTS_H
#define NEVERD_LIB_IR_LOW_INSTRUCTIONCONSTANTS_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowScalarConstant.h"

#include "llvm/ADT/SmallVector.h"

#include <optional>
#include <utility>

namespace neverd {

/// Follows the operations of one instruction in order: ask for an operation's
/// operands with of(), then note() the operation.
class InstructionConstants {
public:
  std::optional<uint32_t> of(const NdVar &Value) const {
    if (Value.isConst())
      return static_cast<uint32_t>(Value.Offset);
    for (const auto &[Variable, Known] : Values)
      if (Variable == Value)
        return Known;
    return std::nullopt;
  }

  void note(const LowOp &Op) {
    std::optional<uint32_t> Result;
    if (Op.Output.Size == sizeof(uint32_t)) {
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
        Result = of(Op.Inputs[0]);
      } else if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
                 Op.NumInputs == 2) {
        const auto Left = of(Op.Inputs[0]), Right = of(Op.Inputs[1]);
        if (Left && Right)
          Result = Op.Opcode == NdOp::INT_ADD ? *Left + *Right : *Left - *Right;
      } else if (Op.Opcode == NdOp::INT_LEFT || Op.Opcode == NdOp::INT_RIGHT ||
                 Op.Opcode == NdOp::INT_OR) {
        // An ARM7 word load can rotate the value within this instruction.
        Result = lowScalarConstantResult(
            Op,
            [&](const NdVar &V) -> std::optional<uint64_t> { return of(V); });
      }
    }
    // What the operation writes no longer holds what it held before.
    llvm::erase_if(Values, [&](const auto &Entry) {
      const NdVar &Old = Entry.first;
      return Old.Space == Op.Output.Space &&
             Old.Offset < Op.Output.Offset + Op.Output.Size &&
             Op.Output.Offset < Old.Offset + Old.Size;
    });
    if (Result)
      Values.emplace_back(Op.Output, *Result);
  }

private:
  llvm::SmallVector<std::pair<NdVar, uint32_t>, 4> Values;
};

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_INSTRUCTIONCONSTANTS_H
