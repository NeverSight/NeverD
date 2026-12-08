//===- LibCUnwind.h - Calls an exception can leave --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Whether a call can end by unwinding into its caller. A frame whose
/// personality ends the program at a call its call-site table leaves out
/// (terminatesOutsideCallSiteTable) needs that answer for each such call:
/// one that cannot unwind needs no landing pad of its own in translated C.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIBC_LIBCUNWIND_H
#define NEVERD_LIBC_LIBCUNWIND_H

#include "neverd/Common.h"

#include <string_view>

namespace neverd {
struct BinaryImage;
struct ExceptionFunction;
namespace libc {

/// Whether translated C states, for each call of the frame \p EH describes
/// that may unwind, that an exception reaching the call ends the program.
/// The frame's personality ends it at a call its call-site table leaves out
/// (terminatesOutsideCallSiteTable), and the table leaves out every call, as
/// GCC builds a noexcept function that holds no try block. A table with rows
/// also leaves out the calls its compiler proved cannot unwind, which C
/// cannot tell from those a noexcept function must not unwind through.
bool callsOutsideTableTerminate(const ExceptionFunction &EH);

/// Whether a call of the routine \p Name that another module defines may end
/// by unwinding into its caller. A C library routine that takes no function
/// cannot: its header declares it nothrow. Neither can a routine of the C++
/// runtime that the Itanium ABI makes noexcept, nor operator delete. Any
/// other routine may. Leading underscores are ignored.
bool externalRoutineMayUnwind(std::string_view Name, BinaryFormat Format);

/// Whether a call of the function at \p Entry of \p Image may end by
/// unwinding into its caller. A function with no unwind record cannot: the
/// unwinder cannot pass it, and an exception raised below it ends the
/// program there. Nor can one whose call-site table __gxx_personality_v0
/// reads is empty, as GCC builds a noexcept function: an exception that
/// reaches it ends the program in its frame. A call of an import's stub is a
/// call of the import (externalRoutineMayUnwind).
bool imageCallMayUnwind(const BinaryImage &Image, va_t Entry);

} // namespace libc
} // namespace neverd

#endif // NEVERD_LIBC_LIBCUNWIND_H
