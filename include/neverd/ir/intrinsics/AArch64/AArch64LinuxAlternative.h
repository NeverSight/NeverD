//===- AArch64LinuxAlternative.h - Linux patch selection -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Builds the arm64 Linux alternatives assembly shared by the LLVM and C
/// emitters.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXALTERNATIVE_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXALTERNATIVE_H

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"

namespace neverd {

inline constexpr char kMalformedAArch64LinuxAlternative[] =
    "arm64 Linux alternative selector requires a 32-bit result and a constant "
    "CPU capability";

// Emit the selector itself as an arm64 Linux alternative. This preserves the
// unpatched value, capability number and patched value when recompiling, even
// in early boot before a capability helper may be called.
inline std::string aarch64LinuxAlternativeAssembly(llvm::StringRef Result,
                                                   llvm::StringRef Cap) {
  return (llvm::Twine("661: mov ") + Result + ", #0\n.subsection 1\n663: mov " +
          Result +
          ", #1\n.previous\n.pushsection .altinstructions,\"a\"\n"
          ".balign 4\n.long 661b - .\n.long 663b - .\n.hword " +
          Cap + "\n.byte 4, 4\n.popsection")
      .str();
}

inline llvm::StringRef aarch64LinuxAlternativeLLVMAsm() {
  static const std::string Assembly =
      aarch64LinuxAlternativeAssembly("${0:w}", "${1:c}");
  return Assembly;
}
inline constexpr llvm::StringLiteral AArch64LinuxAlternativeConstraints =
    "=r,i";

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXALTERNATIVE_H
