//===- COFFArmTrap.h - Windows ARM fast-fail reasons ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Retain the register-supplied fast-fail reason beside a proven terminal
/// instruction in both C projections.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFARMTRAP_H
#define NEVERD_LIB_BACKEND_C_COFFARMTRAP_H

#include "neverd/backend/c/render/AArch64/AArch64BreakC.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/low/SEHArm32Cookie.h"
#include "neverd/ir/low/SEHArm64Cookie.h"

#include "llvm/ADT/StringRef.h"

#include <optional>
#include <string>

namespace neverd {

/// The Thumb fast-fail UDF consumes R0. MOVS also changes the flags.
inline std::optional<std::string>
arm32CookieFailureC(const BinaryImage *Image, va_t Entry,
                    llvm::StringRef Instruction) {
  if (!Image || !Entry ||
      Instruction != intrinsicInstructionText(Intrinsic::ArmUdf, 0xfb) ||
      !seh_local_unwind::isArm32CookieFailure(*Image, Entry))
    return std::nullopt;
  return "__asm__ volatile(\"movs r0, #2\\n\\tudf #0xFB\" "
         "::: \"r0\", \"cc\", \"memory\")";
}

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

#endif // NEVERD_LIB_BACKEND_C_COFFARMTRAP_H
