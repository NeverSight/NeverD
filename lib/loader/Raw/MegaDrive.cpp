//===- MegaDrive.cpp - Linear Mega Drive cartridge placement ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Validate the linear ROM layout and locate 68000 exception handlers.
//===----------------------------------------------------------------------===//

#include "MegaDrive.h"

#include "llvm/Support/Endian.h"

namespace neverd::mega_drive {

namespace {

bool programAddress(llvm::ArrayRef<uint8_t> Bytes, uint32_t Address) {
  return !(Address & 1) && Address >= kProgram && Address < Bytes.size() &&
         Bytes.size() - Address >= sizeof(uint16_t);
}

} // namespace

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
  const auto Entry = Read(kResetVector);
  if (!programAddress(Bytes, Entry) || (Read(0) & 1))
    return Header{0, "invalid Mega Drive reset vectors"};
  return Header{Entry, {}};
}

std::map<va_t, unsigned> readHandlers(llvm::ArrayRef<uint8_t> Bytes) {
  std::map<va_t, unsigned> Handlers;
  if (Bytes.size() < kProgram)
    return Handlers;
  const auto Collect = [&](unsigned First, unsigned Last) {
    for (unsigned V = First; V <= Last; ++V) {
      const auto Address =
          llvm::support::endian::read32be(Bytes.data() + V * sizeof(uint32_t));
      if (programAddress(Bytes, Address))
        Handlers.try_emplace(Address, V);
    }
  };
#define NEVERD_MEGA_DRIVE_VECTOR_RANGE(First, Last)                            \
  static_assert(((Last) + 1) * sizeof(uint32_t) <= kSystem);                   \
  Collect(First, Last);
#include "neverd/loader/Raw/RawFingerprints.def"
  return Handlers;
}

} // namespace neverd::mega_drive
