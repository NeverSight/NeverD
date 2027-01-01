//===- GameBoyAdvancePipelineTests.cpp - ARM cartridge branches ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/Raw/RawLoader.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <set>
#include <vector>

namespace neverd {
namespace {

constexpr va_t Base = 0x08000000;

// A homebrew reset branch and an ARM stub. Only a proven address in
// r3 should become the destination of a direct tail call.
std::vector<uint8_t> exchange(uint32_t Producer) {
  std::vector<uint8_t> Bytes(0xe4);
  auto Put = [&](unsigned At, uint32_t Value) {
    llvm::support::endian::write32le(Bytes.data() + At, Value);
  };
  Put(0, 0xea000032); // b 0x080000d0
  Bytes[0xb2] = 0x96;
  Bytes[0xbd] = 0x51;
  Put(0xd0, Producer);
  Put(0xd4, 0xe12fff13); // bx r3
  Put(0xd8, Base + 0xe1);
  Put(0xe0, 0x47703007); // Thumb adds r0,#7; bx lr
  return Bytes;
}

llvm::Expected<BinaryImage> loadCartridge(llvm::ArrayRef<uint8_t> Bytes) {
  auto Loader = RawLoader::detect(Bytes);
  if (!Loader)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "cartridge not recognized");
  return Loader->loadBuffer(
      {llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                       Bytes.size()),
       "homebrew.bin"});
}

TEST(GameBoyAdvancePipeline, ExchangeNeedsASameBlockConstant) {
  for (uint32_t Producer : {0xe59f3000u,    // ldr r3,[pc]
                            0xe28f3009u,    // adr r3,0x080000e1
                            0x128f3009u,    // addne r3,pc,#9
                            0xe59f2000u,    // ldr r2,[pc]
                            0xe1a03002u}) { // mov r3,r2
    SCOPED_TRACE(Producer);
    auto Image = loadCartridge(exchange(Producer));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    const bool Fixed = Producer == 0xe59f3000 || Producer == 0xe28f3009;
    EXPECT_EQ(Image->ARMVeneerTargets.count(Base + 0xe0), Fixed);
    EXPECT_FALSE(Image->instructionModeAt(Base + 0xd8));
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    CFGBuilder Builder;
    const std::set<va_t> Entries{Base, Base + 0xe0};
    Builder.setKnownFuncEntries(&Entries);
    const auto F = Builder.build(*Image, Dec, Image->Entry);
    ASSERT_TRUE(F.DecodeFailureAddresses.empty());
    bool Direct = false;
    for (const auto &Block : F.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Addr == Base + 0xd4)
          Direct |=
              Op.Inputs[0].isConst() && Op.Inputs[0].Offset == Base + 0xe0;
    EXPECT_EQ(Direct, Fixed);
  }
}

TEST(GameBoyAdvancePipeline, ThumbExchangePCResumesInArmAfterPadding) {
  auto Bytes = exchange(0xe59f3000);
  Bytes.resize(0xec);
  llvm::support::endian::write32le(Bytes.data() + 0xe0,
                                   0x46c04778); // bx pc; nop
  llvm::support::endian::write32le(Bytes.data() + 0xe4, 0xe2800007);
  llvm::support::endian::write32le(Bytes.data() + 0xe8, 0xe12fff1e);
  auto Image = loadCartridge(Bytes);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->instructionModeAt(Base + 0xe0), InstructionMode::Thumb);
  EXPECT_FALSE(Image->instructionModeAt(Base + 0xe2));
  EXPECT_EQ(Image->instructionModeAt(Base + 0xe4), InstructionMode::ARM);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const auto F = CFGBuilder().build(*Image, Dec, Base + 0xe0);
  ASSERT_TRUE(F.DecodeFailureAddresses.empty());
  bool Resumed = false;
  for (const auto &Block : F.Blocks)
    for (const auto &Op : Block.Ops) {
      EXPECT_NE(Op.Addr, Base + 0xe2);
      Resumed |= Op.Addr == Base + 0xe8 && Op.Opcode == NdOp::RETURN;
    }
  EXPECT_TRUE(Resumed);
}

} // namespace
} // namespace neverd
