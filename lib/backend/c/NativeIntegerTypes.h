//===- NativeIntegerTypes.h - Compiler integer type availability --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share native integer type availability, and the declarations of C++'s own
/// character types, between the C source emitters.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_NATIVEINTEGERTYPES_H
#define NEVERD_BACKEND_C_NATIVEINTEGERTYPES_H

#include "neverd/Common.h"
#include "neverd/ir/TargetRegInfo.h"

#include <string>

namespace neverd {

/// GNU-compatible C targets provide __int128 with 64-bit pointers, and also
/// with the 64-bit MIPS registers of n32 and EABI despite their 32-bit
/// pointers.
inline bool cTargetHasInt128(Arch Target) {
  return isMIPSN32(Target) || isMIPSEABI(Target) ||
         getTargetRegInfo(Target).PointerSize >= 8;
}

/// Declares the character types a C unit names that are keywords in C++.
/// macOS does not supply uchar.h, so these are aliases of the same code
/// units, as the local-type renderer declares them.
inline std::string characterTypeAliases(bool Char16, bool Char32) {
  if (!Char16 && !Char32)
    return {};
  std::string Aliases = "#ifndef __cplusplus\n";
  if (Char16)
    Aliases += "typedef uint16_t char16_t;\n";
  if (Char32)
    Aliases += "typedef uint32_t char32_t;\n";
  return Aliases + "#endif\n";
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_NATIVEINTEGERTYPES_H
