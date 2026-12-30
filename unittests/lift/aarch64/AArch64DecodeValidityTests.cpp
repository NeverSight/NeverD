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

TEST(AArch64DecodeValidity, ControlFlowProbeKeepsLiftedTransfers) {
  const uint32_t Instructions[] = {
      0x11001c00u, // add w0, w0, #7
      0x14000002u, // b .+8
      0x54000040u, // b.eq .+8
      0x34000040u, // cbz w0, .+8
      0x94000003u, // bl .+12
      0xd63f0200u, // blr x16
      0xd61f0200u, // br x16
      0xd65f03c0u, // ret
      0xd65f0bffu, // retaa
  };
  const auto IsTransfer = [](const LowOp &Op) {
    return Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR ||
           Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::RETURN;
  };
  Decoder D;
  ASSERT_TRUE(D.init(Arch::AArch64));
  for (uint32_t Word : Instructions) {
    SCOPED_TRACE(Word);
    uint8_t Bytes[sizeof(Word)];
    writeLE(Bytes, Word);
    DecodedExecutionUnit Unit;
    ASSERT_EQ(D.decodeUnitForLift(Bytes, sizeof(Bytes), 0x1000, Unit), 4);
    std::vector<LowOp> Whole, Probe;
    ASSERT_NO_THROW(D.liftUnitToLow(Unit, Whole));
    ASSERT_NO_THROW(D.liftForControlFlow(Unit, Probe));
    // The ordinary ADD has no control-flow evidence to materialize.
    if (Word == Instructions[0]) {
      EXPECT_FALSE(Whole.empty());
      EXPECT_TRUE(Probe.empty());
    }
    std::erase_if(Whole, [&](const LowOp &Op) { return !IsTransfer(Op); });
    std::erase_if(Probe, [&](const LowOp &Op) { return !IsTransfer(Op); });
    EXPECT_EQ(Probe, Whole);
  }
}

TEST(AArch64DecodeValidity, ControlFlowProbeRefusesInvalidInstructions) {
  Decoder D;
  ASSERT_TRUE(D.init(Arch::AArch64));
  // Invalid writeback overlap, then a legal instruction with an unsupported
  // ZA operand. The result of omitting value operations cannot admit either.
  for (uint32_t Word : {0xf8408c00u, 0xc1612a18u}) {
    SCOPED_TRACE(Word);
    uint8_t Bytes[sizeof(Word)];
    writeLE(Bytes, Word);
    DecodedExecutionUnit Unit;
    ASSERT_EQ(D.decodeUnitForLift(Bytes, sizeof(Bytes), 0x1000, Unit), 4);
    std::vector<LowOp> Probe;
    EXPECT_THROW(D.liftForControlFlow(Unit, Probe), UnliftedInstruction);
    EXPECT_TRUE(Probe.empty());
  }
}

TEST(AArch64DecodeValidity, AddSubSaveOperandsOnlyForFlagConsumers) {
  Decoder D;
  ASSERT_TRUE(D.init(Arch::AArch64));
  for (uint32_t Base : {0x11001042u, 0x0b030042u, 0x0b020062u}) {
    // add w2, w2, #4; add w2, w2, w3; add w2, w3, w2. Include
    // the X forms, subtractions and the corresponding flag writes.
    for (unsigned Bits = 0; Bits < 8; ++Bits) {
      const uint32_t Word = Base | (Bits << 29);
      SCOPED_TRACE(Word);
      uint8_t Bytes[4];
      writeLE<uint32_t>(Bytes, Word);
      DecodedInsn I;
      ASSERT_EQ(D.decodeOneForLift(Bytes, sizeof(Bytes), 0x1000, I), 4);
      std::vector<LowOp> Ops;
      D.liftToLow(I, Ops);
      const auto Find = [&](NdOp Kind) {
        return std::find_if(Ops.begin(), Ops.end(), [Kind](const LowOp &Op) {
          return Op.Opcode == Kind;
        });
      };
      const bool Sub = Bits & 2;
      const auto Result = Find(Sub ? NdOp::INT_SUB : NdOp::INT_ADD);
      ASSERT_NE(Result, Ops.end());
      const auto Carry = Find(Sub ? NdOp::INT_LESS : NdOp::INT_CARRY);
      const auto Overflow = Find(Sub ? NdOp::INT_SBOR : NdOp::INT_SOVF);
      if (!(Bits & 1)) {
        EXPECT_EQ(Carry, Ops.end());
        EXPECT_EQ(Overflow, Ops.end());
        EXPECT_TRUE(std::none_of(Ops.begin(), Result, [](const LowOp &Op) {
          return Op.Opcode == NdOp::COPY && Op.Output.isTemp();
        }));
        continue;
      }
      ASSERT_NE(Carry, Ops.end());
      ASSERT_NE(Overflow, Ops.end());
      ASSERT_LT(Result, Carry);
      ASSERT_LT(Result, Overflow);
      for (unsigned K = 0; K != 2; ++K) {
        EXPECT_EQ(Carry->Inputs[K], Overflow->Inputs[K]);
        EXPECT_TRUE(Carry->Inputs[K].isTemp());
        EXPECT_TRUE(std::any_of(Ops.begin(), Result, [&](const LowOp &Op) {
          return Op.Opcode == NdOp::COPY && Op.Output == Carry->Inputs[K] &&
                 Op.Inputs[0] == Result->Inputs[K];
        }));
      }
    }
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
