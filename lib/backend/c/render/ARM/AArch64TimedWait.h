//===- AArch64TimedWait.h - FEAT_WFxT C statements ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64TIMEDWAIT_H
#define NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64TIMEDWAIT_H

#include <stdexcept>
#include <string>

namespace neverd {

// The architectural MSR spelling assembles even for a baseline translation
// unit whose feature test selects this path at run time. Force a full-width
// input for constants too: a bare -1 bound to a W register loses 32 bits.
inline std::string aarch64TimedWaitC(const std::string &Asm,
                                     const std::string &Deadline) {
  if (Asm != "wfit $0" && Asm != "wfet $0")
    throw std::invalid_argument("malformed AArch64 timed wait");
  return std::string("__asm__ volatile(\"msr s0_3_c1_c0_") +
         (Asm == "wfit $0" ? "1" : "0") + ", %x0\" : : \"r\"((uint64_t)(" +
         Deadline + ")) : \"memory\") /* " + Asm.substr(0, 4) + " */";
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64TIMEDWAIT_H
