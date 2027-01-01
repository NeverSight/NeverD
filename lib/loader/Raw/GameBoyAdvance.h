//===- GameBoyAdvance.h - Game Boy Advance cartridges --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_RAW_GAMEBOYADVANCE_H
#define NEVERD_LIB_LOADER_RAW_GAMEBOYADVANCE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::gba {

#define NEVERD_GBA_FIELD(Id, Value) inline constexpr uint32_t k##Id = Value;
#include "neverd/loader/Raw/RawFingerprints.def"

/// Destination of the ARM reset branch in a validated linear cartridge.
/// Homebrew images need not carry the boot logo.
std::optional<uint32_t> resetTarget(llvm::ArrayRef<uint8_t> Bytes);

struct Region {
  llvm::StringRef Name;
  size_t Offset;
  size_t Size;
  bool Executable;
};

/// File and virtual offsets for a validated, linearly mapped cartridge.
std::array<Region, 3> regions(size_t Size);

struct Multiboot {
  uint32_t CodeOffset;
  llvm::StringRef Diagnostic;
};

/// Check a header in a caller-selected work RAM mapping. A recognized boot
/// branch must reach code in the same image.
std::optional<Multiboot> readMultiboot(llvm::ArrayRef<uint8_t> Bytes,
                                       uint64_t EntryOffset);

/// Regions of a validated download, including the BIOS-written boot data.
std::array<Region, 4> multibootRegions(size_t Size, size_t CodeOffset);

} // namespace neverd::gba

#endif // NEVERD_LIB_LOADER_RAW_GAMEBOYADVANCE_H
