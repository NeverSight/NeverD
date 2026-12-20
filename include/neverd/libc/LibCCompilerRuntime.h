//===- LibCCompilerRuntime.h - Compiler runtime arities ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fixed integer arities of the compiler runtime routines that take whole
/// words, for the calls a compiler makes to them where no header declares
/// them.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIBC_LIBCCOMPILERRUNTIME_H
#define NEVERD_LIBC_LIBCCOMPILERRUNTIME_H

#include "neverd/libc/LibCNames.h"

#include <array>

namespace neverd::libc {

/// Integer helpers used for operations on 32-bit operands. An ELF object
/// can refer to a helper through a GOT entry with no STT_FUNC annotation.
/// As in the other arity tables, the names omit the leading underscores.
inline constexpr auto kCompilerRuntimeIntegerArity =
    std::to_array<LibCArityEntry>({
        {"ashlsi3", {2, 0}},
        {"ashrsi3", {2, 0}},
        {"lshrsi3", {2, 0}},
        {"mulsi3", {2, 0}},
        {"divsi3", {2, 0}},
        {"udivsi3", {2, 0}},
        {"modsi3", {2, 0}},
        {"umodsi3", {2, 0}},
    });

/// Arm run-time ABI helpers use the base procedure call standard, including
/// the floating-point helpers in a VFP build. Count core register words.
/// Names are canonical, without their leading underscores.
inline constexpr auto kCompilerRuntimeArity = std::to_array<LibCArityEntry>({
    // Two words.  A compiler calls them with whatever it last left in R2 and
    // R3, which they never read.  The divmod forms return the quotient in R0
    // and the remainder in R1, whether a caller reads one or both results.
    {"aeabi_idiv", {2, 0}},
    {"aeabi_uidiv", {2, 0}},
    {"aeabi_idivmod", {2, 0}},
    {"aeabi_uidivmod", {2, 0}},
    // Two double words, each in a register pair: four words.  Their results
    // are a quotient and a remainder in two pairs, which
    // LowToMedConverter::modelArmDivModCalls models.
    {"aeabi_ldivmod", {4, 0}},
    {"aeabi_uldivmod", {4, 0}},
    // Integer shifts take a register pair and a single count.
    {"aeabi_llsl", {3, 0}},
    {"aeabi_llsr", {3, 0}},
    {"aeabi_lasr", {3, 0}},
    // Other binary operations on long longs take two pairs.
    {"aeabi_lmul", {4, 0}},
    {"aeabi_lcmp", {4, 0}},
    {"aeabi_ulcmp", {4, 0}},
    // Conversions consume the width of the input alone.
    {"aeabi_i2d", {1, 0}},
    {"aeabi_ui2d", {1, 0}},
    {"aeabi_i2f", {1, 0}},
    {"aeabi_ui2f", {1, 0}},
    {"aeabi_f2iz", {1, 0}},
    {"aeabi_f2uiz", {1, 0}},
    {"aeabi_f2lz", {1, 0}},
    {"aeabi_f2ulz", {1, 0}},
    {"aeabi_f2d", {1, 0}},
    {"aeabi_l2d", {2, 0}},
    {"aeabi_ul2d", {2, 0}},
    {"aeabi_l2f", {2, 0}},
    {"aeabi_ul2f", {2, 0}},
    {"aeabi_d2iz", {2, 0}},
    {"aeabi_d2uiz", {2, 0}},
    {"aeabi_d2lz", {2, 0}},
    {"aeabi_d2ulz", {2, 0}},
    {"aeabi_d2f", {2, 0}},
    // Binary arithmetic and comparisons returning a value in core registers.
    {"aeabi_fadd", {2, 0}},
    {"aeabi_fsub", {2, 0}},
    {"aeabi_frsub", {2, 0}},
    {"aeabi_fmul", {2, 0}},
    {"aeabi_fdiv", {2, 0}},
    {"aeabi_fcmpeq", {2, 0}},
    {"aeabi_fcmplt", {2, 0}},
    {"aeabi_fcmple", {2, 0}},
    {"aeabi_fcmpge", {2, 0}},
    {"aeabi_fcmpgt", {2, 0}},
    {"aeabi_fcmpun", {2, 0}},
    {"aeabi_dadd", {4, 0}},
    {"aeabi_dsub", {4, 0}},
    {"aeabi_drsub", {4, 0}},
    {"aeabi_dmul", {4, 0}},
    {"aeabi_ddiv", {4, 0}},
    {"aeabi_dcmpeq", {4, 0}},
    {"aeabi_dcmplt", {4, 0}},
    {"aeabi_dcmple", {4, 0}},
    {"aeabi_dcmpge", {4, 0}},
    {"aeabi_dcmpgt", {4, 0}},
    {"aeabi_dcmpun", {4, 0}},
});

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCCOMPILERRUNTIME_H
