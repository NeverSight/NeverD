//===- AArch64Atomic.h - Atomic intrinsic operands -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64ATOMIC_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64ATOMIC_H

#include "neverd/ir/NdOps.h"

#include <cstdint>
#include <optional>

namespace neverd {

/// The scalar LSE intrinsic carries the C builtin order as a literal in
/// addition to its IR ordering. None is not a relaxed atomic operation.
constexpr std::optional<uint8_t> aarch64AtomicOrder(NdMemoryOrdering Order) {
  switch (Order) {
  case NdMemoryOrdering::Relaxed:
    return 0;
  case NdMemoryOrdering::Acquire:
    return 2;
  case NdMemoryOrdering::Release:
    return 3;
  case NdMemoryOrdering::AcquireRelease:
    return 4;
  case NdMemoryOrdering::SequentiallyConsistent:
    return 5;
  case NdMemoryOrdering::None:
    return std::nullopt;
  }
  return std::nullopt;
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64ATOMIC_H
