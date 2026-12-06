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
    "arm64 Linux patch selector requires a 32-bit result and a constant "
    "CPU capability or a relocatable static key and an initial branch state";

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

// Preserve a static key's tagged relocation and the original NOP/B choice.
// The installable branch selects a temporary just as an alternative does.
inline std::string aarch64LinuxJumpLabelAssembly(llvm::StringRef Result,
                                                 llvm::StringRef Key,
                                                 bool InitiallyTaken) {
  return (llvm::Twine("661: ") + (InitiallyTaken ? "b 662f" : "nop") +
          "\nmov " + Result + ", #0\nb 663f\n662: mov " + Result +
          ", #1\n663:\n.pushsection __jump_table,\"aw\"\n.balign 8\n"
          ".long 661b - .\n.long 662b - .\n.quad " +
          Key + " - .\n.popsection")
      .str();
}

inline llvm::StringRef aarch64LinuxJumpLabelLLVMAsm(bool InitiallyTaken) {
  static const std::string Branch =
      aarch64LinuxJumpLabelAssembly("${0:w}", "${1:c}", true);
  static const std::string Nop =
      aarch64LinuxJumpLabelAssembly("${0:w}", "${1:c}", false);
  return InitiallyTaken ? Branch : Nop;
}
inline constexpr llvm::StringLiteral AArch64LinuxAlternativeConstraints =
    "=r,i";

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXALTERNATIVE_H
