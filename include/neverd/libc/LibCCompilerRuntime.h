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

/// The Arm run-time ABI's 32-bit integer division helpers, each of a
/// dividend and a divisor.  A compiler calls them with whatever it last left
/// in R2 and R3, which they never read.  (The divmod forms return the
/// quotient in R0 and the remainder in R1, which their callers' reads of R1
/// show.)  Names are canonical, without their leading underscores.
inline constexpr auto kCompilerRuntimeArity = std::to_array<LibCArityEntry>({
    {"aeabi_idiv", {2, 0}},
    {"aeabi_uidiv", {2, 0}},
    {"aeabi_idivmod", {2, 0}},
    {"aeabi_uidivmod", {2, 0}},
});

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCCOMPILERRUNTIME_H
