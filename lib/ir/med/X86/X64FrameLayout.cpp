//===- X64FrameLayout.cpp - Whose compiler laid a frame out --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "X64FrameLayout.h"

#include "neverd/Common.h"
#include "neverd/ir/low/LowIR.h"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

namespace neverd {

bool pointsFrameBelowStack(const LowBlock &Entry) {
  // How far each value lies from the stack pointer the function is entered
  // with, and how far that one has gone down.
  const auto Key = [](const NdVar &V) {
    return std::pair(V.isReg(), V.Offset);
  };
  std::map<std::pair<bool, uint64_t>, uint64_t> Places{{{true, reg::RSP}, 0}};
  int64_t Lowest = 0;
  const auto PlaceOf = [&](const NdVar &V) -> std::optional<uint64_t> {
    if (V.Size != sizeof(uint64_t) || (!V.isReg() && !V.isTemp()))
      return std::nullopt;
    const auto At = Places.find(Key(V));
    return At == Places.end() ? std::nullopt : std::optional(At->second);
  };
  for (const LowOp &Op : Entry.Ops) {
    if (!Op.Output.isReg() && !Op.Output.isTemp())
      continue;
    std::optional<uint64_t> Place;
    if (Op.Output.Size == sizeof(uint64_t) && Op.NumInputs) {
      const auto From = PlaceOf(Op.Inputs[0]);
      if (From && Op.Opcode == NdOp::COPY)
        Place = From;
      else if (From && Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
               Op.Opcode == NdOp::INT_ADD)
        Place = *From + Op.Inputs[1].Offset;
      else if (From && Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
               Op.Opcode == NdOp::INT_SUB)
        Place = *From - Op.Inputs[1].Offset;
    }
    Places.erase(Key(Op.Output));
    if (!Place)
      continue;
    Places.emplace(Key(Op.Output), *Place);
    const auto Below = static_cast<int64_t>(*Place);
    if (Op.Output.isReg() && Op.Output.Offset == reg::RSP)
      Lowest = std::min(Lowest, Below);
    else if (Op.Output.isReg() && Op.Output.Offset == reg::RBP &&
             Below < Lowest)
      return true;
  }
  return false;
}

} // namespace neverd
