//===- PowerPCFloatingRegisters.h - Classic scalar FPRs -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_POWERPC_POWERPCFLOATINGREGISTERS_H
#define NEVERD_LIFT_POWERPC_POWERPCFLOATINGREGISTERS_H

#include "neverd/lift/PowerPC/PowerPCVMXRegisters.h"

namespace neverd::ppc {
constexpr uint64_t fpr(unsigned Index) { return vr(VectorCount) + 8 * Index; }
constexpr bool isFPR(uint64_t Offset) {
  return Offset >= fpr(0) && Offset < fpr(32) && (Offset - fpr(0)) % 8 == 0;
}
} // namespace neverd::ppc
#endif
