//===- SPUFrame.h - Cell SPU frame access rules --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Conditions for treating a straight-line SPU leaf as independent of
/// its caller's local-store frame in source projections.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_SPU_SPUFRAME_H
#define NEVERD_LIFT_SPU_SPUFRAME_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/SPU/SPURegisters.h"

#include <utility>

namespace neverd::spu {

constexpr bool localFrameOperation(NdOp Code) {
  switch (Code) {
  case NdOp::NOP:
  case NdOp::COPY:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::CONCAT:
  case NdOp::SUBBYTES:
    return true;
  default:
    return false;
  }
}

inline bool usesStackRegister(const NdVar &V) {
  return V.isReg() && V.Offset >= word(kStackRegister) &&
         V.Offset < word(kStackRegister + 1);
}

inline bool usesLinkRegister(const NdVar &V) {
  return V.isReg() && V.Offset >= word(kLinkRegister) &&
         V.Offset < word(kLinkRegister + 1);
}

// A normal return reads the link only to select the next instruction.
// An arithmetic use of that same word can expose the call site's PC.
inline bool returnsThroughLink(const LowOp &Op, const LowOp *Return) {
  return Return && Return->Opcode == NdOp::RETURN && Return->Addr == Op.Addr &&
         Return->NumInputs == 1 && Op.Output.isTemp() &&
         Return->Inputs[0] == Op.Output && Op.Opcode == NdOp::INT_AND &&
         Op.NumInputs == 2 && Op.Inputs[0].isReg() &&
         Op.Inputs[0].Offset == word(kLinkRegister) && Op.Inputs[1].isConst() &&
         Op.Inputs[1].Offset == kInstructionMask;
}

inline bool independentOfCallerFrame(const LowOp &Op,
                                     const LowOp *Return = nullptr) {
  if ((Op.Opcode != NdOp::RETURN && !localFrameOperation(Op.Opcode)) ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      usesStackRegister(Op.Output) || usesLinkRegister(Op.Output))
    return false;
  for (unsigned I = 0; I < Op.NumInputs; ++I)
    if (usesStackRegister(Op.Inputs[I]) ||
        (usesLinkRegister(Op.Inputs[I]) && !returnsThroughLink(Op, Return)))
      return false;
  return true;
}

// Make the physical call context visible to both source projections.
// The device saves the caller's incoming link and stack on entry. The
// callee sees a cleared link register with the next PC in word zero and
// the current four words of r1, including any stack adjustments.
template <class Sequence, class Bind, class Temp, class Scalar>
void enterFrame(Sequence &Ops, va_t Address, Bind Register, Temp MakeTemp,
                Scalar Constant) {
  const auto Pair = [&](auto High, auto Low) {
    auto &Op = Ops.emplace_back();
    Op.Opcode = NdOp::CONCAT;
    Op.Addr = Address;
    Op.Output = MakeTemp(High.Size + Low.Size);
    Op.addInput(High);
    Op.addInput(Low);
    return Op.Output;
  };
  const auto Half = [&](unsigned I) {
    const auto High = Register(NdVar::reg(word(kStackRegister, I), kWordBytes));
    const auto Low =
        Register(NdVar::reg(word(kStackRegister, I + 1), kWordBytes));
    return Pair(High, Low);
  };
  const auto High = Half(0);
  const auto Low = Half(kWordsPerRegister / 2);
  const auto Stack = Pair(High, Low);
  auto &Enter = Ops.emplace_back();
  Enter.Opcode = NdOp::INTRINSIC;
  Enter.Addr = Address;
  Enter.addInput(Constant(static_cast<uint64_t>(Intrinsic::SPUEnterFrame),
                          sizeof(Intrinsic)));
  Enter.addInput(Constant(nextPC(Address), kWordBytes));
  Enter.addInput(Stack);
}

// A staged value overrides one word of the new device frame. Words
// without a definition at this call are supplied by that frame.
template <class Sequence, class Word, class Scalar>
void stageCallWord(Sequence &Ops, va_t Address, unsigned Index, Word Value,
                   Scalar Constant) {
  auto &Stage = Ops.emplace_back();
  Stage.Opcode = NdOp::INTRINSIC;
  Stage.Addr = Address;
  Stage.addInput(Constant(static_cast<uint64_t>(Intrinsic::SPUCallWord),
                          sizeof(Intrinsic)));
  Stage.addInput(Constant(kFirstArgumentWord + Index, kWordBytes));
  Stage.addInput(Value);
}

// A local-store PC has no native function pointer representation.
// Keep the ordinary scalar r3 result and the original call identity.
template <class Operation, class ReadConstant, class Scalar>
bool projectCallback(Operation &Op, ReadConstant Bits, Scalar Constant) {
  if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1)
    return false;
  auto Callback = Op;
  Callback.Opcode = NdOp::INTRINSIC;
  Callback.addInput(Op.Inputs[0]);
  Callback.Inputs[0] = Constant(
      static_cast<uint64_t>(Intrinsic::SPUCallIndirect), sizeof(Intrinsic));
  if (!effect(Intrinsic::SPUCallIndirect)->matches(Arch::SPU, Callback, Bits))
    return false;
  Op = std::move(Callback);
  return true;
}

template <class Sequence, class Scalar>
void leaveFrame(Sequence &Ops, va_t Address, Scalar Constant) {
  auto &Leave = Ops.emplace_back();
  Leave.Opcode = NdOp::INTRINSIC;
  Leave.Addr = Address;
  Leave.addInput(Constant(static_cast<uint64_t>(Intrinsic::SPULeaveFrame),
                          sizeof(Intrinsic)));
}

} // namespace neverd::spu

#endif // NEVERD_LIFT_SPU_SPUFRAME_H
