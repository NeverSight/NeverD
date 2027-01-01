//===- PowerPCInstructionRelocations.cpp - PowerPC relocation fields -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The half of an address a PowerPC instruction holds, where the file's
/// relocations say of which address it is.
///
//===----------------------------------------------------------------------===//

#include "../InstructionRelocationsDetail.h"

#include "neverd/loader/BinaryImage.h"

namespace neverd {
namespace instruction_relocations_detail {

void addPowerPCFields(const BinaryImage &Img, const DecodedInsn &DI,
                      InstructionRelocations &Result) {
  const auto Known = Img.InstructionPageAddressFragments.find(DI.Addr);
  if (Known == Img.InstructionPageAddressFragments.end() ||
      !Img.relocatedTargetBelongsToOwner(Known->second.TargetVA,
                                         Known->second.TargetOwnerVA))
    return;
  // What the low half, a signed number, leaves for the high one.
  const uint64_t High = ((Known->second.TargetVA + 0x8000) >> 16) & 0xFFFF;
  Result.Addresses.push_back({DI.Addr, High, Known->second.TargetVA,
                              /*Width=*/2,
                              ConstantAddressProvenance::AddressFragment,
                              Known->second.TargetOwnerVA});
}

} // namespace instruction_relocations_detail
} // namespace neverd
