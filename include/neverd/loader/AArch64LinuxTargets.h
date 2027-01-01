//===- AArch64LinuxTargets.h - Incoming kernel transfers -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXTARGETS_H
#define NEVERD_LOADER_AARCH64LINUXTARGETS_H

#include "neverd/loader/AArch64LinuxKernel.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::linux_arm64 {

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
