//===- PSXDiscTests.cpp - Reading PlayStation disc images -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading PlayStation disc images the tests lay out: an ISO 9660 volume of
/// 2048-byte sectors and the same volume in raw 2352-byte sectors of Mode
/// 2, the boot file SYSTEM.CNF names, sectors whose checks fail, and how
/// identify and a load read a disc.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/ISO/ISO9660.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/PSX/PSXDisc.h"
#include "neverd/loader/PSX/PSXExecutable.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::psx;

namespace {

using Bytes = std::vector<uint8_t>;

constexpr size_t kSector = 2048;
constexpr uint32_t kProgram = 0x80010000;

void put16(Bytes &B, size_t At, uint16_t Value) {
  B[At] = static_cast<uint8_t>(Value);
  B[At + 1] = static_cast<uint8_t>(Value >> 8);
}
void put32(Bytes &B, size_t At, uint32_t Value) {
  for (unsigned I = 0; I < 4; ++I)
    B[At + I] = static_cast<uint8_t>(Value >> (8 * I));
}
// ISO 9660 writes a number in both byte orders, the little-endian first.
void both16(Bytes &B, size_t At, uint16_t Value) {
  put16(B, At, Value);
  B[At + 2] = static_cast<uint8_t>(Value >> 8);
  B[At + 3] = static_cast<uint8_t>(Value);
}
void both32(Bytes &B, size_t At, uint32_t Value) {
  put32(B, At, Value);
  for (unsigned I = 0; I < 4; ++I)
    B[At + 4 + I] = static_cast<uint8_t>(Value >> (8 * (3 - I)));
}

// A PS-X EXE whose program is one jump back to itself at its entry.
Bytes executable() {
  Bytes B(kProgramOffset + 0x800, 0);
  std::memcpy(B.data(), "PS-X EXE", 8);
  put32(B, 0x10, kProgram);
  put32(B, 0x18, kProgram);
  put32(B, 0x1C, 0x800);
  put32(B, 0x30, 0x801FFFF0);
  put32(B, kProgramOffset, 0x08004000); // j 0x80010000
  return B;
}

// A directory record naming \p Name at sector \p Extent.
Bytes record(llvm::StringRef Name, uint32_t Extent, uint32_t Size,
             bool Directory) {
  const size_t Length = 33 + Name.size() + (Name.size() % 2 == 0);
  Bytes R(Length, 0);
  R[0] = static_cast<uint8_t>(Length);
  both32(R, 2, Extent);
  both32(R, 10, Size);
  R[25] = Directory ? 0x02 : 0;
  both16(R, 28, 1);
  R[32] = static_cast<uint8_t>(Name.size());
  std::memcpy(R.data() + 33, Name.data(), Name.size());
  return R;
}

struct File {
  std::string Name;
  Bytes Data;
};

// A cooked image: the volume descriptor at sector 16, its terminator, the
// root directory at sector 18 and the files after it.
Bytes cooked(const std::vector<File> &Files, llvm::StringRef System,
             llvm::StringRef Volume = "SLUS_00770") {
  std::vector<uint32_t> Extents;
  uint32_t Next = 19;
  for (const File &F : Files) {
    Extents.push_back(Next);
    Next += static_cast<uint32_t>((F.Data.size() + kSector - 1) / kSector);
  }
  Bytes Image(Next * kSector, 0);
  const size_t PVD = 16 * kSector;
  Image[PVD] = 1;
  std::memcpy(Image.data() + PVD + 1, "CD001", 5);
  Image[PVD + 6] = 1;
  std::memset(Image.data() + PVD + 8, ' ', 64);
  std::memcpy(Image.data() + PVD + 8, System.data(), System.size());
  std::memcpy(Image.data() + PVD + 40, Volume.data(), Volume.size());
  both32(Image, PVD + 80, Next);
  both16(Image, PVD + 128, kSector);
  const Bytes Root = record(llvm::StringRef("\0", 1), 18, kSector, true);
  std::copy(Root.begin(), Root.end(), Image.begin() + PVD + 156);
  const size_t End = 17 * kSector;
  Image[End] = 255;
  std::memcpy(Image.data() + End + 1, "CD001", 5);
  size_t At = 18 * kSector;
  for (const Bytes &R : {record(llvm::StringRef("\0", 1), 18, kSector, true),
                         record(llvm::StringRef("\1", 1), 18, kSector, true)}) {
    std::copy(R.begin(), R.end(), Image.begin() + At);
    At += R.size();
  }
  for (size_t K = 0; K < Files.size(); ++K) {
    const Bytes R = record(Files[K].Name + ";1", Extents[K],
                           static_cast<uint32_t>(Files[K].Data.size()), false);
    std::copy(R.begin(), R.end(), Image.begin() + At);
    At += R.size();
    std::copy(Files[K].Data.begin(), Files[K].Data.end(),
              Image.begin() + Extents[K] * kSector);
  }
  return Image;
}

uint32_t errorDetectionCode(const uint8_t *Data, size_t Size) {
  uint32_t Code = 0;
  for (size_t I = 0; I < Size; ++I) {
    Code ^= Data[I];
    for (unsigned Bit = 0; Bit < 8; ++Bit)
      Code = (Code >> 1) ^ (Code & 1 ? 0xD8018001u : 0);
  }
  return Code;
}

uint8_t bcd(uint32_t Value) {
  return static_cast<uint8_t>((Value / 10) << 4 | (Value % 10));
}

// The same volume in raw sectors of Mode 2 Form 1, as a CD holds it.
Bytes raw(const Bytes &Cooked) {
  const size_t Sectors = Cooked.size() / kSector;
  Bytes Image(Sectors * 2352, 0);
  for (size_t N = 0; N < Sectors; ++N) {
    uint8_t *S = Image.data() + N * 2352;
    S[0] = 0;
    std::memset(S + 1, 0xFF, 10);
    const uint32_t Address = static_cast<uint32_t>(N) + 150;
    S[12] = bcd(Address / 4500);
    S[13] = bcd(Address / 75 % 60);
    S[14] = bcd(Address % 75);
    S[15] = 2;
    S[18] = S[22] = 0x08; // Form 1 data
    std::memcpy(S + 24, Cooked.data() + N * kSector, kSector);
    const uint32_t Code = errorDetectionCode(S + 16, 2072 - 16);
    for (unsigned I = 0; I < 4; ++I)
      S[2072 + I] = static_cast<uint8_t>(Code >> (8 * I));
  }
  return Image;
}

Bytes text(llvm::StringRef Text) { return Bytes(Text.begin(), Text.end()); }

Bytes playStationDisc() {
  return cooked({{"SYSTEM.CNF", text("BOOT = cdrom:\\SLUS_007.70;1\r\n"
                                     "TCB = 4\r\nEVENT = 10\r\n"
                                     "STACK = 801FFF00\r\n")},
                 {"SLUS_007.70", executable()}},
                "PLAYSTATION");
}

std::string failureOf(const Bytes &B) {
  llvm::Expected<DiscBoot> Boot = readDiscBoot(B);
  if (Boot)
    return {};
  return llvm::toString(Boot.takeError());
}

std::vector<LoadCandidate> identify(const Bytes &B,
                                    llvm::Expected<BinaryImage> *Loaded) {
  llvm::SmallString<128> Path;
  EXPECT_FALSE(llvm::sys::fs::createTemporaryFile("disc", "bin", Path));
  {
    std::ofstream Out(Path.str().str(), std::ios::binary);
    Out.write(reinterpret_cast<const char *>(B.data()), B.size());
  }
  std::vector<LoadCandidate> Rows = identifyFile(Path.str().str());
  if (Loaded) {
    const auto Picked = Loader::create(Path.str().str());
    *Loaded = Picked ? Picked->load(Path.str().str())
                     : llvm::Expected<BinaryImage>(llvm::createStringError(
                           llvm::inconvertibleErrorCode(), "no loader"));
  }
  llvm::sys::fs::remove(Path);
  return Rows;
}

TEST(PSXDisc, ReadsTheBootFileSystemCnfNames) {
  for (const Bytes &Image : {playStationDisc(), raw(playStationDisc())}) {
    ASSERT_TRUE(hasPlayStationDisc(Image));
    llvm::Expected<DiscBoot> Boot = readDiscBoot(Image);
    ASSERT_TRUE(static_cast<bool>(Boot)) << llvm::toString(Boot.takeError());
    EXPECT_EQ(Boot->Console, 1u);
    EXPECT_EQ(Boot->Volume, "SLUS_00770");
    EXPECT_EQ(Boot->Path, "SLUS_007.70");
    EXPECT_EQ(Boot->Bytes, executable());
  }
  llvm::Expected<iso9660::Disc> Raw =
      iso9660::Disc::open(raw(playStationDisc()));
  ASSERT_TRUE(static_cast<bool>(Raw)) << llvm::toString(Raw.takeError());
  EXPECT_EQ(Raw->layout(), iso9660::Layout::RawMode2);
  // A disc without SYSTEM.CNF boots PSX.EXE.
  llvm::Expected<DiscBoot> Plain =
      readDiscBoot(cooked({{"PSX.EXE", executable()}}, "PLAYSTATION"));
  ASSERT_TRUE(static_cast<bool>(Plain)) << llvm::toString(Plain.takeError());
  EXPECT_EQ(Plain->Path, "PSX.EXE");
}

TEST(PSXDisc, RefusesADiscWhoseChecksOrBootFileFail) {
  // A changed byte of the boot file's first sector, its sync pattern, or
  // its address.
  const Bytes Good = raw(playStationDisc());
  Bytes Data = Good;
  Data[20 * 2352 + 24 + 3] ^= 1;
  EXPECT_NE(failureOf(Data).find("sector 20's error-detection code does not "
                                 "hold"),
            std::string::npos)
      << failureOf(Data);
  Bytes Sync = Good;
  Sync[20 * 2352 + 5] = 0;
  EXPECT_NE(failureOf(Sync).find("sector 20 does not start with the sync"),
            std::string::npos);
  Bytes Address = Good;
  Address[20 * 2352 + 14] ^= 1;
  EXPECT_NE(failureOf(Address).find("holds the address of another"),
            std::string::npos);
  Bytes Form2 = Good;
  Form2[20 * 2352 + 18] |= 0x20;
  EXPECT_NE(failureOf(Form2).find("data of Form 2"), std::string::npos);
  EXPECT_NE(
      failureOf(cooked({{"SYSTEM.CNF", text("BOOT = cdrom:\\MAIN.EXE;1")}},
                       "PLAYSTATION"))
          .find("no MAIN.EXE"),
      std::string::npos);
  EXPECT_NE(
      failureOf(cooked({{"SYSTEM.CNF", text("TCB = 4\r\n")}}, "PLAYSTATION"))
          .find("names no boot file"),
      std::string::npos);
  // Another system's volume is no PlayStation disc.
  EXPECT_FALSE(
      hasPlayStationDisc(cooked({{"SLUS_007.70", executable()}}, "LINUX")));
}

TEST(PSXDisc, IdentifyAndALoadReadTheBootExecutable) {
  llvm::Expected<BinaryImage> Img =
      llvm::createStringError(llvm::inconvertibleErrorCode(), "unread");
  const std::vector<LoadCandidate> Rows =
      identify(raw(playStationDisc()), &Img);
  ASSERT_FALSE(Rows.empty());
  EXPECT_EQ(Rows[0].Row, LoadRow::PlayStationDisc);
  EXPECT_EQ(Rows[0].Description, "PlayStation disc SLUS_00770: SLUS_007.70, "
                                 "PlayStation executable (PS-X EXE)");
  EXPECT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
  EXPECT_EQ(Rows[0].TheArch, Arch::MIPS32EL);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::MIPS32EL);
  EXPECT_EQ(Img->Entry, kProgram);
}

TEST(PSXDisc, APlayStation2DiscLoadsTheR5900FileItsBoot2LineNames) {
  // A linked ELF file of the PlayStation 2's processor: ELF32, MIPS III
  // with the R5900's machine and EABI64, one segment whose code returns.
  Bytes Elf(0x120, 0);
  const uint8_t Ident[] = {0x7F, 'E', 'L', 'F', 1, 1, 1};
  std::memcpy(Elf.data(), Ident, sizeof Ident);
  put16(Elf, 16, 2);          // ET_EXEC
  put16(Elf, 18, 8);          // EM_MIPS
  put32(Elf, 20, 1);          // EV_CURRENT
  put32(Elf, 24, 0x00100100); // entry
  put32(Elf, 28, 52);         // program headers
  put32(Elf, 36, 0x20924001); // MIPS III, R5900, EABI64, noreorder
  put16(Elf, 40, 52);
  put16(Elf, 42, 32);
  put16(Elf, 44, 1);
  put16(Elf, 46, 40);
  put32(Elf, 52, 1); // PT_LOAD
  put32(Elf, 56, 0);
  put32(Elf, 60, 0x00100000);
  put32(Elf, 64, 0x00100000);
  put32(Elf, 68, 0x120);
  put32(Elf, 72, 0x120);
  put32(Elf, 76, 7);
  put32(Elf, 80, 0x1000);
  put32(Elf, 0x100, 0x03e00008); // jr ra
  llvm::Expected<BinaryImage> Img =
      llvm::createStringError(llvm::inconvertibleErrorCode(), "unread");
  const std::vector<LoadCandidate> Rows = identify(
      cooked({{"SYSTEM.CNF", text("BOOT2 = cdrom0:\\SLUS_200.62;1\r\n")},
              {"SLUS_200.62", Elf}},
             "PLAYSTATION", "SLUS_20062"),
      &Img);
  ASSERT_FALSE(Rows.empty());
  EXPECT_EQ(Rows[0].Row, LoadRow::PlayStationDisc);
  EXPECT_EQ(Rows[0].Description.rfind("PlayStation 2 disc SLUS_20062: "
                                      "SLUS_200.62, ",
                                      0),
            0u)
      << Rows[0].Description;
  EXPECT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
  EXPECT_EQ(Rows[0].TheArch, Arch::MIPS64EABIEL);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::MIPS64EABIEL);
  EXPECT_EQ(Img->Entry, 0x00100100u);
  ASSERT_TRUE(Img->MIPS);
  EXPECT_TRUE(Img->MIPS->R5900);
}

} // namespace
