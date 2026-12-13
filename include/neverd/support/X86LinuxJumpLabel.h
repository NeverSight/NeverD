//===- X86LinuxJumpLabel.h - x86 Linux patch widths -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_X86LINUXJUMPLABEL_H
#define NEVERD_SUPPORT_X86LINUXJUMPLABEL_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

namespace neverd {

// Linux arch/x86/include/asm/nops.h. The i386 forms are register identities,
// not generic x86 NOPs that the decoder can discard.
inline llvm::ArrayRef<uint8_t> x86LinuxLabelNop(Arch A, unsigned Size) {
  static constexpr uint8_t Short32[] = {0x89, 0xf6};
  static constexpr uint8_t Short64[] = {0x66, 0x90};
  static constexpr uint8_t Near32[] = {0x3e, 0x8d, 0x74, 0x26, 0x00};
  static constexpr uint8_t Near64[] = {0x0f, 0x1f, 0x44, 0x00, 0x00};
  if (Size == 2)
    return A == Arch::X64 ? llvm::ArrayRef(Short64) : llvm::ArrayRef(Short32);
  if (Size == 5)
    return A == Arch::X64 ? llvm::ArrayRef(Near64) : llvm::ArrayRef(Near32);
  return {};
}

} // namespace neverd

#endif // NEVERD_SUPPORT_X86LINUXJUMPLABEL_H
