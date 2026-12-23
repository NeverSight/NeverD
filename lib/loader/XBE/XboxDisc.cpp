//===- XboxDisc.cpp - Original Xbox disc images ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The XDVDFS volume of an Xbox game disc: its descriptor in sector 32 of
/// the volume, the magic at its start and end, and directory tables whose
/// entries link to the entries before and after them by name, as the
/// format's public descriptions give them. The game is the root's
/// default.xbe.
//===----------------------------------------------------------------------===//

#include "neverd/loader/XBE/XboxDisc.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/XBE/XBELoader.h"
#include "neverd/loader/XBE/XBEModule.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <cstring>

namespace neverd::xbe {
namespace {

constexpr uint64_t kSectorBytes = 2048;
constexpr uint64_t kDescriptorAt = 32 * kSectorBytes;
constexpr char kMagic[] = "MICROSOFT*XBOX*MEDIA";
constexpr unsigned kMagicBytes = sizeof kMagic - 1;
constexpr unsigned kSecondMagicAt = 0x7EC;
constexpr unsigned kRootSectorAt = 0x14, kRootSizeAt = 0x18;
// Where the game partition starts on an image of the whole disc, the
// layouts of the original Xbox's discs (XGD1) first.
constexpr uint64_t kVolumeOffsets[] = {0, 0x18300000, 0x0FD90000, 0x02080000};
// A directory entry: the links to the entries before and after it, in
// words of four bytes from the start of the table, its first sector, its
// size, its attributes and its name.
constexpr unsigned kEntryBytes = 14;
constexpr uint8_t kDirectory = 0x10;
// A link to this word starts the next sector.
constexpr uint16_t kPadding = 0xFFFF;
constexpr llvm::StringLiteral kGame = "default.xbe";

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "Xbox disc: " + Message);
}

bool hasDescriptorAt(llvm::ArrayRef<uint8_t> Bytes, uint64_t Volume) {
  const uint64_t At = Volume + kDescriptorAt;
  return Bytes.size() >= At + kSectorBytes &&
         std::memcmp(Bytes.data() + At, kMagic, kMagicBytes) == 0 &&
         std::memcmp(Bytes.data() + At + kSecondMagicAt, kMagic, kMagicBytes) ==
             0;
}

std::optional<uint64_t> volumeOf(llvm::ArrayRef<uint8_t> Bytes) {
  for (uint64_t Volume : kVolumeOffsets)
    if (hasDescriptorAt(Bytes, Volume))
      return Volume;
  return std::nullopt;
}

// The entries of the directory table of \p Size bytes at \p Table, by the
// links from its first entry.
llvm::Expected<std::vector<DiscFile>> entries(llvm::ArrayRef<uint8_t> Bytes,
                                              uint64_t Table, uint32_t Size) {
  if (Size > limits::loader::kMaxISODirectoryBytes)
    return failure("a directory table of " + llvm::Twine(Size) +
                   " bytes is larger than " +
                   llvm::Twine(limits::loader::kMaxISODirectoryBytes));
  if (Bytes.size() < Table || Bytes.size() - Table < Size)
    return failure("a directory table runs past the end of the image");
  const llvm::ArrayRef<uint8_t> Data = Bytes.slice(Table, Size);
  std::vector<DiscFile> Files;
  llvm::SmallVector<uint64_t, 16> Pending{0};
  llvm::DenseSet<uint64_t> Seen;
  while (!Pending.empty()) {
    uint64_t At = Pending.pop_back_val();
    if (At + 2 <= Data.size() &&
        llvm::support::endian::read16le(Data.data() + At) == kPadding) {
      At = (At / kSectorBytes + 1) * kSectorBytes;
      // An empty table holds nothing past its padding.
      if (At >= Data.size())
        continue;
    }
    if (!Seen.insert(At).second)
      return failure("a directory table's links form a cycle");
    if (At + kEntryBytes > Data.size())
      return failure("a directory entry runs past its table");
    const uint8_t *E = Data.data() + At;
    const unsigned NameBytes = E[13];
    if (!NameBytes || At + kEntryBytes + NameBytes > Data.size())
      return failure("a directory entry's name runs past its table");
    DiscFile File;
    File.Name.assign(reinterpret_cast<const char *>(E + kEntryBytes),
                     NameBytes);
    File.Sector = llvm::support::endian::read32le(E + 4);
    File.Size = llvm::support::endian::read32le(E + 8);
    File.Directory = E[12] & kDirectory;
    Files.push_back(std::move(File));
    for (unsigned Link : {0u, 2u})
      if (const uint16_t Word = llvm::support::endian::read16le(E + Link))
        Pending.push_back(uint64_t(Word) * 4);
  }
  return Files;
}

} // namespace

bool hasXboxDisc(llvm::ArrayRef<uint8_t> Bytes) {
  return volumeOf(Bytes).has_value();
}

llvm::Expected<XboxDisc> readXboxDisc(llvm::ArrayRef<uint8_t> Bytes) {
  const std::optional<uint64_t> Volume = volumeOf(Bytes);
  if (!Volume)
    return failure("no XDVDFS volume descriptor");
  const uint8_t *Descriptor = Bytes.data() + *Volume + kDescriptorAt;
  const uint32_t RootSector =
      llvm::support::endian::read32le(Descriptor + kRootSectorAt);
  const uint32_t RootSize =
      llvm::support::endian::read32le(Descriptor + kRootSizeAt);
  if (!RootSector || !RootSize)
    return failure("the volume holds no files");
  llvm::Expected<std::vector<DiscFile>> Root =
      entries(Bytes, *Volume + uint64_t(RootSector) * kSectorBytes, RootSize);
  if (!Root)
    return Root.takeError();
  const auto Game = llvm::find_if(*Root, [](const DiscFile &File) {
    return !File.Directory &&
           llvm::StringRef(File.Name).equals_insensitive(kGame);
  });
  if (Game == Root->end())
    return failure("the root holds no " + kGame);
  if (Game->Size > limits::loader::kMaxXboxGameFileBytes)
    return failure(kGame + " is " + llvm::Twine(Game->Size) +
                   " bytes, more than " +
                   llvm::Twine(limits::loader::kMaxXboxGameFileBytes));
  const uint64_t At = *Volume + uint64_t(Game->Sector) * kSectorBytes;
  if (Bytes.size() < At || Bytes.size() - At < Game->Size)
    return failure(kGame + " runs past the end of the image");
  XboxDisc Disc;
  Disc.VolumeOffset = *Volume;
  Disc.Game.assign(Bytes.begin() + At, Bytes.begin() + At + Game->Size);
  return Disc;
}

llvm::Expected<BinaryImage>
XboxDiscLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
XboxDiscLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  llvm::Expected<XboxDisc> Disc =
      readXboxDisc(llvm::arrayRefFromStringRef(Buffer.getBuffer()));
  if (!Disc)
    return Disc.takeError();
  if (!hasXBEHeader(Disc->Game))
    return failure(kGame + " is no XBE image");
  // The game's name on the disc, after the disc's.
  const std::string Name = (Buffer.getBufferIdentifier() + ":" + kGame).str();
  XBELoader Game;
  return Game.loadBuffer(
      llvm::MemoryBufferRef(llvm::toStringRef(Disc->Game), Name));
}

} // namespace neverd::xbe
