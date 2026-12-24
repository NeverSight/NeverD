//===- PSXDisc.h - PlayStation disc images --------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The boot file of a PlayStation or PlayStation 2 disc image: the ISO 9660
/// volume whose system identifier is PLAYSTATION, and the file the BOOT or
/// BOOT2 line of its SYSTEM.CNF names, as the console's BIOS finds it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_PSX_PSXDISC_H
#define NEVERD_LOADER_PSX_PSXDISC_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::psx {

struct DiscBoot {
  /// 1 for a PlayStation disc, 2 for a PlayStation 2 disc, by the key that
  /// names the boot file.
  unsigned Console = 1;
  /// The volume identifier, as "SLUS_00770".
  std::string Volume;
  /// The boot file's path on the disc, as "SLUS_007.70".
  std::string Path;
  /// The boot file's bytes.
  std::vector<uint8_t> Bytes;
};

/// Whether \p Bytes hold an ISO 9660 image whose system identifier is
/// PLAYSTATION.
bool hasPlayStationDisc(llvm::ArrayRef<uint8_t> Bytes);

/// The boot file of PlayStation disc image \p Bytes and the console the key
/// naming it is for, as readDiscBoot finds them, without reading the file.
llvm::Expected<DiscBoot> findDiscBoot(llvm::ArrayRef<uint8_t> Bytes);

/// Read the boot file of the disc image \p Bytes: the file the BOOT line of
/// its SYSTEM.CNF names, or the BOOT2 line of a PlayStation 2 disc; a
/// PlayStation disc without SYSTEM.CNF boots PSX.EXE.
llvm::Expected<DiscBoot> readDiscBoot(llvm::ArrayRef<uint8_t> Bytes);

/// Load the boot executable of a PlayStation disc image: a PS-X EXE as the
/// PS-X EXE loader loads it, or the ELF file of a PlayStation 2 disc as the
/// ELF loader does.
class PSXDiscLoader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd::psx

#endif // NEVERD_LOADER_PSX_PSXDISC_H
