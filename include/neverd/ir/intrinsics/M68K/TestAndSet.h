//===- TestAndSet.h - M68K locked byte test and set ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The memory form of TAS fetches the original byte while setting bit 7 in
/// a single locked transaction. Its operands are the mask, address and width.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_M68K_TESTANDSET_H
#define NEVERD_IR_INTRINSICS_M68K_TESTANDSET_H

#include "neverd/ir/NdOps.h"

#include <cstdint>

namespace neverd::m68k {

inline constexpr uint8_t kTestAndSetMask = 0x80;
inline constexpr auto kTestAndSetOrder =
    NdMemoryOrdering::SequentiallyConsistent;
inline constexpr const char *MalformedTestAndSet = "malformed M68K TAS access";

// Never silently truncate an incomplete address to a different locked byte.
constexpr bool validTestAndSetAddress(uint64_t Value, bool IsFragment) {
  return !IsFragment && Value <= UINT32_MAX;
}

constexpr bool testAndSetShape(unsigned ResultBytes, unsigned AddressBytes,
                               uint64_t Mask, uint64_t Width,
                               NdMemoryOrdering Order,
                               NdMemoryAddressSpace Space) {
  return ResultBytes == sizeof(uint8_t) && AddressBytes == sizeof(uint32_t) &&
         Mask == kTestAndSetMask && Width == ResultBytes &&
         Order == kTestAndSetOrder && Space == NdMemoryAddressSpace::Default;
}

} // namespace neverd::m68k

#endif // NEVERD_IR_INTRINSICS_M68K_TESTANDSET_H
