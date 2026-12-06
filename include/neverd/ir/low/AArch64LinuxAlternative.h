//===- AArch64LinuxAlternative.h - arm64 Linux alternative edges -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_AARCH64LINUXALTERNATIVE_H
#define NEVERD_IR_LOW_AARCH64LINUXALTERNATIVE_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

#include <vector>

namespace neverd {
struct AArch64LinuxAlternative;
struct AArch64LinuxJumpLabel;
struct BinaryImage;
struct LowOp;

llvm::ArrayRef<AArch64LinuxAlternative>
aarch64LinuxAlternativesFrom(const BinaryImage &Image, va_t Address);

bool aarch64LinuxAlternativeIsCurrent(const BinaryImage &Image,
                                      const AArch64LinuxAlternative &Alt);

/// Select the patched path. The normal-byte effects follow the guard in the
/// same execution unit and are materialized before SSA.
void liftLinuxAlternative(const AArch64LinuxAlternative &Alt,
                          std::vector<LowOp> &Ops);

llvm::ArrayRef<AArch64LinuxJumpLabel>
aarch64LinuxJumpLabelsFrom(const BinaryImage &Image, va_t Address);

bool aarch64LinuxJumpLabelIsCurrent(const BinaryImage &Image,
                                    const AArch64LinuxJumpLabel &Label);

void liftLinuxJumpLabel(const AArch64LinuxJumpLabel &Label,
                        std::vector<LowOp> &Ops);

/// Keep replacement instruction provenance and map local transfers to the
/// stored copy. The decoder has already evaluated PC-relative values and LR
/// at the original runtime site.
void bindLinuxAlternativeInstruction(const AArch64LinuxAlternative &Alt,
                                     va_t Storage, std::vector<LowOp> &Ops);

/// Read the unpatched direct branch/NOP selector in the instruction listing.
void liftLinuxAlternativeBranch(const BinaryImage &Image, va_t Site,
                                std::vector<LowOp> &Ops);

} // namespace neverd

#endif // NEVERD_IR_LOW_AARCH64LINUXALTERNATIVE_H
