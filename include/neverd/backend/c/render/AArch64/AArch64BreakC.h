//===- AArch64BreakC.h - Executable C for an AArch64 BRK -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64BREAKC_H
#define NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64BREAKC_H

#include "neverd/backend/c/render/AArch64/AArch64PAuthC.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxCFI.h"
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

/// Present the failed transfer and its type to a Linux exception handler.
/// Evaluate both operands before fixing either register: an initializer may
/// itself need the other register. A warning resumes after the real BRK.
inline std::string aarch64CFIBreakC(aarch64_linux::CFIBreak Guard,
                                    llvm::StringRef Target,
                                    llvm::StringRef Type) {
  const auto Name = aarch64PAuthTemporary("__neverd_cfi", {Target, Type});
  return llvm::formatv(
             "({{ uint64_t {0}_addr = (uint64_t)(uintptr_t)({1}); "
             "uint64_t {0}_id = (uint64_t)({2}); "
             "register uint64_t {0}_target __asm__(\"x{3}\") = {0}_addr; "
             "register uint64_t {0}_type __asm__(\"x{4}\") = {0}_id; "
             "__asm__ volatile(\"{5}\" : : \"r\"({0}_target), "
             "\"r\"({0}_type) : \"memory\"); })",
             Name, Target, Type, Guard.target(), Guard.type(),
             intrinsicInstructionText(Intrinsic::Brk, Guard.Code))
      .str();
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64BREAKC_H
