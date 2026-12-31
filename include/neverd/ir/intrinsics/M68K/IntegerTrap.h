//===- IntegerTrap.h - Conditional 68000 integer exceptions -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One shape for the conditional exception guards across IR levels.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_M68K_INTEGERTRAP_H
#define NEVERD_IR_INTRINSICS_M68K_INTEGERTRAP_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>
#include <optional>

namespace neverd::m68k {

inline constexpr const char *MalformedTrap = "malformed M68K exception guard";

constexpr std::optional<unsigned> exceptionVector(Intrinsic Id) {
  switch (Id) {
#define NEVERD_M68K_INTEGER_TRAP(Name, Value, Vector, Spelling)                \
  case Intrinsic::Name:                                                        \
    return Vector;
#include "neverd/ir/intrinsics/M68K/IntegerTrap.def"
  default:
    return std::nullopt;
  }
}

constexpr bool validTrap(Arch Target, Intrinsic Id, unsigned OutputBytes,
                         unsigned PredicateBytes, bool Plain,
                         std::optional<uint64_t> Constant) {
  return Target == Arch::M68K && exceptionVector(Id) && !OutputBytes &&
         PredicateBytes == 1 && Plain && (!Constant || *Constant <= 1);
}

} // namespace neverd::m68k

#endif // NEVERD_IR_INTRINSICS_M68K_INTEGERTRAP_H
