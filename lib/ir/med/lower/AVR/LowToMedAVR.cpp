//===- LowToMedAVR.cpp - AVR conventions in MedIR -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the AVR's call ABI states of a function's registers as it starts,
/// and its result where code builds it a byte at a time.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/lift/AVR/AVRRegisters.h"
#include "neverd/loader/BinaryImage.h"

namespace neverd {

namespace {

/// The word of RETI, which returns from an interrupt.
constexpr uint16_t RetiWord = 0x9518;

/// Whether \p Func is an interrupt handler: one of its returns is RETI,
/// which enables interrupts where it returns, or avr-gcc names it
/// __vector_N.
bool interruptHandler(const MedFunc &Func, const BinaryImage *Image) {
  if (Image)
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::RETURN)
          if (const uint8_t *Word = Image->readVA(Op.Addr, 2);
              Word && (Word[0] | Word[1] << 8) == RetiWord)
            return true;
  return llvm::StringRef(Func.Name).starts_with("__vector_");
}

} // namespace

void LowToMedConverter::defineAVREntryZero(MedFunc &Func) {
  if (!isAVR(TargetArch) || Func.Blocks.empty())
    return;
  // An interrupt handler starts with whatever r1 held where it interrupted,
  // and clears it itself; it keeps every register of the code it
  // interrupts, takes nothing and returns nothing.
  if (interruptHandler(Func, Image)) {
    Func.PreservesAllRegisters = true;
    return;
  }
  MedVar Zero;
  Zero.Kind = MedVar::Reg;
  Zero.TheArch = TargetArch;
  Zero.RegOff = avr::reg::r(1);
  Zero.Size = 1;
  const auto Key = std::make_pair(Zero.RegOff, Zero.Size);
  const auto Found = RegVarMap.find(Key);
  Zero.Id = Found != RegVarMap.end() ? Found->second
                                     : (RegVarMap[Key] = allocVarId());
  MedOp Define;
  Define.Opcode = NdOp::COPY;
  Define.Addr = Func.Blocks.front().Ops.empty()
                    ? Func.Entry
                    : Func.Blocks.front().Ops.front().Addr;
  Define.Output = Zero;
  Define.addInput(MedVar::makeConst(0, 1, ConstantAddressProvenance::Scalar));
  auto &Ops = Func.Blocks.front().Ops;
  Ops.insert(Ops.begin(), std::move(Define));
}

void LowToMedConverter::composeAVRResult(MedFunc &Func) {
  if (!isAVR(TargetArch) || Func.PreservesAllRegisters)
    return;
  const auto &TRI = getTargetRegInfo(TargetArch);
  const uint64_t Result = TRI.IntReturnReg;
  // A result the function builds a byte at a time: its high byte written by
  // itself somewhere. A result whose low byte alone is written is that
  // byte, as avr-gcc returns a char in r24.
  bool WritesHigh = false;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      WritesHigh |= Op.Output.Kind == MedVar::Reg &&
                    Op.Output.RegOff == Result + 1 && Op.Output.Size == 1;
  if (!WritesHigh)
    return;
  MedVar Pair;
  Pair.Kind = MedVar::Reg;
  Pair.TheArch = TargetArch;
  Pair.RegOff = Result;
  Pair.Size = 2;
  const auto Key = std::make_pair(Pair.RegOff, Pair.Size);
  const auto Found = RegVarMap.find(Key);
  Pair.Id = Found != RegVarMap.end() ? Found->second
                                     : (RegVarMap[Key] = allocVarId());
  for (MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      if (Block.Ops[I].Opcode != NdOp::RETURN)
        continue;
      // The pair as its bytes leave it, written whole where the function
      // returns.
      MedOp Compose;
      Compose.Opcode = NdOp::COPY;
      Compose.Addr = Block.Ops[I].Addr;
      Compose.OriginSeq = Block.Ops[I].OriginSeq;
      Compose.Output = Pair;
      Compose.addInput(Pair);
      Block.Ops.insert(Block.Ops.begin() + I, std::move(Compose));
      ++I;
    }
}

} // namespace neverd
