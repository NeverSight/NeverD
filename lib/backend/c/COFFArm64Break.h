//===- COFFArm64Break.h - Windows ARM64 fast-fail reason ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFARM64BREAK_H
#define NEVERD_LIB_BACKEND_C_COFFARM64BREAK_H

#include "neverd/backend/c/render/AArch64/AArch64BreakC.h"
#include "neverd/ir/low/SEHArm64Cookie.h"

namespace neverd {

/// The immediate selects fast fail. W0 independently supplies its reason.
/// Keep both instructions together so the compiler cannot reuse W0.
inline std::string arm64BreakAtEntryC(const BinaryImage *Image, va_t Entry,
                                      uint64_t Code, bool Unreachable) {
  if (!Image || !Entry || Code != 0xf003 ||
      !seh_local_unwind::isArm64CookieFailure(*Image, Entry))
    return aarch64BreakC(Code, Unreachable);
  const std::string Asm = "__asm__ volatile(\"mov w0, #2\\n\\tbrk #0xF003\" "
                          "::: \"x0\", \"memory\")";
  return Unreachable ? "({ " + Asm + "; __builtin_unreachable(); })" : Asm;
}

} // namespace neverd

#endif
