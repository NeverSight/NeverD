//===- ISO9660.cpp - ISO 9660 disc images ---------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The volume structure of ECMA-119 (ISO 9660) and the sector formats of
/// ECMA-130 and of the CD-ROM XA extension: where a sector's data lies, the
/// sync pattern and address that start a raw sector, and the error-detection
/// code over its data.
//===----------------------------------------------------------------------===//

#include "neverd/loader/ISO/ISO9660.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <cstring>
#include <optional>

namespace neverd::iso9660 {
namespace {

constexpr uint64_t kCookedBytes = 2048;
constexpr uint64_t kRawBytes = 2352;
constexpr uint32_t kFirstDescriptor = 16;
// A raw sector starts with this sync pattern, then its address as minutes,
// seconds and frames in binary-coded decimal, and its mode.
constexpr uint8_t kSync[12] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                               0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
constexpr unsigned kModeAt = 15;
// The two seconds before the first sector, at 75 sectors a second.
constexpr uint32_t kLeadIn = 150;
constexpr unsigned kSubmodeAt = 18;
constexpr uint8_t kForm2 = 0x20;
// The descriptor's fields.
constexpr unsigned kSystemAt = 8, kVolumeAt = 40, kIdentifierBytes = 32;
constexpr unsigned kBlockSizeAt = 128, kRootAt = 156;
// A directory record's fields.
constexpr unsigned kRecordMinBytes = 34, kExtentAt = 2, kSizeAt = 10;
constexpr unsigned kFlagsAt = 25, kNameBytesAt = 32, kNameAt = 33;
constexpr uint8_t kDirectoryFlag = 0x02;

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "ISO 9660 image: " + Message);
}

// The error-detection code of ECMA-130: a 32-bit cyclic redundancy check
// over the polynomial (x^16 + x^15 + x^2 + 1)(x^16 + x^2 + x + 1), least
// significant bit first.
uint32_t errorDetectionCode(llvm::ArrayRef<uint8_t> Bytes) {
  static const std::array<uint32_t, 256> Table = [] {
    std::array<uint32_t, 256> T{};
    for (uint32_t I = 0; I < 256; ++I) {
      uint32_t Code = I;
      for (unsigned Bit = 0; Bit < 8; ++Bit)
        Code = (Code >> 1) ^ (Code & 1 ? 0xD8018001u : 0);
      T[I] = Code;
    }
    return T;
  }();
  uint32_t Code = 0;
  for (uint8_t Byte : Bytes)
    Code = (Code >> 8) ^ Table[(Code ^ Byte) & 0xFF];
  return Code;
}

uint8_t bcd(uint32_t Value) {
  return static_cast<uint8_t>((Value / 10) << 4 | (Value % 10));
}

std::string trimmed(llvm::ArrayRef<uint8_t> Field) {
  std::string Text(Field.begin(), Field.end());
  return llvm::StringRef(Text).rtrim(" ").str();
}

// A name as the tree compares it: without its version and the dot a name
// without an extension keeps, without case.
std::string key(llvm::StringRef Name) {
  Name = Name.take_until([](char C) { return C == ';'; });
  if (Name.ends_with("."))
    Name = Name.drop_back();
  return Name.upper();
}

bool hasDescriptorAt(llvm::ArrayRef<uint8_t> Bytes, uint64_t At) {
  return Bytes.size() >= At + 7 && Bytes[At] == 1 &&
         std::memcmp(Bytes.data() + At + 1, "CD001", 5) == 0 &&
         Bytes[At + 6] == 1;
}

std::optional<Layout> layoutOf(llvm::ArrayRef<uint8_t> Bytes) {
  if (hasDescriptorAt(Bytes, kFirstDescriptor * kCookedBytes))
    return Layout::Cooked;
  const uint64_t Raw = kFirstDescriptor * kRawBytes;
  if (Bytes.size() < Raw + kRawBytes ||
      std::memcmp(Bytes.data() + Raw, kSync, sizeof kSync) != 0)
    return std::nullopt;
  if (Bytes[Raw + kModeAt] == 1 && hasDescriptorAt(Bytes, Raw + 16))
    return Layout::RawMode1;
  if (Bytes[Raw + kModeAt] == 2 && hasDescriptorAt(Bytes, Raw + 24))
    return Layout::RawMode2;
  return std::nullopt;
}

} // namespace

bool hasVolumeDescriptor(llvm::ArrayRef<uint8_t> Bytes) {
  return layoutOf(Bytes).has_value();
}

llvm::Expected<llvm::ArrayRef<uint8_t>> Disc::sector(uint32_t Sector) const {
  if (SectorLayout == Layout::Cooked) {
    const uint64_t At = uint64_t(Sector) * kCookedBytes;
    if (Bytes.size() < At + kCookedBytes)
      return failure("sector " + llvm::Twine(Sector) +
                     " lies past the end of the image");
    return Bytes.slice(At, kCookedBytes);
  }
  const uint64_t At = uint64_t(Sector) * kRawBytes;
  if (Bytes.size() < At + kRawBytes)
    return failure("sector " + llvm::Twine(Sector) +
                   " lies past the end of the image");
  const llvm::ArrayRef<uint8_t> Raw = Bytes.slice(At, kRawBytes);
  if (std::memcmp(Raw.data(), kSync, sizeof kSync) != 0)
    return failure("sector " + llvm::Twine(Sector) +
                   " does not start with the sync pattern");
  const uint32_t Address = Sector + kLeadIn;
  if (Raw[12] != bcd(Address / (75 * 60)) ||
      Raw[13] != bcd(Address / 75 % 60) || Raw[14] != bcd(Address % 75))
    return failure("sector " + llvm::Twine(Sector) +
                   " holds the address of another");
  const uint8_t Mode = SectorLayout == Layout::RawMode1 ? 1 : 2;
  if (Raw[kModeAt] != Mode)
    return failure("sector " + llvm::Twine(Sector) + " is of mode " +
                   llvm::Twine(unsigned(Raw[kModeAt])) + ", not " +
                   llvm::Twine(unsigned(Mode)));
  // Mode 1 checks the sync, address, mode and data; Form 1 of Mode 2 its
  // subheader and data.
  const unsigned Data = Mode == 1 ? 16 : 24;
  const unsigned Covered = Mode == 1 ? 0 : 16;
  if (Mode == 2 && (Raw[kSubmodeAt] & kForm2))
    return failure("sector " + llvm::Twine(Sector) +
                   " holds data of Form 2, not of a file");
  const unsigned CodeAt = Data + kCookedBytes;
  if (errorDetectionCode(Raw.slice(Covered, CodeAt - Covered)) !=
      llvm::support::endian::read32le(Raw.data() + CodeAt))
    return failure("sector " + llvm::Twine(Sector) +
                   "'s error-detection code does not hold");
  return Raw.slice(Data, kCookedBytes);
}

llvm::Expected<Disc> Disc::open(llvm::ArrayRef<uint8_t> Bytes) {
  const std::optional<Layout> L = layoutOf(Bytes);
  if (!L)
    return failure("no primary volume descriptor at sector 16");
  Disc D(Bytes, *L);
  llvm::Expected<llvm::ArrayRef<uint8_t>> Descriptor =
      D.sector(kFirstDescriptor);
  if (!Descriptor)
    return Descriptor.takeError();
  const llvm::ArrayRef<uint8_t> PVD = *Descriptor;
  if (llvm::support::endian::read16le(PVD.data() + kBlockSizeAt) !=
      kCookedBytes)
    return failure("the logical block is not 2048 bytes");
  D.System = trimmed(PVD.slice(kSystemAt, kIdentifierBytes));
  D.Volume = trimmed(PVD.slice(kVolumeAt, kIdentifierBytes));
  const llvm::ArrayRef<uint8_t> Root = PVD.slice(kRootAt, kRecordMinBytes);
  if (Root[0] < kRecordMinBytes || !(Root[kFlagsAt] & kDirectoryFlag))
    return failure("the root directory's record is malformed");
  D.Root.Extent = llvm::support::endian::read32le(Root.data() + kExtentAt);
  D.Root.Size = llvm::support::endian::read32le(Root.data() + kSizeAt);
  D.Root.Directory = true;
  return D;
}

llvm::Expected<std::vector<Entry>> Disc::list(const Entry &Directory) const {
  if (Directory.Size > limits::loader::kMaxISODirectoryBytes)
    return failure("the directory at sector " + llvm::Twine(Directory.Extent) +
                   " is " + llvm::Twine(Directory.Size) + " bytes, more than " +
                   llvm::Twine(limits::loader::kMaxISODirectoryBytes));
  std::vector<Entry> Entries;
  const uint32_t Sectors =
      static_cast<uint32_t>((Directory.Size + kCookedBytes - 1) / kCookedBytes);
  for (uint32_t K = 0; K < Sectors; ++K) {
    llvm::Expected<llvm::ArrayRef<uint8_t>> Data = sector(Directory.Extent + K);
    if (!Data)
      return Data.takeError();
    // A record does not cross a sector: a zero length ends the sector's.
    for (size_t At = 0; At < kCookedBytes && (*Data)[At];) {
      const llvm::ArrayRef<uint8_t> Record = Data->slice(At);
      const unsigned Length = Record[0];
      if (Length < kRecordMinBytes || Length > Record.size() ||
          kNameAt + Record[kNameBytesAt] > Length)
        return failure("a record of the directory at sector " +
                       llvm::Twine(Directory.Extent) + " is malformed");
      const llvm::ArrayRef<uint8_t> Name =
          Record.slice(kNameAt, Record[kNameBytesAt]);
      // The first two name the directory itself and its parent.
      if (!(Name.size() == 1 && Name[0] <= 1)) {
        Entry E;
        E.Name = key(llvm::StringRef(
            reinterpret_cast<const char *>(Name.data()), Name.size()));
        E.Extent = llvm::support::endian::read32le(Record.data() + kExtentAt);
        E.Size = llvm::support::endian::read32le(Record.data() + kSizeAt);
        E.Directory = Record[kFlagsAt] & kDirectoryFlag;
        Entries.push_back(std::move(E));
      }
      At += Length;
    }
  }
  return Entries;
}

llvm::Expected<Entry> Disc::find(llvm::StringRef Path) const {
  llvm::SmallVector<llvm::StringRef, 8> Parts;
  size_t Start = 0;
  for (size_t I = 0; I <= Path.size(); ++I)
    if (I == Path.size() || Path[I] == '\\' || Path[I] == '/') {
      if (I > Start)
        Parts.push_back(Path.slice(Start, I));
      Start = I + 1;
    }
  if (Parts.size() > limits::loader::kMaxISOPathDepth)
    return failure("the path " + Path + " is deeper than " +
                   llvm::Twine(limits::loader::kMaxISOPathDepth));
  Entry Current = Root;
  for (llvm::StringRef Part : Parts) {
    if (!Current.Directory)
      return failure(Current.Name + " in " + Path + " is no directory");
    llvm::Expected<std::vector<Entry>> Entries = list(Current);
    if (!Entries)
      return Entries.takeError();
    const std::string Want = key(Part);
    const auto Found =
        llvm::find_if(*Entries, [&](const Entry &E) { return E.Name == Want; });
    if (Found == Entries->end())
      return failure("no " + Part + " in the path " + Path);
    Current = *Found;
  }
  return Current;
}

llvm::Expected<std::vector<uint8_t>> Disc::read(const Entry &File,
                                                uint64_t MaxBytes) const {
  if (File.Directory)
    return failure(File.Name + " is a directory");
  if (File.Size > MaxBytes)
    return failure(File.Name + " is " + llvm::Twine(File.Size) +
                   " bytes, more than " + llvm::Twine(MaxBytes));
  std::vector<uint8_t> Out;
  Out.reserve(File.Size);
  for (uint32_t K = 0; Out.size() < File.Size; ++K) {
    llvm::Expected<llvm::ArrayRef<uint8_t>> Data = sector(File.Extent + K);
    if (!Data)
      return Data.takeError();
    const size_t Take = std::min<size_t>(Data->size(), File.Size - Out.size());
    Out.insert(Out.end(), Data->begin(), Data->begin() + Take);
  }
  return Out;
}

} // namespace neverd::iso9660
