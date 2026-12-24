//===- XboxDisc.h - Original Xbox disc images -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The game of an original Xbox disc image: the XDVDFS volume, whose
/// directories are binary trees of names, and its default.xbe, which the
/// console starts. An image holds the volume from its start, as an image
/// of the game partition does, or from the partition's place on the disc,
/// as an image of the whole disc does.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_XBE_XBOXDISC_H
#define NEVERD_LOADER_XBE_XBOXDISC_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::xbe {

/// A file of an XDVDFS volume.
struct DiscFile {
  /// Its name, as the volume spells it.
  std::string Name;
  /// Its first sector from the volume's start and its length in bytes.
  uint32_t Sector = 0;
  uint32_t Size = 0;
  bool Directory = false;
};

struct XboxDisc {
  /// Where the volume starts in the image.
  uint64_t VolumeOffset = 0;
  /// The bytes of its default.xbe.
  std::vector<uint8_t> Game;
};

/// Whether \p Bytes hold an XDVDFS volume descriptor where an image of the
/// game partition or of the whole disc holds it.
bool hasXboxDisc(llvm::ArrayRef<uint8_t> Bytes);

/// Read the default.xbe of the root of the disc image \p Bytes.
llvm::Expected<XboxDisc> readXboxDisc(llvm::ArrayRef<uint8_t> Bytes);

/// The entries of an Xbox disc's tree, each directory before what it holds
/// and each directory's entries by name, with what the walk could not list.
struct DiscListing {
  struct Item {
    /// From the root, as "/media/intro.xmv".
    std::string Path;
    DiscFile File;
  };
  /// Where the volume starts in the image.
  uint64_t VolumeOffset = 0;
  std::vector<Item> Items;
  std::vector<std::string> Problems;
};

/// Every entry of the volume's tree, at most \p MaxEntries of them: no
/// directory twice, none deeper than the path limit, and a directory table
/// that cannot be read a problem of the listing.
llvm::Expected<DiscListing> listXboxDisc(llvm::ArrayRef<uint8_t> Bytes,
                                         uint32_t MaxEntries);

/// The bytes of file \p File of the volume at \p VolumeOffset; an error for
/// a directory or for a file that runs past the image.
llvm::Expected<llvm::ArrayRef<uint8_t>>
xboxDiscFile(llvm::ArrayRef<uint8_t> Bytes, uint64_t VolumeOffset,
             const DiscFile &File);

/// Load the default.xbe of an original Xbox disc image as the XBE loader
/// loads it.
class XboxDiscLoader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd::xbe

#endif // NEVERD_LOADER_XBE_XBOXDISC_H
