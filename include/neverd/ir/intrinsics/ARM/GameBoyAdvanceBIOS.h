//===- GameBoyAdvanceBIOS.h - ARM7 BIOS service operands -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// GBA BIOS service numbers and integer arithmetic conventions.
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
inline constexpr uint8_t kSoftReset = 0x00;
inline constexpr uint8_t kDiv = 0x06;
inline constexpr uint8_t kDivArm = 0x07;
inline constexpr uint8_t kSqrt = 0x08;
inline constexpr uint8_t kHardReset = 0x26;

/// A reset transfers control to a new program or restarts the machine.
/// Both leave the current activation, even if execution re-enters the ROM.
inline constexpr Intrinsic resetService(uint8_t Service) {
  return Service == kSoftReset   ? Intrinsic::ArmGBASoftReset
         : Service == kHardReset ? Intrinsic::ArmGBAHardReset
                                 : Intrinsic::None;
}

inline constexpr const char *resetName(Intrinsic Id) {
  return Id == Intrinsic::ArmGBASoftReset   ? "__gba_swi_soft_reset"
         : Id == Intrinsic::ArmGBAHardReset ? "__gba_swi_hard_reset"
                                            : nullptr;
}

/// The square root of a 32-bit unsigned word has at most 16 bits.
inline constexpr uint32_t kFirstRootBit = uint32_t{1} << 15;
inline constexpr char kUnspecifiedResult[] =
    "read of an unspecified GBA BIOS register result";

inline constexpr uint8_t serviceNumber(uint32_t Immediate, bool Thumb) {
  return static_cast<uint8_t>(Thumb ? Immediate
                                    : Immediate >> kARMServiceShift);
}

inline constexpr bool isSqrtScratch(uint64_t Register) {
  return Register == 1 || Register == 3;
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
