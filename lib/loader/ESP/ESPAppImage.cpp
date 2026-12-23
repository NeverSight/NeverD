//===- ESPAppImage.cpp - Espressif app images -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The app image format of Espressif's chips, as their documentation of the
/// firmware image format gives it: an 8-byte header, a 16-byte extended
/// header, the segments, a checksum byte that ends a 16-byte block and an
/// optional SHA-256 digest. The memory maps are those of the chips'
/// technical reference manuals.
//===----------------------------------------------------------------------===//

#include "neverd/loader/ESP/ESPAppImage.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace neverd::esp {
namespace {

constexpr uint8_t kMagic = 0xE9;
constexpr unsigned kHeaderBytes = 24;
constexpr unsigned kSegmentHeaderBytes = 8;
constexpr unsigned kMaxSegments = 16;
// The extended header's fields, by their offsets from the image's start.
constexpr unsigned kEntryAt = 4;
constexpr unsigned kChipAt = 12;
constexpr unsigned kReservedAt = 19;
constexpr unsigned kReservedBytes = 4;
constexpr unsigned kDigestFlagAt = 23;
constexpr uint8_t kChecksumSeed = 0xEF;
constexpr unsigned kDigestBytes = 32;
// The app's description at the start of its read-only data.
constexpr uint32_t kDescriptionMagic = 0xABCD5432;
// esptool aligns a segment the chip maps from flash to the MMU's page by a
// segment of padding before it, at a load address below this, which the
// bootloader checksums and does not load.
constexpr uint32_t kPaddingEnd = 0x10000;
constexpr unsigned kDescriptionVersionAt = 16;
constexpr unsigned kDescriptionProjectAt = 48;
constexpr unsigned kDescriptionTextBytes = 32;

struct Region {
  uint32_t Begin, End;
  Memory Kind;
  /// Code memory that the chip also maps for constants.
  bool AlsoConstants = false;
};

// Where a chip's bootloader can load a segment: its internal RAM on the
// data and instruction buses, the flash it maps for code and for constants,
// and the RTC memories.
constexpr Region kESP32[] = {
    {0x3F400000, 0x3F800000, Memory::Constant},
    {0x3FF80000, 0x3FF82000, Memory::Data},
    {0x3FFAE000, 0x40000000, Memory::Data},
    {0x40070000, 0x400C0000, Memory::Code},
    {0x400C0000, 0x400C2000, Memory::Code},
    {0x400C2000, 0x40C00000, Memory::Code},
    {0x50000000, 0x50002000, Memory::Data},
};
constexpr Region kESP32S2[] = {
    {0x3F000000, 0x3F400000, Memory::Constant},
    {0x3FF9E000, 0x3FFA0000, Memory::Data},
    {0x3FFB0000, 0x40000000, Memory::Data},
    {0x40020000, 0x40070000, Memory::Code},
    {0x40070000, 0x40072000, Memory::Code},
    {0x40080000, 0x40800000, Memory::Code},
    {0x50000000, 0x50002000, Memory::Data},
};
constexpr Region kESP32S3[] = {
    {0x3C000000, 0x3E000000, Memory::Constant},
    {0x3FC88000, 0x3FD00000, Memory::Data},
    {0x40370000, 0x403E0000, Memory::Code},
    {0x42000000, 0x44000000, Memory::Code},
    {0x50000000, 0x50002000, Memory::Data},
    {0x600FE000, 0x60100000, Memory::Data},
};
// The RISC-V chips. The ESP32-C3 and ESP32-C2 reach their internal RAM at
// one address on each bus; the RTC memory of the ESP32-C3 is one range for
// both.
constexpr Region kESP32C3[] = {
    {0x3C000000, 0x3C800000, Memory::Constant},
    {0x3FC80000, 0x3FCE0000, Memory::Data},
    {0x4037C000, 0x403E0000, Memory::Code},
    {0x42000000, 0x42800000, Memory::Code},
    {0x50000000, 0x50002000, Memory::SharedRAM},
};
constexpr Region kESP32C2[] = {
    {0x3C000000, 0x3C400000, Memory::Constant},
    {0x3FCA0000, 0x3FCE0000, Memory::Data},
    {0x4037C000, 0x403C0000, Memory::Code},
    {0x42000000, 0x42400000, Memory::Code},
};
// The ESP32-C6 and ESP32-H2 map their flash for code and for constants at
// the same addresses, and reach their RAM at one address from both buses.
constexpr Region kESP32C6[] = {
    {0x40800000, 0x40880000, Memory::SharedRAM},
    {0x42000000, 0x43000000, Memory::Code, true},
    {0x50000000, 0x50004000, Memory::SharedRAM},
};

struct Chip {
  uint16_t ID;
  const char *Name;
  Cores Set;
  llvm::ArrayRef<Region> Map;
};

constexpr Chip kChips[] = {
    {0, "ESP32", Cores::Xtensa, kESP32},
    {2, "ESP32-S2", Cores::Xtensa, kESP32S2},
    {5, "ESP32-C3", Cores::RV32IMC, kESP32C3},
    {9, "ESP32-S3", Cores::Xtensa, kESP32S3},
    {12, "ESP32-C2", Cores::RV32IMC, kESP32C2},
    {13, "ESP32-C6", Cores::RV32IMAC, kESP32C6},
    {16, "ESP32-H2", Cores::RV32IMAC, kESP32C6},
};

const Chip *chip(uint16_t ID) {
  for (const Chip &C : kChips)
    if (C.ID == ID)
      return &C;
  return nullptr;
}

llvm::ArrayRef<Region> memoryMap(uint16_t ID) {
  const Chip *C = chip(ID);
  return C ? C->Map : llvm::ArrayRef<Region>();
}

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "ESP app image: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

uint32_t word(llvm::ArrayRef<uint8_t> Bytes, size_t At) {
  return llvm::support::endian::read32le(Bytes.data() + At);
}

std::string text(llvm::ArrayRef<uint8_t> Bytes) {
  std::string Out;
  for (uint8_t Byte : Bytes) {
    if (!Byte)
      break;
    if (!llvm::isPrint(Byte))
      return {};
    Out.push_back(static_cast<char>(Byte));
  }
  return Out;
}

} // namespace

const char *chipName(uint16_t ID) {
  const Chip *C = chip(ID);
  return C ? C->Name : "";
}

Cores coresOf(uint16_t ID) {
  const Chip *C = chip(ID);
  return C ? C->Set : Cores::Xtensa;
}

bool hasAppImageHeader(llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.size() < kHeaderBytes || Bytes[0] != kMagic || !Bytes[1] ||
      Bytes[1] > kMaxSegments || Bytes[kDigestFlagAt] > 1)
    return false;
  const uint16_t Chip = llvm::support::endian::read16le(&Bytes[kChipAt]);
  if (memoryMap(Chip).empty())
    return false;
  return std::all_of(Bytes.begin() + kReservedAt,
                     Bytes.begin() + kReservedAt + kReservedBytes,
                     [](uint8_t Byte) { return Byte == 0; });
}

llvm::Expected<AppImage> readAppImage(llvm::ArrayRef<uint8_t> Bytes) {
  if (!hasAppImageHeader(Bytes))
    return failure("the file does not start with the header of an image "
                   "for a chip the reader takes");
  AppImage Image;
  Image.Chip = llvm::support::endian::read16le(&Bytes[kChipAt]);
  Image.Entry = word(Bytes, kEntryAt);
  Image.DigestAppended = Bytes[kDigestFlagAt] == 1;
  const llvm::ArrayRef<Region> Map = memoryMap(Image.Chip);
  uint8_t Checksum = kChecksumSeed;
  size_t At = kHeaderBytes;
  for (unsigned K = 0; K < Bytes[1]; ++K) {
    if (Bytes.size() - At < kSegmentHeaderBytes)
      return failure("segment " + llvm::Twine(K) +
                     "'s header runs past the end of the file");
    Segment S;
    S.Address = word(Bytes, At);
    S.Size = word(Bytes, At + 4);
    At += kSegmentHeaderBytes;
    S.FileOffset = static_cast<uint32_t>(At);
    if (S.Size > Bytes.size() - At)
      return failure("segment " + llvm::Twine(K) + " at " + hex(S.Address) +
                     " runs past the end of the file");
    const uint64_t End = uint64_t(S.Address) + S.Size;
    if (End <= kPaddingEnd) {
      for (uint8_t Byte : Bytes.slice(At, S.Size))
        Checksum ^= Byte;
      At += S.Size;
      continue;
    }
    const Region *Home = nullptr;
    for (const Region &R : Map)
      if (S.Address >= R.Begin && End <= R.End)
        Home = &R;
    if (!Home)
      return failure("segment " + llvm::Twine(K) + " at " + hex(S.Address) +
                     " lies outside the " + chipName(Image.Chip) + "'s memory");
    for (const Segment &Other : Image.Segments)
      if (S.Address < uint64_t(Other.Address) + Other.Size &&
          Other.Address < End)
        return failure("segment " + llvm::Twine(K) + " at " + hex(S.Address) +
                       " lies over another");
    S.Kind = Home->Kind;
    // Where the chip maps its flash for code and for constants at the same
    // addresses, the segment the app's description starts holds constants:
    // the bootloader reads the description there.
    if (Home->AlsoConstants &&
        S.Size >= kDescriptionProjectAt + kDescriptionTextBytes &&
        word(Bytes, At) == kDescriptionMagic)
      S.Kind = Memory::Constant;
    for (uint8_t Byte : Bytes.slice(At, S.Size))
      Checksum ^= Byte;
    At += S.Size;
    if (S.Size)
      Image.Segments.push_back(S);
  }
  // The checksum is the last byte of a 16-byte block.
  const size_t ChecksumAt = (At | 15);
  if (ChecksumAt >= Bytes.size())
    return failure("the checksum lies past the end of the file");
  if (Bytes[ChecksumAt] != Checksum)
    return failure("the checksum " + hex(Bytes[ChecksumAt]) +
                   " is not the segments' " + hex(Checksum));
  if (Image.DigestAppended) {
    const size_t DigestAt = ChecksumAt + 1;
    if (Bytes.size() - DigestAt < kDigestBytes)
      return failure("the SHA-256 digest runs past the end of the file");
    const std::array<uint8_t, 32> Digest =
        llvm::SHA256::hash(Bytes.take_front(DigestAt));
    if (!std::equal(Digest.begin(), Digest.end(), Bytes.begin() + DigestAt))
      return failure("the SHA-256 digest is not the image's");
  }
  if (!llvm::any_of(Image.Segments, [&](const Segment &S) {
        return (S.Kind == Memory::Code || S.Kind == Memory::SharedRAM) &&
               Image.Entry >= S.Address && Image.Entry - S.Address < S.Size;
      }))
    return failure("the entry " + hex(Image.Entry) +
                   " lies in no segment of code");
  // The app's description: its magic, then its version and project name.
  for (const Segment &S : Image.Segments)
    if (S.Kind == Memory::Constant &&
        S.Size >= kDescriptionProjectAt + kDescriptionTextBytes &&
        word(Bytes, S.FileOffset) == kDescriptionMagic) {
      const auto Field = [&](unsigned Offset) {
        return text(Bytes.slice(S.FileOffset + Offset, kDescriptionTextBytes));
      };
      Image.Version = Field(kDescriptionVersionAt);
      Image.Project = Field(kDescriptionProjectAt);
      break;
    }
  return Image;
}

bool isAppImage(llvm::ArrayRef<uint8_t> Bytes) {
  if (!hasAppImageHeader(Bytes))
    return false;
  llvm::Expected<AppImage> Image = readAppImage(Bytes);
  if (Image)
    return true;
  llvm::consumeError(Image.takeError());
  return false;
}

} // namespace neverd::esp
