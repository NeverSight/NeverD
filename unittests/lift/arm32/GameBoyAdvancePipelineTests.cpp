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

TEST(GameBoyAdvancePipeline, ArmLinkedExchangeRequiresUnbrokenDefinitions) {
  struct Case {
    uint32_t Prior;
    uint32_t Load;
    uint32_t Link;
    uint32_t Jump;
    bool Call;
  };
  constexpr uint32_t Load = 0xe59f3010; // ldr r3,[pc,#16]
  constexpr uint32_t Link = 0xe1a0e00f; // mov lr,pc
  constexpr uint32_t Jump = 0xe12fff13; // bx r3
  constexpr uint32_t Move = 0xe1a00000; // mov r0,r0
  const Case Cases[] = {
      {Move, Load, Link, Jump, true},
      {Move, 0xe28f3015, Link, Jump, true},  // adr r3,0x080000f5
      {Move, Load, 0x11a0e00f, Jump, false}, // movne lr,pc
      {Move, Load, 0xe1a0e002, Jump, false}, // mov lr,r2
      {Move, Load, Link, 0xe12fff12, false}, // bx r2
      {0x0a000000, Load, Link, Jump, false}, // beq mov lr,pc
      {0x0a000001, Load, Link, Jump, false}, // beq bx r3
  };
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Prior);
    SCOPED_TRACE(C.Load);
    SCOPED_TRACE(C.Link);
    SCOPED_TRACE(C.Jump);
    auto Bytes = exchange(0xe92d4010); // push {r4,lr}
    Bytes.resize(0xf8);
    auto Put = [&](unsigned At, uint32_t Word) {
      llvm::support::endian::write32le(Bytes.data() + At, Word);
    };
    Put(0xd4, C.Prior);
    Put(0xd8, C.Load);
    Put(0xdc, C.Link);
    Put(0xe0, C.Jump);
    Put(0xe4, 0xe2800003); // add r0,r0,#3
    Put(0xe8, 0xe8bd4010); // pop {r4,lr}
    Put(0xec, 0xe12fff1e); // bx lr
    Put(0xf0, Base + 0xf5);
    Put(0xf4, 0x47703007); // Thumb adds r0,#7; bx lr
    auto Image = loadCartridge(Bytes);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    if (C.Call) {
      EXPECT_EQ(Image->instructionModeAt(Base + 0xe4), InstructionMode::ARM);
      EXPECT_EQ(Image->instructionModeAt(Base + 0xf4), InstructionMode::Thumb);
      EXPECT_FALSE(Image->instructionModeAt(Base + 0xf0));
    }
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    CFGBuilder Builder;
    const std::set<va_t> Entries{Base, Base + 0xf4};
    Builder.setKnownFuncEntries(&Entries);
    const auto F = Builder.build(*Image, Dec, Image->Entry);
    bool CallsThumb = false;
    bool Returned = false;
    for (const auto &Block : F.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Addr == Base + 0xe0)
          CallsThumb |=
              Op.Inputs[0].isConst() && Op.Inputs[0].Offset == Base + 0xf4;
        Returned |= Op.Opcode == NdOp::RETURN && Op.Addr == Base + 0xec;
      }
    EXPECT_EQ(CallsThumb, C.Call);
    if (C.Call) {
      EXPECT_TRUE(Returned);
      bool ThumbCall = false;
      for (const auto &Block : F.Blocks)
        for (const auto &Step : Block.InstructionBoundaries)
          if (Step.Address == Base + 0xe0)
            ThumbCall |= Step.TargetMode == LowInstructionTargetMode::Thumb &&
                         Step.Immediate == Base + 0xf4;
      EXPECT_TRUE(ThumbCall);
    }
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
