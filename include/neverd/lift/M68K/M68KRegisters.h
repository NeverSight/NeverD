//===- M68KRegisters.h - Motorola 68000 integer registers ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Register identities shared by the 68000 lifter and the System V ABI.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_M68K_M68KREGISTERS_H
#define NEVERD_LIFT_M68K_M68KREGISTERS_H

#include "neverd/lift/IntegerRegisters.h"

#include <cstdint>

namespace neverd::m68k {

constexpr uint64_t data(unsigned Index) { return integerreg::gpr(Index); }
constexpr uint64_t address(unsigned Index) {
  return integerreg::gpr(8 + Index);
}
constexpr uint64_t SP = address(7);
constexpr uint64_t FP = address(6);
constexpr uint64_t PointerResult = address(0);

/// CCR bits in architectural order. X and C are independent on compares,
/// moves and logic operations.
constexpr uint64_t C = integerreg::PC + 8;
constexpr uint64_t V = C + 1;
constexpr uint64_t Z = C + 2;
constexpr uint64_t N = C + 3;
constexpr uint64_t X = C + 4;

} // namespace neverd::m68k

#endif // NEVERD_LIFT_M68K_M68KREGISTERS_H
