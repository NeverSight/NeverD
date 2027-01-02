//===- GameBoyAdvancePipelineTests.cpp - ARM cartridge branches ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/ARM/IndexedDispatch.h"
#include "neverd/loader/Raw/RawLoader.h"

#include "llvm/ADT/bit.h"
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

TEST(GameBoyAdvancePipeline, IndexedPCNeedsEverySlotAndAnUnbrokenGuard) {
  for (bool Branches : {false, true}) {
    SCOPED_TRACE(Branches);
    auto Bytes = exchange(0xe3500002); // cmp r0, #2
    Bytes.resize(0xf4);
    auto Put = [&](unsigned At, uint32_t Value) {
      llvm::support::endian::write32le(Bytes.data() + At, Value);
    };
    Put(0xd4, Branches ? 0x908ff100 : 0x979ff100); // addls or ldrls pc
    Put(0xd8, 0xea000004);                         // b default
    Put(0xdc, Branches ? 0xea000001 : Base + 0xe8);
    Put(0xe0, Branches ? 0xea000001 : Base + 0xec);
    Put(0xe4, Branches ? 0xea000000 : Base + 0xec);
    for (auto At : {0xe8, 0xec, 0xf0})
      Put(At, 0xe12fff1e); // bx lr
    const auto Check = [&](bool Valid) {
      auto Image = loadCartridge(Bytes);
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      const auto Targets = [&](unsigned Count, bool Code) {
        return armCartridgeTargets(*Image, Base + 0xd5, Base + 0xdc, Count,
                                   Code);
      };
      if (Valid) {
        const std::vector<va_t> Expected =
            Branches ? std::vector<va_t>{Base + 0xdc, Base + 0xe0, Base + 0xe4}
                     : std::vector<va_t>{Base + 0xe8, Base + 0xec, Base + 0xec};
        EXPECT_EQ(Targets(3, Branches), Expected);
        for (auto At : {0xdc, 0xe0, 0xe4})
          EXPECT_EQ(Image->instructionModeAt(Base + At).has_value(), Branches);
        EXPECT_EQ(Image->instructionModeAt(Base + 0xe8), InstructionMode::ARM);
      } else {
        EXPECT_TRUE(Targets(3, Branches).empty());
      }
      EXPECT_TRUE(Targets(2, Branches).empty());
      EXPECT_TRUE(Targets(3, !Branches).empty());
    };
    Check(true);
    Put(0, 0xea000031);    // b 0xcc
    Put(0xcc, 0x0a000000); // beq 0xd4 bypasses cmp
    Check(false);
    Put(0, 0xea000032);
    Put(0xe4, Branches ? 0xe1a00000 : Base + 0xed);
    Check(false); // One non-branch slot or one misaligned destination.
  }
}

TEST(GameBoyAdvancePipeline, ConditionalExchangeNeedsAllIncomingDefinitions) {
  for (uint32_t Producer : {0xe28f3019u,    // adr r3,0x080000f1
                            0xe59f3010u,    // ldr r3,[pc,#16]
                            0xe59f3011u}) { // ldr r3,[pc,#17] rotates right
    SCOPED_TRACE(Producer);
    auto Bytes = exchange(Producer);
    Bytes.resize(0xf4);
    auto Put = [&](unsigned At, uint32_t Value) {
      llvm::support::endian::write32le(Bytes.data() + At, Value);
    };
    Put(0xd4, 0xe1a02003); // mov r2,r3
    Put(0xd8, 0xe3500009); // cmp r0,#9
    Put(0xdc, 0x012fff12); // bxeq r2
    Put(0xe0, 0xe3a0003d); // mov r0,#61
    Put(0xe4, 0xe12fff1e); // bx lr
    const uint32_t Pointer = Base + 0xf1;
    Put(0xe8, Producer == 0xe59f3011 ? llvm::rotl(Pointer, 8) : Pointer);
    Put(0xf0, 0x47703007); // Thumb adds r0,#7; bx lr
    for (bool Bypass : {false, true}) {
      SCOPED_TRACE(Bypass);
      if (Bypass) {
        Put(0, 0xea000031);    // b 0xcc
        Put(0xcc, 0x0a000001); // beq 0xd8 skips both definitions
      }
      auto Image = loadCartridge(Bytes);
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      Decoder Dec;
      ASSERT_TRUE(Dec.init(*Image));
      CFGBuilder Builder;
      const std::set<va_t> Entries{Base, Base + 0xf0};
      Builder.setKnownFuncEntries(&Entries);
      const auto F = Builder.build(*Image, Dec, Image->Entry);
      bool Direct = false;
      bool Fallthrough = false;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops) {
          if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::COND_BR) &&
              Op.NumInputs && Op.Inputs[0].isConst())
            Direct |= Op.Inputs[0].Offset == Base + 0xf0;
          Fallthrough |= Op.Addr == Base + 0xe0;
        }
      EXPECT_EQ(Direct, !Bypass);
      EXPECT_TRUE(Fallthrough);
    }
  }
}

TEST(GameBoyAdvancePipeline, BIOSServicesUseTheServiceByteOfTheCurrentImage) {
  auto Image = loadCartridge(exchange(0xe59f3000));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const auto Check = [&](uint32_t Word, Intrinsic Expected,
                         bool Terminates = false) {
    SCOPED_TRACE(Word);
    uint8_t Bytes[sizeof(Word)];
    llvm::support::endian::write32le(Bytes, Word);
    DecodedInsn Insn{};
    ASSERT_EQ(Dec.decodeOne(Bytes, sizeof(Bytes), Image->Entry, Insn), 4);
    std::vector<LowOp> Ops;
    EXPECT_EQ(Dec.isFunctionTerminator(Insn), Terminates);
    Dec.liftToLow(Insn, Ops);
    unsigned Calls = 0;
    for (const auto &Op : Ops) {
      if (Op.Opcode != NdOp::INTRINSIC)
        continue;
      ++Calls;
      ASSERT_GE(Op.NumInputs, 1);
      EXPECT_EQ(Op.Inputs[0].Offset, static_cast<unsigned>(Expected));
      if (Expected == Intrinsic::ArmGBASoftReset ||
          Expected == Intrinsic::ArmGBAHardReset ||
          Expected == Intrinsic::ArmGBAHalt) {
        EXPECT_EQ(Op.NumInputs, 1);
        EXPECT_EQ(Op.Output.Size, 0);
      } else if (Expected != Intrinsic::ArmSvc) {
        ASSERT_EQ(Op.NumInputs, 3);
        EXPECT_TRUE(Op.Inputs[1].isReg());
        EXPECT_TRUE(Op.Inputs[2].isReg());
        EXPECT_EQ(Op.Inputs[1].Size, sizeof(uint32_t));
        EXPECT_EQ(Op.Inputs[2].Size, sizeof(uint32_t));
      }
    }
    EXPECT_EQ(Calls, 1u);
  };
  Check(0xef060001, Intrinsic::ArmGBADiv);
  Check(0xef07ffff, Intrinsic::ArmGBADivArm);
  Check(0xef000006, Intrinsic::ArmGBASoftReset, true);
  Check(0xef26abcd, Intrinsic::ArmGBAHardReset, true);
  Check(0x0f000000, Intrinsic::ArmGBASoftReset);
  Check(0x1f260000, Intrinsic::ArmGBAHardReset);
  Check(0xef020000, Intrinsic::ArmGBAHalt);
  Check(0xef310000, Intrinsic::ArmSvc);
  Image->ARMGameBoyAdvance = false;
  ASSERT_TRUE(Dec.selectMode(*Image, Image->Entry));
  Check(0xef020000, Intrinsic::ArmSvc);
  Check(0xef060000, Intrinsic::ArmSvc);
  Check(0xef000000, Intrinsic::ArmSvc);
  Check(0xef260000, Intrinsic::ArmSvc);
}

TEST(GameBoyAdvancePipeline, WaitingReadsTheRegistersBeforeClobberingThem) {
  auto Image = loadCartridge(exchange(0xe59f3000));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  constexpr uint8_t Code[] = {0xcd, 0xab, 0x04, 0xef}; // swi IntrWait
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), Image->Entry, Insn), 4);
  std::vector<LowOp> Ops;
  Dec.liftToLow(Insn, Ops);
  bool Waited = false;
  std::set<uint64_t> Clobbered;
  for (const auto &Op : Ops) {
    if (Op.Opcode != NdOp::INTRINSIC)
      continue;
    ASSERT_EQ(Op.NumInputs, 3);
    if (Op.Inputs[0].Offset == unsigned(Intrinsic::ArmGBAIntrWait)) {
      EXPECT_FALSE(Waited);
      EXPECT_EQ(Op.Output.Size, 0);
      EXPECT_EQ(Op.Inputs[1], NdVar::reg(armreg::R0, 4));
      EXPECT_EQ(Op.Inputs[2], NdVar::reg(armreg::R1, 4));
      Waited = true;
      continue;
    }
    EXPECT_TRUE(Waited);
    EXPECT_EQ(Op.Inputs[0].Offset, unsigned(Intrinsic::ArmGBAUnspecified));
    EXPECT_EQ(Op.Inputs[1], NdVar::cst(4, 4));
    ASSERT_TRUE(Op.Inputs[2].isConst());
    EXPECT_EQ(Op.Output, NdVar::reg(armreg::R0 + Op.Inputs[2].Offset * 4, 4));
    EXPECT_TRUE(Clobbered.insert(Op.Output.Offset).second);
  }
  EXPECT_TRUE(Waited);
  EXPECT_EQ(Clobbered,
            (std::set<uint64_t>{armreg::R0, armreg::R1, armreg::R3}));
}

TEST(GameBoyAdvancePipeline, SqrtDefinesR0AndDiscardsScratchInputs) {
  auto Image = loadCartridge(exchange(0xe59f3000));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  constexpr uint8_t Code[] = {0x00, 0x00, 0x08, 0xef};
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), Image->Entry, Insn), 4);
  std::vector<LowOp> Ops;
  Dec.liftToLow(Insn, Ops);
  unsigned Outputs = 0;
  for (const auto &Op : Ops) {
    if (Op.Opcode != NdOp::INTRINSIC)
      continue;
    ASSERT_TRUE(Op.Output.isReg());
    ASSERT_EQ(Op.Output.Size, sizeof(uint32_t));
    ASSERT_GE(Op.NumInputs, 2);
    if (Op.Inputs[0].Offset == unsigned(Intrinsic::ArmGBASqrt)) {
      EXPECT_EQ(Op.NumInputs, 2);
      EXPECT_EQ(Op.Output.Offset, armreg::R0);
      EXPECT_EQ(Op.Inputs[1], Op.Output);
      Outputs |= 1;
    } else {
      ASSERT_EQ(Op.Inputs[0].Offset, unsigned(Intrinsic::ArmGBAUnspecified));
      ASSERT_EQ(Op.NumInputs, 3);
      ASSERT_TRUE(Op.Inputs[1].isConst() && Op.Inputs[2].isConst());
      EXPECT_EQ(Op.Inputs[1].Offset, 8u);
      const auto R = Op.Inputs[2].Offset;
      ASSERT_TRUE(R == 1 || R == 3);
      EXPECT_EQ(Op.Output.Offset, R == 1 ? armreg::R1 : armreg::R3);
      Outputs |= 1u << R;
    }
  }
  EXPECT_EQ(Outputs, 0xbu);
}

TEST(GameBoyAdvancePipeline, MemoryProfileFollowsTheSelectedImage) {
  auto Image = loadCartridge(exchange(0xe59f3000));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const auto Check = [&](bool Rotate) {
    constexpr uint8_t Bytes[] = {0x00, 0x00, 0x91, 0xe5}; // ldr r0,[r1]
    DecodedInsn Insn{};
    ASSERT_EQ(Dec.decodeOne(Bytes, sizeof(Bytes), Image->Entry, Insn), 4);
    std::vector<LowOp> Ops;
    Dec.liftToLow(Insn, Ops);
    unsigned Loads = 0;
    bool Right = false;
    for (const auto &Op : Ops) {
      Loads += Op.Opcode == NdOp::LOAD;
      Right |= Op.Opcode == NdOp::INT_RIGHT;
    }
    EXPECT_EQ(Loads, 1u);
    EXPECT_EQ(Right, Rotate);
  };
  Check(true);
  for (bool Cartridge : {false, true}) {
    Image->ARMGameBoyAdvance = Cartridge;
    ASSERT_TRUE(Dec.selectMode(*Image, Image->Entry));
    Check(Cartridge);
  }
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::ARM));
  Check(false);
}

TEST(GameBoyAdvancePipeline, LiteralRangeCoversOnlyTheBusBytes) {
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::ARM));
  const auto Check = [&](uint32_t Word, unsigned Nominal, unsigned Size,
                         unsigned First, unsigned Width) {
    SCOPED_TRACE(Word);
    uint8_t Bytes[sizeof(Word)];
    llvm::support::endian::write32le(Bytes, Word);
    DecodedInsn Insn{};
    ASSERT_EQ(Dec.decodeOne(Bytes, sizeof(Bytes), Base + 0xd0, Insn), 4);
    ASSERT_NE(Insn.Raw, nullptr);
    for (bool ARM7 : {false, true}) {
      const auto Read = armLiteralRange(*Insn.Raw, Dec.currentMode(), ARM7);
      ASSERT_TRUE(Read.has_value());
      EXPECT_EQ(Read->first, Base + (ARM7 ? First : Nominal));
      EXPECT_EQ(Read->second - Read->first, ARM7 ? Width : Size);
    }
  };
  Check(0xe51f3017, 0xc1, 4, 0xc0, 4); // ldr r3,[pc,#-23]
  Check(0xe15f01b7, 0xc1, 2, 0xc0, 2); // ldrh r0,[pc,#-23]
  Check(0xe15f01f7, 0xc1, 2, 0xc1, 1); // ldrsh r0,[pc,#-23]
  Check(0xe15f01f6, 0xc2, 2, 0xc2, 2); // ldrsh r0,[pc,#-22]
  Check(0xe55f0017, 0xc1, 1, 0xc1, 1); // ldrb r0,[pc,#-23]
}

TEST(GameBoyAdvancePipeline, ExchangeUsesTheRotatedWordOfTheBusRead) {
  // The aligned word contains the Thumb pointer rotated to the left.
  // Reading four consecutive bytes from the encoded address is wrong.
  for (uint32_t Pool : {0xc0u, 0xc4u, 0xc8u, 0xdcu}) {
    for (unsigned Lane : {1u, 2u, 3u}) {
      SCOPED_TRACE(Pool);
      SCOPED_TRACE(Lane);
      const uint32_t Effective = Pool + Lane;
      const uint32_t Load = Effective < 0xd8 ? 0xe51f3000 + (0xd8 - Effective)
                                             : 0xe59f3000 + (Effective - 0xd8);
      auto Bytes = exchange(Load);
      const uint32_t Pointer = Base + 0xe1;
      llvm::support::endian::write32le(Bytes.data() + Pool,
                                       llvm::rotl(Pointer, Lane * 8));
      auto Image = loadCartridge(Bytes);
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      // The cartridge may supply live GPIO data at either of these words.
      const bool Fixed = Pool != 0xc4 && Pool != 0xc8;
      EXPECT_EQ(Image->ARMVeneerTargets.count(Base + 0xe0), Fixed);
      EXPECT_FALSE(Image->instructionModeAt(Base + Pool));
      if (Fixed)
        EXPECT_EQ(Image->instructionModeAt(Base + 0xe0),
                  InstructionMode::Thumb);
      Decoder Dec;
      ASSERT_TRUE(Dec.init(*Image));
      CFGBuilder Builder;
      const std::set<va_t> Entries{Base, Base + 0xe0};
      Builder.setKnownFuncEntries(&Entries);
      const auto F = Builder.build(*Image, Dec, Image->Entry);
      bool Direct = false;
      for (const auto &Block : F.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Addr == Base + 0xd4)
            Direct |=
                Op.Inputs[0].isConst() && Op.Inputs[0].Offset == Base + 0xe0;
      EXPECT_EQ(Direct, Fixed);
    }
  }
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

llvm::Expected<BinaryImage> loadThumbProgram(llvm::ArrayRef<uint16_t> Code) {
  auto Bytes = exchange(0xe59f3000);
  unsigned At = 0xe0;
  Bytes.resize(At + 2 * Code.size());
  for (const uint16_t Half : Code) {
    llvm::support::endian::write16le(Bytes.data() + At, Half);
    At += 2;
  }
  return loadCartridge(Bytes);
}

void expectThumbExchange(const BinaryImage &Image, Decoder &Dec, unsigned Entry,
                         unsigned BX, bool IsReturn) {
  SCOPED_TRACE(Entry);
  const auto F = CFGBuilder().build(Image, Dec, Base + Entry);
  bool Reached = false, Returned = false, Calls = false;
  for (const auto &Block : F.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Addr == Base + BX) {
        Reached = true;
        Returned |= Op.Opcode == NdOp::RETURN;
        Calls |= Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
      }
  EXPECT_TRUE(Reached);
  EXPECT_EQ(Returned && !Calls, IsReturn);
}

TEST(GameBoyAdvancePipeline, ResetProofFollowsTheUntakenEdge) {
  for (bool Returns : {true, false}) {
    auto Bytes = exchange(0xe3500009); // cmp r0,#9
    llvm::support::endian::write32le(Bytes.data() + 0xd4, 0x0f000000); // swieq
    llvm::support::endian::write32le(Bytes.data() + 0xd8,
                                     Returns ? 0xe12fff1e
                                             : 0xef260000); // bx lr or reset
    auto Image = loadCartridge(Bytes);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    CFGBuilder Builder;
    const auto F = Builder.build(*Image, Dec, Image->Entry);
    EXPECT_EQ(lowFunctionNeverReturns(F, Arch::ARM), !Returns);
  }
}

TEST(GameBoyAdvancePipeline, ExchangeOnlyRequestsTheCalleeProof) {
  for (bool Returns : {true, false}) {
    auto Bytes = exchange(0xe28f3009); // adr r3,0x080000e1
    llvm::support::endian::write16le(Bytes.data() + 0xe0,
                                     Returns ? 0x4770
                                             : 0xdf00); // bx lr or reset
    auto Image = loadCartridge(Bytes);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    const std::set<va_t> Entries{Base, Base + 0xe0};
    InternalNoReturnIndex Proof(*Image, &Entries, nullptr, nullptr, nullptr);
    EXPECT_TRUE(Proof.mayNeverReturn(Image->Entry));
    EXPECT_EQ(Proof.neverReturns(Image->Entry, 0), !Returns);
  }
}

TEST(GameBoyAdvancePipeline, BIOSResetCannotDiscoverUnreachableCallees) {
  for (const uint32_t SWI :
       {0xef000008u, 0xef26abcdu, 0x0f260000u, 0xef050000u}) {
    SCOPED_TRACE(SWI);
    auto Bytes = exchange(SWI);
    llvm::support::endian::write32le(Bytes.data() + 0xd4,
                                     0xe28f3005); // adr r3, 0xe1
    llvm::support::endian::write32le(Bytes.data() + 0xd8, 0xe12fff13); // bx r3
    auto Image = loadCartridge(Bytes);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    const bool Live = SWI == 0x0f260000 || SWI == 0xef050000;
    EXPECT_EQ(Image->ARMVeneerTargets.count(Base + 0xe0), Live);
    EXPECT_EQ(Image->instructionModeAt(Base + 0xe0).has_value(), Live);
  }
  for (const uint16_t SWI : {0xdf00, 0xdf26, 0xdf05}) {
    SCOPED_TRACE(SWI);
    auto Image =
        loadThumbProgram({SWI, 0xf000, 0xf801, 0x4770, // bl 0xe8; bx lr
                          0x3007, 0x4770});
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->instructionModeAt(Base + 0xe8).has_value(), SWI == 0xdf05);
  }
}

TEST(GameBoyAdvancePipeline, ThumbLinkOnlyPushRequiresOneUnbrokenPath) {
  // The stub calls 0xe8. An additional branch to 0xec would bypass PUSH.
  for (uint16_t Before : {0x3000, 0xd104}) {
    SCOPED_TRACE(Before);
    const uint16_t Code[] = {
        Before, 0xf000, 0xf801, 0x4770,  // bl 0x080000e8; bx lr
        0xb500, 0x3007, 0xbc02, 0x4708}; // push lr; adds; pop r1; bx r1
    auto Image = loadThumbProgram(Code);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    expectThumbExchange(*Image, Dec, 0xe8, 0xee, Before == 0x3000);
  }
}

TEST(GameBoyAdvancePipeline,
     ThumbChecksTheFramedCalleeBeforeTrustingItsCaller) {
  // Both functions save r7 and LR and set r7 to SP. The second can
  // overwrite the first one's saved LR with a store to [sp,#12].
  for (uint16_t Body : {0x1dc0, 0x9003, 0xbc01}) {
    SCOPED_TRACE(Body);
    const uint16_t Code[] = {
        0xb580, 0xaf00, 0xf000, 0xf804, // push; frame pointer; bl 0x080000f0
        0x1cc0, 0xbc80, 0xbc02, 0x4708, // adds r0,#3; pop r7; pop r1; bx r1
        0xb580, 0xaf00, Body,   0xbc80, 0xbc02, 0x4708};
    auto Image = loadThumbProgram(Code);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    expectThumbExchange(*Image, Dec, 0xe0, 0xee, Body == 0x1dc0);
    expectThumbExchange(*Image, Dec, 0xf0, 0xfa, Body == 0x1dc0);
  }
}

TEST(GameBoyAdvancePipeline, ThumbReturnNeedsTheSavedLinkWord) {
  struct Case {
    uint16_t Save;
    uint16_t Body;
    uint16_t Restore;
    uint16_t Pop;
    uint16_t BX;
    bool Returns;
    uint16_t Helper = 0x3007;
  };
  const Case Cases[] = {
      {0xb510, 0x3003, 0xbc10, 0xbc02, 0x4708, true}, // pop r1; bx r1
      {0xb570, 0x3003, 0xbc70, 0xbc08, 0x4718,
       true}, // three saved low registers
      {0xb410, 0x3003, 0xbc10, 0xbc02, 0x4708, false}, // no saved LR
      {0xb510, 0x3003, 0xbc10, 0xbc02, 0x4710, false}, // bx r2
      {0xb530, 0x3003, 0xbc10, 0xbc02, 0x4708, false}, // pop r1 reads saved r5
      {0xb510, 0x9001, 0xbc10, 0xbc02, 0x4708, false}, // str r0,[sp,#4]
      {0xb510, 0xd100, 0xbc10, 0xbc02, 0x4708, false}, // branch past first pop
      {0xb510, 0xb001, 0xbc10, 0xbc02, 0x4708, false}, // add sp,#4
      {0xb510, 0x3003, 0xbc10, 0xbc02, 0x4708, false,
       0x9001}, // callee overwrites link
  };
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Save);
    SCOPED_TRACE(C.Body);
    SCOPED_TRACE(C.BX);
    auto Image =
        loadThumbProgram({C.Save, 0xf000, 0xf804, // bl helper
                          C.Body, C.Restore, C.Pop, C.BX, C.Helper, 0x4770});
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    expectThumbExchange(*Image, Dec, 0xe0, 0xec, C.Returns);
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
      {Move, Load + 1, Link, Jump, true},    // rotate the aligned word by 8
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
    Put(0xf0, C.Load == Load + 1 ? llvm::rotl(uint32_t(Base + 0xf5), 8)
                                 : Base + 0xf5);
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
