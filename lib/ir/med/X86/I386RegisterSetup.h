//===- I386RegisterSetup.h - Regparm setup across ISA effects -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_X86_I386REGISTERSETUP_H
#define NEVERD_LIB_IR_MED_X86_I386REGISTERSETUP_H

#include "neverd/ir/intrinsics/X86/X86SegmentRegisters.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/lift/X86/X86Regs.h"

namespace neverd {

/// Register setup alone may cross these effects. The memory or flags
/// operation stays ordered, and still stops any outgoing stack scan.
enum class I386Setup { Barrier, Preserved, String };

inline I386Setup i386SetupEffect(const MedOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || !hasValidMedIntrinsicId(Op) ||
      Op.Inputs[0].ConstVal > UINT16_MAX)
    return I386Setup::Barrier;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
  if ((Id == Intrinsic::X86RepMovsState || Id == Intrinsic::X86RepStosState) &&
      Op.Output.Kind == MedVar::Temp &&
      x86RepShapeIsValid(Id, x86RepMedShape(Op, Arch::X86)))
    return I386Setup::String;
  if (x86LockedMemoryPreservesRegisters(Op, Arch::X86))
    return I386Setup::Preserved;
  // Scalar OUT reads the accumulator and an immediate port or DX. It
  // neither writes a GPR nor consumes a pending register argument.
  if (Id == Intrinsic::Out && Op.NumInputs == 3 && !Op.Output.Size &&
      Op.IntrinsicOutputs.empty() &&
      ((Op.Inputs[1].Size == 1 && Op.Inputs[1].isConst()) ||
       Op.Inputs[1].Size == 2) &&
      (Op.Inputs[2].Size == 1 || Op.Inputs[2].Size == 2 ||
       Op.Inputs[2].Size == 4))
    return I386Setup::Preserved;
  if (Id == Intrinsic::ReadSegment && Op.NumInputs == 2 &&
      Op.Output.Kind == MedVar::Temp && Op.Output.Size == 2 &&
      Op.IntrinsicOutputs.empty() && Op.Inputs[1].isConst() &&
      Op.Inputs[1].Size == 1 && x86SegmentRegisterName(Op.Inputs[1].ConstVal))
    return I386Setup::Preserved;
  if (Op.NumInputs == 1 && Op.IntrinsicOutputs.empty() &&
      (((Id == Intrinsic::Cli || Id == Intrinsic::Sti) && !Op.Output.Size) ||
       (Id == Intrinsic::Pushf && Op.Output.Kind == MedVar::Temp &&
        (Op.Output.Size == 2 || Op.Output.Size == 4))))
    return I386Setup::Preserved;
  return I386Setup::Barrier;
}

inline bool i386KeepsSetup(const MedOp &Op, uint64_t Register) {
  const auto Effect = i386SetupEffect(Op);
  return Effect == I386Setup::Preserved ||
         (Effect == I386Setup::String &&
          (Register == x86reg::RAX || Register == x86reg::RDX));
}

/// A by-value aggregate can be copied into the outgoing area in one
/// instruction. Only the completed forward copy exactly spanning that area
/// establishes every word; neither ECX at entry nor the original source is
/// the value the callee reads.
inline const MedVar *i386CopiedStack(const MedBlock &Block, size_t End,
                                     unsigned Words, bool &Reloaded) {
  // ABI recovery can revisit a call after refining its signature. Consume
  // our own complete reload sequence once, never generate a second set.
  const auto Site = Block.Ops[End].Addr;
  const size_t Call = End;
  if (Words && End >= 2 * Words && Block.Ops[End - 1].Addr == Site &&
      Block.Ops[End - 1].Opcode == NdOp::LOAD) {
    End -= 2 * Words;
    Reloaded = true;
  }
  for (size_t I = End; I; --I) {
    const auto &Op = Block.Ops[I - 1];
    if (Op.Dead)
      continue;
    if (Op.Opcode == NdOp::COPY && Op.Output.Kind == MedVar::Reg &&
        (Op.Output.RegOff == x86reg::RSI || Op.Output.RegOff == x86reg::RDI ||
         Op.Output.RegOff == x86reg::RCX))
      continue;
    if (i386SetupEffect(Op) != I386Setup::String ||
        Op.Inputs[0].ConstVal != uint64_t(Intrinsic::X86RepMovsState) ||
        Op.Inputs[2].Kind != MedVar::Reg ||
        Op.Inputs[2].RegOff != x86reg::RSP || !Op.Inputs[3].isConst() ||
        Op.Inputs[3].ConstVal != Words || !Op.Inputs[4].isConst() ||
        Op.Inputs[4].ConstVal ||
        Op.Inputs[5].ConstVal != x86RepDescriptor(Intrinsic::X86RepMovsState,
                                                  Arch::X86, 4, 4, 0, false))
      return nullptr;
    for (size_t J = End; J < Call; J += 2) {
      const auto &Address = Block.Ops[J], &Load = Block.Ops[J + 1];
      if (Address.Addr != Site || Load.Addr != Site || Address.Dead ||
          Load.Dead || Address.Opcode != NdOp::INT_ADD ||
          Address.NumInputs != 2 || !(Address.Inputs[0] == Op.Inputs[2]) ||
          !Address.Inputs[1].isConst() ||
          Address.Inputs[1].ConstVal != (J - End) * 2 ||
          Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
          !(Load.Inputs[0] == Address.Output) || Load.Output.Size != 4 ||
          Load.MemoryOrdering != NdMemoryOrdering::None ||
          Load.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return nullptr;
    }
    return &Op.Inputs[2];
  }
  return nullptr;
}

} // namespace neverd

#endif
