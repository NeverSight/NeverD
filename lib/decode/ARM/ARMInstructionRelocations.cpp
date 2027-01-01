//===- ARMInstructionRelocations.cpp - ARM relocation fields -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The half of an address a MOVT adds, where the file's relocations say of
/// which address it is, and the instructions that only move numbers.
///
//===----------------------------------------------------------------------===//

#include "../InstructionRelocationsDetail.h"

#include "neverd/loader/ARM/LiteralPool.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CodePointerSources.h"

namespace neverd {
namespace instruction_relocations_detail {
namespace {

/// Whether \p Insn moves an immediate, or half of one, into a register.
bool movesImmediate(const cs_insn &Insn) {
  switch (Insn.id) {
  case ARM_INS_MOV:
  case ARM_INS_MOVS:
  case ARM_INS_MOVW:
  case ARM_INS_MOVT:
  case ARM_INS_MVN:
    return true;
  default:
    return false;
  }
}

} // namespace

void addARMFields(const BinaryImage &Img, const DecodedInsn &DI,
                  InstructionRelocations &Result) {
  if (!DI.Raw || (DI.Size != 2 && DI.Size != 4))
    return;
  const auto &Halves = Img.InstructionPageAddressFragments;
  if (const auto Known = Halves.find(DI.Addr);
      Known != Halves.end() && DI.Raw->id == ARM_INS_MOVT &&
      Img.relocatedTargetBelongsToOwner(Known->second.TargetVA,
                                        Known->second.TargetOwnerVA)) {
    Result.Addresses.push_back(
        {DI.Addr, (Known->second.TargetVA >> 16) & 0xFFFF,
         Known->second.TargetVA,
         /*Width=*/2, ConstantAddressProvenance::AddressFragment,
         Known->second.TargetOwnerVA});
    return;
  }
  // An unlinked object's instruction that no relocation writes keeps the
  // numbers its encoding holds: an address it moved into a register would
  // need one (R_ARM_MOVW_ABS_NC and R_ARM_MOVT_ABS for MOVW and MOVT). Where
  // the relocations say which MOVT makes an address, what MOVW moves is a
  // number too, the low half of one or any other. A linked image that says
  // where it holds addresses says as much of all it moves elsewhere: the
  // halves position-independent code adds to the PC are a distance.
  if (!Img.isUnrelocatedObjectField(DI.Addr, DI.Size) &&
      (Halves.empty() || DI.Raw->id != ARM_INS_MOVW) &&
      (Img.IsRelocatable || !movesImmediate(*DI.Raw) ||
       !relocatesItsAddresses(Img) ||
       mayBeRelocatedARM(Img, DI.Addr, static_cast<uint16_t>(DI.Size))))
    return;
  uint32_t Word = 0;
  for (unsigned Byte = 0; Byte != DI.Size; ++Byte)
    Word |= uint32_t(DI.Raw->bytes[Byte]) << (Byte * 8);
  Result.Scalars.push_back({DI.Addr, Word, static_cast<uint8_t>(DI.Size),
                            RelocatedScalarOperand::Kind::ARMMovesNumbers});
}

} // namespace instruction_relocations_detail
} // namespace neverd
