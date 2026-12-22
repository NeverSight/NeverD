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
#include <string>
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

Bytes image(const Layout &L = {}) {
  Bytes B(24, 0);
  B[0] = 0xE9;
  B[1] = 3;
  B[2] = 2;
  B[3] = 0x20;
  put32(B, 4, L.Entry);
  B[8] = 0xEE;
  B[12] = static_cast<uint8_t>(L.Chip);
  B[13] = static_cast<uint8_t>(L.Chip >> 8);
  B[17] = 0x8F;
  B[18] = 0x01;
  B[23] = L.Digest;
  uint8_t Checksum = 0xEF;
  const auto Add = [&](uint32_t Address, const Bytes &Data) {
    const size_t At = B.size();
    B.resize(At + 8);
    put32(B, At, Address);
    put32(B, At + 4, static_cast<uint32_t>(Data.size()));
    B.insert(B.end(), Data.begin(), Data.end());
    for (uint8_t Byte : Data)
      Checksum ^= Byte;
  };
  Add(L.ConstantsAt, description());
  Add(kData, Bytes{1, 2, 3, 4, 5, 6, 7, 8});
  Add(kCode, Bytes(std::begin(kCodeBytes), std::end(kCodeBytes)));
  B.resize(B.size() | 15, 0);
  B.push_back(Checksum);
  if (L.Digest) {
    const std::array<uint8_t, 32> Hash = llvm::SHA256::hash(B);
    B.insert(B.end(), Hash.begin(), Hash.end());
  }
  return B;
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
  EXPECT_FALSE(hasAppImageHeader(image({.Chip = 5})));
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
