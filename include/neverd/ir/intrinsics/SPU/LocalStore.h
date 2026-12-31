//===- LocalStore.h - Cell SPU memory effects -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Project local-store transfers that do not name proven frame slots.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_SPU_LOCALSTORE_H
#define NEVERD_IR_INTRINSICS_SPU_LOCALSTORE_H

#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/low/LowIR.h"

#include <cstdint>

namespace neverd::spu {

// SPU ISA v1.2 section 3. In the Cell profile the complete offset is
// 18 bits, including zero and storage beyond the ELF segments. The
// lifter has already aligned it and applied the local-store mask.
// Consume an immediate fragment only in this address operand.
template <typename Operation, typename ReadConstant, typename MakeScalar>
bool projectLocalAccess(Operation &Op, ReadConstant Bits, MakeScalar Scalar) {
  const bool Store = Op.Opcode == NdOp::STORE;
  if ((!Store && Op.Opcode != NdOp::LOAD) || Op.NumInputs != (Store ? 2 : 1))
    return false;

  const Intrinsic Id =
      Store ? Intrinsic::SPUStoreQuadword : Intrinsic::SPULoadQuadword;
  auto Offset = Op.Inputs[0];
  if (Offset.isConst()) {
    if (isExactAddressProvenance(Offset.Provenance) ||
        Offset.AddressOwnerVA != InvalidVA)
      return false;
    Offset = Scalar(Bits(Offset), Offset.Size);
  }
  if (Store)
    Op.addInput(Op.Inputs[1]);
  else
    Op.addInput(Offset);
  Op.Opcode = NdOp::INTRINSIC;
  Op.Inputs[0] = Scalar(static_cast<uint64_t>(Id), sizeof(Intrinsic));
  Op.Inputs[1] = Offset;
  return effect(Id)->matches(Arch::SPU, Op, Bits);
}

inline bool projectLocalAccess(LowOp &Op) {
  return projectLocalAccess(
      Op, [](const NdVar &V) { return V.Offset; }, NdVar::scalar);
}

} // namespace neverd::spu

#endif // NEVERD_IR_INTRINSICS_SPU_LOCALSTORE_H
