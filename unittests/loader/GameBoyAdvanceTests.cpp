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
#include <optional>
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
  EXPECT_TRUE(Image->ARMGameBoyAdvance);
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

TEST(GameBoyAdvance, CartridgeIOCanOverrideTheROMBytes) {
  auto Bytes = cartridge();
  llvm::support::endian::write32le(Bytes.data() + 0xc4, 0x12345678);
  auto Reader = RawLoader::detect(Bytes);
  ASSERT_TRUE(Reader);
  auto Image = Reader->loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  // A raw dump and an instruction fetch still have access to the file bytes.
  ASSERT_NE(Image->readVA(Base + 0xc4, 4), nullptr);
  EXPECT_EQ(llvm::support::endian::read32le(Image->readVA(Base + 0xc4, 4)),
            0x12345678u);
  EXPECT_TRUE(Image->isCodeAddress(Base + 0xc4));
  EXPECT_TRUE(Image->readOnlyAfterRelocations(Base + 0xc0, 4));
  EXPECT_FALSE(Image->readOnlyAfterRelocations(Base + 0xc1, 4));
  for (unsigned At = 0xc4; At < 0xca; ++At)
    EXPECT_FALSE(Image->readOnlyAfterRelocations(Base + At, 1)) << At;
  EXPECT_FALSE(Image->mayAccessDeviceMemory(Base + 0xc4, 0));
  EXPECT_FALSE(Image->mayAccessDeviceMemory(InvalidVA, 2));
  EXPECT_TRUE(Image->mayAccessDeviceMemory(Base + 0xc3, 2));
  EXPECT_FALSE(Image->mayAccessDeviceMemory(Base + 0xca, 1));
  EXPECT_FALSE(Image->readImmutableARMLiteral(Base + 0xc4, 4));
  EXPECT_FALSE(Image->readImmutableARMLiteral(Base + 0xc8, 4));
  EXPECT_TRUE(Image->readImmutableARMLiteral(Base + 0xcc, 4));
  EXPECT_FALSE(Image->readOnlyAfterRelocations(Base + 0xc8, 4));
  EXPECT_TRUE(Image->readOnlyAfterRelocations(Base + 0xca, 2));
  EXPECT_TRUE(Image->readOnlyAfterRelocations(Base + 0xcc, 4));

  // The same location in a flat ARM file carries no device semantics.
  Bytes[0xbd] ^= 1;
  RawLoadOptions Options;
  Options.TheArch = Arch::ARM;
  Options.Mode = InstructionMode::ARM;
  Options.Base = Base;
  auto Flat = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Flat)) << llvm::toString(Flat.takeError());
  EXPECT_FALSE(Flat->ARMGameBoyAdvance);
  EXPECT_TRUE(Flat->readOnlyAfterRelocations(Base + 0xc4, 4));
  EXPECT_EQ(Flat->readImmutableARMLiteral(Base + 0xc4, 4), 0x12345678u);
}

TEST(GameBoyAdvance, DeviceMemoryRequiresAPlatformAndAnOverlappingByte) {
  auto Bytes = cartridge();
  auto Reader = RawLoader::detect(Bytes);
  ASSERT_TRUE(Reader);
  auto Image = Reader->loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (va_t At :
       {0x03007ff8u, 0x03fffff9u, 0x03ffffffu, 0x04000000u, 0x04000130u,
        0x040003feu, 0x04000800u, 0x04ff0803u, 0x080000c4u, 0x0a0000c6u,
        0x0c0000c9u, 0x0e000000u, 0x0e00ffffu}) {
    EXPECT_TRUE(Image->mayAccessDeviceMemory(At, 1)) << At;
    EXPECT_TRUE(Image->mayAccessDeviceMemory(At - 1, 2)) << At;
    EXPECT_FALSE(Image->mayAccessDeviceMemory(At, 0)) << At;
  }
  for (va_t At : {0x02000000u, 0x03000000u, 0x03007ff7u, 0x04000400u,
                  0x04000804u, 0x04010000u, 0x05000000u, 0x080000cau,
                  0x0c0000cau, 0x0e010000u, 0xffffffffu})
    EXPECT_FALSE(Image->mayAccessDeviceMemory(At, 1)) << At;
  Image->ARMGameBoyAdvance = false;
  EXPECT_FALSE(Image->mayAccessDeviceMemory(0x04000130, 2));
}

TEST(GameBoyAdvance, RegisterNamesRequireTheExactDeviceAccess) {
  BinaryImage Image;
  EXPECT_TRUE(Image.deviceRegisterName(0x04000130, 2).empty());
  Image.ARMGameBoyAdvance = true;
  EXPECT_EQ(Image.deviceRegisterName(0x04000130, 2), "REG_KEYINPUT");
  EXPECT_EQ(Image.deviceRegisterName(0x040000a4, 4), "REG_FIFO_B");
  EXPECT_EQ(Image.deviceRegisterName(0x040000de, 2), "REG_DMA3CNT_H");
  EXPECT_EQ(Image.deviceRegisterName(0x04000301, 1), "REG_HALTCNT");
  for (va_t At : {0x080000c4u, 0x0a0000c4u, 0x0c0000c4u}) {
    EXPECT_EQ(Image.deviceRegisterName(At, 2), "REG_GPIO_DATA");
    EXPECT_EQ(Image.deviceRegisterName(At + 2, 2), "REG_GPIO_DIRECTION");
    EXPECT_EQ(Image.deviceRegisterName(At + 4, 2), "REG_GPIO_CONTROL");
    EXPECT_TRUE(Image.deviceRegisterName(At + 1, 2).empty());
    EXPECT_TRUE(Image.deviceRegisterName(At, 4).empty());
    EXPECT_TRUE(Image.deviceRegisterName(At + 6, 2).empty());
  }
  for (unsigned Width : {0u, 1u, 4u, 8u})
    EXPECT_TRUE(Image.deviceRegisterName(0x04000130, Width).empty());
  for (va_t At : {0x0400012au, 0x040003feu, 0x04010130u, 0x0e0000c4u})
    EXPECT_TRUE(Image.deviceRegisterName(At, 2).empty());
}

TEST(GameBoyAdvance, CartridgeIODoesNotProveAThumbTarget) {
  for (unsigned Offset : {0xc4u, 0xc8u, 0xccu}) {
    auto Bytes = cartridge();
    Bytes.resize(0xdc);
    llvm::support::endian::write32le(Bytes.data() + Offset, Base + 0xd9);
    // ldr r3, [pc, #-offset] followed by bx r3.
    llvm::support::endian::write32le(Bytes.data() + 0xd0,
                                     0xe51f3000 | (0xd8 - Offset));
    llvm::support::endian::write32le(Bytes.data() + 0xd4, 0xe12fff13);
    llvm::support::endian::write32le(Bytes.data() + 0xd8, 0x47703003);
    auto Reader = RawLoader::detect(Bytes);
    ASSERT_TRUE(Reader);
    auto Image = Reader->loadBuffer(buffer(Bytes));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->instructionModeAt(Base + 0xd8),
              Offset == 0xcc ? std::optional{InstructionMode::Thumb}
                             : std::nullopt)
        << Offset;
  }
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

constexpr va_t RAM = 0x02000000;

std::vector<uint8_t> multiboot() {
  auto Bytes = cartridge();
  Bytes.resize(0x108);
  auto Put = [&](unsigned At, uint32_t Value) {
    llvm::support::endian::write32le(Bytes.data() + At, Value);
  };
  Put(0, 0xea00003a);    // b 0xf0
  Put(0xc0, 0xea00000a); // b 0xf0
  Put(0xe0, 0xea000004); // b 0xf8
  Put(0xf0, 0xe2800007); // add r0, r0, #7
  Put(0xf4, 0xe12fff1e); // bx lr
  Put(0xf8, 0xe2800009); // add r0, r0, #9
  Put(0xfc, 0xe12fff1e); // bx lr
  return Bytes;
}

RawLoadOptions ramOptions() {
  RawLoadOptions Options;
  Options.TheArch = Arch::ARM;
  Options.Mode = InstructionMode::ARM;
  Options.Base = RAM;
  return Options;
}

TEST(GameBoyAdvance, MultibootRequiresTheRamPlacement) {
  const auto Bytes = multiboot();
  auto Cart = RawLoader::detect(Bytes);
  ASSERT_TRUE(Cart);
  auto ROM = Cart->loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(ROM)) << llvm::toString(ROM.takeError());
  EXPECT_EQ(ROM->Entry, Base);
  EXPECT_TRUE(ROM->readOnlyAfterRelocations(Base + 0xf0, 4));

  const auto Options = ramOptions();
  auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Entry, RAM + 0xc0);
  EXPECT_EQ(Image->instructionModeAt(RAM + 0xf0), InstructionMode::ARM);
  EXPECT_FALSE(Image->instructionModeAt(RAM));
  EXPECT_FALSE(Image->instructionModeAt(RAM + 0xc4));
  EXPECT_FALSE(Image->readOnlyAfterRelocations(RAM + 0xf0, 4));
  for (unsigned At : {0u, 0xc0u, 0xc4u, 0xe0u, 0x104u}) {
    const auto *Section = Image->getSectionFor(RAM + At);
    ASSERT_NE(Section, nullptr);
    EXPECT_TRUE(Section->isWritable());
    EXPECT_EQ(Section->isExecutable(), At == 0xc0 || At >= 0xe0);
  }
}

TEST(GameBoyAdvance, MultibootUsesTheSelectedWindowAndEntry) {
  auto Bytes = multiboot();
  Bytes.insert(Bytes.begin(), 17, 0xff);
  Bytes.resize(0x40020, 0xff);
  auto Options = ramOptions();
  Options.Offset = 17;
  Options.Size = 0x108;
  Options.Entry = RAM + 0xe0;
  auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Entry, *Options.Entry);
  EXPECT_EQ(Image->instructionModeAt(RAM + 0xf8), InstructionMode::ARM);
  const auto *Section = Image->getSectionFor(RAM + 0xe0);
  ASSERT_NE(Section, nullptr);
  EXPECT_EQ(Section->FileOff, Options.Offset + 0xe0);
  EXPECT_TRUE(Section->isWritable());
  EXPECT_FALSE(Image->getSectionFor(RAM + 0x108));
}

TEST(GameBoyAdvance, MultibootRejectsNonCodeAndIncompleteEntries) {
  const auto Bytes = multiboot();
  auto Options = ramOptions();
  for (unsigned At : {0u, 4u, 0xbcu, 0xc2u, 0xc4u, 0xdcu, 0xe2u, 0x106u}) {
    Options.Entry = RAM + At;
    auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
    EXPECT_FALSE(static_cast<bool>(Image)) << At;
    if (!Image)
      llvm::consumeError(Image.takeError());
  }
}

TEST(GameBoyAdvance, MultibootDoesNotFreezeAWritableLiteral) {
  auto Bytes = multiboot();
  llvm::support::endian::write32le(Bytes.data() + 0xf0,
                                   0xe59f3008); // ldr r3, [pc, #8]
  llvm::support::endian::write32le(Bytes.data() + 0xf4, 0xe12fff13); // bx r3
  llvm::support::endian::write32le(Bytes.data() + 0x100, RAM + 0x105);
  llvm::support::endian::write32le(Bytes.data() + 0x104, 0x47703007);
  auto Image = RawLoader(ramOptions()).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_FALSE(Image->readOnlyAfterRelocations(RAM + 0x100, 4));
  EXPECT_FALSE(Image->ARMVeneerTargets.count(RAM + 0x104));
  EXPECT_FALSE(Image->instructionModeAt(RAM + 0x104));
}

TEST(GameBoyAdvance, MultibootLimitsTheSelectedProgramToWorkRam) {
  auto Bytes = multiboot();
  Bytes.resize(0x40000);
  auto Reader = RawLoader(ramOptions());
  auto Image = Reader.loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_NE(Image->getSectionFor(RAM + 0x3ffff), nullptr);
  EXPECT_EQ(Image->getSectionFor(RAM + 0x40000), nullptr);
  Bytes.push_back(0);
  auto TooLarge = Reader.loadBuffer(buffer(Bytes));
  ASSERT_FALSE(static_cast<bool>(TooLarge));
  EXPECT_TRUE(llvm::StringRef(llvm::toString(TooLarge.takeError()))
                  .contains("exceeds work RAM"));
}

TEST(GameBoyAdvance, MultibootRequiresACompleteBranchTargetInCode) {
  for (uint32_t Word : {0xeaffffcdu, 0xeaffffffu, 0xea00000fu, 0xea000010u}) {
    auto Bytes = multiboot();
    Bytes.pop_back();
    // Before the image, boot parameters, a partial word or past the end.
    llvm::support::endian::write32le(Bytes.data() + 0xc0, Word);
    auto Image = RawLoader(ramOptions()).loadBuffer(buffer(Bytes));
    ASSERT_FALSE(static_cast<bool>(Image)) << Word;
    EXPECT_TRUE(llvm::StringRef(llvm::toString(Image.takeError()))
                    .contains("branch leaves the program"));
  }
}

TEST(GameBoyAdvance, JoybusMaySupplyTheOnlyBootBranch) {
  auto Bytes = multiboot();
  llvm::support::endian::write32le(Bytes.data() + 0xc0, 0);
  auto Options = ramOptions();
  Options.Entry = RAM + 0xe0;
  auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Entry, RAM + 0xe0);
  EXPECT_FALSE(Image->instructionModeAt(RAM + 0xc0));
  EXPECT_EQ(Image->instructionModeAt(RAM + 0xf8), InstructionMode::ARM);
  const auto *Section = Image->getSectionFor(RAM + 0xc0);
  ASSERT_NE(Section, nullptr);
  EXPECT_TRUE(Section->isWritable());
  EXPECT_FALSE(Section->isExecutable());
}

TEST(GameBoyAdvance, MultibootFollowsPCRelativeThumbExchange) {
  auto Bytes = multiboot();
  llvm::support::endian::write32le(Bytes.data() + 0xf0,
                                   0xe28f3009); // adr r3, 0x101
  llvm::support::endian::write32le(Bytes.data() + 0xf4, 0xe12fff13); // bx r3
  llvm::support::endian::write32le(Bytes.data() + 0x100, 0x4770300c);
  auto Image = RawLoader(ramOptions()).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->instructionModeAt(RAM + 0x100), InstructionMode::Thumb);
}

TEST(GameBoyAdvance, FlatRamNeedsBothHeaderAndBootBranchForMultiboot) {
  for (uint32_t Word : {0u, 0xeb00000au, 0x1a00000au, 0xea00000au}) {
    auto Bytes = multiboot();
    llvm::support::endian::write32le(Bytes.data() + 0xc0, Word);
    if (Word == 0xea00000a)
      Bytes[0xbd] ^= 1;
    auto Image = RawLoader(ramOptions()).loadBuffer(buffer(Bytes));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->Entry, RAM);
    EXPECT_EQ(Image->Segments.size(), 1u);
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
