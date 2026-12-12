//===- LinuxKernelTypes.h - Kernel type containers -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_LINUXKERNELTYPES_H
#define NEVERD_LOADER_LINUXKERNELTYPES_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>

namespace neverd {
struct BinaryImage;

/// A linked Linux kernel or boot image, not user-space ELF or a module
/// whose split BTF requires the exact base kernel.
bool isLinuxKernelTypeImage(const BinaryImage &Image);

/// The allocated .BTF section of vmlinux or the flat arm64 Image that may
/// contain it. The returned view borrows the loaded bytes, never a reopened
/// file.
llvm::Expected<llvm::ArrayRef<uint8_t>>
linuxKernelTypeBytes(const BinaryImage &Image);
} // namespace neverd

#endif // NEVERD_LOADER_LINUXKERNELTYPES_H
