//===- AVRRegisters.h - AVR register storage --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where the AVR's registers lie in the register file. Code passes its
/// 16-bit values in register pairs, an even register and the next one, and
/// MOVW, ADIW and SBIW name them: each pair is a 16-bit register, and its
/// registers are its low and its high byte, as AL and AH are of AX. The
/// stack pointer holds the image address of the next free byte of the stack:
/// the 16-bit data address SPH:SPL with the data space's place in the image,
/// 0x800000, as ELF files place the data space, so that a push and a pop are
/// a store and a load at the stack pointer itself.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_AVR_AVRREGISTERS_H
#define NEVERD_LIFT_AVR_AVRREGISTERS_H

#include "neverd/lift/IntegerRegisters.h"

#include <cstdint>

namespace neverd::avr::reg {

/// The pair r(2k+1):r(2k), two bytes.
constexpr uint64_t pair(unsigned K) { return integerreg::gpr(K); }
/// The register r(I), a byte of its pair.
constexpr uint64_t r(unsigned I) { return pair(I / 2) + (I & 1); }
/// The pointer registers X (r27:r26), Y (r29:r28) and Z (r31:r30).
constexpr unsigned X = 13, Y = 14, Z = 15;
/// The image address of the last byte pushed, four bytes: one above the free
/// byte the processor's stack pointer names, so that a function starts with
/// its return address there, as other machines' stack pointers do.
constexpr uint64_t SP = integerreg::gpr(16);
/// The bytes ELPM and EIJMP and EICALL extend Z with.
constexpr uint64_t RAMPZ = integerreg::gpr(17);
constexpr uint64_t EIND = integerreg::gpr(18);
/// The bits of SREG, a byte each holding 0 or 1, in SREG's order.
constexpr uint64_t Flags = integerreg::gpr(19);
enum FlagBit : unsigned { C, Z_, N, V, S, H, T, I };
constexpr uint64_t flag(unsigned Bit) { return Flags + Bit; }
constexpr uint64_t FlagsEnd = Flags + 8;

/// Where the data space lies in the image.
constexpr uint64_t DataSpace = 0x800000;
/// The I/O registers IN and OUT read and write, 0 to 63, lie in the data
/// space past the registers; LDS and STS reach them there.
constexpr unsigned IoBase = 0x20;
/// SREG, the stack pointer's bytes, RAMPZ and EIND, as IN and OUT number
/// them.
constexpr unsigned IoSPL = 0x3D, IoSPH = 0x3E, IoSREG = 0x3F, IoRAMPZ = 0x3B,
                   IoEIND = 0x3C;

} // namespace neverd::avr::reg

#endif // NEVERD_LIFT_AVR_AVRREGISTERS_H
