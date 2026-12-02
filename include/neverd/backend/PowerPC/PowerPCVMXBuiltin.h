//===- PowerPCVMXBuiltin.h - Native VMX binary operations -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_POWERPC_POWERPCVMXBUILTIN_H
#define NEVERD_BACKEND_POWERPC_POWERPCVMXBUILTIN_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/IR/IntrinsicsPowerPC.h"
#include "llvm/Support/ErrorHandling.h"

namespace neverd::ppc {
struct VMXBuiltin {
  unsigned LLVMId;
  const char *CallPrefix;
};

inline VMXBuiltin vmxBuiltin(Intrinsic Id) {
  switch (Id) {
#define NEVERD_PPC_VMX(...)
#define NEVERD_PPC_VMX_NATIVE(Id, Value, Word, Stem, Bytes, Op)                \
  case Intrinsic::Id:                                                          \
    return {llvm::Intrinsic::ppc_altivec_##Stem,                               \
            "__builtin_altivec_" #Stem "("};
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.def"
  default:
    llvm_unreachable("VMX operation has no target builtin");
  }
}
} // namespace neverd::ppc

#endif // NEVERD_BACKEND_POWERPC_POWERPCVMXBUILTIN_H
