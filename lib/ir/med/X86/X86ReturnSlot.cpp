//===- X86ReturnSlot.cpp - The slot an x86 RET pops -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lower a return whose RET pops a word other than the caller's return
/// address to the jump to that word.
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
#include <map>
#include <optional>
#include <tuple>
#include <vector>

namespace neverd {

namespace {

using ValueKey = std::tuple<int, int, uint64_t, uint32_t, uint16_t>;

ValueKey keyOf(const MedVar &V) {
  return {static_cast<int>(V.Kind), V.Id, V.RegOff, V.SSAVer, V.Size};
}

/// The value the operations of \p Block before \p End store to the whole slot
/// \p Slot bytes from the entry stack pointer, where nothing between that
/// store and \p End may write the slot.
std::optional<MedVar> storedSlotValue(const MedBlock &Block, size_t End,
                                      int64_t Slot, uint16_t Word,
                                      EntryStackOffsetProof &Proof) {
  for (size_t I = End; I-- > 0;) {
    const MedOp &Op = Block.Ops[I];
    if (Op.Dead)
      continue;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INTRINSIC)
      return std::nullopt;
    if (Op.Opcode != NdOp::STORE)
      continue;
    if (Op.NumInputs != 2 ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    const std::optional<int64_t> At = Proof.offset(Op.Inputs[0]);
    if (!At)
      return std::nullopt;
    const int64_t Bytes = Op.Inputs[1].Size;
    if (*At >= Slot + Word || *At + Bytes <= Slot)
      continue;
    if (*At != Slot || Bytes != Word)
      return std::nullopt;
    return Op.Inputs[1];
  }
  return std::nullopt;
}

} // namespace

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
    /// The word a whole slot holds, which the RET's block stored there.
    std::optional<MedVar> Stored;
  };
  std::vector<Transfer> Transfers;
  {
    std::optional<EntryStackOffsetProof> Proof;
    // The definitions of values, and whether any store may write the
    // caller's return address, for the proof that a word is a copy of it.
    std::optional<std::map<ValueKey, const MedOp *>> Defs;
    std::optional<bool> WritesReturnSlot;
    const auto ReturnAddressCopy = [&](MedVar Value) {
      if (!Defs) {
        Defs.emplace();
        WritesReturnSlot = false;
        for (const MedBlock &Block : Func.Blocks)
          for (const MedOp &Op : Block.Ops) {
            if (Op.Dead)
              continue;
            if (Op.Output.Size && !Op.Output.isConst())
              Defs->emplace(keyOf(Op.Output), &Op);
            if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
              const std::optional<int64_t> At = Proof->offset(Op.Inputs[0]);
              if (At && *At < Word && *At + Op.Inputs[1].Size > 0)
                *WritesReturnSlot = true;
            }
          }
      }
      if (*WritesReturnSlot)
        return false;
      for (unsigned Depth = 0; Depth < 8; ++Depth) {
        const auto Def = Defs->find(keyOf(Value));
        if (Def == Defs->end())
          return false;
        const MedOp &Op = *Def->second;
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Inputs[0].Size == Word) {
          Value = Op.Inputs[0];
          continue;
        }
        return Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
               Op.Output.Size == Word && Proof->offset(Op.Inputs[0]) == 0;
      }
      return false;
    };
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      const MedBlock &Block = Func.Blocks[B];
      const auto Return = std::find_if(
          Block.Ops.rbegin(), Block.Ops.rend(), [](const MedOp &Op) {
            return !Op.Dead && Op.Opcode == NdOp::RETURN;
          });
      if (Return == Block.Ops.rend())
        continue;
      const size_t Index =
          static_cast<size_t>(std::distance(Return, Block.Ops.rend()) - 1);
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
      if (!Offset)
        continue;
      if (*Offset % Word) {
        Transfers.push_back({B, Index, *At, *Offset, std::nullopt});
        continue;
      }
      // A whole slot at or below the return address goes elsewhere where its
      // block stored a word in it that is no copy of the return address.  A
      // slot above it, which the function never wrote, is the caller's.
      if (*Offset > 0)
        continue;
      if (const std::optional<MedVar> Stored =
              storedSlotValue(Block, Index, *Offset, Word, *Proof);
          Stored && !ReturnAddressCopy(*Stored))
        Transfers.push_back({B, Index, *At, *Offset, Stored});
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
    std::vector<MedOp> Lowered;
    MedVar Target;
    if (T.Stored) {
      Target = *T.Stored;
    } else {
      // The popped word starts Below bytes into the slot under it and ends
      // in the slot above it.
      const int64_t Slot = T.Offset >= 0
                               ? T.Offset / Word * Word
                               : -((-T.Offset + Word - 1) / Word * Word);
      const uint64_t Below = static_cast<uint64_t>(T.Offset - Slot);
      const auto Emit = [&](NdOp Opcode, const MedVar &A,
                            std::optional<MedVar> B) {
        MedOp Op;
        Op.Opcode = Opcode;
        Op.Addr = Addr;
        Op.Output = Temporary();
        Op.addInput(A);
        if (B)
          Op.addInput(*B);
        Lowered.push_back(std::move(Op));
        return Lowered.back().Output;
      };
      const auto Number = [](uint64_t Value, uint16_t Bytes) {
        return MedVar::makeConst(Value, Bytes,
                                 ConstantAddressProvenance::Scalar);
      };
      const MedVar LowSlot =
          Emit(NdOp::INT_SUB, T.StackAt, Number(Below, Word));
      const MedVar LowWord = Emit(NdOp::LOAD, LowSlot, std::nullopt);
      const MedVar HighSlot =
          Emit(NdOp::INT_ADD, T.StackAt, Number(Word - Below, Word));
      const MedVar HighWord = Emit(NdOp::LOAD, HighSlot, std::nullopt);
      const MedVar LowPart =
          Emit(NdOp::INT_RIGHT, LowWord, Number(Below * 8, 4));
      const MedVar HighPart =
          Emit(NdOp::INT_LEFT, HighWord, Number((Word - Below) * 8, 4));
      Target = Emit(NdOp::INT_OR, LowPart, HighPart);
    }
    MedOp &Return = Ops[T.Index];
    Return.Opcode = NdOp::INTRINSIC;
    Return.Inputs = MedOp::InputStorage(MedOp::InlineInputs);
    Return.NumInputs = 0;
    Return.addInput(MedVar::makeConst(
        static_cast<uint64_t>(Intrinsic::X86ReturnTransfer), 2));
    Return.addInput(Target);
    Return.addInput(MedVar::makeConst(static_cast<uint64_t>(T.Offset), 8,
                                      ConstantAddressProvenance::Scalar));
    Return.HasSourceErrorResult = false;
    Ops.insert(Ops.begin() + static_cast<std::ptrdiff_t>(T.Index),
               std::make_move_iterator(Lowered.begin()),
               std::make_move_iterator(Lowered.end()));
  }
  return !Transfers.empty();
}

} // namespace neverd
