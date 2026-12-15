//===- X86ReturnSlot.cpp - The slot an x86 RET pops -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lower a return whose RET pops a slot that straddles the caller's return
/// address to a jump to the word it pops.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86ReturnSlot.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <vector>

namespace neverd {

bool lowerX86ReturnTransfers(MedFunc &Func, Arch Architecture,
                             BinaryFormat Format,
                             const std::function<int()> &NewTemp) {
  if (Architecture != Arch::X86 && Architecture != Arch::X64)
    return false;
  const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
  const uint16_t Word = static_cast<uint16_t>(TRI.PointerSize);
  const auto StackPointer = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.RegOff == TRI.StackPointer &&
           Value.Size == Word;
  };
  struct Transfer {
    size_t Block = 0;
    size_t Index = 0;
    MedVar StackAt;
    int64_t Offset = 0;
  };
  std::vector<Transfer> Transfers;
  {
    std::optional<EntryStackOffsetProof> Proof;
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      const MedBlock &Block = Func.Blocks[B];
      const auto Return = std::find_if(
          Block.Ops.rbegin(), Block.Ops.rend(), [](const MedOp &Op) {
            return !Op.Dead && Op.Opcode == NdOp::RETURN;
          });
      if (Return == Block.Ops.rend())
        continue;
      // The stack pointer the RET pops at: the block's last definition of it
      // before the return, else the block's PHI of it.
      std::optional<MedVar> At;
      for (auto It = std::next(Return); It != Block.Ops.rend() && !At; ++It)
        if (!It->Dead && StackPointer(It->Output))
          At = It->Output;
      for (const PhiNode &Phi : Block.Phis)
        if (!At && StackPointer(Phi.Output))
          At = Phi.Output;
      if (!At)
        continue;
      if (!Proof)
        Proof.emplace(Func, Architecture, Format);
      const std::optional<int64_t> Offset = Proof->offset(*At);
      if (!Offset || *Offset % Word == 0)
        continue;
      Transfers.push_back(
          {B, static_cast<size_t>(std::distance(Return, Block.Ops.rend()) - 1),
           *At, *Offset});
    }
  }
  const auto Temporary = [&] {
    MedVar Temp;
    Temp.Kind = MedVar::Temp;
    Temp.TheArch = Architecture;
    Temp.Id = NewTemp();
    Temp.SSAVer = 1;
    Temp.Size = Word;
    return Temp;
  };
  for (const Transfer &T : Transfers) {
    std::vector<MedOp> &Ops = Func.Blocks[T.Block].Ops;
    const va_t Addr = Ops[T.Index].Addr;
    // The popped word starts Below bytes into the slot under it and ends in
    // the slot above it.
    const int64_t Slot = T.Offset >= 0
                             ? T.Offset / Word * Word
                             : -((-T.Offset + Word - 1) / Word * Word);
    const uint64_t Below = static_cast<uint64_t>(T.Offset - Slot);
    std::vector<MedOp> Lowered;
    const auto Emit = [&](NdOp Opcode, const MedVar &A, const MedVar &B) {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Addr = Addr;
      Op.Output = Temporary();
      Op.addInput(A);
      if (B.Size)
        Op.addInput(B);
      Lowered.push_back(std::move(Op));
      return Lowered.back().Output;
    };
    const MedVar None;
    const auto Number = [](uint64_t Value, uint16_t Bytes) {
      return MedVar::makeConst(Value, Bytes, ConstantAddressProvenance::Scalar);
    };
    const MedVar LowSlot = Emit(NdOp::INT_SUB, T.StackAt, Number(Below, Word));
    const MedVar LowWord = Emit(NdOp::LOAD, LowSlot, None);
    const MedVar HighSlot =
        Emit(NdOp::INT_ADD, T.StackAt, Number(Word - Below, Word));
    const MedVar HighWord = Emit(NdOp::LOAD, HighSlot, None);
    const MedVar LowPart = Emit(NdOp::INT_RIGHT, LowWord, Number(Below * 8, 4));
    const MedVar HighPart =
        Emit(NdOp::INT_LEFT, HighWord, Number((Word - Below) * 8, 4));
    const MedVar Target = Emit(NdOp::INT_OR, LowPart, HighPart);
    MedOp &Return = Ops[T.Index];
    Return.Opcode = NdOp::INTRINSIC;
    Return.Inputs = MedOp::InputStorage(MedOp::InlineInputs);
    Return.NumInputs = 0;
    Return.addInput(MedVar::makeConst(
        static_cast<uint64_t>(Intrinsic::X86ReturnTransfer), 2));
    Return.addInput(Target);
    Return.addInput(Number(static_cast<uint64_t>(T.Offset), 8));
    Return.HasSourceErrorResult = false;
    Ops.insert(Ops.begin() + static_cast<std::ptrdiff_t>(T.Index),
               std::make_move_iterator(Lowered.begin()),
               std::make_move_iterator(Lowered.end()));
  }
  return !Transfers.empty();
}

} // namespace neverd
