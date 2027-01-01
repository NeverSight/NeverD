//===- GameBoyAdvanceBIOS.h - ARM7 BIOS service operands -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The GBA BIOS service number and signed division calling conventions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_ARM_GAMEBOYADVANCEBIOS_H
#define NEVERD_IR_INTRINSICS_ARM_GAMEBOYADVANCEBIOS_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>

namespace neverd::gba {

// GBATEK, BIOS Functions and BIOS Arithmetic Functions. The BIOS reads
// the byte just before the exception return address in either state.
inline constexpr unsigned kARMServiceShift = 16;
inline constexpr uint8_t kDiv = 0x06;
inline constexpr uint8_t kDivArm = 0x07;

inline constexpr uint8_t serviceNumber(uint32_t Immediate, bool Thumb) {
  return static_cast<uint8_t>(Thumb ? Immediate
                                    : Immediate >> kARMServiceShift);
}

inline constexpr bool isDivision(Intrinsic Id) {
  return Id == Intrinsic::ArmGBADiv || Id == Intrinsic::ArmGBADivArm;
}

/// Both operations take the registers in machine order. DivArm exchanges
/// the roles of r0 and r1, while the results use the same registers.
inline constexpr unsigned numerator(Intrinsic Id) {
  return Id == Intrinsic::ArmGBADivArm ? 1 : 0;
}

inline constexpr unsigned denominator(Intrinsic Id) {
  return 1 - numerator(Id);
}

} // namespace neverd::gba

#endif // NEVERD_IR_INTRINSICS_ARM_GAMEBOYADVANCEBIOS_H
