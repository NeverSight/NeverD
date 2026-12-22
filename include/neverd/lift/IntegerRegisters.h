//===- IntegerRegisters.h - RISC-V and PowerPC register storage -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Both integer files have 32 numbered GPRs. Offsets denote architectural slots
/// independent of guest byte order.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_INTEGERREGISTERS_H
#define NEVERD_LIFT_INTEGERREGISTERS_H

#include <cstdint>

namespace neverd::integerreg {
constexpr uint64_t gpr(unsigned Index) { return (1 + Index) * 8; }
constexpr uint64_t PC = gpr(32);
namespace riscv {
constexpr uint64_t fpr(unsigned Index) { return PC + (1 + Index) * 8; }
} // namespace riscv
namespace ppc {
constexpr uint64_t LR = PC + 8;
constexpr uint64_t CTR = LR + 8;
constexpr uint64_t XER = CTR + 8;
#define NEVERD_PPC_XER_BIT(Name, Shift) constexpr unsigned XER##Name = Shift;
#define NEVERD_PPC_CR_BIT(Name, BI) constexpr unsigned CR##Name = BI;
#include "neverd/lift/PowerPC/PowerPCRegisterFields.def"
// Architectural CR bit zero is the most significant bit of CR0.
constexpr uint64_t crBit(unsigned BI) { return XER + 8 + BI; }
constexpr unsigned crShift(unsigned BI) { return 31 - BI; }
constexpr uint32_t CR0ComparisonMask = UINT32_C(7) << crShift(CREQ);
} // namespace ppc
namespace sparc {
/// The multiply and divide register.
constexpr uint64_t Y = PC + 8;
/// The integer condition codes of a 32-bit result (icc) and, on V9, of a
/// 64-bit one (xcc): one byte each for negative, zero, overflow and carry.
constexpr uint64_t ICC = Y + 8;
constexpr uint64_t XCC = ICC + 4;
constexpr uint64_t N = 0, Z = 1, V = 2, C = 3;
} // namespace sparc
namespace xtensa {
/// The shift amount register, and the zero-overhead loop's registers.
constexpr uint64_t SAR = PC + 8;
constexpr uint64_t LBEG = SAR + 8;
constexpr uint64_t LEND = LBEG + 8;
constexpr uint64_t LCOUNT = LEND + 8;
/// The caller's a0-a7, a slot each, while a windowed call's callee runs:
/// the callee's window keeps them out of its sight, and `retw` shows them
/// again.
constexpr uint64_t Caller = LCOUNT + 8;
constexpr uint64_t caller(unsigned Index) { return Caller + 8 * Index; }
constexpr uint64_t CallerEnd = Caller + 8 * 8;
/// The value S32C1I compares memory with.
constexpr uint64_t SCOMPARE1 = CallerEnd;
/// The floating registers f0-f15, a slot each, and the Boolean registers
/// b0-b15, a byte each.
constexpr uint64_t FR = SCOMPARE1 + 8;
constexpr uint64_t fr(unsigned Index) { return FR + 8 * Index; }
constexpr uint64_t BR = FR + 8 * 16;
constexpr uint64_t br(unsigned Index) { return BR + Index; }
constexpr uint64_t BREnd = BR + 16;
} // namespace xtensa
} // namespace neverd::integerreg
#endif // NEVERD_LIFT_INTEGERREGISTERS_H
