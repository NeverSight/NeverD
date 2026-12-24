//===- HybridTransfer.h - x64 code entering ARM64EC code -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Where x64 code of a hybrid PE image's x64 view goes on in the image's
/// ARM64EC code, as an x64 thunk does to the function it stands for:
/// discovery, the fast route and both C routes take such a jump for one to
/// a function of the image's other view.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_HYBRIDTRANSFER_H
#define NEVERD_LOADER_COFF_HYBRIDTRANSFER_H

#include "neverd/Common.h"
#include "neverd/loader/BinaryImage.h"

namespace neverd::coff_loader {

/// Whether x64 code of a hybrid PE image read as its x64 view, jumping to
/// \p Target, goes on in a function of the image's ARM64EC code: the system
/// enters ARM64EC code from x64 code by the entry thunk of the function
/// there. No other code of the image's other view is such a destination:
/// its ARM64 code is not entered from x64 code, nor its x64 code from the
/// AArch64 view's.
inline bool entersARM64EC(const BinaryImage &Image, va_t Target) {
  if (Image.Arch != Arch::X64)
    return false;
  const HybridCodeRange *Range = Image.foreignHybridCodeAt(Target);
  return Range && Range->Kind == HybridCodeKind::Arm64EC;
}

/// The name of code of \p Kind in a hybrid PE image.
inline const char *hybridCodeName(HybridCodeKind Kind) {
  switch (Kind) {
  case HybridCodeKind::Arm64:
    return "ARM64";
  case HybridCodeKind::Arm64EC:
    return "ARM64EC";
  case HybridCodeKind::Amd64:
    return "x64";
  }
  return "unknown";
}

} // namespace neverd::coff_loader

#endif // NEVERD_LOADER_COFF_HYBRIDTRANSFER_H
