//===- SPUInstructionTests.cpp - Cell SPU instruction semantics ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Execute physical SPU words through the LowIR emulator, including overlapping
/// operands, memory alignment and local-store boundary cases.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/decode/SPU/SPUDecoder.h"
#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/ir/intrinsics/SPU/LocalStore.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/lift/SPU/SPUInsertion.h"
#include "neverd/lift/SPU/SPULifter.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/loader/BinaryImage.h"

#include "capstone/capstone.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace {

using namespace neverd;
using Words = std::array<uint32_t, 4>;

class SPUInstruction : public testing::Test {
protected:
  BinaryImage Image;
  NdOpEmulator CPU{Image};
  std::vector<LowOp> Ops;
  cs_insn I{};

  void SetUp() override {
    Image.Arch = Arch::SPU;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    CPU.setStrictMode(true);
  }

  void set(unsigned R, Words Contents) {
    for (unsigned L = 0; L < Contents.size(); ++L)
      CPU.setRegister(spu::word(R, L), Contents[L]);
  }

  void expect(unsigned R, Words Contents) {
    for (unsigned L = 0; L < Contents.size(); ++L)
      EXPECT_EQ(CPU.getRegister(spu::word(R, L)), Contents[L]) << L;
  }

  void translate(uint32_t Word, uint32_t PC = 0) {
    Ops.clear();
    std::array<uint8_t, 4> Code;
    llvm::support::endian::write32be(Code.data(), Word);
    ASSERT_TRUE(spu::decode(Code, PC, I, false));
    spu::lift(I, Ops);
    ASSERT_FALSE(Ops.empty());
  }

  void expectTransfer(uint32_t Word, uint32_t PC, uint32_t Target) {
    ASSERT_NO_FATAL_FAILURE(translate(Word, PC));
    const auto Value = [&](const NdVar &V) -> std::optional<uint64_t> {
      if (V.isConst())
        return V.Offset;
      return CPU.getRegister(V.Offset);
    };
    for (const LowOp &Op : Ops) {
      if (Op.Opcode == NdOp::COND_BR) {
        const auto Condition = Value(Op.Inputs[1]);
        ASSERT_TRUE(Condition);
        ASSERT_LE(*Condition, 1u);
        if (!*Condition)
          continue;
      } else if (Op.Opcode != NdOp::INDIR_BR && Op.Opcode != NdOp::INDIR_CALL &&
                 Op.Opcode != NdOp::RETURN) {
        ASSERT_TRUE(CPU.step(Op));
        continue;
      }
      EXPECT_EQ(Value(Op.Inputs[0]), Target);
      return;
    }
    EXPECT_EQ(spu::nextPC(PC), Target);
  }

  void execute(uint32_t Word, uint32_t PC = 0) {
    ASSERT_NO_FATAL_FAILURE(translate(Word, PC));
    for (const auto &Op : Ops)
      ASSERT_TRUE(CPU.step(Op)) << static_cast<unsigned>(Op.Opcode);
  }
};

TEST_F(SPUInstruction, IntegerWordsWrapIndependently) {
  set(4, {0xffffffffu, 2, 0x80000000, 0});
  set(5, {1, 1, 0x80000000, 3});
  execute(0x18014203); // a $3,$4,$5
  expect(3, {0, 3, 0, 3});
  execute(0x08014203); // sf $3,$4,$5
  expect(3, {2, 0xffffffffu, 0, 3});
  execute(0x48014203); // cgt $3,$4,$5
  expect(3, {0, 0xffffffffu, 0, 0});
  execute(0x78014203); // ceq $3,$4,$5
  expect(3, {0, 0, 0xffffffffu, 0});
  execute(0x1cff4204); // ai $4,$4,-3
  expect(4, {0xfffffffc, 0xffffffff, 0x7ffffffd, 0xfffffffd});
}

TEST_F(SPUInstruction, ExtendedArithmeticReadsTheOldDestinationsCarryBit) {
  set(4, {0xffffffff, 7, 0x80000000, 0});
  set(5, {1, 7, 0x80000000, 0});
  execute(0x18414203); // cg $3,$4,$5
  expect(3, {1, 0, 1, 0});
  execute(0x08414203); // bg $3,$4,$5
  expect(3, {0, 1, 1, 1});
  set(3, {0, 1, 2, 3});
  execute(0x68014203); // addx $3,$4,$5
  expect(3, {0, 15, 0, 1});
  set(3, {0, 1, 2, 3});
  execute(0x68214203); // sfx $3,$4,$5
  expect(3, {1, 0, 0xffffffff, 0});
}

TEST_F(SPUInstruction, SignedAndUnsignedProductsUseTheLowHalfwords) {
  set(4, {0x1234ffff, 0xffff8000, 0x80000000, 7});
  set(5, {0x01000002, 0x7fff8000, 0xffffffff, 0xfffe});
  set(6, {2, 1, 0xffffffff, 14});
  execute(0x78814203); // mpy $3,$4,$5
  expect(3, {0xfffffffe, 0x40000000, 0, 0xfffffff2});
  execute(0x79814203); // mpyu $3,$4,$5
  expect(3, {0x1fffe, 0x40000000, 0, 0x6fff2});
  execute(0xc0614206); // mpya $3,$4,$5,$6
  expect(3, {0, 0x40000001, 0xffffffff, 0});
}

TEST_F(SPUInstruction, RegisterCountsDoNotWrapAtTheWordWidth) {
  set(4, {1, 1, 0xffffffff, 0x80000000});
  set(5, {31, 32, 63, 64});
  execute(0x0b614203); // shl $3,$4,$5
  expect(3, {0x80000000, 0, 0, 0x80000000});
  execute(0x0f5f4203); // rotmai $3,$4,-3
  expect(3, {0, 0, 0xffffffff, 0xf0000000});
  execute(0x0f00c203); // roti $3,$4,3
  expect(3, {8, 8, 0xffffffff, 4});
}

TEST_F(SPUInstruction, InsertionControlsSelectThePreferredElement) {
  set(4, {8, 0, 0, 0});
  set(5, {0xfffffffb, 0, 0, 0});
  execute(0x3e9f4203); // cbd $3,-3($4)
  expect(3, {0x10111213, 0x14031617, 0x18191a1b, 0x1c1d1e1f});
  execute(0x3aa14203); // chx $3,$4,$5
  expect(3, {0x10110203, 0x14151617, 0x18191a1b, 0x1c1d1e1f});
  execute(0x3edf4203); // cwd $3,-3($4)
  expect(3, {0x10111213, 0x00010203, 0x18191a1b, 0x1c1d1e1f});
  execute(0x3ae14203); // cdx $3,$4,$5
  expect(3, {0x00010203, 0x04050607, 0x18191a1b, 0x1c1d1e1f});
}

TEST_F(SPUInstruction, WholeWordInsertionsPreserveAliasedInputs) {
  // Target r3 aliases the source, r7 aliases the old value, and r6 is
  // the control register. All inputs belong to the state before SHUFB.
  const Words Source{0x01234567, 0x89abcdef, 0x13371337, 0x76543210};
  const Words Old{0xaabbccdd, 0x44332211, 0xefbeadde, 0x03020100};
  for (auto Mask : {0x3ec00206u, 0x3ee00206u, 0x3ac14206u, 0x3ae14206u})
    for (unsigned Offset = 0; Offset < spu::kQuadwordBytes; ++Offset)
      for (auto Shuffle : {0xb061c186u, 0xb0e1c186u, 0xb0c1c186u}) {
        spu::InsertionShuffles Reader;
        const auto Matches = [&](llvm::ArrayRef<LowOp> Actual) {
          return Actual == llvm::ArrayRef<LowOp>(Ops);
        };
        set(3, Source);
        set(4, {Offset, 0, 0, 0});
        set(5, {0xfffffffd, 0, 0, 0});
        set(7, Old);
        execute(Mask);
        ASSERT_TRUE(Reader.read(0, Mask, Matches).empty());
        translate(Shuffle, spu::kInstructionBytes);
        const auto Short =
            Reader.read(spu::kInstructionBytes, Shuffle, Matches);
        ASSERT_FALSE(Short.empty());
        EXPECT_LT(Short.size(), Ops.size());
        for (const auto &Op : Short)
          ASSERT_TRUE(CPU.step(Op));
        const unsigned Size =
            Mask == 0x3ee00206u || Mask == 0x3ae14206u ? 2 : 1;
        const unsigned At =
            Mask == 0x3ac14206u || Mask == 0x3ae14206u ? Offset - 3 : Offset;
        const unsigned First =
            (At & (spu::kQuadwordBytes - Size * spu::kWordBytes)) /
            spu::kWordBytes;
        Words Want = Old;
        for (unsigned L = 0; L < Size; ++L)
          Want[First + L] = Source[L];
        expect(Shuffle == 0xb061c186u   ? 3
               : Shuffle == 0xb0e1c186u ? 7
                                        : 6,
               Want);
      }
}

TEST_F(SPUInstruction, AnInsertionNeedsAnUnbrokenRunOfOriginalOperations) {
  const auto Yes = [](llvm::ArrayRef<LowOp>) { return true; };
  const auto No = [](llvm::ArrayRef<LowOp>) { return false; };
  const uint32_t Mask = 0x3ec00206, Shuffle = 0xb061c186;
  spu::InsertionShuffles Reader;
  EXPECT_TRUE(Reader.read(0, Mask, No).empty());
  EXPECT_TRUE(Reader.read(4, Shuffle, Yes).empty());
  EXPECT_TRUE(Reader.read(0, Mask, Yes).empty());
  EXPECT_TRUE(Reader.read(8, Shuffle, Yes).empty());
  EXPECT_TRUE(Reader.read(0, Mask, Yes).empty());
  EXPECT_TRUE(Reader.read(4, 0x04000186, Yes).empty()); // ori $6,$3,0
  EXPECT_TRUE(Reader.read(8, Shuffle, Yes).empty());
  EXPECT_TRUE(Reader.read(0, Mask, Yes).empty());
  EXPECT_TRUE(Reader.read(4, Shuffle, No).empty());
  EXPECT_TRUE(Reader.read(0, Mask, Yes).empty());
  EXPECT_TRUE(Reader.read(4, 0x24000087, Yes).empty()); // stqd $7,0($1)
  EXPECT_FALSE(Reader.read(8, Shuffle, Yes).empty());
  EXPECT_FALSE(Reader.read(12, 0xb0c1c186, Yes).empty()); // writes r6
  EXPECT_TRUE(Reader.read(16, Shuffle, Yes).empty());
}

TEST_F(SPUInstruction, QuadwordCountsComeFromOneWordAndIncludeSaturation) {
  set(4, {0x80000000, 0x00000001, 0x7fffffff, 0x40000000});
  set(5, {1, 4, 8, 12});
  execute(0x3b014203); // rotqbi $3,$4,$5
  expect(3, {0, 2, 0xfffffffe, 0x80000001});
  execute(0x3b614203); // shlqbi $3,$4,$5
  expect(3, {0, 2, 0xfffffffe, 0x80000000});
  set(5, {0xffffffff, 0, 0, 0});
  execute(0x3b214203); // rotqmbi $3,$4,$5
  expect(3, {0x40000000, 0, 0xbfffffff, 0xa0000000});
  set(5, {16, 0, 0, 0});
  execute(0x3be14203); // shlqby $3,$4,$5
  expect(3, {0, 0, 0, 0});
  execute(0x3ba14203); // rotqmby $3,$4,$5
  expect(3, {0, 0, 0, 0});
  execute(0x3b814203); // rotqby $3,$4,$5
  expect(3, {0x80000000, 1, 0x7fffffff, 0x40000000});
  set(5, {39, 0, 0, 0});
  execute(0x39814204); // rotqbybi $4,$4,$5
  expect(4, {1, 0x7fffffff, 0x40000000, 0x80000000});
}

TEST_F(SPUInstruction, CarryAndBorrowTestTheCompleteExtendedResult) {
  set(3, {1, 0, 3, 2});
  set(4, {0xffffffff, 0xffffffff, 4, 5});
  set(5, {0, 0, 4, 5});
  execute(0x68414203); // cgx $3,$4,$5
  expect(3, {1, 0, 0, 0});
  set(3, {1, 0, 3, 2});
  execute(0x68614203); // bgx $3,$4,$5
  expect(3, {0, 0, 1, 0});
}

TEST_F(SPUInstruction, MultiplyHighAccumulatesAndByteSumsKeepOperandOrder) {
  set(3, {10, 10, 10, 10});
  set(4, {0xffff8000, 0x0002ffff, 0x00010001, 0});
  set(5, {0x00020002, 0xffff0002, 0x0003ffff, 0});
  execute(0x68c14203); // mpyhha $3,$4,$5
  expect(3, {8, 8, 13, 10});
  execute(0x78e14203); // mpys $3,$4,$5
  expect(3, {0xffffffff, 0xffffffff, 0xffffffff, 0});
  set(4, {0xffffffff, 0x01020304, 0, 1});
  set(5, {0, 0x10203040, 0xffffffff, 2});
  execute(0x4a614203); // sumb $3,$4,$5
  expect(3, {0x000003fc, 0x00a0000a, 0x03fc0000, 0x00020001});
}

TEST_F(SPUInstruction, ShuffleReadsBothSourcesBeforeOverwritingEither) {
  set(4, {0x00010203, 0x04050607, 0x08090a0b, 0x0c0d0e0f});
  set(5, {0x10111213, 0x14151617, 0x18191a1b, 0x1c1d1e1f});
  set(6, {0x1f10030c, 0x00010203, 0x80c0e0ff, 0x7f210804});
  execute(0xb0814206); // shufb $4,$4,$5,$6
  expect(4, {0x1f10030c, 0x00010203, 0x00ff8080, 0x1f010804});
}

TEST_F(SPUInstruction, GatherAndFormMaskKeepTheFirstByteMostSignificant) {
  set(4, {0x01000100, 0x00000000, 0xfffffffe, 0x02020203});
  execute(0x36400203); // gbb $3,$4
  expect(3, {0xa0e1, 0, 0, 0});
  set(4, {0xffffa0e1, 1, 2, 3});
  execute(0x36c00203); // fsmb $3,$4
  expect(3, {0xff00ff00, 0, 0xffffff00, 0x000000ff});
}

TEST_F(SPUInstruction, QuadwordRotationsMoveBytesAcrossWordBoundaries) {
  set(4, {0x00010203, 0x04050607, 0x08090a0b, 0x0c0d0e0f});
  execute(0x3f80c204); // rotqbyi $4,$4,3
  expect(4, {0x03040506, 0x0708090a, 0x0b0c0d0e, 0x0f000102});
  execute(0x3fbf4204); // rotqmbyi $4,$4,-3
  expect(4, {0x00000003, 0x04050607, 0x08090a0b, 0x0c0d0e0f});
}

TEST_F(SPUInstruction, QuadwordTransfersAlignAndWrapTheLocalAddress) {
  auto &M = Image.addSegment(".data", 0x3fff0, 16,
                             SegmentFlags::Readable | SegmentFlags::Writable);
  M.Data.resize(M.Size);
  for (unsigned J = 0; J < M.Data.size(); ++J)
    M.Data[J] = J;
  set(4, {0x2f, 1, 2, 3});
  execute(0x34ff4203); // lqd $3,-48($4)
  expect(3, {0x00010203, 0x04050607, 0x08090a0b, 0x0c0d0e0f});
  set(3, {0x89abcdef, 0x12345678, 0, 0xff00ff00});
  execute(0x24ff4203); // stqd $3,-48($4)
  set(5, {0xffffffc3, 0, 0, 0});
  execute(0x38814204); // lqx $4,$4,$5
  expect(4, {0x89abcdef, 0x12345678, 0, 0xff00ff00});
}

TEST_F(SPUInstruction, LocalEffectsKeepAllBytesAndCheckTheOffset) {
  auto &M = Image.addSegment(".data", 0x3fff0, 16,
                             SegmentFlags::Readable | SegmentFlags::Writable);
  M.Data.resize(M.Size);
  const Words Value{0x89abcdef, 0x12345678, 0, 0xff00ff00};
  set(3, Value);
  unsigned Count = 0;
  // stqa $3,-16; lqa $4,-16
  for (uint32_t Word : {0x20fffe03u, 0x30fffe04u}) {
    ASSERT_NO_FATAL_FAILURE(translate(Word));
    for (auto &Op : Ops) {
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
        ++Count;
        auto Bad = Op;
        Bad.Inputs[0] = NdVar::codeAddress(0, spu::kWordBytes);
        EXPECT_FALSE(spu::projectLocalAccess(Bad));
        Bad = Op;
        Bad.Inputs[0].AddressOwnerVA = 0;
        EXPECT_FALSE(spu::projectLocalAccess(Bad));
        Bad = Op;
        Bad.Inputs[0].Size = 2;
        const auto Short = Bad;
        EXPECT_FALSE(spu::projectLocalAccess(Bad));
        EXPECT_EQ(Bad, Short);
        ASSERT_TRUE(spu::projectLocalAccess(Op));
        EXPECT_EQ(Op.Inputs[1], NdVar::scalar(0x3fff0, spu::kWordBytes));
        Bad = Op;
        if (Op.NumInputs == 3)
          Bad.Inputs[2] = NdVar::reg(spu::word(8), spu::kQuadwordBytes);
        else
          Bad.Output = NdVar::cst(0, spu::kQuadwordBytes);
        EXPECT_FALSE(CPU.step(Bad));
        Bad = Op;
        Bad.Inputs[1] = NdVar::address(0x3fff0, spu::kWordBytes);
        EXPECT_FALSE(CPU.step(Bad));
        Bad = Op;
        Bad.Inputs[1].Size = 2;
        EXPECT_FALSE(CPU.step(Bad));
        Bad = Op;
        Bad.Inputs[1] = NdVar::reg(spu::word(5), spu::kWordBytes);
        for (uint32_t Offset : {0x3fff1u, 0x40000u}) {
          set(5, {Offset, 0, 0, 0});
          EXPECT_FALSE(CPU.step(Bad));
          auto Immediate = Op;
          Immediate.Inputs[1] = NdVar::scalar(Offset, spu::kWordBytes);
          EXPECT_FALSE(CPU.step(Immediate));
        }
      }
      ASSERT_TRUE(CPU.step(Op));
    }
  }
  EXPECT_EQ(Count, 2u);
  expect(4, Value);
}

TEST(SPUInstructionShape, CallbackWordsRequireArgumentSlotsAndALocalPC) {
  const auto Stage = spu::effect(Intrinsic::SPUCallWord);
  const auto Call = spu::effect(Intrinsic::SPUCallIndirect);
  ASSERT_TRUE(Stage && Call);
  const auto Bits = [](const NdVar &V) { return V.Offset; };
  LowOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.addInput(
      NdVar::scalar(static_cast<uint64_t>(Stage->Id), sizeof(Intrinsic)));
  constexpr unsigned First = spu::kFirstArgument * spu::kWordsPerRegister;
  constexpr unsigned End = (spu::kLastArgument + 1) * spu::kWordsPerRegister;
  Op.addInput(NdVar::scalar(First, spu::kWordBytes));
  Op.addInput(NdVar::tmp(0, spu::kWordBytes));
  const auto ValidStage = [&]() { return Stage->matches(Arch::SPU, Op, Bits); };
  EXPECT_TRUE(ValidStage());
  Op.Inputs[1] = NdVar::scalar(End - 1, spu::kWordBytes);
  EXPECT_TRUE(ValidStage());
  Op.Inputs[2].Size = spu::kQuadwordBytes;
  EXPECT_FALSE(ValidStage());
  Op.Inputs[2].Size = spu::kWordBytes;
  for (auto Bad : {NdVar::scalar(First - 1, spu::kWordBytes),
                   NdVar::scalar(End, spu::kWordBytes),
                   NdVar::address(First, spu::kWordBytes),
                   NdVar::tmp(1, spu::kWordBytes)}) {
    Op.Inputs[1] = Bad;
    EXPECT_FALSE(ValidStage());
  }
  Op.Inputs[0] =
      NdVar::scalar(static_cast<uint64_t>(Call->Id), sizeof(Intrinsic));
  Op.Inputs[1] = NdVar::tmp(1, spu::kWordBytes);
  Op.NumInputs = 2;
  const auto ValidCall = [&]() { return Call->matches(Arch::SPU, Op, Bits); };
  EXPECT_FALSE(ValidCall());
  Op.Output = NdVar::tmp(2, spu::kWordBytes);
  EXPECT_TRUE(ValidCall());
  EXPECT_FALSE(Call->matches(Arch::X64, Op, Bits));
  Op.Inputs[1] = NdVar::scalar(0, spu::kWordBytes);
  EXPECT_TRUE(ValidCall());
  for (auto Bad :
       {NdVar::address(0, spu::kWordBytes), NdVar::scalar(2, spu::kWordBytes),
        NdVar::scalar(spu::kLocalStoreBytes, spu::kWordBytes),
        NdVar::tmp(1, 2)}) {
    Op.Inputs[1] = Bad;
    EXPECT_FALSE(ValidCall());
  }
}

TEST(SPUInstructionShape, CallContextRequiresADevicePCAndFourStackWords) {
  const auto Enter = spu::effect(Intrinsic::SPUEnterFrame);
  const auto Leave = spu::effect(Intrinsic::SPULeaveFrame);
  ASSERT_TRUE(Enter && Leave);
  LowOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.addInput(
      NdVar::scalar(static_cast<uint64_t>(Enter->Id), sizeof(Intrinsic)));
  Op.addInput(NdVar::scalar(spu::kInstructionMask, spu::kWordBytes));
  Op.addInput(NdVar::tmp(0, spu::kQuadwordBytes));
  const auto Bits = [](const NdVar &V) { return V.Offset; };
  const auto Valid = [&]() { return Enter->matches(Arch::SPU, Op, Bits); };
  EXPECT_TRUE(Valid());
  EXPECT_FALSE(Enter->matches(Arch::AArch64, Op, Bits));
  Op.Inputs[0].AddressOwnerVA = 4;
  EXPECT_FALSE(Valid());
  Op.Inputs[0].AddressOwnerVA = InvalidVA;
  Op.Inputs[1] = NdVar::scalar(0, spu::kWordBytes);
  EXPECT_TRUE(Valid());
  for (auto Link :
       {NdVar::address(0, spu::kWordBytes), NdVar::scalar(2, spu::kWordBytes),
        NdVar::scalar(spu::kLocalStoreBytes, spu::kWordBytes),
        NdVar::scalar(4, 2), NdVar::tmp(1, spu::kWordBytes)}) {
    Op.Inputs[1] = Link;
    EXPECT_FALSE(Valid());
  }
  Op.Inputs[1] = NdVar::scalar(4, spu::kWordBytes);
  Op.Inputs[1].AddressOwnerVA = 0;
  EXPECT_FALSE(Valid());
  Op.Inputs[1] = NdVar::scalar(4, spu::kWordBytes);
  Op.Inputs[2].Size = spu::kWordBytes;
  EXPECT_FALSE(Valid());
  Op.Inputs[0] =
      NdVar::scalar(static_cast<uint64_t>(Leave->Id), sizeof(Intrinsic));
  EXPECT_FALSE(Leave->matches(Arch::SPU, Op, Bits));
  Op.NumInputs = 1;
  EXPECT_TRUE(Leave->matches(Arch::SPU, Op, Bits));
  Op.Output = NdVar::tmp(2, spu::kWordBytes);
  EXPECT_FALSE(Leave->matches(Arch::SPU, Op, Bits));
}

TEST_F(SPUInstruction, EntryRegisterNeedsKnownWordsInArchitecturalOrder) {
  LowOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.Output = NdVar::reg(spu::word(3), spu::kQuadwordBytes);
  Op.addInput(NdVar::scalar(static_cast<uint64_t>(Intrinsic::SPUEntryRegister),
                            sizeof(Intrinsic)));
  Op.addInput(NdVar::scalar(spu::kStackRegister, spu::kWordBytes));
  CPU.setRegister(spu::word(1), 0x76543fff);
  EXPECT_FALSE(CPU.step(Op));
  const Words Value{0x76543fff, 0x12345678, 0x81234567, 0xabcdefff};
  set(1, Value);
  ASSERT_TRUE(CPU.step(Op));
  const auto Bytes = CPU.getRegisterBytes(spu::word(3));
  ASSERT_TRUE(Bytes);
  ASSERT_EQ(Bytes->size(), spu::kQuadwordBytes);
  for (unsigned I = 0; I < Value.size(); ++I)
    EXPECT_EQ(
        llvm::support::endian::read32le(Bytes->data() + I * spu::kWordBytes),
        Value[Value.size() - I - 1]);
  Op.Inputs[1] = NdVar::scalar(spu::kRegisterCount, spu::kWordBytes);
  EXPECT_FALSE(CPU.step(Op));
  Op.Inputs[1] = NdVar::reg(spu::word(1), spu::kWordBytes);
  EXPECT_FALSE(CPU.step(Op));
}

TEST_F(SPUInstruction, LocalStackPointerReadsTheWholePreferredWord) {
  LowOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.Output = NdVar::reg(spu::word(3), spu::kWordBytes);
  Op.addInput(NdVar::scalar(static_cast<uint64_t>(Intrinsic::SPUStackPointer),
                            sizeof(Intrinsic)));
  EXPECT_FALSE(CPU.step(Op));
  set(1, {0x76543fff, 5, 6, 7});
  ASSERT_TRUE(CPU.step(Op));
  EXPECT_EQ(CPU.getRegister(spu::word(3)), 0x76543fffu);
  Op.Output = NdVar::cst(0, spu::kWordBytes);
  EXPECT_FALSE(CPU.step(Op));
}

TEST_F(SPUInstruction, TransfersUseTheLinkAndPreferredWord) {
  translate(0x337fff80, 0); // brsl $0,-4
  auto C = spu::control(I);
  ASSERT_EQ(C.Opcode, NdOp::CALL);
  EXPECT_EQ(C.Target, 0x3fffcu);
  ASSERT_EQ(Ops.back().Opcode, NdOp::CALL);
  EXPECT_EQ(Ops.back().Inputs[0].Offset, C.Target);
  for (auto It = Ops.begin(); It != Ops.end() - 1; ++It)
    ASSERT_TRUE(CPU.step(*It));
  expect(0, {4, 0, 0, 0});
  translate(0x33000080, 0x3fffc); // brsl $0,.+4 materializes the PC
  EXPECT_EQ(spu::control(I).Opcode, NdOp::COPY);
  for (const auto &Op : Ops)
    ASSERT_TRUE(CPU.step(Op));
  expect(0, {0, 0, 0, 0});
  translate(0x35000000); // bi $0
  EXPECT_EQ(Ops.back().Opcode, NdOp::RETURN);
  translate(0x35000200); // bi $4
  EXPECT_EQ(Ops.back().Opcode, NdOp::INDIR_BR);
  translate(0x20000683, 0x3fff0); // brz $3,.+52
  EXPECT_EQ(spu::control(I).Target, 0x24u);
  EXPECT_EQ(Ops.back().Opcode, NdOp::COND_BR);
}

TEST_F(SPUInstruction, ConditionalTransfersTestOnlyTheSpecifiedSlot) {
  set(3, {0x10000, 0, 0, 0});
  set(4, {0x40043, 1, 2, 3});
  expectTransfer(0x20000683, 0x3fffc, 0);    // brz $3,.+52
  expectTransfer(0x21000683, 0x3fffc, 48);   // brnz $3,.+52
  expectTransfer(0x22000683, 0x3fffc, 48);   // brhz $3,.+52
  expectTransfer(0x25400203, 0x3fffc, 0x40); // bihz $3,$4
  set(3, {1, 0, 0, 0});
  expectTransfer(0x25400203, 0x3fffc, 0); // bihz $3,$4
  set(0, {0xfff80123, 0, 0, 0});
  expectTransfer(0x35200000, 0x100, 0x120); // bisl $0,$0
  expect(0, {0x104, 0, 0, 0});
}

TEST_F(SPUInstruction,
       ExtendedSingleComparisonsIncludeZerosAndTheFullExponentRange) {
  set(4, {0x80000000u, 0x807fffffu, 0x7fffffffu, 0xff800000u});
  set(5, {0x007fffffu, 0x80000001u, 0x7f800000u, 0x7f800000u});
  execute(0x78414203); // fceq $3,$4,$5
  expect(3, {~0u, ~0u, 0, 0});
  execute(0x79414203); // fcmeq
  expect(3, {~0u, ~0u, 0, ~0u});
  execute(0x58414203); // fcgt
  expect(3, {0, 0, ~0u, 0});
  execute(0x59414203); // fcmgt
  expect(3, {0, 0, ~0u, 0});
  set(4, {0xbf800000u, 0xff800000u, 0x80800000u, 0x80000001u});
  set(5, {0xc0000000u, 0xff800001u, 0x80000000u, 0x80800000u});
  execute(0x58414204); // fcgt $4,$4,$5
  expect(4, {~0u, ~0u, 0, ~0u});
}

TEST_F(SPUInstruction, ExtendPicksTheLeftWordOfEachPairBeforeWriting) {
  set(4, {0xc00, 0, 0, 7});
  execute(0x77400200); // fscrwr $0,$4
  // The unused words would signal an exception if read.
  set(3, {0x3f800005, 0xff800001, 0x80800000, 0x00000001});
  execute(0x77000183); // fesd $3,$3
  expect(3, {0x3ff00000, 0xa0000000, 0xb8100000, 0});
  set(4, {0x7f7fffff, 1, 0xff800000, 2});
  execute(0x77000203); // fesd $3,$4
  expect(3, {0x47efffff, 0xe0000000, 0xfff00000, 0});
  set(4, {0x80000000, 1, 0, 2});
  execute(0x77000203);
  expect(3, {0x80000000, 0, 0, 0});
  execute(0x73000005); // fscrrd $5
  expect(5, {0xc00, 0, 0, 7});
}

TEST_F(SPUInstruction, ExtendAccumulatesExceptionsInTheDoublePrecisionSlots) {
  set(4, {0xc00, 0x1000, 2, 7});
  execute(0x77400200);
  set(4, {0x807fffff, 0, 0x7f800000, 0});
  execute(0x77000203);
  expect(3, {0x80000000, 0, 0x7ff00000, 0});
  execute(0x73000005);
  expect(5, {0xc00, 0x1100, 2, 7});
  set(4, {0xffc00001, 0, 0x7f800001, 0});
  execute(0x77000203);
  expect(3, {0x7ff80000, 0, 0x7ff80000, 0});
  execute(0x73000005);
  expect(5, {0xc00, 0x1300, 0x602, 7});
  set(4, {0, 0, 1, 0});
  execute(0x77000203);
  expect(3, {0, 0, 0, 0});
  execute(0x73000005);
  expect(5, {0xc00, 0x1300, 0x702, 7});
}

TEST_F(SPUInstruction, RoundDoubleUsesEachSlicesRoundingMode) {
  set(4, {0, 1, 2, 3});
  execute(0x77400200); // fscrwr $0,$4
  // At a midpoint, keep an even low bit and carry through an odd one.
  set(3, {0x3ff00000, 0x10000000, 0xbff00000, 0x30000000});
  execute(0x77200183); // frds $3,$3
  expect(3, {0x3f800000, 0, 0xbf800002, 0});
  execute(0x73000005); // fscrrd $5
  expect(5, {0, 0x801, 0x802, 3});

  set(4, {0xb00, 0, 0, 0}); // Up in slice 0, down in slice 1.
  execute(0x77400200);
  set(4, {0x3ff00000, 1, 0xbff00000, 1});
  execute(0x77200203); // frds $3,$4
  expect(3, {0x3f800001, 0, 0xbf800001, 0});
  set(4, {0xbff00000, 1, 0x3ff00000, 1});
  execute(0x77200203);
  expect(3, {0xbf800000, 0, 0x3f800000, 0});
  execute(0x73000005);
  expect(5, {0xb00, 0x800, 0x800, 0});
}

TEST_F(SPUInstruction, RoundDoubleDetectsTininessBeforeRounding) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x36a00000, 0, 0x380fffff, 0xe0000000});
  execute(0x77200203);
  // An exact subnormal is valid. The second result rounds up to the
  // smallest normal but the unrounded value was tiny and lost precision.
  expect(3, {1, 0, 0x00800000, 0});
  execute(0x73000005);
  expect(5, {0, 0, 0x1800, 0});

  set(4, {0x36900000, 0, 0xb6900000, 1});
  execute(0x77200203);
  expect(3, {0, 0, 0x80000001, 0});
  execute(0x73000005);
  expect(5, {0, 0x1800, 0x1800, 0});

  set(4, {0xe00, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x80100000, 0, 0x00100000, 0});
  execute(0x77200203);
  expect(3, {0x80000001, 0, 1, 0});
  execute(0x73000005);
  expect(5, {0xe00, 0x1800, 0x1800, 0});
}

TEST_F(SPUInstruction, RoundDoubleChecksOverflowAfterPrecisionRounding) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x47efffff, 0xe0000000, 0xc7efffff, 0xf0000000});
  execute(0x77200203);
  expect(3, {0x7f7fffff, 0, 0xff800000, 0});
  execute(0x73000005);
  expect(5, {0, 0, 0x2800, 0});

  set(4, {0x500, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x47efffff, 0xffffffff, 0xc7f00000, 0});
  execute(0x77200203);
  expect(3, {0x7f7fffff, 0, 0xff7fffff, 0});
  execute(0x73000005);
  expect(5, {0x500, 0x800, 0x2800, 0});
}

TEST_F(SPUInstruction, RoundDoubleDistinguishesSpecialInputs) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x80000000, 0, 0xfff00000, 0});
  execute(0x77200203);
  expect(3, {0x80000000, 0, 0xff800000, 0});
  execute(0x73000005);
  expect(5, {0, 0, 0, 0});

  set(4, {0, 1, 0x800fffff, 0xffffffff});
  execute(0x77200203);
  expect(3, {0, 0, 0x80000000, 0});
  execute(0x73000005);
  expect(5, {0, 0x100, 0x100, 0});

  set(4, {0xfff80000, 0, 0x7ff00000, 1});
  execute(0x77200203);
  expect(3, {0x7fc00000, 0, 0x7fc00000, 0});
  execute(0x73000005);
  expect(5, {0, 0x300, 0x700, 0});
}

TEST_F(SPUInstruction, DoubleComparisonsProduceWholeDoublewordMasks) {
  set(5, {0xc00, 0x1000, 2, 7});
  execute(0x77400280); // fscrwr $0,$5
  // -2 vs +2 and -1 vs -2. The result replaces the first operand.
  for (const auto Word : {0x78610183u, 0x79610183u, 0x58610183u, 0x59610183u}) {
    SCOPED_TRACE(Word);
    set(3, {0xc0000000, 0, 0xbff00000, 0});
    set(4, {0x40000000, 0, 0xc0000000, 0});
    execute(Word); // dfceq, dfcmeq, dfcgt, dfcmgt
    const uint32_t First = Word == 0x79610183u ? ~0u : 0;
    const uint32_t Second = Word == 0x58610183u ? ~0u : 0;
    expect(3, {First, First, Second, Second});
  }
  set(3, {0x80000000, 0, 0x7ff00000, 0});
  set(4, {0, 0, 0xfff00000, 0});
  execute(0x78610184); // dfceq $4,$3,$4
  expect(4, {~0u, ~0u, 0, 0});
  set(3, {0x3ff00000, 5, 0x80000000, 0});
  set(4, {0x3ff00000, 4, 0, 0});
  execute(0x59610183); // dfcmgt $3,$3,$4
  expect(3, {~0u, ~0u, 0, 0});
  execute(0x73000006);
  expect(6, {0xc00, 0x1000, 2, 7});
}

TEST_F(SPUInstruction, UnorderedDoubleComparisonsAccumulateEachSlicesFlags) {
  for (const auto Word : {0x78610183u, 0x79610183u, 0x58610183u, 0x59610183u}) {
    SCOPED_TRACE(Word);
    set(5, {0x300, 2, 0x800, 7});
    execute(0x77400280);
    set(3, {0xfff80000, 1, 0x80000000, 1});
    set(4, {0xfff80000, 1, 0, 0});
    execute(Word);
    const uint32_t Equal = Word == 0x78610183u || Word == 0x79610183u ? ~0u : 0;
    expect(3, {0, 0, Equal, Equal});
    execute(0x73000006);
    expect(6, {0x300, 0x402, 0x900, 7});
    set(3, {0x7ff00000, 0, 0x7ff00000, 1});
    set(4, {0x7ff00000, 1, 0, 3});
    execute(Word);
    expect(3, {0, 0, 0, 0});
    execute(0x73000006);
    expect(6, {0x300, 0x402, 0xd00, 7});
  }
}

TEST_F(SPUInstruction, DoubleSpecialTestsSeeOriginalBitsWithoutRaisingFlags) {
  set(5, {0xc00, 1, 0x200, 7});
  execute(0x77400280);
  // Positive and negative infinity, zero, and subnormal. Two NaNs.
  constexpr Words Pairs[] = {{0x7ff00000, 0, 0xfff00000, 0},
                             {0, 0, 0x80000000, 0},
                             {0, 1, 0x800fffff, 0xffffffff},
                             {0x7ff00000, 1, 0xfff80000, 0},
                             {0x00100000, 0, 0xffefffff, 0xffffffff}};
  constexpr unsigned Bits[][2] = {{32, 16}, {8, 4}, {2, 1}, {64, 64}, {0, 0}};
  for (unsigned I = 0; I < std::size(Pairs); ++I)
    for (unsigned Checks = 0; Checks < 128; ++Checks) {
      SCOPED_TRACE(I);
      SCOPED_TRACE(Checks);
      set(3, Pairs[I]);
      execute(0x77e00183 | (Checks << 14)); // dftsv $3,$3,Checks
      const uint32_t A = Checks & Bits[I][0] ? ~0u : 0;
      const uint32_t B = Checks & Bits[I][1] ? ~0u : 0;
      expect(3, {A, A, B, B});
    }
  execute(0x73000006);
  expect(6, {0xc00, 1, 0x200, 7});
}

TEST_F(SPUInstruction, DoubleArithmeticUsesTheOldOperandsAndAccumulatesFlags) {
  set(4, {0x800, 0x100, 7, 3});
  execute(0x77400200); // Up in slice 0, nearest in slice 1.
  set(4, {0x3ff00000, 0, 0x3ff00000, 0});
  set(5, {0x00100000, 0, 0x00100000, 0});
  execute(0x59814203); // dfa $3,$4,$5
  expect(3, {0x3ff00000, 1, 0x3ff00000, 0});
  execute(0x59a14204); // dfs $4,$4,$5
  expect(4, {0x3ff00000, 0, 0x3ff00000, 0});
  execute(0x73000005);
  expect(5, {0x800, 0x900, 0x807, 3});

  set(4, {0x7ff00000, 0, 0x80000000, 1});
  set(5, {0xfff00000, 0, 0x7ff00000, 0});
  execute(0x59814203);
  expect(3, {0x7ff80000, 0, 0x7ff00000, 0});
  execute(0x59c14205); // dfm $5,$4,$5
  expect(5, {0xfff00000, 0, 0x7ff80000, 0});
  execute(0x73000005);
  expect(5, {0x800, 0xd00, 0xd07, 3});
}

TEST_F(SPUInstruction, DoubleMultiplyReportsRangeAfterPrecisionRounding) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x00100000, 0, 0x00100000, 0});
  set(5, {0x3fefffff, 0xffffffff, 0x3fe00000, 0});
  execute(0x59c14203);
  expect(3, {0x00100000, 0, 0x00080000, 0});
  execute(0x73000005);
  expect(5, {0, 0x1800, 0, 0});

  set(4, {0x500, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x7fefffff, 0xffffffff, 0xffefffff, 0xffffffff});
  set(5, {0x40000000, 0, 0xbff00000, 0});
  execute(0x59814203);
  expect(3, {0x7fefffff, 0xffffffff, 0xffefffff, 0xffffffff});
  execute(0x73000005);
  expect(5, {0x500, 0x800, 0x800, 0});
  set(5, {0x40000000, 0, 0x40000000, 0});
  execute(0x59c14203);
  expect(3, {0x7fefffff, 0xffffffff, 0xffefffff, 0xffffffff});
  execute(0x73000005);
  expect(5, {0x500, 0x2800, 0x2800, 0});
}

TEST_F(SPUInstruction, DoubleFusedVariantsReadRTAndRoundOnlyOnce) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  // (1 + 2^-52) * (1 - 2^-52) - 1 is exactly -2^-104.
  set(4, {0x3ff00000, 1, 0x40000000, 0});
  set(5, {0x3fefffff, 0xfffffffe, 0x40080000, 0});
  set(3, {0xbff00000, 0, 0x40100000, 0});
  execute(0x6b814203); // dfma $3,$4,$5
  expect(3, {0xb9700000, 0, 0x40240000, 0});
  set(3, {0x3ff00000, 0, 0x40100000, 0});
  execute(0x6ba14203); // dfms $3,$4,$5
  expect(3, {0xb9700000, 0, 0x40000000, 0});
  set(3, {0xbff00000, 0, 0x40100000, 0});
  execute(0x6be14203); // dfnma $3,$4,$5
  expect(3, {0x39700000, 0, 0xc0240000, 0});
  set(3, {0x3ff00000, 0, 0x40100000, 0});
  execute(0x6bc14203); // dfnms $3,$4,$5
  expect(3, {0x39700000, 0, 0xc0000000, 0});
  execute(0x73000005);
  expect(5, {0, 0, 0, 0});
}

TEST_F(SPUInstruction, DoubleNegationFollowsRoundingAndLeavesNaNsPositive) {
  set(4, {0xb00, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x3ff00000, 0, 0x3ff00000, 0});
  set(5, {0x3ff00000, 0, 0x3ff00000, 0});
  set(3, {0x00100000, 0, 0x00100000, 0});
  execute(0x6be14203);
  expect(3, {0xbff00000, 1, 0xbff00000, 0});
  set(3, {0x3ff00000, 0, 0x3ff00000, 0});
  execute(0x6bc14203);
  expect(3, {0x80000000, 0, 0, 0});
  set(3, {0xfff80000, 1, 0x7ff00000, 1});
  execute(0x6be14203);
  expect(3, {0x7ff80000, 0, 0x7ff80000, 0});
  execute(0x73000005);
  expect(5, {0xb00, 0xa00, 0xe00, 0});
}

TEST_F(SPUInstruction, DoubleEffectsRequireAllOperandsAndKnownRounding) {
  set(3, {0, 0, 0, 0});
  set(4, {0, 0, 0, 0});
  set(5, {0x7ff00000, 0, 0x7ff00000, 0});
  translate(0x6b814203);
  for (const auto &Op : Ops) {
    if (Op.Opcode == NdOp::INTRINSIC) {
      EXPECT_FALSE(CPU.step(Op));
      break;
    }
    ASSERT_TRUE(CPU.step(Op));
  }
  execute(0x77400200);
  translate(0x6b814203);
  unsigned Effects = 0;
  for (const auto &Op : Ops) {
    if (Op.Opcode == NdOp::INTRINSIC) {
      ++Effects;
      ASSERT_EQ(Op.NumInputs, 4u);
      auto Short = Op;
      --Short.NumInputs;
      EXPECT_FALSE(CPU.step(Short));
      for (unsigned I = 1; I < Op.NumInputs; ++I) {
        auto Truncated = Op;
        Truncated.Inputs[I].Size = spu::kWordBytes;
        EXPECT_FALSE(CPU.step(Truncated));
      }
      break;
    }
    ASSERT_TRUE(CPU.step(Op));
  }
  EXPECT_EQ(Effects, 1u);
  execute(0x73000005);
  expect(5, {0, 0, 0, 0});
}

TEST_F(SPUInstruction, SinglePrecisionIncludesExponent255AndTruncates) {
  set(4, {0xf00, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x7fffffff, 0x7f800000, 0x3f800000, 0x80000000});
  set(5, {0x00800000, 0x3f800000, 0x80800000, 0x80000000});
  execute(0x58814203); // fa $3,$4,$5
  expect(3, {0x7fffffff, 0x7f800000, 0x3f7fffff, 0});
  execute(0x58a14203); // fs $3,$4,$5
  expect(3, {0x7ffffffe, 0x7f7fffff, 0x3f800000, 0});
  execute(0x73000005);
  expect(5, {0xf05, 1, 0, 0});

  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x80800000, 0xff800000, 0x80000001, 0x3f800001});
  set(5, {0x3f000000, 0x40000000, 0x3f800000, 0x3f7ffffe});
  execute(0x58c14204); // fm $4,$4,$5
  expect(4, {0, 0xffffffff, 0, 0x3f7fffff});
  execute(0x73000005);
  expect(5, {3, 5, 1, 0});
}

TEST_F(SPUInstruction, SingleMultiplyAddUsesTheFourthRegisterWithoutRounding) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x3f800001, 0x3f800001, 0x40000000, 0x80000000});
  set(5, {0x3f7ffffe, 0x3f7ffffe, 0x40400000, 0x3f800000});
  set(6, {0xbf800000, 0x3f800000, 0x40800000, 0});
  execute(0xe0614206); // fma $3,$4,$5,$6
  expect(3, {0xa8800000, 0x3fffffff, 0x41200000, 0});
  execute(0xf0614206); // fms $3,$4,$5,$6
  expect(3, {0x3fffffff, 0xa8800000, 0x40000000, 0});
  execute(0xd0614206); // fnms $3,$4,$5,$6
  expect(3, {0xbfffffff, 0x28800000, 0xc0000000, 0});
  set(127, {0x3f800000, 0x40000000, 0x40400000, 0});
  execute(0xffffffff); // fms $127,$127,$127,$127
  expect(127, {0, 0x40000000, 0x40c00000, 0});
  execute(0x73000005);
  expect(5, {0, 0, 0, 0});
}

TEST_F(SPUInstruction, InterpolationUsesTheStepAndLowNineteenBits) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x3f87ffff, 0x3f800001, 0x3f801fff, 0x3f800000});
  set(5, {0x3f8003ff, 0x80800001, 0xbf9003fc, 0x7ff80400});
  execute(0x7a814203); // fi $3,$4,$5
  expect(3, {0x3f600803, 0, 0xbf8fc041, 0x7ff80400});
  execute(0x73000005);
  expect(5, {0, 3, 0, 1});
}

TEST_F(SPUInstruction, EstimatesProduceInterpolationFieldsAndSeparateDBZFlags) {
  set(4, {0xf00, 2, 3, 0x204});
  execute(0x77400200);
  set(4, {0, 0x80000001, 0x3f800000, 0xff800000});
  execute(0x37000203); // frest $3,$4
  expect(3, {0x7ffffbe0, 0xfffffbe0, 0x3f7ffbe0, 0x807ffbe0});
  execute(0x37200204); // frsqest $4,$4
  expect(4, {0x7fb50160, 0x7fb50160, 0x3f7ffdf4, 0x1f7ffdf4});
  execute(0x73000005);
  expect(5, {0xf00, 2, 3, 0xe04});

  set(4, {0x7fffffff, 0x40000000, 0x00800000, 0x807fffff});
  execute(0x37000203);
  expect(3, {0x00041d07, 0x3efffbe0, 0x7e7ffbe0, 0xff841d07});
  execute(0x37200203);
  expect(3, {0x1f37e8ba, 0x3f350160, 0x5efffdf4, 0x7f820c83});
  execute(0x73000005);
  expect(5, {0xf00, 2, 3, 0xf04});
}

TEST_F(SPUInstruction, EstimatesSelectBothHalvesOfAnInterpolationInterval) {
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  set(4, {0x3f87ffff, 0x3f880000, 0x3fb33333, 0x3fcccccd});
  execute(0x37000203);
  expect(3, {0x3f7f87a6, 0x3f70ef72, 0x3f3a2e12, 0x3f23bd8e});
  execute(0x37200203);
  expect(3, {0x3f7fd1de, 0x3f7859c8, 0x3f5a4d33, 0x3f4cc8fe});
  execute(0x73000005);
  expect(5, {0, 0, 0, 0});
}

TEST_F(SPUInstruction, ScaledConversionsTruncateBeforeStoringEachWord) {
  set(4, {0x3fffffffu, 0xbfffffffu, 0x3f7fffffu, 0xbf7fffffu});
  execute(0x762b4203); // cflts $3,$4,0
  expect(3, {1, ~0u, 0, 0});
  execute(0x766b4203); // cfltu $3,$4,0
  expect(3, {1, 0, 0, 0});
  execute(0x762a4204); // cflts $4,$4,4
  expect(4, {31, 0u - 31, 15, 0u - 15});

  set(4, {0x007fffffu, 0x807fffffu, 0x00800000u, 0x80ffffffu});
  execute(0x760b8203); // cflts $3,$4,127
  expect(3, {0, 0, 2, 0u - 3});
  execute(0x764b8204); // cfltu $4,$4,127
  expect(4, {0, 0, 2, 0});
}

TEST_F(SPUInstruction, ScaledConversionsSaturateAcrossTheExtendedRange) {
  set(4, {0x4effffffu, 0xceffffffu, 0x4f000000u, 0xcf000000u});
  execute(0x762b4203); // cflts $3,$4,0
  expect(3, {0x7fffff80u, 0x80000080u, 0x7fffffffu, 0x80000000u});
  execute(0x766b4203); // cfltu $3,$4,0
  expect(3, {0x7fffff80u, 0, 0x80000000u, 0});
  set(4, {0x4f7fffffu, 0x4f800000u, 0x7f800000u, 0xffffffffu});
  execute(0x766b4203); // cfltu $3,$4,0
  expect(3, {0xffffff00u, ~0u, ~0u, 0});
  execute(0x762b4204); // cflts $4,$4,0
  expect(4, {0x7fffffffu, 0x7fffffffu, 0x7fffffffu, 0x80000000u});
}

TEST_F(SPUInstruction, IntegerConversionsDiscardLowBitsAndScaleByPowersOfTwo) {
  set(4, {0u, 1u, 0xffffffffu, 0x80000000u});
  execute(0x76a6c203); // csflt $3,$4,0
  expect(3, {0, 0x3f800000u, 0xbf800000u, 0xcf000000u});
  execute(0x76e6c203); // cuflt $3,$4,0
  expect(3, {0, 0x3f800000u, 0x4f7fffffu, 0x4f000000u});
  execute(0x76874204); // csflt $4,$4,126
  expect(4, {0, 0x00800000u, 0x80800000u, 0x90000000u});
  set(4, {0x01000003u, 0xfefffffdu, 0x7fffffffu, 0x80000001u});
  execute(0x76a5c203); // csflt $3,$4,4
  expect(3, {0x49800001u, 0xc9800001u, 0x4cffffffu, 0xccffffffu});
  execute(0x76df0204); // cuflt $4,$4,31
  expect(4, {0x3c000001u, 0x3ffeffffu, 0x3f7fffffu, 0x3f800000u});
}

TEST_F(SPUInstruction, StatusWritesIgnoreFalseTargetsAndClearUnusedBits) {
  set(4, {~0u, ~0u, ~0u, ~0u});
  set(5, {1, 2, 3, 4});
  execute(0x77400205); // fscrwr $5,$4
  expect(5, {1, 2, 3, 4});
  execute(0x73000003); // fscrrd $3
  expect(3, {0xf07, 0x3f07, 0x3f07, 0xf07});
  set(4, {0x301u, 0x402u, 0x2104u, 0x900u});
  execute(0x77400204); // fscrwr $4,$4
  expect(4, {0x301u, 0x402u, 0x2104u, 0x900u});
  execute(0x73000005); // fscrrd $5
  expect(5, {0x301u, 0x402u, 0x2104u, 0x900u});
}

TEST_F(SPUInstruction, StatusReadsNeedStateAndCannotCrossAnUnknownCall) {
  translate(0x73000003);
  ASSERT_EQ(Ops.front().Opcode, NdOp::INTRINSIC);
  EXPECT_FALSE(CPU.step(Ops.front()));
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  execute(0x73000003);
  CPU.setCallPreservedRegisters({});
  execute(0x33000100); // brsl $0,.+8
  translate(0x73000003);
  EXPECT_FALSE(CPU.step(Ops.front()));
}

TEST_F(SPUInstruction, StatusFlagsAccumulateOnlyForNonzeroUnderflow) {
  set(4, {0x804u, 0x1200u, 0x2001u, 0x100u});
  execute(0x77400200); // fscrwr $4
  set(4, {1, ~0u, 0, 2});
  execute(0x76870204); // csflt $4,$4,127
  expect(4, {0, 0, 0, 0x00800000u});
  execute(0x73000005); // fscrrd $5
  expect(5, {0x807, 0x1203, 0x2001, 0x100});
  set(4, {0, ~0u, 1, 0x80000000u});
  execute(0x76c70203); // cuflt $3,$4,127
  expect(3, {0, 0x0fffffffu, 0, 0x0f800000u});
  execute(0x73000005);
  expect(5, {0x807, 0x1203, 0x2003, 0x100});
  set(4, {0, 0, 0, 0});
  execute(0x77400200);
  execute(0x73000005);
  expect(5, {0, 0, 0, 0});
}

TEST_F(SPUInstruction, ChannelEffectsNeedADeviceEvenWithKnownInputs) {
  set(3, {17, 18, 19, 20});
  set(4, {1, 2, 3, 4});
  for (uint32_t Word : {0x01a00e83u, 0x01e00c03u, 0x21a00e04u}) {
    SCOPED_TRACE(Word);
    translate(Word);
    unsigned Effects = 0;
    for (const LowOp &Op : Ops) {
      if (Op.Opcode == NdOp::INTRINSIC) {
        ++Effects;
        EXPECT_FALSE(CPU.step(Op));
      } else if (!Effects) {
        ASSERT_TRUE(CPU.step(Op));
      }
    }
    EXPECT_EQ(Effects, 1u);
    expect(3, {17, 18, 19, 20});
  }
}

TEST_F(SPUInstruction, BranchHintsDoNotWriteArchitecturalState) {
  for (uint32_t Word : {0x35900000u, 0x3580c1feu, 0x10002002u, 0x127fff83u}) {
    SCOPED_TRACE(Word);
    translate(Word, 0x3fffc);
    EXPECT_FALSE(spu::control(I).terminates());
    ASSERT_EQ(Ops.size(), 1u);
    EXPECT_EQ(Ops.front().Opcode, NdOp::NOP);
  }
}

TEST_F(SPUInstruction, ConditionalHaltsReadOnlyThePreferredWords) {
  // RT is a false target. An untaken halt can execute in isolation. A
  // taken one needs a device to decide when execution actually stops.
  auto check = [&](uint32_t Word, uint32_t A, uint32_t B, bool Halt) {
    SCOPED_TRACE(Word);
    SCOPED_TRACE(A);
    set(3, {A, 11, 13, 17});
    set(4, {B, 5, 7, 19});
    set(7, {1, 2, 3, 4});
    translate(Word);
    ASSERT_FALSE(spu::control(I).terminates());
    unsigned Effects = 0;
    for (const auto &Op : Ops) {
      if (Op.Opcode == NdOp::INTRINSIC) {
        ++Effects;
        EXPECT_FALSE(isArchitecturalNoReturn(Op));
        EXPECT_EQ(CPU.step(Op), !Halt);
      } else {
        ASSERT_TRUE(CPU.step(Op));
      }
    }
    EXPECT_EQ(Effects, 1u);
    expect(3, {A, 11, 13, 17});
    expect(4, {B, 5, 7, 19});
    expect(7, {1, 2, 3, 4});
  };
  check(0x7b010187, 5, 5, true); // heq
  check(0x7b010187, 5, 6, false);
  check(0x4b010187, ~0u, 1, false); // hgt
  check(0x4b010187, 1, ~0u, true);
  check(0x5b010187, ~0u, 1, true); // hlgt
  check(0x5b010187, 1, ~0u, false);
  check(0x7fffc187, ~0u, 0, true); // heqi -1
  check(0x7fffc187, 1023, 0, false);
  check(0x4f800187, 1, 0, true); // hgti -512
  check(0x4f800187, 0xfffffe00, 0, false);
  check(0x5f800187, 1, 0, false); // hlgti -512
  check(0x5f800187, 0xfffffe01, 0, true);
}

TEST_F(SPUInstruction, ControlEffectsNeedAnEnvironment) {
  set(3, {1, 2, 3, 4});
  for (uint32_t Word : {0x00600000u, 0x00400000u, 0x00500000u, 0x01800283u,
                        0x21800283u, 0x00000102u, 0x28014203u}) {
    SCOPED_TRACE(Word);
    translate(Word);
    const bool Ends = Word == 0x00000102u || Word == 0x28014203u;
    unsigned Effects = 0;
    for (const LowOp &Op : Ops) {
      if (Op.Opcode == NdOp::INTRINSIC) {
        ++Effects;
        EXPECT_EQ(isArchitecturalNoReturn(Op), Ends);
        EXPECT_FALSE(CPU.step(Op));
      } else if (!Effects) {
        ASSERT_TRUE(CPU.step(Op));
      }
    }
    EXPECT_EQ(Effects, 1u);
    expect(3, {1, 2, 3, 4});
  }
}

TEST_F(SPUInstruction, StopsEndTheBlockEvenWithoutExternalState) {
  for (uint32_t Word : {0u, 0x102u, 0x28014203u}) {
    std::array<uint8_t, 4> Code;
    llvm::support::endian::write32be(Code.data(), Word);
    ASSERT_TRUE(spu::decode(Code, 0, I, false));
    EXPECT_TRUE(spu::control(I).terminates());
    EXPECT_NE(spu::control(I).Opcode, NdOp::RETURN);
  }
}

TEST_F(SPUInstruction, InterruptReturnUsesSavedStateAndIgnoresRA) {
  // iret $4, irete $7, iretd $6. The transfer through saved state is
  // an exit into the environment, never a call to the address in RA.
  for (uint32_t Word : {0x35400200u, 0x35440380u, 0x35480300u}) {
    SCOPED_TRACE(Word);
    translate(Word);
    EXPECT_EQ(spu::control(I).Opcode, NdOp::INTRINSIC);
    EXPECT_TRUE(spu::control(I).terminates());
    ASSERT_EQ(Ops.size(), 1u);
    auto &Op = Ops.front();
    ASSERT_EQ(Op.Opcode, NdOp::INTRINSIC);
    ASSERT_EQ(Op.NumInputs, 2u);
    EXPECT_STREQ(intrinsicCName(static_cast<Intrinsic>(Op.Inputs[0].Offset)),
                 "neverd_spu_iret");
    EXPECT_TRUE(Op.Inputs[1].isConst());
    EXPECT_EQ(Op.Inputs[1].Offset, (Word >> 18) & 3);
    EXPECT_TRUE(isArchitecturalNoReturn(Op));
    EXPECT_FALSE(CPU.step(Op));
    Op.Inputs[1].Offset = 3;
    EXPECT_FALSE(isArchitecturalNoReturn(Op));
  }
}

TEST_F(SPUInstruction, InterruptModeChangeKeepsTheSampledCallTarget) {
  // ila $0,4096 followed by bisle or bislede $0,$0. Both instructions
  // overwrite the link after sampling the target but before changing mode.
  for (uint32_t Branch : {0x35240000u, 0x35640000u}) {
    SCOPED_TRACE(Branch);
    LowFunc F;
    auto &Block = F.Blocks.emplace_back();
    ASSERT_NO_FATAL_FAILURE(translate(0x42080000));
    Block.Ops = Ops;
    ASSERT_NO_FATAL_FAILURE(translate(Branch, 4));
    Block.Ops.insert(Block.Ops.end(), Ops.begin(), Ops.end());
    ASSERT_GE(Block.Ops.size(), 2u);
    ASSERT_EQ(Block.Ops.back().Opcode, NdOp::INDIR_CALL);
    auto &Mode = Block.Ops[Block.Ops.size() - 2];
    ASSERT_EQ(Mode.Opcode, NdOp::INTRINSIC);
    ASSERT_EQ(Mode.NumInputs, 2u);
    ASSERT_EQ(Mode.Inputs[0].Offset,
              static_cast<uint64_t>(Intrinsic::SPUSetInterrupts));
    auto Targets = constantRegisterCallTargets(F);
    EXPECT_EQ(Targets.size(), 1u);
    if (!Targets.empty())
      EXPECT_EQ(Targets.begin()->second, 4096u);
    // A reserved mode or a malformed operand cannot prove the transfer.
    Mode.Inputs[1].Offset = 3;
    EXPECT_TRUE(constantRegisterCallTargets(F).empty());
    Mode.Inputs[1].Offset = 2;
    Mode.Inputs[1].Size = 1;
    EXPECT_TRUE(constantRegisterCallTargets(F).empty());
  }
}

TEST_F(SPUInstruction, InterruptEventLinksEvenWhenTheBranchFallsThrough) {
  // bislede $3,$3; bisledd $0,$0. The old destination must survive
  // the link write. Only a taken branch changes interrupt state.
  for (uint32_t Word : {0x35640183u, 0x35680000u}) {
    SCOPED_TRACE(Word);
    const auto R = Word & 127;
    const auto End = R ? NdOp::INDIR_BR : NdOp::INDIR_CALL;
    for (unsigned Pending : {0u, 1u, 0x80000000u}) {
      SCOPED_TRACE(Pending);
      set(R, {0x40043, 7, 11, 15});
      translate(Word, 0x3fffc);
      EXPECT_EQ(spu::control(I).Opcode, End);
      EXPECT_FALSE(spu::control(I).terminates());
      EXPECT_EQ(Ops.back().Opcode, End);
      bool Checked = false, Guarded = false, Changed = false, Taken = false;
      for (const auto &Op : Ops) {
        if (Op.Opcode == NdOp::INTRINSIC) {
          EXPECT_FALSE(CPU.step(Op));
          const auto *Name =
              intrinsicCName(static_cast<Intrinsic>(Op.Inputs[0].Offset));
          if (!Checked) {
            EXPECT_STREQ(Name, "neverd_spu_external_event");
            ASSERT_EQ(Op.NumInputs, 1u);
            EXPECT_EQ(Op.Output.Size, 4u);
            CPU.setRegister(Op.Output.Offset, Pending);
            Checked = true;
          } else {
            EXPECT_TRUE(Guarded);
            EXPECT_FALSE(Changed);
            EXPECT_STREQ(Name, "neverd_spu_set_interrupts");
            ASSERT_EQ(Op.NumInputs, 2u);
            EXPECT_EQ(Op.Inputs[1].Offset, R ? 1u : 2u);
            Changed = true;
          }
        } else if (Op.Opcode == NdOp::COND_BR) {
          EXPECT_TRUE(Checked);
          EXPECT_EQ(Op.Inputs[0].Offset, 0u);
          const auto Skip = CPU.getRegister(Op.Inputs[1].Offset);
          ASSERT_TRUE(Skip);
          Guarded = true;
          if (*Skip)
            break;
        } else if (Op.Opcode == End) {
          EXPECT_EQ(CPU.getRegister(Op.Inputs[0].Offset), 0x40u);
          Taken = true;
        } else {
          ASSERT_TRUE(CPU.step(Op));
        }
      }
      EXPECT_TRUE(Guarded);
      EXPECT_EQ(Changed, Pending != 0);
      EXPECT_EQ(Taken, Pending != 0);
      expect(R, {0, 0, 0, 0});
    }
  }
}

TEST_F(SPUInstruction, InterruptModifiersDoNotAdmitReservedPairs) {
  for (uint32_t Word : {0x35000000u, 0x35200200u, 0x35400200u, 0x35600180u,
                        0x25000003u, 0x25200284u, 0x25400203u, 0x25600203u}) {
    SCOPED_TRACE(Word);
    std::array<uint8_t, 4> Code;
    llvm::support::endian::write32be(Code.data(), Word | 0xc0000);
    EXPECT_FALSE(spu::decode(Code, 0, I, false));
  }
}

TEST_F(SPUInstruction, EveryDeclaredOpcodeHasAnExplicitTranslation) {
  // Use one legal encoding per opcode without requesting text. The four
  // scaled conversions require a nonzero encoded scale for this sample.
  for (unsigned ID = 1; ID < std::size(spu::detail::Encodings); ++ID) {
    const auto &Encoding = spu::detail::Encodings[ID];
    SCOPED_TRACE(Encoding.Name);
    const auto Shift = 32 - spu::detail::opcodeWidth(Encoding.Form);
    uint32_t Word = static_cast<uint32_t>(Encoding.Code) << Shift;
    if (Encoding.Form == spu::Format::Scale)
      Word |= 128u << 14;
    ASSERT_NO_FATAL_FAILURE(translate(Word));
    ASSERT_EQ(I.id, ID);
    const auto Code = static_cast<spu::Opcode>(ID);
    const bool Hint = Code == spu::Opcode::HBR || Code == spu::Opcode::HBRA ||
                      Code == spu::Opcode::HBRR;
    const bool NoOp = Code == spu::Opcode::NOP || Code == spu::Opcode::LNOP;
    bool HasEffect = false;
    for (const auto &Op : Ops)
      HasEffect |= Op.Opcode != NdOp::NOP;
    EXPECT_EQ(HasEffect, !Hint && !NoOp);
  }
}

TEST_F(SPUInstruction, RejectsStaleIdentitiesWithoutPartialOperations) {
  translate(0x18014203);
  const size_t Count = Ops.size();
  I.bytes[0] = 0x08;
  EXPECT_THROW(spu::lift(I, Ops), UnliftedInstruction);
  EXPECT_EQ(Ops.size(), Count);
  I.size = 0;
  EXPECT_THROW(spu::lift(I, Ops), UnliftedInstruction);
  EXPECT_EQ(Ops.size(), Count);
}

} // namespace
