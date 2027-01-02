//===- ARM7Memory.h - ARM7TDMI data transfers --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bus addresses, widths and rotations of ARM7TDMI loads.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_ARM_ARM7MEMORY_H
#define NEVERD_IR_INTRINSICS_ARM_ARM7MEMORY_H

#include <cstdint>

namespace neverd {

struct ARM7RotatedLoad {
  uint32_t Address;
  unsigned Rotate;
};

/// LDR and LDRH read one aligned word or halfword, then rotate the
/// zero-extended value right according to the original byte address.
constexpr ARM7RotatedLoad arm7RotatedLoad(uint32_t Address, unsigned Bytes) {
  const uint32_t Offset = Address & (Bytes - 1);
  return {Address - Offset, Offset * 8};
}

/// LDRSH on the ARM7TDMI reads a signed byte at an odd address. Both
/// addresses name the first byte of the actual access, including on a device.
constexpr uint8_t arm7SignedHalfwordBytes(uint32_t Address) {
  return Address & 1 ? 1 : 2;
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_ARM_ARM7MEMORY_H
