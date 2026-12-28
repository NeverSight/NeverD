//===- ARMDecoder.cpp - ARM and Thumb decoder support --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ARM/Thumb mode selection and scalar relocation handling for lifting.
///
//===----------------------------------------------------------------------===//

#include "../DecoderDetail.h"

#include "neverd/decode/Decoder.h"
#include "neverd/lift/ARM/ARMLifter.h"
#include "neverd/lift/MIPS/MIPSLifter.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/Support/raw_ostream.h"

namespace neverd {
namespace decoder_detail {

cs_mode armHandleMode(InstructionMode Mode, bool Microcontroller) {
  // An M-profile part has its own system instructions: the encodings of
  // `mrs r0, primask` and `msr basepri, r0` are no instruction of another
  // profile, and a decoder that does not know them loses step at each.
  return static_cast<cs_mode>(
      (Mode == InstructionMode::Thumb ? CS_MODE_THUMB : CS_MODE_ARM) |
      CS_MODE_V8 |
      (Microcontroller && Mode == InstructionMode::Thumb ? CS_MODE_MCLASS : 0));
}

bool isARMInstructionAligned(va_t Addr, InstructionMode Mode) {
  return Addr % (Mode == InstructionMode::Thumb ? 2 : 4) == 0;
}

} // namespace decoder_detail

bool Decoder::initARMImageMode(const BinaryImage &Img) {
  if (Img.Arch != Arch::ARM)
    return false;
  if (Img.Entry != 0)
    if (const auto EntryMode = Img.instructionModeAt(Img.Entry))
      return initWithMIPSRevision(Img.Arch, *EntryMode, 2);
  for (const auto &[Addr, Mode] : Img.ARMCodeModeEntries)
    if (Img.instructionModeAt(Addr) == Mode)
      return initWithMIPSRevision(Img.Arch, Mode, 2);
  for (const ARMCodeRegion &Region : Img.ARMCodeRegions)
    if (const auto Mode = Img.instructionModeAt(Region.Start))
      return initWithMIPSRevision(Img.Arch, *Mode, 2);
  syncError() << "mixed ARM/Thumb image has no authenticated code mode\n";
  return false;
}

void Decoder::liftARMToLow(
    const DecodedInsn &Insn, std::vector<LowOp> &Ops,
    llvm::ArrayRef<RelocatedAddressOperand> Relocs,
    llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs) {
  bool MovesNumbers = false;
  std::optional<NdVar> HighHalf;
  if (Insn.Raw) {
    for (const RelocatedScalarOperand &Scalar : ScalarRelocs)
      MovesNumbers |=
          Scalar.Semantics == RelocatedScalarOperand::Kind::ARMMovesNumbers &&
          Scalar.FieldVA == Insn.Raw->address && Scalar.Width == Insn.Raw->size;
    for (const RelocatedAddressOperand &Half : Relocs)
      if (Half.Provenance == ConstantAddressProvenance::AddressFragment &&
          Half.FieldVA == Insn.Raw->address && Half.Width == 2) {
        HighHalf = NdVar::addressFragment(Half.EncodedValue << 16, 4);
        HighHalf->AddressOwnerVA = Half.TargetOwnerVA;
      }
  }
  ARM->lift(Insn.Raw, Ops, MovesNumbers, HighHalf);
}

LowInstructionTargetMode
Decoder::controlTargetMode(const DecodedInsn &Insn,
                           InstructionMode SourceMode) const {
  if (Insn.Raw && MIPS)
    return MIPS->controlTargetMode(*Insn.Raw);
  if (!Insn.Raw || !ARM)
    return LowInstructionTargetMode::Preserve;
  return ARMLifter::controlTargetMode(Insn.Raw, SourceMode);
}

} // namespace neverd
