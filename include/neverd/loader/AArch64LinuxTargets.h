//===- AArch64LinuxTargets.h - Kernel control transfers --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXTARGETS_H
#define NEVERD_LOADER_AARCH64LINUXTARGETS_H

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"

#include <cstdint>

namespace neverd::linux_arm64 {

/// Return-stack maintenance uses BL to the following instruction, not
/// calls to independent functions. Match the complete signed sequence,
/// including at least two links and a restore from the saved register.
inline bool signedLinkChain(const uint8_t *Code, uint64_t Size) {
  if (Size < 7 * 4 || Size % 4)
    return false;
  const auto First = readLE<uint32_t>(Code);
  const auto Save = readLE<uint32_t>(Code + 4);
  const auto Temp = Save & 31;
  if (!AArch64SignLR.matches(First) || Temp >= 30 ||
      Save != (0xaa1e03e0u | Temp) ||
      readLE<uint32_t>(Code + Size - 12) != (0xaa0003feu | Temp << 16) ||
      readLE<uint32_t>(Code + Size - 8) != (First | 0x80u) ||
      readLE<uint32_t>(Code + Size - 4) != 0xd65f03c0)
    return false;
  for (uint64_t I = 8; I < Size - 12; I += 4)
    if (readLE<uint32_t>(Code + I) != 0x94000001) // bl .+4
      return false;
  return true;
}

/// Check inbound edges regardless of the source function. The tables are
/// ordered by site, not target; reserve this scan for verified candidates.
/// A single patched branch is stored on its alternative, not in the list
/// of transfers decoded from multi-instruction replacements.
inline bool hasMetadataTarget(const AArch64LinuxKernelMetadata &K, va_t Begin,
                              va_t End) {
  const auto inside = [=](va_t PC) { return Begin <= PC && PC < End; };
  const auto enters = [&](const auto &J) { return inside(J.Target); };
  return llvm::any_of(K.JumpLabels, enters) ||
         llvm::any_of(K.Alternatives,
                      [&](const auto &A) { return inside(A.DirectTarget); }) ||
         llvm::any_of(K.ReplacementTransfers, enters) ||
         llvm::any_of(K.ExceptionSites,
                      [&](const auto &Site) { return inside(Site.Fixup); });
}

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXTARGETS_H
