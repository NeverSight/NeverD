//===- AArch64LinuxAlternativeC.h - Patchable C predicate ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Renders a patchable arm64 Linux capability selector as a C expression.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64LINUXALTERNATIVEC_H
#define NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64LINUXALTERNATIVEC_H

#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxAlternative.h"

namespace neverd {

inline std::string aarch64LinuxAlternativeC(llvm::StringRef Capability) {
  static const std::string Assembly =
      escapeCString(aarch64LinuxAlternativeAssembly("%w0", "%c1"));
  return "({ uint32_t __alternative_applied; __asm__ volatile(\"" + Assembly +
         "\" : \"=r\"(__alternative_applied) : \"i\"(" + Capability.str() +
         ")); __alternative_applied; })";
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64LINUXALTERNATIVEC_H
