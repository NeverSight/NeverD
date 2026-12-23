//===- CFGBuilderAVRPairs.cpp - AVR register pair operations --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Code for the AVR does a register pair's 16-bit arithmetic, comparisons,
/// shifts, moves, loads and stores and the stack pointer's writes a byte at
/// a time, in instructions one after the other. Where they lie in one
/// block, so that nothing enters between them, the first instruction's
/// LowIR becomes their one 16-bit operation, with the state as the last
/// leaves it, and the others' none.
///
//===----------------------------------------------------------------------===//

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/lift/AVR/AVRInstruction.h"
#include "neverd/lift/AVR/AVRLifter.h"

#include <optional>
#include <vector>

namespace neverd {
namespace {

/// Whether \p Boundary is an instruction that only computes.
bool computes(const LowInstructionBoundary &Boundary) {
  return Boundary.Control == LowInstructionControl::None &&
         Boundary.ControlFlags == LowInstructionControlFlag::None &&
         !Boundary.DelaySlot && Boundary.Mode == InstructionMode::Default;
}

std::optional<avr::Instruction> decodeAt(const BinaryImage &Img,
                                         const avr::Profile &Core,
                                         const LowInstructionBoundary &At) {
  // The bytes the instruction decoded from.
  const uint8_t *Bytes = Img.readVA(At.Address, At.Size);
  if (!Bytes)
    return std::nullopt;
  std::optional<avr::Instruction> Decoded =
      avr::decode(llvm::ArrayRef<uint8_t>(Bytes, At.Size), Core);
  if (!Decoded || Decoded->Bytes != At.Size)
    return std::nullopt;
  return Decoded;
}

/// Whether the boundaries of \p Block tile its operations in order.
bool tiles(const LowBlock &Block) {
  uint64_t Next = 0;
  for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
    if (Boundary.FirstOp != Next)
      return false;
    Next += Boundary.OpCount;
  }
  return Next == Block.Ops.size();
}

} // namespace

void CFGBuilder::fuseAVRPairs(const BinaryImage &Img, const Decoder &Dec,
                              LowFunc &Func) {
  if (!isAVR(Img.Arch))
    return;
  const avr::Profile &Core = Dec.avrCore();
  for (LowBlock &Block : Func.Blocks) {
    std::vector<LowInstructionBoundary> &Bounds = Block.InstructionBoundaries;
    if (Bounds.size() < 2 || !tiles(Block))
      continue;
    std::vector<LowOp> Ops;
    Ops.reserve(Block.Ops.size());
    bool Fused = false;
    for (size_t I = 0; I < Bounds.size(); ++I) {
      LowInstructionBoundary &At = Bounds[I];
      const uint64_t First = At.FirstOp, Count = At.OpCount;
      At.FirstOp = Ops.size();
      // The longest run fused is three instructions.
      std::vector<avr::Instruction> Run;
      for (size_t J = I; J < Bounds.size() && Run.size() < 3; ++J) {
        if (!computes(Bounds[J]))
          break;
        std::optional<avr::Instruction> Decoded =
            decodeAt(Img, Core, Bounds[J]);
        if (!Decoded)
          break;
        Run.push_back(*Decoded);
      }
      std::vector<LowOp> Lifted;
      if (const unsigned Taken = avr::liftRun(Core, At.Address, Run, Lifted)) {
        At.OpCount = Lifted.size();
        Ops.insert(Ops.end(), std::make_move_iterator(Lifted.begin()),
                   std::make_move_iterator(Lifted.end()));
        for (unsigned K = 1; K < Taken; ++K) {
          Bounds[I + K].FirstOp = Ops.size();
          Bounds[I + K].OpCount = 0;
        }
        I += Taken - 1;
        Fused = true;
        continue;
      }
      Ops.insert(Ops.end(), Block.Ops.begin() + First,
                 Block.Ops.begin() + First + Count);
    }
    if (Fused)
      Block.Ops = std::move(Ops);
  }
}

} // namespace neverd
