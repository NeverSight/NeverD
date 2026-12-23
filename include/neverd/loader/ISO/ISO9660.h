//===- ISO9660.h - ISO 9660 disc images -----------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the files of an ISO 9660 disc image: an image of 2048-byte sectors,
/// as an .iso file holds them, or of the 2352-byte sectors a CD holds, as a
/// raw .bin file does, of Mode 1 or of Mode 2 Form 1. Each raw sector's
/// sync pattern, address and error-detection code must hold. The reader
/// reads the primary volume descriptor and its directory tree.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ISO_ISO9660_H
#define NEVERD_LOADER_ISO_ISO9660_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::iso9660 {

/// How an image holds its sectors.
enum class Layout : uint8_t {
  /// 2048 bytes of data a sector.
  Cooked,
  /// 2352-byte sectors of Mode 1: sync, address and mode, 2048 bytes of
  /// data, then the error-detection and -correction codes.
  RawMode1,
  /// 2352-byte sectors of Mode 2, whose files are in Form 1: sync, address
  /// and mode, a subheader, 2048 bytes of data and the codes.
  RawMode2,
};

/// A file or directory of the tree.
struct Entry {
  /// Its name without the version, as "SYSTEM.CNF".
  std::string Name;
  /// Its first sector and its length in bytes.
  uint32_t Extent = 0;
  uint32_t Size = 0;
  bool Directory = false;
};

class Disc {
public:
  /// Read the volume descriptor of \p Bytes, which the returned disc reads
  /// its sectors from and must outlive it.
  static llvm::Expected<Disc> open(llvm::ArrayRef<uint8_t> Bytes);

  Layout layout() const { return SectorLayout; }
  /// The system and volume identifiers, without their padding.
  llvm::StringRef system() const { return System; }
  llvm::StringRef volume() const { return Volume; }

  /// The entry at \p Path, its names parted by '\\' or '/' from the root,
  /// compared without case and without the version a name may carry.
  llvm::Expected<Entry> find(llvm::StringRef Path) const;
  /// The bytes of file \p File, at most \p MaxBytes of them.
  llvm::Expected<std::vector<uint8_t>> read(const Entry &File,
                                            uint64_t MaxBytes) const;

private:
  Disc(llvm::ArrayRef<uint8_t> Bytes, Layout L)
      : Bytes(Bytes), SectorLayout(L) {}
  /// The 2048 bytes of data of sector \p Sector, its checks held.
  llvm::Expected<llvm::ArrayRef<uint8_t>> sector(uint32_t Sector) const;
  llvm::Expected<std::vector<Entry>> list(const Entry &Directory) const;

  llvm::ArrayRef<uint8_t> Bytes;
  Layout SectorLayout;
  std::string System, Volume;
  Entry Root;
};

/// Whether \p Bytes hold a primary volume descriptor where an image of
/// either sector size holds its sixteenth sector.
bool hasVolumeDescriptor(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::iso9660

#endif // NEVERD_LOADER_ISO_ISO9660_H
