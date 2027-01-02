//===- ThumbTailFrame.cpp - Separate Thumb call frames --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ThumbTailFrame.h"

#include "neverd/Limits.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstdint>

namespace neverd {
namespace {

/// Between PUSH.W and POP.W keep the saved words private. The only
/// allowed mention of SP is a word load from the caller's argument area:
/// no stack adjustment, outgoing stack arguments or escaped addresses.
bool privateCallerFrame(const BinaryImage &Img, const LowBlock &Block,
                        va_t Push, va_t Pop, unsigned Bytes) {
  const auto SP = [](const NdVar &V) {
    return V.isReg() && V.Offset == armreg::SP;
  };
  for (const auto &Op : Block.Ops) {
    if (Op.Addr == Push || Op.Addr == Pop)
      continue;
    if (SP(Op.Output))
      return false;
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      if (!SP(Op.Inputs[I]))
        continue;
      // LDR.W Rt,[sp,#imm12], without writeback.
      const auto *P = Img.readVA(Op.Addr, 4);
      if (!P || readLE<uint16_t>(P) != 0xf8dd ||
          (readLE<uint16_t>(P + 2) & 0xfff) < Bytes)
        return false;
    }
  }
  return true;
}

/// Follow only register shuffles and unconditional branches to the new
/// prologue. A jump to an epilogue by itself proves no new call frame.
std::optional<uint8_t> pushedRegisters(const BinaryImage &Img, const LowFunc &F,
                                       int Head) {
  for (size_t Left = F.Blocks.size(); Left; --Left) {
    const auto &B = F.Blocks[Head];
    if (B.Preds.size() != 1)
      return {};
    const auto *P = Img.readVA(B.StartAddr, 2);
    if (P &&
        (readLE<uint16_t>(P) & 0xff00) == 0xb500) // push {low registers,lr}
      return *P;
    if (B.Succs.size() != 1 || B.Ops.empty() ||
        B.Ops.back().Opcode != NdOp::BRANCH)
      return {};
    for (const auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::BRANCH)
        continue;
      if (Op.Opcode != NdOp::COPY || !Op.Output.isReg() || Op.NumInputs != 1)
        return {};
      const auto &V = Op.Inputs[0];
      if (Op.Output.Offset == armreg::PC && V.isConst())
        continue;
      if (Op.Output.Offset > armreg::R3 || !V.isReg() || V.Offset > armreg::R3)
        return {};
    }
    Head = B.Succs.front();
  }
  return {};
}

bool popsPC(const BinaryImage &Img, const LowInstructionBoundary &I,
            uint8_t Saved) {
  if (I.Control != LowInstructionControl::Return)
    return false;
  const auto *P = Img.readVA(I.Address, I.Size);
  if (!P)
    return false;
  if (I.Size == 2)
    return readLE<uint16_t>(P) == (0xbd00 | Saved);
  // A push of LR alone can return with LDR.W pc,[sp],#4.
  return I.Size == 4 && !Saved && readLE<uint16_t>(P) == 0xf85d &&
         readLE<uint16_t>(P + 2) == 0xfb04;
}

} // namespace

std::optional<va_t> thumbRestoredTail(const BinaryImage &Img,
                                      const LowFunc &Func) {
  if (Img.ARMRequiredMode != InstructionMode::Thumb || Func.Blocks.size() < 2 ||
      Func.Blocks.size() > limits::kMaxVerifyInsns ||
      Func.ModuleAnalysisRoots.size() != 1 ||
      !Func.ModuleAnalysisRoots.count(Func.Entry) ||
      Func.Blocks.front().StartAddr != Func.Entry ||
      !Func.Blocks.front().Preds.empty() || !Func.JumpTables.empty() ||
      Img.functionHasBytePatch(Func.Entry))
    return {};
  // PUSH.W and POP.W of the same preserved registers and link. Reloading
  // the argument bank may itself be part of a different calling sequence.
  const auto *P = Img.readVA(Func.Entry, 4);
  if (!P || readLE<uint16_t>(P) != 0xe92d)
    return {};
  const auto Saved = readLE<uint16_t>(P + 2);
  if ((Saved & ~0xff0) != 0x4000 || !(Saved & 0xff0))
    return {};

  // Use the entry verifier's instruction bound, including the putative
  // callee. Require a single transfer immediately after the restore.
  const LowBlock *Exit = nullptr;
  va_t Restore = InvalidVA;
  size_t Left = limits::kMaxVerifyInsns;
  for (const auto &B : Func.Blocks) {
    const auto &Seq = B.InstructionBoundaries;
    if (Seq.empty() || Seq.size() > Left || !B.ExceptionalPreds.empty() ||
        !B.ExceptionalSuccs.empty() ||
        Img.hasBytePatchIn(B.StartAddr, B.EndAddr - B.StartAddr))
      return {};
    Left -= Seq.size();
    if (Seq.size() < 2 || B.Succs.size() != 1)
      continue;
    const auto &Jump = Seq.back();
    const auto &Pop = Seq[Seq.size() - 2];
    if (Jump.Control != LowInstructionControl::Branch ||
        Jump.ControlFlags != LowInstructionControlFlag::Branch ||
        Jump.Size != 4 || !Jump.Immediate ||
        Jump.TargetMode != LowInstructionTargetMode::Preserve ||
        Pop.Size != 4 || Pop.ControlFlags != LowInstructionControlFlag::None ||
        Pop.Address + Pop.Size != Jump.Address)
      continue;
    const auto *Bytes = Img.readVA(Pop.Address, 4);
    if (!Bytes || readLE<uint16_t>(Bytes) != 0xe8bd ||
        readLE<uint16_t>(Bytes + 2) != Saved)
      continue;
    if (Exit)
      return {};
    Exit = &B;
    Restore = Pop.Address;
  }
  if (!Exit)
    return {};
  const auto &Jump = Exit->InstructionBoundaries.back();
  const auto Head = Exit->Succs.front();
  if (Func.Blocks[Head].StartAddr != *Jump.Immediate ||
      *Jump.Immediate == Exit->EndAddr)
    return {};
  const auto Pushed = pushedRegisters(Img, Func, Head);
  if (!Pushed)
    return {};

  // Cutting the jump must separate the entire caller from the target.
  // No second way in, edge back, shared block or overlapping code range.
  std::bitset<limits::kMaxVerifyInsns> Caller;
  llvm::SmallVector<int, 16> Todo{0};
  va_t End = Func.Entry;
  while (!Todo.empty()) {
    const int Id = Todo.pop_back_val();
    if (Caller.test(Id))
      continue;
    Caller.set(Id);
    const auto &B = Func.Blocks[Id];
    if (Id == Head || B.StartAddr < Func.Entry || B.Succs.empty() ||
        !privateCallerFrame(Img, B, Func.Entry, Restore,
                            std::popcount(Saved) * 4))
      return {};
    End = std::max(End, B.EndAddr);
    if (&B != Exit)
      Todo.append(B.Succs.begin(), B.Succs.end());
  }
  bool Returns = false;
  for (const auto &B : Func.Blocks) {
    if (Caller.test(B.Id))
      continue;
    if (B.EndAddr > Func.Entry && B.StartAddr < End)
      return {};
    for (int Id : B.Succs)
      if (Caller.test(Id))
        return {};
    if (B.Succs.empty()) {
      if (!popsPC(Img, B.InstructionBoundaries.back(), *Pushed))
        return {};
      Returns = true;
    }
  }
  if (!Returns || !Caller.test(Exit->Id))
    return {};
  return Jump.Address;
}

} // namespace neverd
