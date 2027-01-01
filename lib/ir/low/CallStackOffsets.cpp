//===- CallStackOffsets.cpp - Finite incoming stack offsets --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reuse complete scalar dataflow covers without sampling memory or paths.
///
//===----------------------------------------------------------------------===//

#include "CallStackOffsets.h"

#include "LowScalarTargets.h"

#include "neverd/Limits.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace neverd {

std::optional<StackRepTransfer> stackRepTransfer(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs || !Op.Inputs[0].isConst())
    return std::nullopt;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  if (Id != Intrinsic::X86RepMovsState && Id != Intrinsic::X86RepStosState)
    return std::nullopt;
  const auto Shape = x86RepLowShape(Op, Arch::X64);
  if (!x86RepShapeIsValid(Id, Shape))
    return std::nullopt;
  const auto Control = x86RepControl(Id, Arch::X64, *Shape.Descriptor);
  if (Control->AddressBytes != Op.Output.Size)
    return std::nullopt;
  return StackRepTransfer{Id == Intrinsic::X86RepMovsState ? 3u : 2u,
                          Control->ElementBytes};
}

CallStackOffsets finiteCallStackOffsets(CallRegisterBodyView Function,
                                        const std::set<va_t> &StackProbes) {
  size_t Remaining = limits::kMaxIncomingStackScalarWork;
  LowScalarOperandQueries Queries;
  for (const auto &Block : Function.Blocks) {
    if (Block.Ops.size() > Remaining)
      return {};
    Remaining -= Block.Ops.size();
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::INTRINSIC) {
        if (const auto Copy = stackRepTransfer(Op);
            Copy && !Op.Inputs[Copy->CountInput].isConst())
          Queries[&Op].push_back(Copy->CountInput);
        continue;
      }
      if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
          Op.NumInputs != 2 || Op.Output.Size != sizeof(uint64_t))
        continue;
      for (unsigned I = 0; I != 2; ++I)
        if (Op.Inputs[I].Size == sizeof(uint64_t) && !Op.Inputs[I].isConst())
          Queries[&Op].push_back(I);
    }
  }
  std::map<va_t, uint32_t> BodyMayWrite;
  for (const va_t Probe : StackProbes)
    BodyMayWrite.emplace(Probe, 0);
  const LowScalarCallEffects Calls{Arch::X64, BodyMayWrite};
  const auto Values =
      finiteScalarOperandValues(Function, Queries, Remaining, &Calls);
  if (!Values)
    return {};
  CallStackOffsets Result;
  for (const auto &[Query, Cover] : *Values) {
    if (Cover.empty())
      continue;
    auto Lo = std::bit_cast<int64_t>(Cover.front()), Hi = Lo;
    for (uint64_t Bits : Cover) {
      const auto Offset = std::bit_cast<int64_t>(Bits);
      Lo = std::min(Lo, Offset);
      Hi = std::max(Hi, Offset);
    }
    Result.emplace(Query, std::pair{Lo, Hi});
  }
  return Result;
}

} // namespace neverd
