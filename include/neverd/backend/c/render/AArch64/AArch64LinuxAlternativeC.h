//===- AArch64LinuxAlternativeC.h - Patchable C predicate ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Renders a patchable arm64 Linux capability selector as a C expression.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64LINUXALTERNATIVEC_H
#define NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64LINUXALTERNATIVEC_H

#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxAlternative.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxFault.h"

namespace neverd {

inline std::string aarch64LinuxLoadC(const AArch64LinuxLoadForm &Form,
                                     llvm::StringRef Address,
                                     llvm::StringRef Capability) {
  const auto Assembly = escapeCString(
      Form.assembly(Form.Bytes == 8 ? "%x0" : "%w0", "%x1", "%c2"));
  return "({ uint" + std::to_string(Form.Bytes * 8) +
         "_t __neverd_loaded; __asm__ volatile(\"" + Assembly +
         "\" : \"=r\"(__neverd_loaded) : \"r\"((uint64_t)(uintptr_t)(" +
         Address.str() + ")), \"i\"(" + Capability.str() +
         ") : \"memory\"); __neverd_loaded; })";
}

inline std::string aarch64LinuxAlternativeC(llvm::StringRef Capability) {
  static const std::string Assembly =
      escapeCString(aarch64LinuxAlternativeAssembly("%w0", "%c1"));
  return "({ uint32_t __alternative_applied; __asm__ volatile(\"" + Assembly +
         "\" : \"=r\"(__alternative_applied) : \"i\"(" + Capability.str() +
         ")); __alternative_applied; })";
}

inline std::string aarch64LinuxPerCPUC(llvm::StringRef Capability) {
  static const std::string Assembly =
      escapeCString(aarch64LinuxPerCPUAssembly("%x0", "%c1"));
  return "({ uint64_t __percpu_offset; __asm__ volatile(\"" + Assembly +
         "\" : \"=r\"(__percpu_offset) : \"i\"(" + Capability.str() +
         ") : \"memory\"); __percpu_offset; })";
}

inline std::string aarch64LinuxPhysvirtC(llvm::StringRef Capability) {
  static const std::string Assembly =
      escapeCString(aarch64LinuxPhysvirtAssembly("%x0", "%c1"));
  return "({ uint64_t __physvirt_offset; __asm__ volatile(\"" + Assembly +
         "\" : \"=r\"(__physvirt_offset) : \"i\"(" + Capability.str() +
         ")); __physvirt_offset; })";
}

inline std::string aarch64LinuxHypVAC(llvm::StringRef Value,
                                      llvm::StringRef Capability) {
  static const std::string Assembly =
      escapeCString(aarch64LinuxHypVAAssembly("%x0", "%c1"));
  return "({ uint64_t __hyp_va = (uint64_t)(" + Value.str() +
         "); __asm__ volatile(\"" + Assembly +
         "\" : \"+r\"(__hyp_va) : \"i\"(" + Capability.str() +
         ")); __hyp_va; })";
}

inline std::string aarch64LinuxJumpLabelC(llvm::StringRef Key,
                                          bool InitiallyTaken) {
  static const std::string Branch =
      escapeCString(aarch64LinuxJumpLabelAssembly("%w0", "%c1", true));
  static const std::string Nop =
      escapeCString(aarch64LinuxJumpLabelAssembly("%w0", "%c1", false));
  return "({ uint32_t __branch_taken; __asm__ volatile(\"" +
         (InitiallyTaken ? Branch : Nop) +
         "\" : \"=r\"(__branch_taken) : \"i\"(" + Key.str() +
         ")); __branch_taken; })";
}

inline std::string aarch64KVMTranslationC(const aarch64_linux::Translation &Op,
                                          llvm::StringRef Address) {
  return "({ uint32_t __fault; __asm__ volatile(\"" +
         escapeCString(Op.assembly("%w0", "%x1")) +
         "\" : \"=r\"(__fault) : \"r\"((uint64_t)(" + Address.str() +
         ")) : \"memory\"); __fault; })";
}

inline std::string aarch64FaultAccessC(const aarch64_linux::Access &Access,
                                       llvm::StringRef Address,
                                       llvm::StringRef Value) {
  const bool Result = Access.Op.writesRegister();
  const bool GCS = Access.Op.Action == aarch64_linux::Effect::GCS;
  const bool FixedLoad = Access.zeroPad() && Access.typed();
  std::string Text = "({ uint32_t __fault; ";
  std::string Base = "(uint64_t)(" + Address.str() + ")";
  std::string Source;
  if (Access.Op.takesValue())
    Source = "(uint64_t)(" + Value.str() + ")";
  if (GCS || FixedLoad) {
    // Evaluate the operands before assigning the fixed-register variables.
    if (GCS)
      Text += "uint64_t __src = " + Source + "; ";
    Text += "register uint64_t __addr __asm__(\"x0\") = " + Base +
            "; register uint64_t __value __asm__(\"x1\")";
    Base = "__addr";
    if (GCS) {
      Text += " = __src";
      Source = "__value";
    }
    Text += "; ";
  } else if (Result)
    Text += "uint64_t __value; ";
  Text +=
      "__asm__ volatile(\"" + escapeCString(Access.assembly(false)) + "\" : ";
  if (Result)
    Text += "\"=&r\"(__value), ";
  Text += Access.Type == aarch64_linux::LegacyZeroPad ? "\"=&r\"" : "\"=r\"";
  Text += "(__fault) : \"r\"(" + Base + ")";
  if (Access.Op.takesValue())
    Text += ", \"r\"(" + Source + ")";
  Text += " : \"memory\"); ";
  Text += Result ? "((unsigned __int128)__fault << 64) | __value; })"
                 : "__fault; })";
  return Text;
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64LINUXALTERNATIVEC_H
