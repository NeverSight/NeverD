//===- GameBoyAdvance.h - Game Boy Advance cartridges --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_RAW_GAMEBOYADVANCE_H
#define NEVERD_LIB_LOADER_RAW_GAMEBOYADVANCE_H

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>

namespace neverd::gba {

#define NEVERD_GBA_FIELD(Id, Value) inline constexpr uint32_t k##Id = Value;
#include "neverd/loader/Raw/RawFingerprints.def"

/// Whether the header and reset branch establish a linear cartridge image.
/// Homebrew images need not carry the boot logo.
bool hasCartridgeHeader(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::gba

#endif // NEVERD_LIB_LOADER_RAW_GAMEBOYADVANCE_H
