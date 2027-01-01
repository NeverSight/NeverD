//===- TestAndSet.h - MedIR M68K TAS operation -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the old byte result, constant fields and address before lowering TAS.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_M68K_TESTANDSET_H
#define NEVERD_IR_MED_M68K_TESTANDSET_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/M68K/Memory.h"
#include "neverd/ir/intrinsics/M68K/TestAndSet.h"
#include "neverd/ir/med/MedIR.h"

namespace neverd::m68k {

inline bool validTestAndSet(const MedOp &Op, Arch Target) {
  if (Target != Arch::M68K || Op.Opcode != NdOp::INTRINSIC ||
      Op.NumInputs != 4 || Op.Inputs.size() < 4 ||
      !Op.IntrinsicOutputs.empty() || !Op.Inputs[0].isConst() ||
      Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.Inputs[0].ConstVal != uint64_t(Intrinsic::M68KTestAndSet) ||
      (Op.Output.Kind != MedVar::Reg && Op.Output.Kind != MedVar::Temp) ||
      (Op.Output.TheArch != Arch::Unknown && Op.Output.TheArch != Target))
    return false;
  const auto &Mask = Op.Inputs[1], &Address = Op.Inputs[2],
             &Width = Op.Inputs[3];
  if (!Mask.isConst() || Mask.Size != 1 ||
      isAddressProvenance(Mask.Provenance) || !Width.isConst() ||
      Width.Size != 2 || isAddressProvenance(Width.Provenance) ||
      isAddressProvenance(Op.Inputs[0].Provenance))
    return false;
  if (Address.isConst()) {
    if (!validConstantAddress(Address.ConstVal,
                              Address.Provenance ==
                                  ConstantAddressProvenance::AddressFragment))
      return false;
  } else if ((Address.Kind != MedVar::Reg && Address.Kind != MedVar::Temp &&
              Address.Kind != MedVar::Param && Address.Kind != MedVar::Stack) ||
             (Address.TheArch != Arch::Unknown && Address.TheArch != Target)) {
    return false;
  }
  return testAndSetShape(Op.Output.Size, Address.Size, Mask.ConstVal,
                         Width.ConstVal, Op.MemoryOrdering,
                         Op.MemoryAddressSpace);
}

} // namespace neverd::m68k

#endif // NEVERD_IR_MED_M68K_TESTANDSET_H
