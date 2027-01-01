//===- LinuxBoot.h - Linux kernel boot containers ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The outer bytes of a boot image or compressed Linux module. The inner
/// ELF, PE or raw loader owns the address space.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_LINUXBOOT_H
#define NEVERD_LOADER_LINUXBOOT_H

#include "neverd/loader/Loader.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

/// Declared by the module itself. Views borrow the unmodified ELF section.
/// A missing dependency record is distinct from a declared empty list.
struct LinuxModuleInfo {
  llvm::StringRef Name, VersionMagic, Description, SourceVersion;
  std::optional<llvm::StringRef> Dependencies;
  uint32_t AliasCount = 0, FirmwareCount = 0;
};

/// Require both a writable module descriptor and terminated version metadata.
std::optional<LinuxModuleInfo> linuxModuleInfo(const BinaryImage &Image);

/// A nonempty NUL-delimited .modinfo record. Text borrows the image's
/// section data. FileOffset is relative to the uncompressed ELF.
struct LinuxModuleRecord {
  uint64_t FileOffset;
  llvm::StringRef Text;
};
llvm::Expected<std::vector<LinuxModuleRecord>>
linuxModuleRecords(const BinaryImage &Image);

struct LinuxKernelContainer {
  bool IsModule = false;
  bool UnifiedKernelImage = false;
  bool EFIZboot = false;
  std::optional<uint32_t> AndroidHeaderVersion;
  std::optional<uint16_t> X86Protocol;
  std::string Compression;
  uint64_t PayloadOffset = 0, PayloadSize = 0, KernelSize = 0;
  std::array<uint8_t, 32> KernelSHA256{};
  /// Single-profile UKI .initrd, relative to the original input. Excludes
  /// PE alignment padding. Zero size means no selected ramdisk.
  uint64_t InitrdOffset = 0, InitrdSize = 0;
};

/// Fields of an arm64 Image boot header, independent of the storage wrapper.
/// PageSize is absent when the kernel did not specify its translation granule.
struct LinuxArm64ImageHeader {
  uint64_t TextOffset, ImageSize, Flags;
  std::optional<uint32_t> PageSize;
  bool bigEndian() const { return Flags & 1; }
  bool nearDRAMBase() const { return !(Flags & 8); }
};

/// Requires a sized flat or EFI Image. Older headers without an image size
/// do not define the byte order of the text offset.
std::optional<LinuxArm64ImageHeader>
linuxArm64ImageHeader(const BinaryImage &Image);

class LinuxBootLoader final : public Loader {
public:
  /// A standalone stream must identify an arm64 Image or a possible ELF
  /// module. The loader subsequently verifies the module metadata.
  static bool recognizes(llvm::ArrayRef<uint8_t> Bytes);
  static LoadCandidate identify(llvm::ArrayRef<uint8_t> Bytes);
  /// The inner file for object readers, without building a linked image.
  /// Empty for an invalid wrapper, a non-module object or a non-ELF kernel.
  static std::vector<uint8_t> elfPayload(llvm::ArrayRef<uint8_t> Bytes);
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd

#endif // NEVERD_LOADER_LINUXBOOT_H
