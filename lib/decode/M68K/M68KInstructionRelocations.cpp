//===- M68KInstructionRelocations.cpp - Absolute PEA operands -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A compiler can use PEA to push a number in fewer bytes than MOVE.L.
//===----------------------------------------------------------------------===//

#include "../InstructionRelocationsDetail.h"

#include "neverd/lift/M68K/M68KLifter.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/RelocationProvenance.h"

namespace neverd::instruction_relocations_detail {

void addM68KFields(const BinaryImage &Img, const DecodedInsn &DI,
                   InstructionRelocations &Result) {
  if (!DI.Raw || DI.Raw->id != M68K_INS_PEA || DI.Raw->address != DI.Addr ||
      DI.Raw->size != DI.Size || DI.Addr > InvalidVA - DI.Size ||
      Img.abiFormat() != BinaryFormat::ELF)
    return;
  const auto Value = m68k::absolutePush(*DI.Raw);
  if (!Value || Img.getSegmentFor(*Value))
    return;
  // Keep even an unmapped address when the loader binds the field. For
  // objects require complete knowledge of the relocation writes as well.
  if ((Img.IsRelocatable && !Img.isUnrelocatedObjectField(DI.Addr, DI.Size)) ||
      Img.hasUnappliedCodeRelocation(DI.Addr, DI.Size) ||
      hasRelocationProvenanceIn(Img, DI.Addr, DI.Addr + DI.Size))
    return;
  constexpr unsigned OpcodeBytes = sizeof(uint16_t);
  const auto Width = static_cast<uint8_t>(DI.Size - OpcodeBytes);
  Result.Scalars.push_back(
      {DI.Addr + OpcodeBytes,
       Width == sizeof(uint16_t) ? uint16_t(*Value) : *Value, Width,
       RelocatedScalarOperand::Kind::M68KAbsolutePush});
}

} // namespace neverd::instruction_relocations_detail
