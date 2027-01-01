//===- LinuxKernelTypes.h - Kernel type containers -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_LINUXKERNELTYPES_H
#define NEVERD_LOADER_LINUXKERNELTYPES_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>

namespace neverd {
struct BinaryImage;
struct AArch64LinuxKernelMetadata;

namespace linux_arm64 {
/// The sole spelling covering an independently established body (global)
/// or a proven call target or result-storage candidate (global or local).
/// Only a lookup key: never a function root, display name or declaration.
std::string boundedTextLabel(const AArch64LinuxKernelMetadata &Kernel,
                             va_t Address, uint64_t Length, bool AllowLocal);

/// A label can contradict a BTF binding, not establish a function. Look
/// through the original compressed groups, not just their displayed names.
/// Each spelling is valid only during its callback.
void visitTextLabels(const AArch64LinuxKernelMetadata &Kernel,
                     llvm::function_ref<void(va_t, llvm::StringRef)> Visit);
} // namespace linux_arm64

/// A linked Linux kernel or boot image, not user-space ELF or a module
/// whose split BTF requires the exact base kernel.
bool isLinuxKernelTypeImage(const BinaryImage &Image);

/// The allocated .BTF section of vmlinux or the flat arm64 Image that may
/// contain it. The returned view borrows the loaded bytes, never a reopened
/// file.
llvm::Expected<llvm::ArrayRef<uint8_t>>
linuxKernelTypeBytes(const BinaryImage &Image);

/// Borrow a recognized module's .BTF bytes, including non-allocated
/// sections. An absent table returns an empty view. The type reader
/// distinguishes self-contained tables from split ones.
llvm::Expected<llvm::ArrayRef<uint8_t>>
linuxModuleTypeBytes(const BinaryImage &Module);

/// Paired module sections borrow the module's raw bytes. A distilled base
/// maps references into the supplied kernel before importing the split table.
struct LinuxModuleBTFSections {
  llvm::ArrayRef<uint8_t> Split;
  llvm::ArrayRef<uint8_t> Distilled;
};
llvm::Expected<LinuxModuleBTFSections>
linuxModuleBTFSections(const BinaryImage &Module, const BinaryImage &Kernel);

/// A conventional split .BTF from a recognized module. Check the target,
/// kernel release and any shared export versions before using the kernel's
/// type IDs. These checks cannot identify a build uniquely. The caller
/// supplies the module's actual build kernel. Bytes borrow the module file.
llvm::Expected<llvm::ArrayRef<uint8_t>>
linuxModuleTypeBytes(const BinaryImage &Module, const BinaryImage &Kernel);
} // namespace neverd

#endif // NEVERD_LOADER_LINUXKERNELTYPES_H
