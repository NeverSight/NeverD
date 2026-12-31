//===- CallArgumentSlots.h - Local argument register slots -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared register positions and scalar write widths for call setup and
/// entry register read summaries.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_CALLARGUMENTSLOTS_H
#define NEVERD_LIB_IR_LOW_CALLARGUMENTSLOTS_H

#include "neverd/ir/low/CallArgumentSetup.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::call_argument_detail {

/// The register of \p Bank, each \p Stride bytes long, that \p V lies in.
inline std::optional<unsigned> registerOf(llvm::ArrayRef<uint64_t> Bank,
                                          uint64_t Stride, const NdVar &V) {
  if (!V.isReg())
    return std::nullopt;
  for (size_t K = 0; K < Bank.size() && K < CallArgumentSetup::kRegisters; ++K)
    if (V.Offset >= Bank[K] && V.Offset - Bank[K] < Stride)
      return static_cast<unsigned>(K);
  return std::nullopt;
}

/// How many bytes of a vector register the op at \p Index of \p Ops gives a
/// scalar: the low part it joins with the old upper one, or what it widens
/// with zeros, itself or ahead of a copy in the same block.  All it writes
/// where it moves a whole vector.
inline uint16_t scalarBytes(llvm::ArrayRef<LowOp> Ops, size_t Index) {
  const uint16_t Whole = Ops[Index].Output.Size;
  NdVar Value = Ops[Index].Output;
  for (size_t I = Index + 1; I-- > 0;) {
    const LowOp &Op = Ops[I];
    // A copy from a call result cannot borrow the width of a value that
    // occupied the register before the call.
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Output != Value)
      continue;
    if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1)
      return std::min(Whole, Op.Inputs[0].Size);
    if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2)
      return std::min(Whole, Op.Inputs[1].Size);
    if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1)
      break;
    Value = Op.Inputs[0];
  }
  return Whole;
}

} // namespace neverd::call_argument_detail

#endif // NEVERD_LIB_IR_LOW_CALLARGUMENTSLOTS_H
