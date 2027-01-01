//===- Memory.h - M68K memory operands -----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Conditional field bytes have a 32-bit address and a one-byte predicate.
/// An inactive load returns zero. An inactive store has no memory effect.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_M68K_MEMORY_H
#define NEVERD_IR_INTRINSICS_M68K_MEMORY_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>
#include <optional>

namespace neverd::m68k {

constexpr bool validConstantAddress(uint64_t Value, bool IsFragment) {
  return !IsFragment && Value <= UINT32_MAX;
}

inline constexpr const char *MalformedFieldByte =
    "malformed M68K conditional bit-field byte";

constexpr bool isFieldByte(Intrinsic Id) {
  return Id == Intrinsic::M68KLoadFieldByte ||
         Id == Intrinsic::M68KStoreFieldByte;
}

struct FieldByteShape {
  unsigned Operands;
  unsigned Result;
  unsigned Address;
  unsigned Predicate;
  unsigned Data;
  NdMemoryOrdering Ordering;
  NdMemoryAddressSpace Space;
  std::optional<uint64_t> Active;

  constexpr bool valid(Arch Target, Intrinsic Id) const {
    if (Target != Arch::M68K || Address != sizeof(uint32_t) || Predicate != 1 ||
        (Active && *Active > 1) || Ordering != NdMemoryOrdering::None ||
        Space != NdMemoryAddressSpace::Default)
      return false;
    if (Id == Intrinsic::M68KLoadFieldByte)
      return Operands == 2 && Result == 1 && !Data;
    return Id == Intrinsic::M68KStoreFieldByte && Operands == 3 && !Result &&
           Data == 1;
  }
};

} // namespace neverd::m68k

#endif // NEVERD_IR_INTRINSICS_M68K_MEMORY_H
