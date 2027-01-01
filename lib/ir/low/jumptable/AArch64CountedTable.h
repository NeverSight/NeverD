//===- AArch64CountedTable.h - Counted dispatch guard ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Prove the index domain of AArch64 counted dispatches before admitting
/// their case edges. Both the initial state and every loop latch are checked.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_JUMPTABLE_AARCH64COUNTEDTABLE_H
#define NEVERD_IR_LOW_JUMPTABLE_AARCH64COUNTEDTABLE_H

#include "AArch64DispatchDomain.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <vector>

namespace neverd::guard_detail {

struct CountedLatch {
  NdVar Count;
  va_t Step;
};

// The domain solver proves the value at SUB, but a data-only alternative
// need not have an edge in its graph. Include the straight-line producer
// chain (e.g. MRS; UBFX), not unrelated code preceding the definition.
inline std::optional<va_t> countedSourceStart(const auto &Insns, auto At,
                                              NdVar Need, const auto &Charge) {
  va_t PC = At->first;
  for (unsigned N = 0; N < limits::kMaxPathEmulationOps; ++N) {
    if (At == Insns.begin() || PC - (--At)->first != 4)
      return {};
    PC = At->first;
    const auto &R = At->second;
    if (R.IsCall || R.IsBranch || R.IsInstructionGuard ||
        R.IsOpaqueTerminator || !Charge(16 + R.Ops.size(), 8))
      return {};
    for (auto I = R.Ops.rbegin(); I != R.Ops.rend(); ++I) {
      if (I->Output.Space != Need.Space || I->Output.Offset != Need.Offset)
        continue;
      if (I->Output.Size < Need.Size)
        return {};
      const NdVar *Input = nullptr;
      for (unsigned J = 0; J < I->NumInputs; ++J) {
        if (I->Inputs[J].isConst())
          continue;
        if (Input)
          return {};
        Input = &I->Inputs[J];
      }
      if (!Input)
        return PC;
      Need = *Input;
    }
    // A temporary cannot reach a different instruction.
    if (!Need.isReg())
      return {};
  }
  return {};
}

/// Establish ++i; cmp n,i; b.ne Header, with one independently scheduled
/// instruction. Every internal edge before the latch goes forward and cannot
/// bypass the increment. Both n and the table pointer must be loop-invariant.
inline std::optional<CountedLatch> countedLatch(const uint8_t *Bytes, va_t Body,
                                                va_t End, va_t Header,
                                                NdVar Counter, NdVar Base,
                                                bool Split) {
  Decoder Dec;
  if (!Dec.init(Arch::AArch64))
    return {};
  Dec.setStrict(true);
  const auto Z = NdVar::reg(a64reg::ZFLAG, 1);
  std::vector<LowOp> Ops;
  auto lift = [&](va_t PC) {
    DecodedInsn DI{};
    if (Dec.decodeOne(Bytes + (PC - Body), 4, PC, DI) != 4)
      return false;
    Ops.clear();
    Dec.liftToLow(DI, Ops);
    return !Ops.empty();
  };
  // An inverted entry test can branch around the loop to a common join.
  // The latch then ends with B join, followed by a straight-line exit from
  // the cases. Prove that tail cannot feed another value back to the loop.
  if (Split) {
    const va_t Join = End;
    for (;;) {
      if (End - Body <= 16)
        return {};
      End -= 4;
      if (!lift(End))
        return {};
      if (Ops.size() == 1 && Ops[0].Opcode == NdOp::BRANCH &&
          Ops[0].Inputs[0].isConst() && Ops[0].Inputs[0].Offset == Join)
        break;
      for (const auto &Op : Ops) {
        switch (Op.Opcode) {
        case NdOp::COPY:
        case NdOp::NOP:
        case NdOp::INT_AND:
        case NdOp::INT_SUB:
        case NdOp::INT_LEFT:
        case NdOp::INT_RIGHT:
        case NdOp::INT_XOR:
        case NdOp::INT_ZEXT:
        case NdOp::LZCOUNT:
          break;
        case NdOp::INTRINSIC:
          if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
              (Op.Inputs[0].Offset != static_cast<unsigned>(Intrinsic::Mrs) &&
               Op.Inputs[0].Offset !=
                   static_cast<unsigned>(Intrinsic::A64_Rbit)))
            return {};
          break;
        default:
          return {};
        }
      }
    }
  }
  const va_t Step = End - 16;
  llvm::SmallVector<uint64_t, 16> Writes;
  NdVar Count{};
  va_t Comparison = InvalidVA;
  bool Increment = false;
  for (va_t PC = Body; PC < End; PC += 4) {
    if (!lift(PC))
      return {};
    if (PC == End - 4) {
      if (Ops.size() != 2 || Ops[0].Opcode != NdOp::BOOL_NOT ||
          Ops[0].Inputs[0] != Z || Ops[1].Opcode != NdOp::COND_BR ||
          Ops[1].Inputs[1] != Ops[0].Output || !Ops[1].Inputs[0].isConst() ||
          Ops[1].Inputs[0].Offset != Header)
        return {};
      break;
    }
    if (PC > Step && Ops.size() == 6 && Ops[0].Opcode == NdOp::INT_SUB &&
        Ops[0].Inputs[1] == Counter && Ops[0].Inputs[0].isReg() &&
        Ops[0].Inputs[0].Size == 4 && Ops[1].Opcode == NdOp::INT_EQUAL &&
        Ops[1].Output == Z && Ops[1].Inputs[0] == Ops[0].Output &&
        Ops[1].Inputs[1].isConst() && Ops[1].Inputs[1].Offset == 0) {
      if (Count.isReg())
        return {};
      Count = Ops[0].Inputs[0];
      Comparison = PC;
    }
    for (const auto &Op : Ops) {
      if (Op.Output.isReg()) {
        if (Op.Output == Z && PC > Step && (PC != Comparison || &Op != &Ops[1]))
          return {};
        if (Op.Output.Offset == Counter.Offset) {
          if (PC != Step)
            return {};
          if (Op.Opcode == NdOp::INT_ADD && Op.Output == Counter &&
              Op.Inputs[0] == Counter && Op.Inputs[1].isConst() &&
              Op.Inputs[1].Offset == 1)
            Increment = true;
          else if (!Increment || Op.Opcode != NdOp::INT_ZEXT ||
                   Op.Inputs[0] != Counter)
            return {};
        }
        Writes.push_back(Op.Output.Offset);
      }
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::NOP:
      case NdOp::INT_AND:
      case NdOp::INT_OR:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_EQUAL:
      case NdOp::INT_NOTEQUAL:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SLESS:
      case NdOp::INT_LESS:
      case NdOp::INT_SBOR:
      case NdOp::BOOL_NOT:
        break;
      case NdOp::INTRINSIC:
        if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
            Op.Inputs[0].Offset != static_cast<unsigned>(Intrinsic::Mrs))
          return {};
        break;
      case NdOp::COND_BR:
      case NdOp::BRANCH: {
        const auto &T = Op.Inputs[0];
        if (PC >= Step || !T.isConst() || T.Offset <= PC ||
            (T.Offset > Step && T.Offset < End))
          return {};
        break;
      }
      default:
        return {};
      }
    }
  }
  if (!Increment || !Count.isReg() || Count.Offset == Base.Offset ||
      std::any_of(Writes.begin(), Writes.end(), [&](uint64_t Off) {
        return Off == Count.Offset || Off == Base.Offset;
      }))
    return {};
  return CountedLatch{Count, Step};
}

// A rotated loop enters through B dispatch, bypassing both one case and
// the latch. The first iteration alone says nothing about the selector's
// upper bound. Prove a zero start, a common unit step, and either a masked
// trip count or an equality exit before the table load on every iteration.
inline std::optional<uint32_t>
rotatedCountedPrefix(const BinaryImage &Img, va_t Branch, const auto &Info,
                     const auto &Insns, const ExecutableCodeOwnerIndex *Owners,
                     const auto &InsideRoot, const auto &Charge,
                     const auto &Targets, NdVar Lane, NdVar Base,
                     bool RequireCap) {
  const va_t Copy = Info.IndexUseAddr;
  if (Copy < 32 || Lane.Offset == Base.Offset)
    return {};
  const auto equal = [](const auto &Ops) -> va_t {
    if (Ops.size() != 2 || Ops[0].Opcode != NdOp::COPY ||
        Ops[0].Inputs[0] != NdVar::reg(a64reg::ZFLAG, 1) ||
        Ops[1].Opcode != NdOp::COND_BR || Ops[1].Inputs[1] != Ops[0].Output ||
        !Ops[1].Inputs[0].isConst())
      return InvalidVA;
    return Ops[1].Inputs[0].Offset;
  };
  const auto compare = [](const auto &Ops) {
    return Ops.size() == 6 && Ops[0].Opcode == NdOp::INT_SUB &&
           Ops[0].Output.isTemp() && Ops[1].Opcode == NdOp::INT_EQUAL &&
           Ops[1].Output == NdVar::reg(a64reg::ZFLAG, 1) &&
           Ops[1].Inputs[0] == Ops[0].Output && Ops[1].Inputs[1].isConst() &&
           Ops[1].Inputs[1].Offset == 0;
  };
  va_t Head = Copy, LimitExit = InvalidVA;
  NdVar Counter = Lane;
  uint64_t Bound = 0;
  auto Cmp = Insns.find(Copy - 8), Stop = Insns.find(Copy - 4);
  if (Cmp != Insns.end() && Stop != Insns.end() && compare(Cmp->second.Ops) &&
      Cmp->second.Ops[0].Inputs[1].isConst()) {
    const auto &Sub = Cmp->second.Ops[0];
    Counter = Sub.Inputs[0];
    Bound = Sub.Inputs[1].Offset;
    LimitExit = equal(Stop->second.Ops);
    if (!Counter.isReg() || Counter.Offset != Lane.Offset ||
        (Counter.Size != 4 && Counter.Size != 8) ||
        Bound < limits::kMinJumpTableEntries ||
        Bound > limits::kMaxJumpTableEntries || LimitExit == InvalidVA)
      return {};
    Head -= 8;
  }
  if (RequireCap && !Bound)
    return {};
  const va_t Step = Head - 12;
  auto Gate = Insns.lower_bound(Step);
  while (true) {
    if (Gate == Insns.begin() || !Charge(16))
      return {};
    --Gate;
    if (Branch - Gate->first > limits::kMaxPathEmulationOps * 4)
      return {};
    if (Gate->second.IsBranch)
      break;
  }
  const auto &Jump = Gate->second;
  const va_t FirstCase = Gate->first + 4;
  if (Jump.BranchTarget != Head || Jump.Ops.size() != 1 ||
      Jump.Ops[0].Opcode != NdOp::BRANCH || Jump.IsInstructionGuard ||
      FirstCase >= Step || !Charge(3, 8192))
    return {};

  Decoder Dec;
  if (!Dec.init(Arch::AArch64))
    return {};
  Dec.setStrict(true);
  std::vector<LowOp> Ops;
  auto lift = [&](const uint8_t *Bytes, va_t PC) {
    DecodedInsn DI{};
    if (Dec.decodeOne(Bytes, 4, PC, DI) != 4)
      return false;
    Ops.clear();
    Dec.liftToLow(DI, Ops);
    return !Ops.empty();
  };
  auto increment = [](const LowOp &Op, NdVar Var) {
    return Op.Opcode == NdOp::INT_ADD && Op.Output == Var &&
           Op.Inputs[0] == Var && Op.Inputs[1].isConst() &&
           Op.Inputs[1].Offset == 1;
  };
  const auto *Latch = Img.readVA(Step, 12);
  if (!Latch || !lift(Latch, Step) ||
      !simpleDispatchUpdate(Ops, NdOp::INT_ADD) ||
      !increment(Ops.front(), Counter) || !lift(Latch + 4, Step + 4) ||
      !compare(Ops) || Ops[0].Inputs[1] != Counter || !Ops[0].Inputs[0].isReg())
    return {};
  const NdVar Count = Ops[0].Inputs[0];
  if (Count.Size != Counter.Size || Count.Offset == Counter.Offset ||
      !lift(Latch + 8, Step + 8))
    return {};
  const va_t End = equal(Ops);
  if (End == InvalidVA || End <= Branch + 4 || End % 4 ||
      End - Gate->first > limits::kMaxPathEmulationOps * 4 || LimitExit < End)
    return {};

  bool Zero = false;
  bool Added = false;
  // With a separate limit the latch can only shorten the trip count.
  // Otherwise both the masked trip count and the table base are invariant.
  const bool Capped = Bound != 0;
  va_t Begin = Gate->first;
  while (!Zero || !Bound) {
    if (Gate == Insns.begin() || Begin - (--Gate)->first != 4 ||
        End - Gate->first > limits::kMaxPathEmulationOps * 4 ||
        !Charge(16 + Gate->second.Ops.size(), 4))
      return {};
    Begin = Gate->first;
    const auto &R = Gate->second;
    if (R.IsBranch || R.IsCall || R.IsInstructionGuard || R.IsOpaqueTerminator)
      return {};
    for (const LowOp &Op : llvm::reverse(R.Ops)) {
      if (Op.Opcode != NdOp::NOP && Op.Opcode != NdOp::COPY &&
          Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_AND &&
          Op.Opcode != NdOp::INT_ZEXT)
        return {};
      if (!Op.Output.isReg())
        continue;
      if (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0].isReg() &&
          Op.Output.Offset == Op.Inputs[0].Offset && Op.Output.Size == 8 &&
          Op.Inputs[0].Size == 4 && Counter.Size == 4)
        continue;
      if (!Zero && Op.Output.Offset == Counter.Offset) {
        if (Op.Opcode != NdOp::COPY || Op.Output != Counter ||
            !Op.Inputs[0].isConst() || Op.Inputs[0].Offset)
          return {};
        Zero = true;
      }
      if (!Bound && Op.Output.Offset == Count.Offset) {
        if (!Added) {
          if (!increment(Op, Count))
            return {};
          Added = true;
        } else {
          if (Op.Opcode != NdOp::INT_AND || Op.Output != Count ||
              !Op.Inputs[1].isConst() ||
              Op.Inputs[1].Offset >= limits::kMaxJumpTableEntries)
            return {};
          Bound = Op.Inputs[1].Offset + 1;
        }
      }
    }
  }
  if (Bound < limits::kMinJumpTableEntries ||
      (Info.MaxEntries && Info.MaxEntries < Bound) ||
      !closedDispatchRegion(Img, Begin, End, Insns, Owners, InsideRoot,
                            Charge) ||
      !Charge(Bound, 16))
    return {};
  const auto Slots = Targets(Bound);
  if (Slots.size() != Bound)
    return {};
  for (auto T : Slots)
    if (!((FirstCase <= T && T < Step) || (Branch < T && T < End)))
      return {};
  auto preserved = [&](const LowOp &Op) {
    return !Op.Output.isReg() || (Op.Output.Offset != Base.Offset &&
                                  Op.Output.Offset != Counter.Offset &&
                                  (Capped || Op.Output.Offset != Count.Offset));
  };
  for (va_t PC = Copy; PC <= Branch; PC += 4) {
    auto It = Insns.find(PC);
    if (It == Insns.end() || It->second.IsInstructionGuard ||
        It->second.IsCall || (PC < Branch && It->second.IsBranch))
      return {};
    for (const auto &Op : It->second.Ops) {
      if (!preserved(Op))
        return {};
      if (Op.Opcode == NdOp::INTRINSIC &&
          Op.Inputs[0].Offset != unsigned(Intrinsic::A64_LoadRegisterOffset) &&
          Op.Inputs[0].Offset != unsigned(Intrinsic::A64_Load64RegisterOffset))
        return {};
    }
  }
  // All arms end at the same step. The last one in the main run must
  // branch back too, not fall into the exit or another function.
  const auto *Code = Img.readVA(FirstCase, End - FirstCase);
  if (!Code)
    return {};
  for (va_t PC = FirstCase; PC < End; PC += 4) {
    if (PC == Step)
      PC = Branch + 4;
    if (!lift(Code + (PC - FirstCase), PC))
      return {};
    for (const auto &Op : Ops) {
      if (!preserved(Op))
        return {};
      switch (Op.Opcode) {
      case NdOp::BRANCH:
        if (!Op.Inputs[0].isConst() || Op.Inputs[0].Offset != Step)
          return {};
        break;
      case NdOp::COPY:
      case NdOp::NOP:
      case NdOp::INT_ZEXT:
        break;
      case NdOp::INTRINSIC:
        if (Op.Inputs[0].Offset != unsigned(Intrinsic::Msr))
          return {};
        break;
      default:
        return {};
      }
    }
  }
  if (Ops.back().Opcode != NdOp::BRANCH)
    return {};
  return uint32_t(Bound);
}

// Check every proven source value, not a representative. No unknown input,
// memory, call, or approximate operation can establish an initial count.
inline std::optional<uint32_t>
countedPrefix(const BinaryImage &Img, va_t Branch, const auto &Info,
              const auto &Insns, const ExecutableCodeOwnerIndex *Owners,
              const auto &InsideRoot, const auto &Values, const auto &Charge,
              const auto &Targets, bool RequireCap) {
  const va_t Header = Info.IndexUseAddr;
  if (Header < 16 || Header > InvalidVA - 24 ||
      (Branch - Header != 16 && Branch - Header != 20) ||
      Info.IndexUseSeq != 1 || !signedRelativeDispatch(Info) ||
      Info.TargetBase != Branch - 12 || Info.TableLoadAddr != Branch - 8 ||
      !Info.RuntimeSlotIndices.empty())
    return {};
  auto It = Insns.find(Header);
  if (It == Insns.end() || It->second.Ops.size() != 2 ||
      It->second.Ops[0].Opcode != NdOp::COPY ||
      It->second.Ops[0].Output != Info.IndexValueAtUse)
    return {};
  const NdVar Counter = It->second.Ops[0].Inputs[0];
  if (!Counter.isReg() || Counter.Size != 4)
    return {};
  const auto Load = Insns.find(Info.TableLoadAddr);
  if (Load == Insns.end() || Load->second.Ops.empty())
    return {};
  const auto &Mem = Load->second.Ops.front();
  if (Mem.Opcode != NdOp::INTRINSIC || Mem.NumInputs != 4 ||
      Mem.Inputs[0].Offset != unsigned(Intrinsic::A64_LoadRegisterOffset) ||
      !Mem.Inputs[1].isReg() || !Mem.Inputs[2].isReg() ||
      Mem.Inputs[2].Offset != Info.IndexValueAtUse.Offset)
    return {};
  const NdVar Base = Mem.Inputs[1];
  if (auto N =
          rotatedCountedPrefix(Img, Branch, Info, Insns, Owners, InsideRoot,
                               Charge, Targets, Counter, Base, RequireCap))
    return N;
  if (RequireCap || Branch - Header != 16)
    return {};
  va_t Guard = Header;
  auto previous = [&] {
    if (It == Insns.begin())
      return false;
    --It;
    if (!Charge(16 + It->second.Ops.size()) || Guard - It->first != 4 ||
        Header - It->first > limits::kMaxPathEmulationOps * 4 ||
        It->second.IsInstructionGuard)
      return false;
    Guard = It->first;
    return true;
  };
  bool Shift = false;
  for (;;) {
    if (!previous())
      return {};
    if (It->second.IsBranch)
      break;
    for (const auto &Op : It->second.Ops)
      Shift |= Op.Opcode == NdOp::INT_LEFT && Op.Output.Size == 4;
  }
  const va_t End = It->second.BranchTarget;
  if (!Shift || End == InvalidVA || End <= Branch || End - Branch < 24 ||
      End % 4 || End - Header > limits::kMaxPathEmulationOps * 4)
    return {};
  const bool Split = !It->second.IsCond;
  const va_t Setup = Guard + 4;
  if (Split) {
    // B.cond setup; <constant result>; B join. Only the taken path
    // initializes the counter. Never treat a branch into setup as a guard
    // unless the other path is proved to bypass the dispatch entirely.
    if (It->second.Ops.size() != 1 ||
        It->second.Ops.front().Opcode != NdOp::BRANCH)
      return {};
    for (;;) {
      if (!previous())
        return {};
      if (It->second.IsBranch)
        break;
      for (const auto &Op : It->second.Ops)
        if (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::NOP &&
            Op.Opcode != NdOp::INT_ZEXT)
          return {};
    }
    if (!It->second.IsCond || It->second.BranchTarget != Setup)
      return {};
  }
  if (Guard < 8)
    return {};
  const va_t First = Guard - 8;
  const auto Start = Insns.find(First);
  if (Start == Insns.end() ||
      !simpleDispatchUpdate(Start->second.Ops, NdOp::INT_SUB) ||
      Start->second.Ops.front().Output.Size != 4)
    return {};
  const auto &Sub = Start->second.Ops.front();
  va_t Source = First;
  const auto *Kernel = Img.AArch64LinuxKernel.get();
  if ((Kernel && (Kernel->TableSize || !Kernel->AlternativeSites.empty())) ||
      !Img.BytePatchRanges.empty()) {
    const auto Begin = countedSourceStart(Insns, Start, Sub.Inputs[0], Charge);
    if (!Begin)
      return {};
    Source = *Begin;
  }
  if (!closedDispatchRegion(Img, Source, End, Insns, Owners, InsideRoot,
                            Charge))
    return {};
  const auto *Bytes = Img.readVA(First, End - First);
  if (!Bytes)
    return {};
  const auto Latch = countedLatch(Bytes + (Branch + 4 - First), Branch + 4, End,
                                  Header, Counter, Base, Split);
  if (!Latch)
    return {};
  for (va_t PC = Header; PC <= Branch; PC += 4) {
    const auto P = Insns.find(PC);
    if (P == Insns.end() || P->second.IsInstructionGuard)
      return {};
    for (const auto &Op : P->second.Ops)
      if (Op.Output.isReg() && (Op.Output.Offset == Base.Offset ||
                                Op.Output.Offset == Counter.Offset ||
                                Op.Output.Offset == Latch->Count.Offset))
        return {};
  }
  auto Inputs = Values(Sub);
  if (Inputs.none())
    return {};
  uint32_t Bound = 0;
  NdOpEmulator Emu(Img);
  Emu.setStrictMode(true);
  for (unsigned X = 0; X < Inputs.bitWidth(); X++) {
    if (!Inputs.test(X))
      continue;
    Emu.reset();
    Emu.setRegister(Sub.Inputs[0].Offset, X);
    bool Skip = false;
    for (va_t PC = First; PC < Header && !Skip;
         PC = PC == Guard ? Setup : PC + 4) {
      auto R = Insns.find(PC);
      if (R == Insns.end() || R->second.IsInstructionGuard ||
          !Charge(R->second.Ops.size(), 64))
        return {};
      for (const auto &Op : R->second.Ops) {
        // The solver certified a W value only, never its incoming high half.
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isReg() &&
              Op.Inputs[I].Offset == Sub.Inputs[0].Offset &&
              Op.Inputs[I].Size > 4)
            return {};
        switch (Op.Opcode) {
        case NdOp::COND_BR: {
          if (PC != Guard || Op.NumInputs != 2 || !Op.Inputs[1].isTemp() ||
              !Op.Inputs[0].isConst() ||
              Op.Inputs[0].Offset != (Split ? Setup : End))
            return {};
          const auto Taken = Emu.getRegister(Op.Inputs[1].Offset);
          if (!Taken)
            return {};
          Skip = Split ? *Taken == 0 : *Taken != 0;
          break;
        }
        case NdOp::COPY:
        case NdOp::NOP:
        case NdOp::INT_AND:
        case NdOp::INT_ADD:
        case NdOp::INT_SUB:
        case NdOp::INT_LEFT:
        case NdOp::INT_EQUAL:
        case NdOp::INT_ZEXT:
        case NdOp::INT_SLESS:
        case NdOp::INT_LESS:
        case NdOp::INT_SBOR:
        case NdOp::BOOL_NOT:
        case NdOp::BOOL_AND:
        case NdOp::BOOL_OR:
        case NdOp::SELECT:
          if (!Emu.step(Op))
            return {};
          break;
        default:
          return {};
        }
      }
    }
    if (Emu.skips().any())
      return {};
    if (Skip)
      continue;
    auto N = Emu.getRegister(Latch->Count.Offset);
    if (!N || *N == 0 || *N > limits::kMaxJumpTableEntries ||
        Emu.getRegister(Counter.Offset) != 0 ||
        Emu.getRegister(Base.Offset) != Info.BaseAddr)
      return {};
    Bound = std::max(Bound, uint32_t(*N));
  }
  if (Bound < limits::kMinJumpTableEntries ||
      (Info.MaxEntries && Info.MaxEntries < Bound) || !Charge(Bound, 16))
    return {};
  const auto Slots = Targets(Bound);
  if (Slots.size() != Bound)
    return {};
  for (auto T : Slots)
    if (T <= Branch || T >= Latch->Step)
      return {};
  return Bound;
}

} // namespace neverd::guard_detail
#endif // NEVERD_IR_LOW_JUMPTABLE_AARCH64COUNTEDTABLE_H
