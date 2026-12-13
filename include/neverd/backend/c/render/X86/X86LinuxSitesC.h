//===- X86LinuxSitesC.h - Linux linked site projection ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_X86_X86LINUXSITESC_H
#define NEVERD_BACKEND_C_RENDER_X86_X86LINUXSITESC_H

#include "neverd/backend/X86/X86LinuxSites.h"
#include "neverd/backend/c/render/CTypeFormat.h"

namespace neverd::x86_linux {

inline std::string stateC(Arch A, const StateOp &Op,
                          llvm::ArrayRef<std::string> Args) {
  std::string Result = "({ uintptr_t __status; __asm__ volatile(\"" +
                       escapeCString(stateAsm(A, Op, false)) + "\" : ";
  const bool Tied = !Op.Mask || Op.Trap;
  Result += Tied ? "\"=a\"" : "\"=D\"";
  Result += "(__status) : \"r\"((uintptr_t)(" + Args[0] + ")), ";
  Result += Tied ? "\"0\"((uintptr_t)(" : "\"a\"((uint32_t)(";
  Result += Args[1] + ")), ";
  if (Op.Mask)
    Result += "\"d\"((uint32_t)(" + Args[2] + ")), ";
  return Result + "\"i\"(" + Args.back() +
         ") : " + stateClobbers(A, Op, false) + "); __status; })";
}

// Volatile alone permits the C compiler to merge identical asm on
// exclusive paths. Give each WARN or selector its own immediate input.
// It is not referenced in the template: neither code nor data acquires
// an extra byte, relocation, register or guest address.
inline std::string warningC(Arch A, llvm::ArrayRef<std::string> Args) {
  const bool Verbose = Args.size() == 3;
  std::string Result = "__asm__ volatile(\"" +
                       escapeCString(warningAsm(A, Verbose, false)) + "\" : : ";
  if (Verbose)
    Result += "\"i\"((uintptr_t)(" + Args[0] + ")), \"i\"(" + Args[1] + "), ";
  return Result + "\"i\"(" + Args.back() +
         "), \"i\"(__COUNTER__) : \"memory\")";
}

inline std::string labelC(Arch A, unsigned Size, bool Taken,
                          const std::string &Key) {
  return "({ uint32_t __branch_taken; __asm__ volatile(\"" +
         escapeCString(labelAsm(A, Size, Taken, false)) +
         "\" : \"=r\"(__branch_taken) : \"i\"((uintptr_t)(" + Key +
         ")), \"i\"(__COUNTER__)); __branch_taken; })";
}

} // namespace neverd::x86_linux

#endif // NEVERD_BACKEND_C_RENDER_X86_X86LINUXSITESC_H
