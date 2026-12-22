//===- ESPAppImageTests.cpp - Reading Espressif app images ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading ESP app images the tests lay out: the header, the segments, the
/// checksum and the digest, images that fail one of the checks, and how
/// identify, a load and the fast route read one.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/fast/FastDecompile.h"
#include "neverd/loader/ESP/ESPAppImage.h"
#include "neverd/loader/ESP/ESPImageLoader.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::esp;

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes &B, size_t At, uint32_t Value) {
  for (unsigned I = 0; I < 4; ++I)
    B[At + I] = static_cast<uint8_t>(Value >> (8 * I));
}

constexpr uint32_t kConstants = 0x3F400020, kData = 0x3FFB0000,
                   kCode = 0x40080400, kStart = 0x40080410,
                   kHelper = 0x40080420;

// At kCode, ESP-IDF's windowed code:
//   literal: the address of helper
//   start:   entry a1, 32; l32r a8, literal; movi.n a10, 41; callx8 a8;
//            mov.n a2, a10; retw.n
//   helper:  entry a1, 32; addi.n a2, a2, 1; retw.n
const uint8_t kCodeBytes[] = {0x20, 0x04, 0x08, 0x40, 0x00, 0x00, 0x00, 0x00,
                              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                              0x36, 0x41, 0x00, 0x81, 0xfb, 0xff, 0x2c, 0x9a,
                              0xe0, 0x08, 0x00, 0x2d, 0x0a, 0x1d, 0xf0, 0x00,
                              0x36, 0x41, 0x00, 0x1b, 0x22, 0x1d, 0xf0, 0x00};

struct Layout {
  uint16_t Chip = 0;
  uint32_t ConstantsAt = kConstants;
  uint32_t Entry = kStart;
  bool Digest = true;
};

// The app's description: its magic, a version and a project name.
Bytes description() {
  Bytes D(256, 0);
  put32(D, 0, 0xABCD5432);
  std::memcpy(D.data() + 16, "v1.2", 4);
  std::memcpy(D.data() + 48, "blink", 5);
  return D;
}

// An image for chip \p Chip with entry \p Entry and the segments \p
// Segments, each at its address, closed by the checksum and, where \p
// Digest is set, the SHA-256 digest.
Bytes imageOf(uint16_t Chip, uint32_t Entry,
              const std::vector<std::pair<uint32_t, Bytes>> &Segments,
              bool Digest) {
  Bytes B(24, 0);
  B[0] = 0xE9;
  B[1] = static_cast<uint8_t>(Segments.size());
  B[2] = 2;
  B[3] = 0x20;
  put32(B, 4, Entry);
  B[8] = 0xEE;
  B[12] = static_cast<uint8_t>(Chip);
  B[13] = static_cast<uint8_t>(Chip >> 8);
  B[17] = 0x8F;
  B[18] = 0x01;
  B[23] = Digest;
  uint8_t Checksum = 0xEF;
  for (const auto &[Address, Data] : Segments) {
    const size_t At = B.size();
    B.resize(At + 8);
    put32(B, At, Address);
    put32(B, At + 4, static_cast<uint32_t>(Data.size()));
    B.insert(B.end(), Data.begin(), Data.end());
    for (uint8_t Byte : Data)
      Checksum ^= Byte;
  }
  B.resize(B.size() | 15, 0);
  B.push_back(Checksum);
  if (Digest) {
    const std::array<uint8_t, 32> Hash = llvm::SHA256::hash(B);
    B.insert(B.end(), Hash.begin(), Hash.end());
  }
  return B;
}

Bytes image(const Layout &L = {}) {
  return imageOf(L.Chip, L.Entry,
                 {{L.ConstantsAt, description()},
                  {kData, Bytes{1, 2, 3, 4, 5, 6, 7, 8}},
                  {kCode, Bytes(std::begin(kCodeBytes), std::end(kCodeBytes))}},
                 L.Digest);
}

// RISC-V code, as ESP-IDF builds it for the chips whose cores are RV32:
//   start:  addi sp, sp, -16; sw ra, 12(sp); li a0, 41; jal ra, helper;
//           lw ra, 12(sp); addi sp, sp, 16; ret
//   helper: addi a0, a0, 1; ret
Bytes riscvCode() {
  const uint32_t Words[] = {0xff010113, 0x00112623, 0x02900513,
                            0x010000ef, 0x00c12083, 0x01010113,
                            0x00008067, 0x00150513, 0x00008067};
  Bytes Code(sizeof Words);
  for (size_t I = 0; I < std::size(Words); ++I)
    put32(Code, 4 * I, Words[I]);
  return Code;
}

std::string failureOf(const Bytes &B) {
  llvm::Expected<AppImage> I = readAppImage(B);
  if (I)
    return {};
  return llvm::toString(I.takeError());
}

llvm::Expected<BinaryImage> load(const Bytes &B) {
  const auto Buffer = llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(B.data()), B.size()),
      "app.bin", /*RequiresNullTerminator=*/false);
  ESPImageLoader L;
  return L.loadBuffer(Buffer->getMemBufferRef());
}

TEST(ESPAppImage, ReadsTheImage) {
  const Bytes B = image();
  ASSERT_TRUE(hasAppImageHeader(B));
  llvm::Expected<AppImage> I = readAppImage(B);
  ASSERT_TRUE(static_cast<bool>(I)) << llvm::toString(I.takeError());
  EXPECT_EQ(I->Chip, 0u);
  EXPECT_EQ(I->Entry, kStart);
  EXPECT_TRUE(I->DigestAppended);
  ASSERT_EQ(I->Segments.size(), 3u);
  EXPECT_EQ(I->Segments[0].Address, kConstants);
  EXPECT_EQ(I->Segments[0].Kind, Memory::Constant);
  EXPECT_EQ(I->Segments[1].Kind, Memory::Data);
  EXPECT_EQ(I->Segments[2].Address, kCode);
  EXPECT_EQ(I->Segments[2].Kind, Memory::Code);
  EXPECT_EQ(I->Segments[2].Size, sizeof kCodeBytes);
  EXPECT_EQ(I->Project, "blink");
  EXPECT_EQ(I->Version, "v1.2");
  // Without the digest the checksum alone closes the image.
  EXPECT_TRUE(static_cast<bool>(readAppImage(image({.Digest = false}))));
}

TEST(ESPAppImage, RefusesWhatFailsACheck) {
  Bytes Checksum = image({.Digest = false});
  Checksum.back() ^= 1;
  EXPECT_NE(failureOf(Checksum).find("checksum"), std::string::npos);
  Bytes Digest = image();
  Digest.back() ^= 1;
  EXPECT_NE(failureOf(Digest).find("SHA-256 digest is not the image's"),
            std::string::npos);
  Bytes Short = image();
  Short.resize(100);
  EXPECT_NE(failureOf(Short).find("past the end of the file"),
            std::string::npos);
  EXPECT_NE(failureOf(image({.ConstantsAt = 0x10000000}))
                .find("at 0x10000000 lies outside the ESP32's memory"),
            std::string::npos);
  EXPECT_NE(failureOf(image({.Entry = kData}))
                .find("the entry 0x3FFB0000 lies in no segment of code"),
            std::string::npos);
  // ESP32-S3 maps its flash elsewhere.
  EXPECT_NE(failureOf(image({.Chip = 9})).find("outside the ESP32-S3's"),
            std::string::npos);
  // An unknown chip, or an x86 jump, is no image this reads.
  EXPECT_FALSE(hasAppImageHeader(image({.Chip = 1})));
  EXPECT_FALSE(hasAppImageHeader(Bytes{0xE9, 0x10, 0x00, 0x00}));
}

TEST(ESPImageLoader, MapsTheSegments) {
  llvm::Expected<BinaryImage> Img = load(image());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::XTENSA);
  EXPECT_EQ(Img->Bits, Bitness::Bits32);
  EXPECT_EQ(Img->Format, BinaryFormat::Raw);
  EXPECT_EQ(Img->abiFormat(), BinaryFormat::ELF);
  EXPECT_TRUE(Img->LoadsAtLinkAddress);
  EXPECT_EQ(Img->Entry, kStart);
  ASSERT_EQ(Img->Segments.size(), 3u);
  EXPECT_FALSE(Img->Segments[0].isWritable());
  EXPECT_FALSE(Img->Segments[0].isExecutable());
  EXPECT_TRUE(Img->Segments[1].isWritable());
  EXPECT_TRUE(Img->Segments[2].isExecutable());
  EXPECT_FALSE(Img->Segments[2].isWritable());
  const Symbol *Start = Img->findSymbolAt(kStart);
  ASSERT_NE(Start, nullptr);
  EXPECT_EQ(Start->Name, "start");
}

TEST(ESPImageLoader, TheFastRouteReadsTheCode) {
  llvm::Expected<BinaryImage> Img = load(image());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure =
      fast::fastDecompile(*Img, {{kStart, "start"}, {kHelper, "helper"}}, OS);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  // The literal holds helper's address, through which start calls it.
  EXPECT_NE(Text.find("return helper(0x29);"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return a10 + 1;"), std::string::npos) << Text;
}

TEST(ESPAppImage, ReadsTheImageOfARISCVChip) {
  // An ESP32-C3 app: constants and data on the data bus, code in its
  // internal RAM on the instruction bus.
  constexpr uint32_t Code = 0x40380000;
  const Bytes B = imageOf(5, Code,
                          {{0x3C000020, description()},
                           {0x3FC88000, Bytes{1, 2, 3, 4}},
                           {Code, riscvCode()}},
                          true);
  llvm::Expected<AppImage> I = readAppImage(B);
  ASSERT_TRUE(static_cast<bool>(I)) << llvm::toString(I.takeError());
  EXPECT_STREQ(chipName(I->Chip), "ESP32-C3");
  EXPECT_EQ(coresOf(I->Chip), Cores::RV32IMC);
  EXPECT_EQ(I->Project, "blink");
  llvm::Expected<BinaryImage> Img = load(B);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::RISCV32);
  EXPECT_TRUE(Img->RISCV.Multiply);
  EXPECT_TRUE(Img->RISCV.Compressed);
  EXPECT_TRUE(Img->RISCV.Zicsr);
  EXPECT_FALSE(Img->RISCV.Atomic);
  EXPECT_FALSE(Img->RISCV.SingleFloat);
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure =
      fast::fastDecompile(*Img, {{Code, "start"}, {Code + 28, "helper"}}, OS);
  ASSERT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  EXPECT_NE(Text.find("return helper(0x29);"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return a0 + 1;"), std::string::npos) << Text;
}

TEST(ESPAppImage, ChecksumsPaddingWithoutLoadingIt) {
  // esptool pads before a segment the chip maps from flash, so that the
  // segment starts on the MMU's page: the padding's load address is 0.
  constexpr uint32_t Code = 0x42010020;
  const Bytes B = imageOf(5, Code,
                          {{0x3C000020, description()},
                           {0, Bytes(0xFEF0, 0)},
                           {0, Bytes(8, 0xA5)},
                           {Code, riscvCode()}},
                          true);
  llvm::Expected<AppImage> I = readAppImage(B);
  ASSERT_TRUE(static_cast<bool>(I)) << llvm::toString(I.takeError());
  ASSERT_EQ(I->Segments.size(), 2u);
  EXPECT_EQ(I->Segments[0].Address, 0x3C000020u);
  EXPECT_EQ(I->Segments[1].Address, Code);
  // The padding's bytes count in the checksum.
  Bytes Changed = B;
  Changed[24 + 8 + 256 + 8 + 16] ^= 1;
  EXPECT_NE(failureOf(Changed).find("checksum"), std::string::npos)
      << failureOf(Changed);
}

TEST(ESPAppImage, SharedFlashHoldsTheDescriptionsConstantsAndCode) {
  // The ESP32-C6 maps its flash for code and for constants at the same
  // addresses: the segment the app's description starts holds constants,
  // another there holds code. Its RAM is one range for both buses.
  constexpr uint32_t Code = 0x42010000, RAMCode = 0x40800100;
  const std::vector<std::pair<uint32_t, Bytes>> Segments = {
      {0x42000020, description()},
      {0x40800000, Bytes{1, 2, 3, 4}},
      {RAMCode, riscvCode()},
      {Code, riscvCode()}};
  llvm::Expected<AppImage> I = readAppImage(imageOf(13, Code, Segments, true));
  ASSERT_TRUE(static_cast<bool>(I)) << llvm::toString(I.takeError());
  EXPECT_STREQ(chipName(I->Chip), "ESP32-C6");
  EXPECT_EQ(coresOf(I->Chip), Cores::RV32IMAC);
  ASSERT_EQ(I->Segments.size(), 4u);
  EXPECT_EQ(I->Segments[0].Kind, Memory::Constant);
  EXPECT_EQ(I->Segments[1].Kind, Memory::SharedRAM);
  EXPECT_EQ(I->Segments[3].Kind, Memory::Code);
  EXPECT_EQ(I->Version, "v1.2");
  // The entry may lie in the RAM both buses reach.
  llvm::Expected<BinaryImage> Img = load(imageOf(16, RAMCode, Segments, false));
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::RISCV32);
  EXPECT_TRUE(Img->RISCV.Atomic);
  ASSERT_EQ(Img->Segments.size(), 4u);
  EXPECT_FALSE(Img->Segments[0].isExecutable());
  EXPECT_FALSE(Img->Segments[0].isWritable());
  EXPECT_TRUE(Img->Segments[2].isExecutable());
  EXPECT_TRUE(Img->Segments[2].isWritable());
  EXPECT_TRUE(Img->Segments[3].isExecutable());
  EXPECT_FALSE(Img->Segments[3].isWritable());
  // Without the description, constants there cannot be told from code.
  llvm::Expected<AppImage> Bare =
      readAppImage(imageOf(13, Code, {{Code, riscvCode()}}, false));
  ASSERT_TRUE(static_cast<bool>(Bare)) << llvm::toString(Bare.takeError());
  EXPECT_EQ(Bare->Segments[0].Kind, Memory::Code);
}

TEST(ESPImageLoader, IdentifyNamesTheChipAndProjectAndALoadPicksTheLoader) {
  const Bytes B = image();
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("esp-app", "bin", Path));
  {
    std::ofstream Out(Path.str().str(), std::ios::binary);
    Out.write(reinterpret_cast<const char *>(B.data()), B.size());
  }
  const std::vector<LoadCandidate> Rows = identifyFile(Path.str().str());
  const auto Picked = Loader::create(Path.str().str());
  llvm::Expected<BinaryImage> Img =
      Picked ? Picked->load(Path.str().str())
             : llvm::Expected<BinaryImage>(llvm::createStringError(
                   llvm::inconvertibleErrorCode(), "no loader"));
  llvm::sys::fs::remove(Path);
  ASSERT_FALSE(Rows.empty());
  EXPECT_EQ(Rows[0].Row, LoadRow::ESP);
  EXPECT_EQ(Rows[0].Description, "App image for ESP32: blink v1.2 (ESP)");
  EXPECT_TRUE(Rows[0].Loadable);
  EXPECT_EQ(Rows[0].TheArch, Arch::XTENSA);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Entry, kStart);
}

} // namespace
