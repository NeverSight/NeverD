//===- ARM7Memory.h - ARM7TDMI data transfers --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Access width of an ARM7TDMI signed halfword load.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_ARM_ARM7MEMORY_H
#define NEVERD_IR_INTRINSICS_ARM_ARM7MEMORY_H

#include <cstdint>

namespace neverd {

/// LDRSH on the ARM7TDMI reads a signed byte at an odd address. Both
/// addresses name the first byte of the actual access, including on a device.
constexpr uint8_t arm7SignedHalfwordBytes(uint32_t Address) {
  return Address & 1 ? 1 : 2;
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_ARM_ARM7MEMORY_H
