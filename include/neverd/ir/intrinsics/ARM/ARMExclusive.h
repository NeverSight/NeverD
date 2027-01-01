//===- ARMExclusive.h - ARM32 single-register exclusive access -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The memory operand of a single-register ARM exclusive access. The store
/// returns a full word of status even when it attempts to write a byte.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_ARM_ARMEXCLUSIVE_H
#define NEVERD_IR_INTRINSICS_ARM_ARMEXCLUSIVE_H

#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct ARMExclusiveAccess {
  uint8_t Bytes;
  bool Store;
  NdMemoryOrdering Ordering;

  constexpr uint8_t resultBytes() const { return Store ? 4 : Bytes; }
};

constexpr std::optional<ARMExclusiveAccess> armExclusiveAccess(Intrinsic Id) {
  switch (Id) {
#define NEVERD_ARM_EXCLUSIVE(Opcode, Name, Width, IsStore, Order)              \
  case Intrinsic::Name:                                                        \
    return ARMExclusiveAccess{Width, IsStore, NdMemoryOrdering::Order};
#include "neverd/ir/intrinsics/ARM/ARMExclusive.def"
  default:
    return std::nullopt;
  }
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_ARM_ARMEXCLUSIVE_H
