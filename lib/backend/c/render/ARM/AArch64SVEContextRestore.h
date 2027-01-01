//===- AArch64SVEContextRestore.h - Physical restore C body ------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Print a naked register-file restore as basic asm, one instruction per line.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SVECONTEXTRESTORE_H
#define NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SVECONTEXTRESTORE_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

namespace neverd {

/// An AAPCS64 variadic definition can spill X1-X7 and Q0-Q7 at -O0 even
/// with naked. That writes into the caller's stack before the first branch.
/// Keep the variadic declaration for C callers, but put only the physical
/// instructions at its link name, using a parameterless naked definition.
inline void writeAArch64VariadicBridge(llvm::raw_ostream &OS,
                                       llvm::StringRef Body,
                                       llvm::StringRef Symbol) {
  OS << "__attribute__((naked)) void " << Body << "(void) __asm__(\"";
  OS.write_escaped(Symbol);
  OS << "\");\nvoid " << Body << "(void) {\n";
}

inline void writeAArch64SVEContextRestore(llvm::raw_ostream &OS,
                                          llvm::StringRef Assembly) {
  OS << "    __asm__(\n";
  while (!Assembly.empty()) {
    auto [Line, Rest] = Assembly.split('\n');
    OS << "        \"";
    OS.write_escaped(Line);
    OS << (Rest.empty() ? "\");\n" : "\\n\"\n");
    Assembly = Rest;
  }
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SVECONTEXTRESTORE_H
