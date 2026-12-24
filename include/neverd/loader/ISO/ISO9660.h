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
#include <optional>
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
/// The CD-ROM XA attributes a directory record's system use area gives a
/// file, in its big-endian word.
namespace xa {
inline constexpr uint16_t Mode2 = 0x0800, Form2 = 0x1000, Interleaved = 0x2000,
                          Audio = 0x4000, Directory = 0x8000;
} // namespace xa

struct Entry {
  /// Its name as the tree compares it: without the version, upper case, as
  /// "SYSTEM.CNF".
  std::string Name;
  /// Its name as the record spells it, without the version.
  std::string Identifier;
  /// Its first sector and its length in bytes.
  uint32_t Extent = 0;
  uint32_t Size = 0;
  bool Directory = false;
  /// The file goes on in the next record of its directory (the record's
  /// multi-extent flag).
  bool MoreExtents = false;
  /// The record holds a later part of a file that an earlier record of its
  /// directory begins: it follows a record of the same name that goes on,
  /// the last part's own flag clear.
  bool Continued = false;
  /// The record gives the file a unit size or a gap: its sectors interleave
  /// with those of others.
  bool Interleaved = false;
  /// The CD-ROM XA attributes of the record, when its system use area has
  /// them.
  std::optional<uint16_t> XAAttributes;
};

/// The entries of a volume's tree, each directory before what it holds,
/// with what the walk could not list.
struct Listing {
  struct Item {
    /// From the root, as "/MOVIES/OPENING.STR".
    std::string Path;
    Entry File;
  };
  std::vector<Item> Items;
  std::vector<std::string> Problems;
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
  /// The bytes of file \p File, at most \p MaxBytes of them; an error for
  /// a file whose data is no run of data sectors of its own: one that goes
  /// on in another record, interleaves with others, or is held in CD-ROM XA
  /// Form 2 or CD-DA sectors.
  llvm::Expected<std::vector<uint8_t>> read(const Entry &File,
                                            uint64_t MaxBytes) const;
  /// Why \p File cannot be read as one run of data sectors, or success.
  llvm::Error readable(const Entry &File) const;
  /// The sector bodies of \p File, at most \p MaxBytes of them: 2336 bytes
  /// of each raw sector past its address and mode, the subheader first, as
  /// a stream of CD-ROM XA sectors (audio, video) is kept apart from its
  /// disc. An error for a file \c readable reads, for a directory, a CD-DA
  /// track or a file in more than one record, and for an image that keeps
  /// no raw sectors of Mode 2.
  llvm::Expected<std::vector<uint8_t>> readSectors(const Entry &File,
                                                   uint64_t MaxBytes) const;
  /// Why \p File cannot be read as sector bodies, or success.
  llvm::Error sectorsReadable(const Entry &File) const;
  /// The bytes of \p File where the image holds them in one run, as a
  /// cooked image does; none for a raw image.
  std::optional<llvm::ArrayRef<uint8_t>> span(const Entry &File) const;
  /// Where the data of sector \p Sector starts in the image.
  uint64_t dataOffset(uint32_t Sector) const;

  /// The root directory, and the entries of \p Directory but the records
  /// naming itself and its parent.
  const Entry &root() const { return Root; }
  llvm::Expected<std::vector<Entry>> list(const Entry &Directory) const;
  /// Every entry of the tree from the root, at most \p MaxEntries of them:
  /// no directory twice, none deeper than the path limit, and a directory
  /// that cannot be read a problem of the listing.
  Listing walk(uint32_t MaxEntries) const;

private:
  Disc(llvm::ArrayRef<uint8_t> Bytes, Layout L)
      : Bytes(Bytes), SectorLayout(L) {}
  /// The 2048 bytes of data of sector \p Sector, its checks held.
  llvm::Expected<llvm::ArrayRef<uint8_t>> sector(uint32_t Sector) const;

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
