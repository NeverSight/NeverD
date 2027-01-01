//===- AArch64SystemRegister.h - C system register operands -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SYSTEMREGISTER_H
#define NEVERD_LIB_BACKEND_C_RENDER_ARM_AARCH64SYSTEMREGISTER_H

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSwitch.h"

#include <string>

namespace neverd {

/// The input to SYS and its aliases is an Xt, including when constant
/// propagation exposes an untyped C literal such as zero.
inline std::string aarch64SystemInput(llvm::StringRef Mnemonic,
                                      const std::string &Input) {
  if (llvm::StringSwitch<bool>(Mnemonic)
          .Cases({"sys", "tlbi", "dc", "ic", "at", "trcit"}, true)
          .Default(false))
    return "\"r\"((uint64_t)(" + Input + "))";
  return "\"r\"(" + Input + ")";
}

/// ACLE interprets names shared with PSTATE fields as MSR (immediate),
/// even for a register operand. Use the architectural register spelling
/// only at the C boundary. Keep the listing, MRS and immediate MSR intact.
inline llvm::StringRef aarch64ACLEWriteRegister(llvm::StringRef Name) {
  return llvm::StringSwitch<llvm::StringRef>(Name)
      .Case("spsel", "s3_0_c4_c2_0")
      .Case("pan", "s3_0_c4_c2_3")
      .Case("uao", "s3_0_c4_c2_4")
      .Case("allint", "s3_0_c4_c3_0")
      .Case("pm", "s3_0_c4_c3_1")
      .Case("dit", "s3_3_c4_c2_5")
      .Case("ssbs", "s3_3_c4_c2_6")
      .Case("tco", "s3_3_c4_c2_7")
      .Default(Name);
}

} // namespace neverd

#endif
