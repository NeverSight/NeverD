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

/// The Arm run-time ABI's integer division helpers, each of a dividend and
/// a divisor.  Names are canonical, without their leading underscores.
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
});

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCCOMPILERRUNTIME_H
