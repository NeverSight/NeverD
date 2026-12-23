//===- XboxDiscTests.cpp - Reading original Xbox disc images --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading Xbox disc images the tests lay out: an XDVDFS volume whose root
/// links its entries by name, volumes whose links or files fail, an image
/// of the whole disc with the volume at the game partition, and how
/// identify and a load read the game.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/XBE/XBEModule.h"
#include "neverd/loader/XBE/XboxDisc.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::xbe;

namespace {

using Bytes = std::vector<uint8_t>;

constexpr size_t kSector = 2048;
constexpr uint32_t kBase = 0x10000, kText = 0x11000, kRData = 0x12000;

void put16(Bytes &B, size_t At, uint16_t Value) {
  B[At] = static_cast<uint8_t>(Value);
  B[At + 1] = static_cast<uint8_t>(Value >> 8);
}
void put32(Bytes &B, size_t At, uint32_t Value) {
  for (unsigned I = 0; I < 4; ++I)
    B[At + I] = static_cast<uint8_t>(Value >> (8 * I));
}

// A retail XBE image: code at 0x11000 that calls through a kernel table at
// 0x12000, and a certificate that names the title.
Bytes game() {
  Bytes B(0x1030, 0);
  B[0] = 'X', B[1] = 'B', B[2] = 'E', B[3] = 'H';
  put32(B, 0x104, kBase);
  put32(B, 0x108, 0x1000);
  put32(B, 0x10C, 0x3000);
  put32(B, 0x110, 0x178);
  put32(B, 0x118, kBase + 0x200);
  put32(B, 0x11C, 2);
  put32(B, 0x120, kBase + 0x300);
  put32(B, 0x128, kText ^ 0xA8FC57AB);
  put32(B, 0x158, kRData ^ 0x5B6D40B6);
  put32(B, 0x200, 0x1D0);
  const std::u16string Title = u"Test Title";
  for (size_t I = 0; I < Title.size(); ++I)
    put16(B, 0x20C + 2 * I, Title[I]);
  const auto Section = [&](size_t At, uint32_t Flags, uint32_t VA,
                           uint32_t VSize, uint32_t Raw, uint32_t RawSize,
                           uint32_t Name) {
    put32(B, At + 0x00, Flags);
    put32(B, At + 0x04, VA);
    put32(B, At + 0x08, VSize);
    put32(B, At + 0x0C, Raw);
    put32(B, At + 0x10, RawSize);
    put32(B, At + 0x14, Name);
  };
  Section(0x300, section_flags::Executable | section_flags::Preload, kText,
          0x1000, 0x1000, 1, kBase + 0x400);
  Section(0x338, section_flags::Preload, kRData, 0x100, 0x1020, 0x10,
          kBase + 0x408);
  const char Names[] = ".text\0\0\0.rdata";
  std::copy(std::begin(Names), std::end(Names), B.begin() + 0x400);
  B[0x1000] = 0xC3; // ret
  put32(B, 0x1020, 0x80000031);
  put32(B, 0x1024, 0x80000001);
  return B;
}

struct Layout {
  // Where the root's second entry links back to, in words.
  uint16_t SecondRight = 0;
  const char *GameName = "default.xbe";
  bool SecondMagic = true;
};

// A volume: the descriptor at sector 32, the root's table at sector 33 and
// the game at sector 34. The root's first entry, a directory, links on to
// the game's.
Bytes volume(const Layout &L = {}) {
  const Bytes Game = game();
  const size_t GameSectors = (Game.size() + kSector - 1) / kSector;
  Bytes V((34 + GameSectors) * kSector, 0);
  const size_t D = 32 * kSector;
  std::memcpy(V.data() + D, "MICROSOFT*XBOX*MEDIA", 20);
  if (L.SecondMagic)
    std::memcpy(V.data() + D + 0x7EC, "MICROSOFT*XBOX*MEDIA", 20);
  put32(V, D + 0x14, 33);
  put32(V, D + 0x18, kSector);
  const size_t Root = 33 * kSector;
  std::memset(V.data() + Root, 0xFF, kSector);
  // "media": a directory, its right link to the entry at word 5.
  put16(V, Root + 0, 0);
  put16(V, Root + 2, 5);
  put32(V, Root + 4, 0);
  put32(V, Root + 8, 0);
  V[Root + 12] = 0x10;
  V[Root + 13] = 5;
  std::memcpy(V.data() + Root + 14, "media", 5);
  const size_t Second = Root + 20;
  const size_t NameBytes = std::strlen(L.GameName);
  put16(V, Second + 0, 0);
  put16(V, Second + 2, L.SecondRight);
  put32(V, Second + 4, 34);
  put32(V, Second + 8, static_cast<uint32_t>(Game.size()));
  V[Second + 12] = 0x20;
  V[Second + 13] = static_cast<uint8_t>(NameBytes);
  std::memcpy(V.data() + Second + 14, L.GameName, NameBytes);
  std::copy(Game.begin(), Game.end(), V.begin() + 34 * kSector);
  return V;
}

std::string failureOf(const Bytes &B) {
  llvm::Expected<XboxDisc> Disc = readXboxDisc(B);
  if (Disc)
    return {};
  return llvm::toString(Disc.takeError());
}

// Identify and load the file of \p B, written at \p Offset of an otherwise
// empty file.
std::vector<LoadCandidate> identify(const Bytes &B, uint64_t Offset,
                                    llvm::Expected<BinaryImage> &Loaded) {
  llvm::SmallString<128> Path;
  EXPECT_FALSE(llvm::sys::fs::createTemporaryFile("xbox", "iso", Path));
  {
    std::ofstream Out(Path.str().str(), std::ios::binary);
    Out.seekp(static_cast<std::streamoff>(Offset));
    Out.write(reinterpret_cast<const char *>(B.data()),
              static_cast<std::streamsize>(B.size()));
  }
  std::vector<LoadCandidate> Rows = identifyFile(Path.str().str());
  const auto Picked = Loader::create(Path.str().str());
  Loaded = Picked ? Picked->load(Path.str().str())
                  : llvm::Expected<BinaryImage>(llvm::createStringError(
                        llvm::inconvertibleErrorCode(), "no loader"));
  llvm::sys::fs::remove(Path);
  return Rows;
}

TEST(XboxDisc, ReadsTheGameItsRootLinksTo) {
  const Bytes V = volume();
  ASSERT_TRUE(hasXboxDisc(V));
  llvm::Expected<XboxDisc> Disc = readXboxDisc(V);
  ASSERT_TRUE(static_cast<bool>(Disc)) << llvm::toString(Disc.takeError());
  EXPECT_EQ(Disc->VolumeOffset, 0u);
  EXPECT_EQ(Disc->Game, game());
  // Names are compared without case.
  EXPECT_TRUE(
      static_cast<bool>(readXboxDisc(volume({.GameName = "DEFAULT.XBE"}))));
}

TEST(XboxDisc, RefusesWhatTheVolumeDoesNotHold) {
  // A link of the game's entry back to itself, or no game in the root.
  Bytes Cycle = volume({.SecondRight = 5});
  EXPECT_NE(failureOf(Cycle).find("links form a cycle"), std::string::npos);
  EXPECT_NE(failureOf(volume({.GameName = "readme.txt"}))
                .find("the root holds no default.xbe"),
            std::string::npos);
  Bytes Past = volume();
  put32(Past, 33 * kSector + 20 + 8, 0x100000);
  EXPECT_NE(failureOf(Past).find("runs past the end of the image"),
            std::string::npos);
  // Without its closing magic the sector is no descriptor.
  EXPECT_FALSE(hasXboxDisc(volume({.SecondMagic = false})));
}

TEST(XboxDisc, IdentifyAndALoadReadTheGame) {
  llvm::Expected<BinaryImage> Img =
      llvm::createStringError(llvm::inconvertibleErrorCode(), "unread");
  const std::vector<LoadCandidate> Rows = identify(volume(), 0, Img);
  ASSERT_FALSE(Rows.empty());
  EXPECT_EQ(Rows[0].Row, LoadRow::XboxDisc);
  EXPECT_EQ(Rows[0].Description, "Original Xbox disc: default.xbe, Original "
                                 "Xbox executable of Test Title (XBE)");
  EXPECT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
  EXPECT_EQ(Rows[0].TheArch, Arch::X86);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::X86);
  EXPECT_EQ(Img->Entry, kText);
}

TEST(XboxDisc, AnImageOfTheWholeDiscHoldsTheVolumeAtTheGamePartition) {
#ifdef _WIN32
  GTEST_SKIP() << "NTFS writes the 386 MiB before the game partition";
#endif
  // The file is sparse: only the volume's sectors are written.
  llvm::Expected<BinaryImage> Img =
      llvm::createStringError(llvm::inconvertibleErrorCode(), "unread");
  const std::vector<LoadCandidate> Rows = identify(volume(), 0x18300000, Img);
  ASSERT_FALSE(Rows.empty());
  EXPECT_EQ(Rows[0].Row, LoadRow::XboxDisc);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Entry, kText);
}

} // namespace
