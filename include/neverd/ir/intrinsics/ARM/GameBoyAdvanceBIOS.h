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

/// GBATEK, BIOS Halt Functions and BIOS Reset Functions. The environment
/// receives the input registers in order and supplies the hardware effects.
/// HALT explicitly preserves every register on the GBA.
struct ExternalService {
  uint8_t Number;
  Intrinsic Id;
  const char *Name;
  uint8_t FirstRegister;
  uint8_t Arguments;
};

inline constexpr ExternalService kExternalServices[] = {
    {0x01, Intrinsic::ArmGBARegisterRamReset, "__gba_swi_register_ram_reset", 0,
     1},
    {0x02, Intrinsic::ArmGBAHalt, "__gba_swi_halt", 0, 0},
    {0x03, Intrinsic::ArmGBAStop, "__gba_swi_stop", 0, 0},
    {0x04, Intrinsic::ArmGBAIntrWait, "__gba_swi_intr_wait", 0, 2},
    {0x05, Intrinsic::ArmGBAVBlankIntrWait, "__gba_swi_vblank_intr_wait", 0, 0},
    {0x27, Intrinsic::ArmGBACustomHalt, "__gba_swi_custom_halt", 2, 1},
};

inline constexpr const ExternalService *externalService(uint64_t Number) {
  for (const auto &Service : kExternalServices)
    if (Service.Number == Number)
      return &Service;
  return nullptr;
}

inline constexpr const ExternalService *externalService(Intrinsic Id) {
  for (const auto &Service : kExternalServices)
    if (Service.Id == Id)
      return &Service;
  return nullptr;
}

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

/// The ordinary BIOS calling convention preserves r2 and r4 through r14.
/// A scratch definition has no specified value. Keep it until all uses die.
inline constexpr bool isUnspecifiedResult(uint64_t Number, uint64_t Register) {
  if (Register != 0 && Register != 1 && Register != 3)
    return false;
  if (Number == kSqrt)
    return Register != 0;
  const auto *Service = externalService(Number);
  return Service && Service->Id != Intrinsic::ArmGBAHalt;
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
