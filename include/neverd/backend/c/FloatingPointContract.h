//===- FloatingPointContract.h - C floating-point rounding -------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared source contract for distinct floating-point rounding operations.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_FLOATINGPOINTCONTRACT_H
#define NEVERD_BACKEND_C_FLOATINGPOINTCONTRACT_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

namespace neverd::c_float {

/// Distinct source operations retain their distinct rounding. An explicit FMA
/// still uses its fused builtin. Source assemblers may admit this exact prefix;
/// it contains only compiler-specific pragmas, never conditional declarations.
inline constexpr llvm::StringLiteral ContractionPolicy =
    "#if defined(_MSC_VER) && !defined(__clang__)\n"
    "#pragma fp_contract(off)\n"
    "#elif defined(__GNUC__) && !defined(__clang__)\n"
    "#pragma GCC optimize (\"fp-contract=off\")\n"
    "#else\n"
    "#pragma STDC FP_CONTRACT OFF\n"
    "#endif\n\n";

inline void writeContractionPolicy(llvm::raw_ostream &OS) {
  OS << ContractionPolicy;
}

/// Writes \p Name, the rounding of a float of \p FloatBits (16, 32 or 64) to
/// the nearest integral value, ties to even, as C23's roundeven: the rounding
/// mode does not change it, as it changes nearbyint. Without SSE4.1, Clang
/// calls a roundeven routine for it on x86, which Windows' UCRT lacks; there
/// C99's remainder(x, 1) takes off what the nearest even-when-tied integer
/// leaves.
inline void writeRoundEven(llvm::raw_ostream &OS, llvm::StringRef Name,
                           unsigned FloatBits) {
  const char *Type = FloatBits == 16   ? "_Float16"
                     : FloatBits == 32 ? "float"
                                       : "double";
  OS << "static inline " << Type << " " << Name << "(" << Type << " value) {\n"
     << "#if defined(_WIN32) && (defined(__i386__) || defined(__x86_64__)) "
        "&& !defined(__SSE4_1__)\n"
     << "    const double x = value;\n"
     << "    if (!__builtin_isfinite(x)) return value + value;\n"
     << "    return (" << Type
     << ")__builtin_copysign(x - __builtin_remainder(x, 1.0), x);\n"
     << "#else\n    return __builtin_elementwise_roundeven(value);\n"
     << "#endif\n}\n\n";
}

} // namespace neverd::c_float

#endif
