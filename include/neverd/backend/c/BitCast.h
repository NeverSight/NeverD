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
inline constexpr llvm::StringLiteral
    BitCastCPrelude("#if defined(__GNUC__) && !defined(__clang__)\n"
                    "#ifndef __has_builtin\n"
                    "#define __has_builtin(x) 0\n"
                    "#endif\n"
                    "#if !__has_builtin(__builtin_bit_cast)\n"
                    "#define __builtin_bit_cast(T, V) __extension__ ({ \\\n"
                    "    __auto_type __bit_cast_from = (V); \\\n"
                    "    T __bit_cast_to; \\\n"
                    "    _Static_assert(sizeof(__bit_cast_from) == sizeof(T), "
                    "\"bit_cast size mismatch\"); \\\n"
                    "    __builtin_memcpy(&__bit_cast_to, "
                    "&__bit_cast_from, sizeof(T)); \\\n"
                    "    __bit_cast_to; })\n"
                    "#endif\n"
                    "#endif\n\n");

} // namespace neverd::c_bit_cast

#endif // NEVERD_BACKEND_C_BITCAST_H
