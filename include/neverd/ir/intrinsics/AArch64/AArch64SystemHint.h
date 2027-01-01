//===- AArch64SystemHint.h - Hints and trace barriers ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64SYSTEMHINT_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64SYSTEMHINT_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>

namespace neverd {

/// Match the complete system field and register inputs of a hint or trace
/// operation with no register outputs. The matched spelling uses $0 for Xt.
constexpr const char *aarch64SystemHint(Intrinsic Id, uint64_t Field,
                                        bool HasRegister) {
  switch (Id) {
  case Intrinsic::A64_Psb:
    return !HasRegister && Field == 0x1911 ? "psb csync" : nullptr;
  case Intrinsic::A64_Tsb:
    return !HasRegister && Field == 0x1912 ? "tsb csync" : nullptr;
  case Intrinsic::A64_Sb:
    return !HasRegister && Field == 0x1987 ? "sb" : nullptr;
  case Intrinsic::A64_Brb:
    if (HasRegister)
      return nullptr;
    if (Field == 0x4B94)
      return "brb iall";
    return Field == 0x4B95 ? "brb inj" : nullptr;
  case Intrinsic::A64_Wfet:
    return HasRegister && Field == 0x1880 ? "wfet $0" : nullptr;
  case Intrinsic::A64_Wfit:
    return HasRegister && Field == 0x1881 ? "wfit $0" : nullptr;
  case Intrinsic::A64_Trcit:
    return HasRegister && Field == 0x5B97 ? "trcit $0" : nullptr;
  default:
    return nullptr;
  }
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64SYSTEMHINT_H
