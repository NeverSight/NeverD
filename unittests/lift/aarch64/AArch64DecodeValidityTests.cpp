//===- AArch64DecodeValidityTests.cpp - Decode validity and lift admission ===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Illegal instructions remain inspectable, but never acquire invented LowIR.
/// Reused full, light and native decoder buffers must not carry validity state.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/lift/AArch64/AArch64Lifter.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <cstdint>
#include <vector>

using namespace neverd;

TEST(AArch64DecodeValidity, IllegalOperandsRefuseSemanticsAcrossDecodePaths) {
  // LDR writeback overlaps its destination; LDP duplicates a GPR or FP
  // destination; LDP/STP writeback overlaps one of their transferred registers.
  for (const uint32_t Word :
       {0xf8408c00u, 0xa9400020u, 0xad400020u, 0xa9c10400u, 0xa9810400u})
    for (unsigned Route = 0; Route != 3; ++Route) {
      SCOPED_TRACE(Word);
      SCOPED_TRACE(Route);
      Decoder D;
      ASSERT_TRUE(D.init(Arch::AArch64));
      const auto Decode = [&](uint32_t Encoding, DecodedInsn &I) {
        uint8_t Bytes[4];
        writeLE<uint32_t>(Bytes, Encoding);
        return Route == 0 ? D.decodeOne(Bytes, sizeof(Bytes), 0x1000, I)
               : Route == 1
                   ? D.decodeOneForLift(Bytes, sizeof(Bytes), 0x1000, I)
                   : D.decodeOneLight(Bytes, sizeof(Bytes), 0x1000, I);
      };
      // ADD uses the native fast path; MRS falls back to the full decoder.
      for (const uint32_t Valid : {0x91000400u, 0xd53b4200u}) {
        DecodedInsn I;
        ASSERT_EQ(Decode(Word, I), 4);
        ASSERT_TRUE(I.Raw->illegal);
        std::vector<LowOp> Ops;
        EXPECT_THROW(D.liftToLow(I, Ops), UnliftedInstruction);
        EXPECT_TRUE(Ops.empty());
        AArch64Lifter Direct(Arch::AArch64);
        Direct.setStrict(false);
        EXPECT_THROW(Direct.lift(I.Raw, Ops), UnliftedInstruction);
        EXPECT_TRUE(Ops.empty());
        ASSERT_EQ(Decode(Valid, I), 4);
        EXPECT_FALSE(I.Raw->illegal);
        EXPECT_NO_THROW(D.liftToLow(I, Ops));
        EXPECT_FALSE(Ops.empty());
      }
    }
}

TEST(AArch64DecodeValidity, ZAOperandsRefuseSemanticsBeforeSharedHandlers) {
  // Legal SME forms Capstone gives NEON, SVE and core ids: a multi-vector
  // UMLSL once aborted in the widening-multiply handler, and the outer
  // product, ZA load, ADD and FMLA lifted into a discarded register.
  for (const uint32_t Word :
       {0xc1612a18u, 0xa087aa4au, 0xe01cdae6u, 0xc1321837u, 0xc11e7307u}) {
    SCOPED_TRACE(Word);
    Decoder D;
    ASSERT_TRUE(D.init(Arch::AArch64));
    uint8_t Bytes[4];
    writeLE<uint32_t>(Bytes, Word);
    DecodedInsn I;
    ASSERT_EQ(D.decodeOneForLift(Bytes, sizeof(Bytes), 0x1000, I), 4);
    EXPECT_FALSE(I.Raw->illegal);
    std::vector<LowOp> Ops;
    EXPECT_THROW(D.liftToLow(I, Ops), UnliftedInstruction);
    EXPECT_TRUE(Ops.empty());
    AArch64Lifter Direct(Arch::AArch64);
    Direct.setStrict(false);
    EXPECT_THROW(Direct.lift(I.Raw, Ops), UnliftedInstruction);
    EXPECT_TRUE(Ops.empty());
  }
}

TEST(AArch64DecodeValidity, PredicateTestsCannotMasqueradeAsFFRWrites) {
  // PTEST, predicated RDFFR and RDFFRS have predicate/flag results that the
  // legacy opaque WRFFR operation does not model.
  for (uint32_t Word : {0x2550c020u, 0x2518f020u, 0x2558f020u})
    for (bool Strict : {false, true})
      for (bool Fast : {false, true}) {
        SCOPED_TRACE(testing::Message() << Word << Strict << Fast);
        Decoder D;
        ASSERT_TRUE(D.init(Arch::AArch64));
        D.setStrict(Strict);
        uint8_t Bytes[4];
        writeLE<uint32_t>(Bytes, Word);
        DecodedInsn I;
        ASSERT_EQ(Fast ? D.decodeOneForLift(Bytes, 4, 0x1000, I)
                       : D.decodeOne(Bytes, 4, 0x1000, I),
                  4);
        std::vector<LowOp> Ops;
        EXPECT_THROW(D.liftToLow(I, Ops), UnliftedInstruction);
        EXPECT_TRUE(Ops.empty());
      }
}

TEST(AArch64DecodeValidity, ExtendsRepeatedWordWritesOnlyOnce) {
  constexpr uint32_t MnegW8W10W1 = 0x1b01fd48u;
  uint8_t Bytes[sizeof(MnegW8W10W1)];
  writeLE(Bytes, MnegW8W10W1);
  Decoder D;
  ASSERT_TRUE(D.init(Arch::AArch64));
  DecodedInsn I;
  ASSERT_EQ(D.decodeOne(Bytes, sizeof(Bytes), 0x1000, I), sizeof(Bytes));
  std::vector<LowOp> Ops;
  D.liftToLow(I, Ops);
  const auto WritesWord = [](const LowOp &Op) {
    return Op.Output == NdVar::reg(a64reg::X8, 4);
  };
  ASSERT_EQ(std::count_if(Ops.begin(), Ops.end(), WritesWord), 2);
  const auto IsExtension = [](const LowOp &Op) {
    return Op.Opcode == NdOp::INT_ZEXT &&
           Op.Output == NdVar::reg(a64reg::X8, 8) && Op.NumInputs == 1 &&
           Op.Inputs[0] == NdVar::reg(a64reg::X8, 4);
  };
  EXPECT_EQ(std::count_if(Ops.begin(), Ops.end(), IsExtension), 1);
  EXPECT_TRUE(IsExtension(Ops.back()));
}
