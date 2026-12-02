//===- PowerPCFloatingSource.h - Native scalar FP operations --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_POWERPC_POWERPCFLOATINGSOURCE_H
#define NEVERD_BACKEND_POWERPC_POWERPCFLOATINGSOURCE_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <string>

namespace neverd::ppc {
inline const char *doubleMnemonic(Intrinsic Id) {
  switch (Id) {
  case Intrinsic::PPCFAdd:
    return "fadd";
  case Intrinsic::PPCFMul:
    return "fmul";
  default:
    return nullptr;
  }
}
inline std::string doubleAssembly(const char *Mnemonic) {
  return std::string(Mnemonic) + " $0,$1,$2";
}
inline std::string doubleSource(const char *Mnemonic, const std::string &Left,
                                const std::string &Right) {
  return std::string("({ double __nd_result; __asm__ volatile (\"") + Mnemonic +
         " %0,%1,%2\" : \"=d\" (__nd_result) : \"d\" (" + Left + "), \"d\" (" +
         Right + ")); __nd_result; })";
}
} // namespace neverd::ppc
#endif
