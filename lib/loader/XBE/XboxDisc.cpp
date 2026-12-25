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
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <cstring>
#include <string>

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
  // A directory that holds nothing has no table.
  if (Size == 0)
    return std::vector<DiscFile>();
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

namespace {

// The volume's start and its root directory.
struct Volume {
  uint64_t Offset = 0;
  DiscFile Root;
};

llvm::Expected<Volume> openVolume(llvm::ArrayRef<uint8_t> Bytes) {
  const std::optional<uint64_t> At = volumeOf(Bytes);
  if (!At)
    return failure("no XDVDFS volume descriptor");
  const uint8_t *Descriptor = Bytes.data() + *At + kDescriptorAt;
  Volume V;
  V.Offset = *At;
  V.Root.Sector = llvm::support::endian::read32le(Descriptor + kRootSectorAt);
  V.Root.Size = llvm::support::endian::read32le(Descriptor + kRootSizeAt);
  V.Root.Directory = true;
  if (!V.Root.Sector || !V.Root.Size)
    return failure("the volume holds no files");
  return V;
}

} // namespace

llvm::Expected<DiscListing> listXboxDisc(llvm::ArrayRef<uint8_t> Bytes,
                                         uint32_t MaxEntries) {
  llvm::Expected<Volume> V = openVolume(Bytes);
  if (!V)
    return V.takeError();
  DiscListing Out;
  Out.VolumeOffset = V->Offset;
  llvm::DenseSet<uint32_t> Listed{V->Root.Sector};
  struct Pending {
    std::string Path;
    DiscFile Directory;
    uint32_t Depth;
  };
  llvm::SmallVector<Pending, 16> Stack{{"", V->Root, 0}};
  while (!Stack.empty()) {
    Pending P = Stack.pop_back_val();
    llvm::Expected<std::vector<DiscFile>> Files =
        entries(Bytes, V->Offset + uint64_t(P.Directory.Sector) * kSectorBytes,
                P.Directory.Size);
    if (!Files) {
      Out.Problems.push_back((P.Path.empty() ? "/" : P.Path) + ": " +
                             llvm::toString(Files.takeError()));
      continue;
    }
    // A table orders its entries by name without case; its links give
    // them in another order.
    llvm::stable_sort(*Files, [](const DiscFile &A, const DiscFile &B) {
      return llvm::StringRef(A.Name).compare_insensitive(B.Name) < 0;
    });
    llvm::SmallVector<Pending, 16> Inner;
    for (DiscFile &File : *Files) {
      if (Out.Items.size() >= MaxEntries) {
        Out.Problems.push_back("the tree has more than " +
                               std::to_string(MaxEntries) +
                               " entries; the rest are not listed");
        return Out;
      }
      std::string Path = P.Path + "/" + File.Name;
      if (File.Directory) {
        if (P.Depth + 1 >= limits::loader::kMaxISOPathDepth)
          Out.Problems.push_back(
              Path + " is deeper than " +
              std::to_string(limits::loader::kMaxISOPathDepth) +
              " names; what it holds is not listed");
        else if (File.Size && !Listed.insert(File.Sector).second)
          Out.Problems.push_back(Path + " at sector " +
                                 std::to_string(File.Sector) +
                                 " is a directory listed before; it is not "
                                 "listed again");
        else
          Inner.push_back({Path, File, P.Depth + 1});
      }
      Out.Items.push_back({std::move(Path), std::move(File)});
    }
    Stack.append(Inner.rbegin(), Inner.rend());
  }
  return Out;
}

llvm::Expected<llvm::ArrayRef<uint8_t>>
xboxDiscFile(llvm::ArrayRef<uint8_t> Bytes, uint64_t VolumeOffset,
             const DiscFile &File) {
  if (File.Directory)
    return failure(File.Name + " is a directory");
  const uint64_t At = VolumeOffset + uint64_t(File.Sector) * kSectorBytes;
  if (Bytes.size() < At || Bytes.size() - At < File.Size)
    return failure(File.Name + " runs past the end of the image");
  return Bytes.slice(At, File.Size);
}

llvm::Expected<XboxDisc> readXboxDisc(llvm::ArrayRef<uint8_t> Bytes) {
  llvm::Expected<Volume> V = openVolume(Bytes);
  if (!V)
    return V.takeError();
  const std::optional<uint64_t> Volume = V->Offset;
  const uint32_t RootSector = V->Root.Sector;
  const uint32_t RootSize = V->Root.Size;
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
