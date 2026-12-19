//===- AArch64SystemRegisterC.h - ACLE system register access ----*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// AArch64 system register constraints shared by both C projections.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SYSTEMREGISTERC_H
#define NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SYSTEMREGISTERC_H

#include "llvm/ADT/StringRef.h"

#include <string>

namespace neverd {

/// Both projections use the canonical spelling from
/// aarch64SystemInstructionAsm. A PSTATE immediate and a register write require
/// the same CPU feature.
inline const char *aarch64SystemTargetFeature(llvm::StringRef Assembly) {
  if (Assembly == "mrs $0, dit" || Assembly.starts_with("msr dit, "))
    return "+dit";
  return nullptr;
}

inline std::string aarch64SystemRegisterWriteC(llvm::StringRef Register,
                                               const std::string &Value) {
  // Clang treats __arm_wsr64("dit", ...) as a PSTATE immediate. Preserve an
  // MSR from an X register even when its value happens to be constant.
  if (Register == "dit")
    return "__asm__ volatile(\"msr dit, %x0\" : : \"r\"((uint64_t)(" + Value +
           ")) : \"memory\")";
  return "__arm_wsr64(\"" + Register.str() + "\", " + Value + ")";
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SYSTEMREGISTERC_H
