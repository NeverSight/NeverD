//===- AArch64BreakC.h - Executable C for an AArch64 BRK -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64BREAKC_H
#define NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64BREAKC_H

#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/support/AArch64LinuxBug.h"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace neverd {

inline std::string aarch64LegacyBugC() {
  return "({ __asm__ volatile(\"" +
         intrinsicInstructionText(Intrinsic::Udf_A64, kAArch64LegacyBugWord) +
         "\" ::: \"memory\"); __builtin_unreachable(); })";
}

/// A breakpoint handler can observe memory and the encoded 16-bit payload.
inline std::string aarch64BreakC(uint64_t Code, bool Unreachable = false) {
  if (Code > UINT16_MAX)
    throw std::invalid_argument("AArch64 BRK requires an imm16");
  std::string Asm = "__asm__ volatile(\"" +
                    intrinsicInstructionText(Intrinsic::Brk, Code) +
                    "\" ::: \"memory\")";
  if (Unreachable)
    return "({ " + Asm + "; __builtin_unreachable(); })";
  return Asm;
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64BREAKC_H
