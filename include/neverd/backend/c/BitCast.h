//===- BitCast.h - Preserve object representations in C -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compiler support for bit copies emitted by both C writers.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_BITCAST_H
#define NEVERD_BACKEND_C_BITCAST_H

#include "llvm/ADT/StringRef.h"

namespace neverd::c_bit_cast {

inline constexpr llvm::StringLiteral BitCastCallPrefix("__builtin_bit_cast(");

// GNU C can lack the C++ builtin. Evaluate the operand once, preserve all
// its bits and reject unequal widths before copying.
inline constexpr llvm::StringLiteral BitCastCPrelude(
    "#if defined(__GNUC__) && !defined(__clang__)\n"
    "#ifndef __has_builtin\n"
    "#define __has_builtin(x) 0\n"
    "#endif\n"
    "#if !__has_builtin(__builtin_bit_cast)\n"
    "#define __builtin_bit_cast(T, V) __extension__ ({ \\\n"
    "    __auto_type __neverd_bit_cast_source = (V); \\\n"
    "    T __neverd_bit_cast_result; \\\n"
    "    _Static_assert(sizeof(__neverd_bit_cast_source) == sizeof(T), "
    "\"bit_cast size mismatch\"); \\\n"
    "    __builtin_memcpy(&__neverd_bit_cast_result, "
    "&__neverd_bit_cast_source, sizeof(T)); \\\n"
    "    __neverd_bit_cast_result; })\n"
    "#endif\n"
    "#endif\n\n");

} // namespace neverd::c_bit_cast

#endif // NEVERD_BACKEND_C_BITCAST_H
