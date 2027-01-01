//===- GameBoyAdvanceTests.cpp - Cartridge image loading --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/Raw/ISAIdentify.h"
#include "neverd/loader/Raw/RawLoader.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <vector>

namespace neverd {
namespace {

constexpr va_t Base = 0x08000000;

void updateCheck(std::vector<uint8_t> &Bytes) {
  uint8_t Sum = 0x19;
  for (unsigned I = 0xa0; I <= 0xbc; ++I)
    Sum += Bytes[I];
  Bytes[0xbd] = -Sum;
}

// A small homebrew image. No boot logo, no symbols and no filename hint.
std::vector<uint8_t> cartridge() {
  std::vector<uint8_t> Bytes(0xd8);
  llvm::support::endian::write32le(Bytes.data(), 0xea000032); // b 0x080000d0
  Bytes[0xa0] = 'N';
  Bytes[0xb2] = 0x96;
  updateCheck(Bytes);
  llvm::support::endian::write32le(Bytes.data() + 0xd0,
                                   0xe3a0002a); // mov r0,#42
  llvm::support::endian::write32le(Bytes.data() + 0xd4, 0xe12fff1e); // bx lr
  return Bytes;
}

llvm::MemoryBufferRef buffer(llvm::ArrayRef<uint8_t> Bytes) {
  return {llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                          Bytes.size()),
          "image.bin"};
}

TEST(GameBoyAdvance, FingerprintAndLoaderAgreeOnTheResetInstruction) {
  const auto Bytes = cartridge();
  const auto Found = readRawFingerprint(Bytes);
  ASSERT_TRUE(Found);
  EXPECT_TRUE(Found->Name.contains("Game Boy Advance"));
  EXPECT_EQ(Found->Processor, "arm");
  EXPECT_EQ(Found->Base, Base);
  EXPECT_EQ(Found->Entry, Base);
  auto Reader = RawLoader::detect(Bytes);
  ASSERT_TRUE(Reader);
  auto Image = Reader->loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::ARM);
  EXPECT_EQ(Image->Bits, Bitness::Bits32);
  EXPECT_EQ(Image->Base, Found->Base);
  EXPECT_EQ(Image->Entry, Found->Entry);
  EXPECT_EQ(Image->instructionModeAt(Base), InstructionMode::ARM);
  EXPECT_FALSE(Image->ARMMicrocontrollerProfile);
  EXPECT_TRUE(Image->isCodeAddress(Base));
  EXPECT_TRUE(Image->isCodeAddress(Base + 3));
  EXPECT_FALSE(Image->isCodeAddress(Base + 4));
  EXPECT_FALSE(Image->isCodeAddress(Base + 0xbf));
  EXPECT_TRUE(Image->isCodeAddress(Base + 0xc0));
  EXPECT_TRUE(Image->isCodeAddress(Base + 0xd0));
  EXPECT_FALSE(Image->isCodeAddress(Base + Bytes.size()));
  const auto *Title = Image->readVA(Base + 0xa0, 1);
  ASSERT_NE(Title, nullptr);
  EXPECT_EQ(*Title, 'N');
  ASSERT_NE(Image->getSectionFor(Base + 0xa0), nullptr);
  EXPECT_FALSE(Image->getSectionFor(Base + 0xa0)->isWritable());
}

TEST(GameBoyAdvance, FollowsAPointerOnlyWhenTheBranchReadsIt) {
  for (const bool Overwrite : {false, true}) {
    auto Bytes = cartridge();
    Bytes.resize(0xe4);
    auto Put = [&](unsigned At, uint32_t Word) {
      llvm::support::endian::write32le(Bytes.data() + At, Word);
    };
    Put(0xd0, 0xe59f3004);                          // ldr r3, [pc, #4]
    Put(0xd4, Overwrite ? 0xe1a03002 : 0xe1a00000); // mov r3,r2 or mov r0,r0
    Put(0xd8, 0xe12fff13);                          // bx r3
    Put(0xdc, Base + 0xe1);
    Put(0xe0, 0x47703007); // Thumb adds r0,#7; bx lr
    auto Reader = RawLoader::detect(Bytes);
    ASSERT_TRUE(Reader);
    auto Image = Reader->loadBuffer(buffer(Bytes));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->instructionModeAt(Base + 0xd0), InstructionMode::ARM);
    EXPECT_FALSE(Image->instructionModeAt(Base + 0xdc));
    if (Overwrite) {
      EXPECT_FALSE(Image->instructionModeAt(Base + 0xe0));
      EXPECT_TRUE(Image->ARMVeneerTargets.empty());
    } else {
      EXPECT_EQ(Image->instructionModeAt(Base + 0xe0), InstructionMode::Thumb);
      EXPECT_TRUE(Image->ARMVeneerTargets.count(Base + 0xe0));
    }
  }
}

TEST(GameBoyAdvance, RequiresAnInFileArmBranchBeyondTheHeader) {
  for (const auto Word : {0xe1a00000u, 0xeb000032u, 0x1a000032u, 0xfa000032u,
                          0xeafffffdu, 0xea00002du, 0xea000034u}) {
    auto Bytes = cartridge();
    llvm::support::endian::write32le(Bytes.data(), Word);
    EXPECT_FALSE(readRawFingerprint(Bytes)) << Word;
    EXPECT_FALSE(RawLoader::detect(Bytes)) << Word;
  }
  for (unsigned Size : {0u, 3u, 0xb2u, 0xbdu, 0xbfu, 0xc0u, 0xd3u}) {
    auto Bytes = cartridge();
    Bytes.resize(Size);
    EXPECT_FALSE(readRawFingerprint(Bytes)) << Size;
    EXPECT_FALSE(RawLoader::detect(Bytes)) << Size;
  }
  auto Bytes = cartridge();
  Bytes.resize(0xd4);
  EXPECT_TRUE(readRawFingerprint(Bytes));
  llvm::support::endian::write32le(Bytes.data(), 0xea00002e); // b 0x080000c0
  EXPECT_TRUE(readRawFingerprint(Bytes));
}

TEST(GameBoyAdvance, RequiresConsistentHeaderFields) {
  for (unsigned Field : {0xa0u, 0xafu, 0xb1u, 0xb2u, 0xb3u, 0xbdu}) {
    auto Bytes = cartridge();
    Bytes[Field] ^= 0x80;
    if (Field != 0xbd)
      updateCheck(Bytes);
    EXPECT_FALSE(readRawFingerprint(Bytes)) << Field;
    EXPECT_FALSE(RawLoader::detect(Bytes)) << Field;
  }
}

TEST(GameBoyAdvance, RejectsEntryInHeaderOrBetweenArmInstructions) {
  const auto Bytes = cartridge();
  for (const auto Offset : {4u, 0xacu, 0xbcu, 0xc2u, 0xd6u}) {
    RawLoadOptions Options;
    Options.TheArch = Arch::ARM;
    Options.Mode = InstructionMode::ARM;
    Options.Base = Base;
    Options.Entry = Base + Offset;
    auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
    EXPECT_FALSE(static_cast<bool>(Image)) << Offset;
    if (!Image)
      llvm::consumeError(Image.takeError());
  }
}

TEST(GameBoyAdvance, RejectsBadExchangeDestinations) {
  for (const auto Target : {Base + 0xa1, Base + 0xe2, Base + 0xe5}) {
    auto Bytes = cartridge();
    Bytes.resize(0xe4);
    llvm::support::endian::write32le(Bytes.data() + 0xd0, 0xe59f3000);
    llvm::support::endian::write32le(Bytes.data() + 0xd4, 0xe12fff13);
    llvm::support::endian::write32le(Bytes.data() + 0xd8, Target);
    auto Reader = RawLoader::detect(Bytes);
    ASSERT_TRUE(Reader);
    auto Image = Reader->loadBuffer(buffer(Bytes));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_TRUE(Image->ARMVeneerTargets.empty()) << Target;
  }
}

TEST(GameBoyAdvance, ExplicitFlatArmPlacementIsPreserved) {
  const auto Bytes = cartridge();
  RawLoadOptions Options;
  Options.TheArch = Arch::ARM;
  Options.Mode = InstructionMode::ARM;
  Options.Base = 0x02000000;
  Options.Entry = Options.Base + 0xd0;
  auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Base, Options.Base);
  EXPECT_EQ(Image->Entry, *Options.Entry);
  EXPECT_EQ(Image->Segments.size(), 1u);
}

} // namespace
} // namespace neverd
