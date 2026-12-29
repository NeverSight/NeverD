//===- MedMIPSSourceAccumulators.cpp - Defined HI/LO source inputs --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reuse SSA and call-clobber identities for all MIPS instruction encodings.
/// A copied unknown accumulator is not evidence that a function returns void.
//===----------------------------------------------------------------------===//

#include "../../abi/MedABIPassDetail.h"

#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MIPS/MIPSSourceAccumulators.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <initializer_list>
#include <utility>
#include <vector>

namespace neverd {

void requireMIPSSourceAccumulators(const MedFunc &Function) {
  const auto IsAccumulator = [](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && (mipsreg::isAccumulator(Value.RegOff) ||
                                         Value.RegOff == mipsreg::AC0Pending);
  };
  llvm::SmallVector<MedVar, 8> Pending;
  for (const auto &Block : Function.Blocks) {
    for (const auto &Op : Block.Ops) {
      // SSA's live-in definition is not itself an observation. A real use
      // below still reaches this entry copy and is rejected by the proof.
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          IsAccumulator(Op.Output) && Op.Output == Op.Inputs[0])
        continue;
      // This operation transports unknown bits; it does not observe them.
      if (mipsScalarMedShapeIsValid(Op, Op.Output.TheArch) &&
          static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
              Intrinsic::MIPSAccumulatorAfterWrite)
        continue;
      for (unsigned I = 0; I != Op.NumInputs; ++I)
        if (IsAccumulator(Op.Inputs[I]))
          Pending.push_back(Op.Inputs[I]);
    }
  }
  if (Pending.empty())
    return;
  llvm::DenseSet<std::pair<int, int>> Clobbers;
  for (const auto &Clobber : Function.CallClobbers)
    if (IsAccumulator(Clobber.Value))
      Clobbers.insert({Clobber.Value.Id, Clobber.Value.SSAVer});
  MedDefSiteIndex Definitions(Function);
  llvm::DenseSet<std::pair<int, int>> Seen;
  while (!Pending.empty()) {
    const MedVar Value = Pending.pop_back_val();
    if (!Seen.insert({Value.Id, Value.SSAVer}).second)
      continue;
    if (Function.SkippedSSA)
      throw LowToMedConversionError("MIPS HI/LO source proof requires SSA");
    const auto Definition = Definitions.find(Value);
    // Version zero can also be the first real definition. Only the entry
    // self-copy (or a missing definition) denotes incoming machine state.
    const auto *Op = Definition.Op;
    const bool EntryCopy = Op && Op->Opcode == NdOp::COPY &&
                           Op->NumInputs == 1 && IsAccumulator(Op->Inputs[0]) &&
                           Op->Inputs[0].Id == Value.Id &&
                           Op->Inputs[0].SSAVer == Value.SSAVer;
    if (Definition.Ambiguous || (!Op && !Definition.Phi) || EntryCopy ||
        Clobbers.contains({Value.Id, Value.SSAVer}))
      throw LowToMedConversionError("MIPS incoming or call-clobbered HI/LO "
                                    "source state is not qualified");
    if (Definition.Phi)
      for (const auto &[Predecessor, Input] : Definition.Phi->Args) {
        (void)Predecessor;
        if (Input.Kind == MedVar::Unspecified)
          throw LowToMedConversionError(
              "MIPS HI/LO source has an undefined incoming edge");
        if (IsAccumulator(Input))
          Pending.push_back(Input);
      }
  }
}

namespace {

bool plainTemporary(const MedOp &Op) {
  return !Op.Dead && !Op.DoesNotReturn && Op.Output.Kind == MedVar::Temp &&
         Op.NumInputs <= Op.Inputs.size() &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
         Op.IntrinsicOutputs.empty() && !Op.SourceCallHint;
}

bool wordSlice(const MedOp &Op) {
  return Op.Opcode == NdOp::SUBBYTES && plainTemporary(Op) &&
         medScalarByteProjectionIsValid(Op) && Op.Output.Size == 4 &&
         Op.Inputs[0].Size == 8;
}

// On n32 and n64 the trap tests the entire register. Its zero test covers
// the low word only after the word-input check for this very version.
const MedVar *checkedWordInput(const MedVar &Divisor,
                               llvm::ArrayRef<MedOp> &Before, Arch Target) {
  if (!isMIPS64(Target))
    return &Divisor;
  const MedVar *Wide = nullptr;
  while (!Before.empty() && wordSlice(Before.back())) {
    const auto &Slice = Before.back();
    if (Slice.Output == Divisor && Slice.Inputs[1].ConstVal == 0)
      Wide = &Slice.Inputs[0];
    Before = Before.drop_back();
  }
  bool Checked = false;
  while (Wide && !Before.empty()) {
    const auto &Check = Before.back();
    if (Check.Dead || !mipsScalarMedShapeIsValid(Check, Target) ||
        Check.Inputs[0].ConstVal != uint64_t(Intrinsic::MIPSRequireWord))
      break;
    Checked |= Check.Inputs[1] == *Wide;
    Before = Before.drop_back();
  }
  return Checked ? Wide : nullptr;
}

// Only the lifter's pure extractions and their extensions belong to the
// division. Never move a trap past a memory access or call.
size_t endOfHalves(llvm::ArrayRef<MedOp> Ops, size_t I) {
  const auto &Div = Ops[I];
  size_t End = I + 1;
  const MedVar *Low = nullptr, *High = nullptr;
  while (End < Ops.size()) {
    const auto &Op = Ops[End];
    if (wordSlice(Op) && Op.Inputs[0] == Div.Output) {
      const auto Offset = Op.Inputs[1].ConstVal;
      if (Offset == 0 && !Low)
        Low = &Op.Output;
      else if (Offset == 4 && !High)
        High = &Op.Output;
      else
        return 0;
    } else if (Op.Opcode != NdOp::INT_SEXT || !plainTemporary(Op) ||
               Op.NumInputs != 1 || Op.Inputs[0].Size != 4 ||
               Op.Output.Size != 8 ||
               ((!Low || Op.Inputs[0] != *Low) &&
                (!High || Op.Inputs[0] != *High))) {
      break;
    }
    ++End;
  }
  return End;
}

bool trapsOnZero(const MedOp &Equal, const MedOp &Trap, const MedVar &Input,
                 Arch Target) {
  if (Equal.Opcode != NdOp::INT_EQUAL || !plainTemporary(Equal) ||
      Equal.Output.Size != 1 || Equal.NumInputs != 2 || Trap.Dead ||
      Trap.DoesNotReturn || Trap.SourceCallHint ||
      !mipsScalarMedShapeIsValid(Trap, Target) ||
      Trap.Inputs[0].ConstVal != uint64_t(Intrinsic::MIPSTrapIf) ||
      Trap.Inputs[1] != Equal.Output)
    return false;
  const unsigned Zero = Equal.Inputs[1].isConst() ? 1 : 0;
  const auto &Tested = Equal.Inputs[1 - Zero];
  return Equal.Inputs[Zero].isConst() && !Equal.Inputs[Zero].ConstVal &&
         Equal.Inputs[Zero].Size == Tested.Size && Tested.Size == Input.Size &&
         Tested == Input;
}

// Like State::divide, use MIN / +1 for the one overflowing signed pair.
// Both the wrapped quotient and the zero remainder agree, even on o32.
MedVar safeSignedDivisor(std::vector<MedOp> &Ops, const MedOp &Div,
                         llvm::function_ref<int()> NewTempId) {
  const auto Emit = [&](NdOp Opcode, uint16_t Size,
                        std::initializer_list<MedVar> Inputs) {
    MedOp &Op = Ops.emplace_back();
    Op.Opcode = Opcode;
    Op.Addr = Div.Addr;
    Op.Output.TheArch = Div.Output.TheArch;
    Op.Output.Id = NewTempId();
    Op.Output.SSAVer = 1;
    Op.Output.Size = Size;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    return Op.Output;
  };
  const auto Word = [](uint32_t Value) {
    return MedVar::makeConst(Value, 4, ConstantAddressProvenance::Scalar);
  };
  const auto Min = Emit(NdOp::INT_EQUAL, 1, {Div.Inputs[1], Word(0x80000000)});
  const auto MinusOne =
      Emit(NdOp::INT_EQUAL, 1, {Div.Inputs[2], Word(UINT32_MAX)});
  const auto Overflow = Emit(NdOp::BOOL_AND, 1, {Min, MinusOne});
  return Emit(NdOp::SELECT, 4, {Overflow, Word(1), Div.Inputs[2]});
}

} // namespace

bool recoverGuardedMIPSWordDivisions(MedFunc &Function, Arch Target,
                                     llvm::function_ref<int()> NewTempId) {
  if (Function.SkippedSSA || !isMIPS(Target))
    return false;
  bool Changed = false;
  for (auto &Block : Function.Blocks) {
    auto &Ops = Block.Ops;
    std::vector<MedOp> Result;
    size_t Start = 0;
    for (size_t I = 0; I < Ops.size(); ++I) {
      const auto &Div = Ops[I];
      if (!mipsScalarMedShapeIsValid(Div, Target) || !plainTemporary(Div))
        continue;
      const auto Id = static_cast<Intrinsic>(Div.Inputs[0].ConstVal);
      if (!mips::isWordDivision(Id))
        continue;
      const size_t End = endOfHalves(Ops, I);
      if (End == I + 1)
        continue;
      auto Before = llvm::ArrayRef(Ops).slice(Start, I - Start);
      const MedVar *Input = checkedWordInput(Div.Inputs[2], Before, Target);
      if (!Input)
        continue;
      // GCC commonly checks just before DIV. Clang checks just after it.
      // Keep an earlier check in place, including before any word guards.
      const bool Prechecked =
          Before.size() >= 2 &&
          trapsOnZero(Before[Before.size() - 2], Before.back(), *Input, Target);
      if (!Prechecked && (Ops.size() - End < 2 ||
                          !trapsOnZero(Ops[End], Ops[End + 1], *Input, Target)))
        continue;
      const bool Signed = Id == Intrinsic::MIPSDivWord;
      const auto Dividend = Div.Inputs[1];
      auto Divisor = Div.Inputs[2];
      if (Result.empty())
        Result.reserve(Ops.size() + (Signed ? 4 : 0));
      for (; Start < I; ++Start)
        Result.push_back(std::move(Ops[Start]));
      if (!Prechecked) {
        Result.push_back(std::move(Ops[End]));
        Result.push_back(std::move(Ops[End + 1]));
      }
      if (Signed)
        Divisor = safeSignedDivisor(Result, Div, NewTempId);
      // Keep any independent use of the packed value. DCE handles the
      // usual case where only the quotient or remainder is live.
      Result.push_back(std::move(Ops[I]));
      for (size_t J = I + 1; J < End; ++J) {
        auto &Op = Ops[J];
        if (Op.Opcode == NdOp::SUBBYTES) {
          Op.Opcode = Op.Inputs[1].ConstVal
                          ? (Signed ? NdOp::INT_SREM : NdOp::INT_REM)
                          : (Signed ? NdOp::INT_SDIV : NdOp::INT_DIV);
          Op.Inputs[0] = Dividend;
          Op.Inputs[1] = Divisor;
        }
        Result.push_back(std::move(Op));
      }
      Start = Prechecked ? End : End + 2;
      I = Start - 1;
    }
    if (Start) {
      for (; Start < Ops.size(); ++Start)
        Result.push_back(std::move(Ops[Start]));
      Ops = std::move(Result);
      Changed = true;
    }
  }
  return Changed;
}

} // namespace neverd
