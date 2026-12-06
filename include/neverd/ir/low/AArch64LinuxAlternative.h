//===- AArch64LinuxAlternative.h - arm64 Linux alternative edges -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_AARCH64LINUXALTERNATIVE_H
#define NEVERD_IR_LOW_AARCH64LINUXALTERNATIVE_H

#include "neverd/Common.h"

#include <capstone/aarch64.h>
#include <vector>

namespace neverd {
struct BinaryImage;
struct LowOp;

/// A decoded word at which a verified single-branch alternative can apply.
constexpr bool isLinuxAlternativeBranchOpcode(uint32_t Opcode) {
  return Opcode == AARCH64_INS_B || Opcode == AARCH64_INS_HINT ||
         Opcode == AARCH64_INS_ALIAS_NOP;
}

/// Project a patch site from the image's Linux metadata into ordinary LowIR.
void liftLinuxAlternativeBranch(const BinaryImage &Image, va_t Site,
                                std::vector<LowOp> &Ops);
} // namespace neverd

#endif // NEVERD_IR_LOW_AARCH64LINUXALTERNATIVE_H
