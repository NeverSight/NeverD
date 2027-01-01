//===- X64FrameLayout.cpp - Whose compiler laid a frame out --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "X64FrameLayout.h"

#include "neverd/Common.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"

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

bool encodesLikeMicrosoft(llvm::ArrayRef<LowBlock> Code,
                          const BinaryImage &Image) {
  bool Loads = false;
  for (const LowBlock &Block : Code)
    for (const LowInstructionBoundary &At : Block.InstructionBoundaries) {
      const uint8_t *Bytes = Image.readVA(At.Address, At.Size);
      if (!Bytes)
        return false;
      llvm::ArrayRef<uint8_t> Left(Bytes, At.Size);
      // The operand size, and a REX prefix.
      if (!Left.empty() && Left.front() == 0x66)
        Left = Left.drop_front();
      if (!Left.empty() && (Left.front() & 0xF0) == 0x40)
        Left = Left.drop_front();
      // An opcode and the byte that names two registers.
      if (Left.size() != 2 || Left[1] < 0xC0)
        continue;
      const bool Moves = (Left[0] & 0xFC) == 0x88;
      const bool Computes = (Left[0] & 0xC4) == 0;
      if (!Moves && !Computes)
        continue;
      // This bit tells which of the two is written.
      if (!(Left[0] & 0x02))
        return false;
      Loads = true;
    }
  return Loads;
}

} // namespace neverd
