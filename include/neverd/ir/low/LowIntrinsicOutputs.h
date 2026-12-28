//===- LowIntrinsicOutputs.h - Original multi-result bindings -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Consecutive result transports identify an original intrinsic's temporary
/// carriers before SSA. Conversion, validation and tracing share this query.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_LOWINTRINSICOUTPUTS_H
#define NEVERD_IR_LOW_LOWINTRINSICOUTPUTS_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace neverd {

inline bool ofOneInstruction(const LowOp &A, const LowOp &B) {
  return A.Addr == B.Addr;
}

/// The compact FAST walk and ordinary LowIR keep the same operand identity
/// for these transports, and say each with ofOneInstruction() where an
/// instruction's operations end.
template <typename Operation>
inline auto collectLowIntrinsicOutputBindings(
    const Operation &Instruction,
    llvm::ArrayRef<std::type_identity_t<Operation>> Following,
    uint8_t OutputCount) {
  using Operand = std::remove_cvref_t<decltype(Instruction.Output)>;
  std::vector<Operand> Outputs;
  Outputs.reserve(OutputCount);
  for (const auto &Write : Following) {
    if (Outputs.size() == OutputCount || !ofOneInstruction(Write, Instruction))
      break;
    if (Write.Opcode != NdOp::COPY && Write.Opcode != NdOp::INT_ZEXT &&
        Write.Opcode != NdOp::INT_SEXT && Write.Opcode != NdOp::SUBBYTES)
      break;
    if (!Write.NumInputs || !Write.Inputs[0].isTemp())
      continue;
    const auto &Source = Write.Inputs[0];
    // Match LowToMed's typed temporary identity without merging width views.
    if (std::none_of(Outputs.begin(), Outputs.end(), [&](const Operand &V) {
          return V.Offset == Source.Offset && V.Size == Source.Size;
        }))
      Outputs.push_back(Source);
  }
  return Outputs;
}

} // namespace neverd

#endif // NEVERD_IR_LOW_LOWINTRINSICOUTPUTS_H
