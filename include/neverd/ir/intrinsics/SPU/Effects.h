//===- Effects.h - Cell SPU instruction effects ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Channels transfer a whole register in one operation. The device can
/// implement a narrower channel using only its preferred word.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_SPU_EFFECTS_H
#define NEVERD_IR_INTRINSICS_SPU_EFFECTS_H

#include "neverd/Common.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>
#include <optional>

namespace neverd::spu {

struct Effect {
  Intrinsic Id;
  unsigned ResultBytes;
  bool Channel;
  unsigned DataBytes;

  // Low and Med variables use different fields for constant bits.
  template <typename Operation, typename ReadConstant>
  bool matches(Arch A, const Operation &Op, ReadConstant Bits) const {
    if (A != Arch::SPU || Op.Opcode != NdOp::INTRINSIC ||
        Op.NumInputs != 1u + Channel + (DataBytes != 0) ||
        Op.Output.Size != ResultBytes ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(Intrinsic) ||
        Bits(Op.Inputs[0]) != static_cast<uint64_t>(Id))
      return false;
    if (Channel &&
        (!Op.Inputs[1].isConst() || Op.Inputs[1].Size != sizeof(uint32_t) ||
         Bits(Op.Inputs[1]) > 0x7f))
      return false;
    return !DataBytes || Op.Inputs[1 + Channel].Size == DataBytes;
  }
};

constexpr std::optional<Effect> effect(Intrinsic Id) {
  switch (Id) {
#define NEVERD_SPU_EFFECT(Name, Value, Text, Result, Channel, Data)            \
  case Intrinsic::Name:                                                        \
    return Effect{Id, Result, Channel, Data};
#include "neverd/ir/intrinsics/SPU/Effects.def"
  default:
    return std::nullopt;
  }
}

} // namespace neverd::spu

#endif // NEVERD_IR_INTRINSICS_SPU_EFFECTS_H
