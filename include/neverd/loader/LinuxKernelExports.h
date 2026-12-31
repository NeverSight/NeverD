//===- LinuxKernelExports.h - Linux kernel export tables --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LOADER_LINUXKERNELEXPORTS_H
#define NEVERD_LOADER_LINUXKERNELEXPORTS_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <optional>
#include <string>
#include <vector>

namespace neverd {
struct BinaryImage;
struct Section;

/// A zero-based x86-64 per-CPU segment contains offsets, not guest pointers.
/// LoadAddress is the linked address of the initial bytes before SMP setup.
struct LinuxX86PerCPU {
  const Segment *Storage;
  va_t LoadAddress;
};
std::optional<LinuxX86PerCPU> linuxX86PerCPU(const BinaryImage &Image);

/// Borrowed from a linked kernel. A table entry alone does not establish a
/// function type, accessible RAM, a live driver or a per-CPU base.
struct LinuxKernelExport {
  llvm::StringRef Name;
  va_t Address;
  std::optional<uint32_t> Version;
  /// Empty for an unqualified export or a zero assembly namespace field.
  llvm::StringRef Namespace = {};
};

/// Read both ordered tables as a unit, with matching __kcrctab entries when
/// available. An absent, malformed or ambiguous table supplies no bindings.
/// String views remain valid for the lifetime of the unmodified image.
std::vector<LinuxKernelExport> linuxKernelExports(const BinaryImage &Image);

/// Flat arm64 kernels without a native export directory can answer explicit
/// queries with corroborating kallsyms text evidence and executable bytes.
/// These labels do not become automatic function roots or PE exports.
std::vector<LinuxKernelExport>
linuxArm64TextExports(const BinaryImage &Image,
                      std::optional<va_t> Address = std::nullopt);

/// Explicit name lookups can also use a uniquely defined BTF function
/// at a unique global kallsyms text label. Entries borrow the image's BTF
/// string table and do not participate in module import resolution.
struct LinuxKernelTextDefinition {
  llvm::StringRef Name;
  va_t Address;
};
std::vector<LinuxKernelTextDefinition>
linuxArm64TextDefinitions(const BinaryImage &Image,
                          std::optional<va_t> Address = std::nullopt);

/// Replace a synthetic display name for a single explicitly selected
/// function. Prefer a unique verified export. In its absence require a
/// unique corroborated definition. Leave the image and symbols unchanged.
void nameSelectedKernelFunction(const BinaryImage &Image, va_t Address,
                                std::string &Name);

/// Read the module's own exports at its static analysis addresses. Require
/// local relocations for both the value and name of every ET_REL entry.
std::vector<LinuxKernelExport>
linuxModuleImageExports(const BinaryImage &Image);

/// For ET_REL the owning linker provides section addresses and bytes after
/// its relocations. Returned names borrow those bytes, never the original
/// file's relocation placeholders.
struct LinuxExportRegion {
  va_t VA = 0;
  llvm::ArrayRef<uint8_t> Bytes;
};
using LinuxExportReader =
    llvm::function_ref<LinuxExportRegion(const Section &)>;
std::vector<LinuxKernelExport> linuxModuleExports(const BinaryImage &Image,
                                                  LinuxExportReader Read);
} // namespace neverd

#endif // NEVERD_LOADER_LINUXKERNELEXPORTS_H
