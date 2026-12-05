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
