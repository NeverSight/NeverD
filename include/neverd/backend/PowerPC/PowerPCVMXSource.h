//===- PowerPCVMXSource.h - VMX instructions that update VSCR ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_POWERPC_POWERPCVMXSOURCE_H
#define NEVERD_BACKEND_POWERPC_POWERPCVMXSOURCE_H

#include "llvm/Support/FormatVariadic.h"

#include <string>

namespace neverd::ppc {
struct VMXStatusAssembly {
  const char *LLVM;
  const char *Constraints;
  const char *C;

  std::string source(const std::string &VectorType, const std::string &Left,
                     const std::string &Right, bool Used) const {
    return llvm::formatv(C, VectorType, Left, Right, Used ? "__nd_result;" : "")
        .str();
  }
};

// Both native projections clobber VSCR even if the result is unused.
#define NEVERD_PPC_VMX(...)
#define NEVERD_PPC_VMX_SAT(Id, Value, Word, Stem, Bytes, Op, Reg, Status)      \
  inline constexpr VMXStatusAssembly Id##Asm{                                  \
      #Stem " $0,$1,$2", "=" Reg "," Reg "," Reg ",~{" Status "}",             \
      "({{ {0} __nd_result; __asm__ volatile (\"" #Stem                        \
      " %0,%1,%2\" : \"=" Reg "\" (__nd_result) : \"" Reg "\" ({1}), \"" Reg   \
      "\" ({2}) : \"" Status "\"); {3} })"};
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.def"
} // namespace neverd::ppc

#endif // NEVERD_BACKEND_POWERPC_POWERPCVMXSOURCE_H
