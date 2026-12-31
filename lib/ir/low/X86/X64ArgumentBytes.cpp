//===- X64ArgumentBytes.cpp - Local low bytes of arguments ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Identify x64 transfers and updates whose low byte was written
/// on all incoming paths, before register liveness determines how much
/// of the result the rest of the function reads.
///
//===----------------------------------------------------------------------===//

#include "X64ArgumentBytes.h"

#include "../StackAddressFlow.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd {
namespace {

bool writesDword(llvm::ArrayRef<LowOp> Ops, NdVar Word) {
  const auto &Extend = Ops.back();
  return Word.isReg() && !(Word.Offset % 8) && Word.Size == 4 &&
         Extend.Opcode == NdOp::INT_ZEXT && Extend.NumInputs == 1 &&
         Extend.Inputs[0] == Word &&
         Extend.Output == NdVar::reg(Word.Offset, 8) &&
         llvm::none_of(Ops, [&](const LowOp &Op) {
           return Op.Addr != Ops.front().Addr ||
                  Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
                  Op.MemoryOrdering != NdMemoryOrdering::None;
         });
}

/// A complete instruction copying a register or adding a displacement to
/// it into a 32-bit register. The sum's byte zero needs only byte zero of
/// the input. The instruction must have no other use, including flags or a
/// memory address, of the full value it computes.
bool transfersByte(llvm::ArrayRef<LowOp> Ops) {
  if (Ops.size() != 2 && Ops.size() != 5)
    return false;
  const LowOp &First = Ops.front(), &Write = Ops[Ops.size() - 2];
  if (First.Opcode != NdOp::COPY || First.NumInputs != 1 ||
      !First.Inputs[0].isReg() || First.Inputs[0].Offset % 8 ||
      Write.Opcode != NdOp::COPY || Write.NumInputs != 1 ||
      !writesDword(Ops, Write.Output))
    return false;
  if (Ops.size() == 2)
    return First.Inputs[0].Size == Write.Output.Size;

  const LowOp &Add = Ops[1], &Low = Ops[2];
  return First.Inputs[0].Size == 8 && First.Output.isTemp() &&
         First.Output.Size == 8 && Add.Opcode == NdOp::INT_ADD &&
         Add.NumInputs == 2 && Add.Inputs[0] == First.Output &&
         Add.Inputs[1].isConst() && Add.Inputs[1].Size == 8 &&
         Add.Output.isTemp() && Add.Output.Size == 8 &&
         Low.Opcode == NdOp::SUBBYTES && Low.NumInputs == 2 &&
         Low.Inputs[0] == Add.Output && Low.Inputs[1].isConst() &&
         Low.Inputs[1].Size == 4 && !Low.Inputs[1].Offset &&
         Low.Output.isTemp() && Low.Output.Size == 4 &&
         Write.Inputs[0] == Low.Output;
}

/// An in-place logical update can also expose the other bytes through
/// flags. Between the write and zero extension accept only instruction-local
/// temporaries and arithmetic flags produced by the logical instruction.
bool updatesByte(llvm::ArrayRef<LowOp> Ops) {
  if (Ops.size() < 2)
    return false;
  const LowOp &Op = Ops.front();
  if ((Op.Opcode != NdOp::INT_OR && Op.Opcode != NdOp::INT_AND &&
       Op.Opcode != NdOp::INT_XOR) ||
      Op.NumInputs != 2 || Op.Inputs[0] != Op.Output ||
      !Op.Inputs[1].isConst() || Op.Inputs[1].Size != Op.Output.Size ||
      !writesDword(Ops, Op.Output))
    return false;
  for (const auto &Flag : Ops.drop_front().drop_back()) {
    if (Flag.Opcode != NdOp::COPY && Flag.Opcode != NdOp::INT_EQUAL &&
        Flag.Opcode != NdOp::INT_SLESS && Flag.Opcode != NdOp::SUBBYTES &&
        Flag.Opcode != NdOp::POPCOUNT && Flag.Opcode != NdOp::INT_AND)
      return false;
    const auto &Out = Flag.Output;
    if (!Out.isTemp() &&
        (!Out.isReg() || Out.Size != 1 ||
         (Out.Offset != x86reg::ZF && Out.Offset != x86reg::SF &&
          Out.Offset != x86reg::PF && Out.Offset != x86reg::CF &&
          Out.Offset != x86reg::OF)))
      return false;
    for (unsigned I = 0; I < Flag.NumInputs; ++I) {
      const auto &In = Flag.Inputs[I];
      if (!In.isConst() && !In.isTemp() && In != Op.Output)
        return false;
    }
  }
  return true;
}

/// Stay on straight-line code up to an ordinary return. A call or an
/// opaque operation could also observe the flags.
bool ignoresFlags(llvm::ArrayRef<LowOp> Ops) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  for (const auto &Op : Ops) {
    if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::CALL ||
        Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::BRANCH ||
        Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::COND_BR)
      return false;
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const auto &In = Op.Inputs[I];
      if (In.isReg() && TRI.isFlag(In.Offset, In.Size))
        return false;
    }
  }
  return true;
}

} // namespace

void markX64ArgumentBytes(const BinaryImage &Img, CallRegisterBodyView F,
                          GPRFamilyMask Partial, LocalRegisterEffect &Effect) {
  const auto Args =
      getTargetRegInfo(Arch::X64).integerParamRegs(Img.abiFormat());
  GPRFamilyMask Candidates = 0;
  for (uint64_t Reg : Args)
    Candidates |= GPRFamilyMask{1} << (Reg / 8);
  Candidates &= Partial;
  if (!Candidates)
    return;

  struct Flow {
    GPRFamilyMask Incoming = 0;
    GPRFamilyMask Written = 0;
    std::optional<bool> ExitIgnoresFlags;
  };
  struct Transfer {
    size_t Block, Begin, End;
    unsigned Source, Output;
    bool WrittenHere;
  };
  llvm::SmallVector<Flow, 8> Blocks(Effect.Blocks.size());
  llvm::SmallVector<Transfer, 4> Transfers;
  auto Returns = [&](size_t I) {
    const auto &Ops = F.Blocks[I].Ops;
    return Effect.Blocks[I].Succs.empty() && !Ops.empty() &&
           Ops.back().Opcode == NdOp::RETURN;
  };
  auto FlagsUnused = [&](size_t I, size_t Next) {
    if (!ignoresFlags(llvm::ArrayRef(F.Blocks[I].Ops).drop_front(Next)))
      return false;
    if (Returns(I))
      return true;
    // Several paths can share the same epilogue. Check it just once.
    const auto &Succs = Effect.Blocks[I].Succs;
    if (Succs.size() != 1 || !Returns(Succs.front()))
      return false;
    const auto S = Succs.front();
    auto &Unused = Blocks[S].ExitIgnoresFlags;
    if (!Unused)
      Unused = ignoresFlags(F.Blocks[S].Ops);
    return *Unused;
  };
  for (size_t I = 0; I < Blocks.size(); ++I) {
    const auto &B = F.Blocks[I];
    const auto &Steps = Effect.Blocks[I].Steps;
    auto &Written = Blocks[I].Written;
    GPRFamilyMask Killed = 0;
    size_t Next = 0;
    for (const auto &Insn : B.InstructionBoundaries) {
      if (Insn.FirstOp != Next || Insn.OpCount > B.Ops.size() - Next)
        return;
      const size_t Begin = Next;
      Next += Insn.OpCount;
      const auto Ops = llvm::ArrayRef(B.Ops).slice(Begin, Insn.OpCount);
      // A prior whole write already ends the incoming value's life.
      const auto Needed = Candidates & ~Killed;
      if (Needed && Insn.Control == LowInstructionControl::None &&
          (transfersByte(Ops) || updatesByte(Ops)) &&
          Insn.Address == Ops.front().Addr) {
        const auto Reg = Ops.back().Output.Offset;
        const auto Source =
            gprFamilyOf(Arch::X64, Ops.front().Inputs[0].Offset);
        const auto Output = gprFamilyOf(Arch::X64, Reg);
        if (Source && Output && ((Needed >> *Source) & 1) &&
            Reg != x86reg::RSP && Reg != x86reg::RAX && Reg != x86reg::RDX &&
            (*Source != *Output ||
             (Ops.front().Opcode != NdOp::COPY && FlagsUnused(I, Next))))
          Transfers.push_back({I, Begin, Next, *Source, *Output,
                               bool((Written >> *Source) & 1)});
      }
      for (size_t J = Begin; J < Next; ++J) {
        Killed |= Steps[J].Kills;
        const auto &Out = B.Ops[J].Output;
        if (Out.isReg() && Out.Offset < kX64GPRBytes &&
            Steps[J].LowWrites[Out.Offset / 8])
          Written |= GPRFamilyMask{1} << (Out.Offset / 8);
      }
    }
    if (Next != B.Ops.size())
      return;
    Written |= Killed;
  }
  if (Transfers.empty())
    return;

  // Propagate the registers whose original low byte can still reach a
  // block. Each bit can change once per block, including in loops.
  // A genuine incoming argument keeps its original access width.
  llvm::SmallVector<size_t, 8> Work{0};
  Blocks.front().Incoming = Candidates;
  while (!Work.empty()) {
    const size_t I = Work.pop_back_val();
    const auto Out = Blocks[I].Incoming & ~Blocks[I].Written;
    for (size_t S : Effect.Blocks[I].Succs)
      if (Out & ~Blocks[S].Incoming) {
        Blocks[S].Incoming |= Out;
        Work.push_back(S);
      }
  }
  for (const auto &T : Transfers) {
    if (!T.WrittenHere && ((Blocks[T.Block].Incoming >> T.Source) & 1))
      continue;
    auto &Steps = Effect.Blocks[T.Block].Steps;
    const bool Update = T.Source == T.Output;
    RegisterStep &Read = Steps[T.Begin];
    RegisterStep &Write = Update ? Read : Steps[T.End - 2];
    RegisterStep &Extend = Steps[T.End - 1];
    const auto Bit = GPRFamilyMask{1} << T.Output;
    if (!Read.Reads[T.Source] || Write.Kills != Bit || Extend.Kills != Bit ||
        !Extend.Reads[T.Output] || Extend.Reads[T.Output] > 4)
      continue;
    // A dword write already kills the whole family. Fold its explicit
    // zero extension into that write, keeping the physical source read.
    // A later overwrite can already have narrowed the extension's read.
    // An in-place update has already written its result when the unused
    // flags read it. Keep the original read at the update itself.
    if (Update) {
      for (size_t J = T.Begin + 1; J < T.End - 1; ++J)
        Steps[J].Reads[T.Output] = 0;
    } else {
      Write.Kills = 0;
    }
    Extend.Kills = 0;
    Extend.Reads[T.Output] = 0;
    Read.Kills = Bit;
    Read.LocalByte = {static_cast<uint8_t>(T.Source),
                      static_cast<uint8_t>(T.Output)};
    Effect.ByteTransferTargets |= Bit;
  }
}

} // namespace neverd
