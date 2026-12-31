//===- MegaDrive.cpp - Linear Mega Drive cartridge placement ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Validate the linear ROM layout and locate 68000 exception handlers.
//===----------------------------------------------------------------------===//

#include "MegaDrive.h"

#include "M68KVectorTable.h"

#include "llvm/Support/Endian.h"

namespace neverd::mega_drive {

static_assert(kSystem == m68k::vectors::kTableSize);

std::optional<Header> readHeader(llvm::ArrayRef<uint8_t> Bytes) {
  // The system field follows the vector table. Require the full field,
  // not just "SEGA", which is shared with other cartridge formats.
  if (Bytes.size() < kSystem + kSystemBytes)
    return std::nullopt;
  const auto System = llvm::toStringRef(Bytes.slice(kSystem, kSystemBytes))
                          .rtrim(llvm::StringRef(" \0", 2));
  if (System != "SEGA MEGA DRIVE" && System != "SEGA GENESIS" &&
      System != "SEGA MEGADRIVE")
    return std::nullopt;
  if (Bytes.size() < kProgram + sizeof(uint16_t))
    return Header{0, "truncated Mega Drive cartridge"};
  if (Bytes.size() > kLinearBytes || Bytes.size() % sizeof(uint16_t))
    return Header{0, "unsupported Mega Drive cartridge size"};

  // The ROM end is inclusive. Do not silently treat a banked, padded
  // or truncated image as a flat mapping of the file.
  const auto Read = [&](uint32_t Offset) {
    return llvm::support::endian::read32be(Bytes.data() + Offset);
  };
  if (Read(kROMStart) != 0 || Read(kROMEnd) != Bytes.size() - 1)
    return Header{0, "Mega Drive ROM range does not match the file"};
  const auto Entry = m68k::vectors::readReset(Bytes, 0, kProgram);
  if (!Entry)
    return Header{0, "invalid Mega Drive reset vectors"};
  return Header{*Entry, {}};
}

} // namespace neverd::mega_drive
