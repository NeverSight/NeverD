//===- NdOpEmulatorBitOpsTests.cpp - bitfield, select and extension tests -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NdOpEmulatorTestsDetail.h"
#include "gtest/gtest.h"

#include <limits>

namespace {

using namespace neverd;
using namespace neverd::ndop_emulator_test;

std::vector<uint8_t> shiftedBytes(llvm::ArrayRef<uint8_t> Input, uint64_t Count,
                                  NdOp Opcode, uint16_t OutputBytes) {
  const uint64_t Bits = Input.size() * 8;
  const bool Sign = (Input.back() & 0x80) != 0;
  std::vector<uint8_t> Result(OutputBytes, 0);
  for (uint64_t Bit = 0; Bit != Bits; ++Bit) {
    bool Set = false;
    if (Opcode == NdOp::INT_LEFT) {
      if (Count <= Bit) {
        const uint64_t Source = Bit - Count;
        Set = (Input[Source / 8] >> (Source % 8)) & 1;
      }
    } else if (Count < Bits - Bit) {
      const uint64_t Source = Bit + Count;
      Set = (Input[Source / 8] >> (Source % 8)) & 1;
    } else {
      Set = Opcode == NdOp::INT_ASHR && Sign;
    }
    if (Set)
      Result[Bit / 8] |= uint8_t(1u << (Bit % 8));
  }
  return Result;
}

TEST_F(NdOpEmulatorTest, SaturatingLanesClampBeforeNarrowing) {
  NdOpEmulator E(Img);
  E.setStrictMode(true);
  for (uint16_t Width : {uint16_t(1), uint16_t(2)}) {
    const uint64_t Max = Width == 1 ? UINT8_MAX : UINT16_MAX;
    const uint64_t Sign = (Max + 1) / 2;
    LowOp Op;
    Op.Opcode = NdOp::INTRINSIC;
    Op.Output = NdVar::tmp(TmpBase, Width);
    Op.addInput(NdVar::cst(0, 2));
    Op.addInput(NdVar::reg(0x100, Width));
    Op.addInput(NdVar::cst(1, Width));
    auto Check = [&](Intrinsic Id, uint64_t Left, uint64_t Expected) {
      E.setRegister(0x100, Left);
      Op.Inputs[0].Offset = static_cast<uint64_t>(Id);
      ASSERT_TRUE(E.step(Op));
      EXPECT_EQ(E.getRegister(Op.Output.Offset), Expected);
    };
    Check(Intrinsic::X86_SaddSat, Sign - 1, Sign - 1);
    Check(Intrinsic::X86_SsubSat, Sign, Sign);
    Check(Intrinsic::X86_UaddSat, Max, Max);
    Check(Intrinsic::X86_UsubSat, 0, 0);
    Check(Intrinsic::X86_SaddSat, Max, 0);
    Check(Intrinsic::X86_UsubSat, Max, Max - 1);
    Op.Inputs[1] = NdVar::reg(0x200, Width);
    EXPECT_FALSE(E.step(Op));
    Op.Inputs[1] = NdVar::reg(0x100, 4);
    EXPECT_FALSE(E.step(Op));
    EXPECT_EQ(E.getRegister(Op.Output.Offset), Max - 1);
  }
}

TEST_F(NdOpEmulatorTest, OrderedComparisonsAndNaNsPreserveIEEEBits) {
  NdOpEmulator E(Img);
  E.setStrictMode(true);
  for (uint16_t Width : {uint16_t(4), uint16_t(8)}) {
    const uint64_t Sign = uint64_t(1) << (Width * 8 - 1);
    const uint64_t Inf =
        Width == 4 ? UINT64_C(0x7f800000) : UINT64_C(0x7ff0000000000000);
    const uint64_t Quiet =
        Width == 4 ? UINT64_C(0x7fc00000) : UINT64_C(0x7ff8000000000000);
    LowOp Op;
    Op.Output = NdVar::tmp(0x10000, 1);
    Op.addInput(NdVar::reg(0x100, Width));
    auto Check = [&](NdOp Code, uint64_t Left, uint64_t Right, bool Expected) {
      E.setRegister(0x100, Left);
      Op.Opcode = Code;
      Op.NumInputs = 1;
      if (Code != NdOp::FLOAT_ISNAN)
        Op.addInput(NdVar::cst(Right, Width));
      ASSERT_TRUE(E.step(Op));
      EXPECT_EQ(E.getRegister(Op.Output.Offset), uint64_t(Expected));
    };
    Check(NdOp::FLOAT_LESS, Sign, 0, false);
    Check(NdOp::FLOAT_LESSEQUAL, 0, Sign, true);
    Check(NdOp::FLOAT_LESSEQUAL, Sign | Inf, Inf, true);
    Check(NdOp::FLOAT_LESSEQUAL, 1, 0, false);
    Check(NdOp::FLOAT_LESSEQUAL, Inf, Inf, true);
    Check(NdOp::FLOAT_LESSEQUAL, Inf | 1, 0, false);
    Check(NdOp::FLOAT_LESSEQUAL, 0, Quiet, false);
    Check(NdOp::FLOAT_ISNAN, Sign | Quiet, 0, true);
    Check(NdOp::FLOAT_ISNAN, Inf | 1, 0, true);
    Check(NdOp::FLOAT_ISNAN, Inf, 0, false);
    Op.addInput(NdVar::cst(1, Width));
    EXPECT_FALSE(E.step(Op));
    Op.Opcode = NdOp::FLOAT_LESSEQUAL;
    Op.Inputs[1].Size = 2;
    EXPECT_FALSE(E.step(Op));
    Op.Inputs[1] = NdVar::reg(0x200, Width);
    EXPECT_FALSE(E.step(Op));
    EXPECT_EQ(E.getRegister(Op.Output.Offset), 0u);
  }
}

TEST_F(NdOpEmulatorTest, IntegerShiftsUseOperandWidthWithoutMaskingTheCount) {
  for (uint16_t Bytes : {uint16_t(1), uint16_t(2), uint16_t(4), uint16_t(8)}) {
    const uint64_t Bits = uint64_t(Bytes) * 8;
    for (NdOp Opcode : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR}) {
      for (uint64_t Count :
           {uint64_t(0), uint64_t(1), Bits - 1, Bits, Bits + 1, uint64_t(64),
            uint64_t(256), std::numeric_limits<uint64_t>::max()}) {
        for (uint8_t Top : {uint8_t(0x71), uint8_t(0x91)}) {
          for (uint16_t OutputBytes : {Bytes, uint16_t(8)}) {
            SCOPED_TRACE(::testing::Message()
                         << unsigned(Opcode) << ": " << Bits << " bits, "
                         << Count << " positions, " << OutputBytes
                         << " output bytes, " << unsigned(Top));
            NdOpEmulator Emu(Img);
            Emu.setStrictMode(true);
            std::vector<uint8_t> Input(Bytes, 0x55);
            Input.back() = Top;
            Emu.setRegisterBytes(0x100, Input);
            Emu.setRegister(0x200, Count);
            LowOp Shift;
            Shift.Opcode = Opcode;
            Shift.Output = NdVar::reg(0x300, OutputBytes);
            Shift.addInput(NdVar::reg(0x100, Bytes));
            Shift.addInput(NdVar::reg(0x200, 8));
            ASSERT_TRUE(Emu.step(Shift));
            ASSERT_TRUE(Emu.getRegisterBytes(0x300).has_value());
            EXPECT_EQ(*Emu.getRegisterBytes(0x300),
                      shiftedBytes(Input, Count, Opcode, 8));
            EXPECT_FALSE(Emu.skips().any());
          }
        }
      }
    }
  }
}

TEST_F(NdOpEmulatorTest,
       WideIntegerShiftsSaturateIncludingNonPowerOfTwoWidths) {
  for (uint16_t Bytes : {uint16_t(12), uint16_t(16), uint16_t(32)}) {
    const uint64_t Bits = uint64_t(Bytes) * 8;
    for (NdOp Opcode : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR}) {
      for (uint64_t Count :
           {uint64_t(0), uint64_t(1), uint64_t(32), Bits - 1, Bits, Bits + 1,
            std::numeric_limits<uint64_t>::max()}) {
        for (bool HighCountBit : {false, true}) {
          SCOPED_TRACE(::testing::Message()
                       << unsigned(Opcode) << ": " << Bits << " bits, " << Count
                       << " positions, high count bit " << HighCountBit);
          NdOpEmulator Emu(Img);
          Emu.setStrictMode(true);
          std::vector<uint8_t> Input(Bytes, 0x55);
          Input.back() = 0x91;
          std::vector<uint8_t> Amount(Bytes, 0);
          for (unsigned I = 0; I != 8; ++I)
            Amount[I] = uint8_t(Count >> (I * 8));
          if (HighCountBit)
            Amount[8] = 1;
          Emu.setRegisterBytes(0x100, Input);
          Emu.setRegisterBytes(0x200, Amount);
          LowOp Shift;
          Shift.Opcode = Opcode;
          Shift.Output = NdVar::reg(0x300, Bytes);
          Shift.addInput(NdVar::reg(0x100, Bytes));
          Shift.addInput(NdVar::reg(0x200, Bytes));
          ASSERT_TRUE(Emu.step(Shift));
          ASSERT_TRUE(Emu.getRegisterBytes(0x300).has_value());
          EXPECT_EQ(
              *Emu.getRegisterBytes(0x300),
              shiftedBytes(Input, HighCountBit ? Bits : Count, Opcode, Bytes));
          if (!HighCountBit && Count <= std::numeric_limits<uint8_t>::max()) {
            Shift.Inputs[1] = NdVar::cst(Count, 1);
            ASSERT_TRUE(Emu.step(Shift));
            ASSERT_TRUE(Emu.getRegisterBytes(0x300).has_value());
            EXPECT_EQ(*Emu.getRegisterBytes(0x300),
                      shiftedBytes(Input, Count, Opcode, Bytes));
          }
          EXPECT_FALSE(Emu.skips().any());
        }
      }
    }
  }
}

TEST_F(NdOpEmulatorTest, WideArithmeticRejectsInvalidCountOrDivisorWidth) {
  NdOpEmulator Emu(Img);
  Emu.setStrictMode(true);
  LowOp Op;
  Op.Opcode = NdOp::INT_LEFT;
  Op.Output = NdVar::reg(0x300, 16);
  Op.addInput(NdVar::cst(1, 16));
  Op.addInput(NdVar::cst(1, 32));
  EXPECT_FALSE(Emu.step(Op));
  Op.Inputs[1] = NdVar::cst(1, 0);
  EXPECT_FALSE(Emu.step(Op));
  Op.Opcode = NdOp::INT_DIV;
  Op.Inputs[1] = NdVar::cst(1, 1);
  EXPECT_FALSE(Emu.step(Op));
}

TEST_F(NdOpEmulatorTest, PieceOp) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 0xAB);
  Emu.setRegister(8, 0xCD);

  LowOp Piece;
  Piece.Opcode = NdOp::CONCAT;
  Piece.Output = NdVar::reg(16, 2);
  Piece.addInput(NdVar::reg(0, 1));
  Piece.addInput(NdVar::reg(8, 1));
  ASSERT_TRUE(Emu.step(Piece));
  EXPECT_EQ(Emu.getRegister(16).value_or(0), 0xABCDu);
}

TEST_F(NdOpEmulatorTest, WideLogicalOperationsRequireCompleteInputs) {
  for (uint16_t Bytes : {12, 16, 32, 64})
    for (bool Strict : {false, true})
      for (NdOp Opcode :
           {NdOp::INT_AND, NdOp::INT_OR, NdOp::INT_XOR, NdOp::INT_NOT}) {
        LowOp Op;
        Op.Opcode = Opcode;
        Op.Output = NdVar::reg(0x300, Bytes);
        Op.addInput(NdVar::reg(0x100, Bytes));
        if (Opcode != NdOp::INT_NOT)
          Op.addInput(NdVar::reg(0x200, Bytes));
        for (unsigned Missing = 0; Missing != Op.NumInputs; ++Missing)
          for (unsigned Available : {0u, 8u}) {
            SCOPED_TRACE(::testing::Message()
                         << unsigned(Opcode) << ": " << Bytes << " bytes, "
                         << Strict << " strict, input " << Missing << " has "
                         << Available << " bytes");
            NdOpEmulator Emu(Img);
            Emu.setStrictMode(Strict);
            for (unsigned I = 0; I != Op.NumInputs; ++I)
              if (I != Missing)
                Emu.setRegisterBytes(Op.Inputs[I].Offset,
                                     std::vector<uint8_t>(Bytes, 0xff));
              else if (Available)
                Emu.setRegister(Op.Inputs[I].Offset, 0x123456789abcdef0);
            const std::vector<uint8_t> Before(Bytes, 0x5a);
            Emu.setRegisterBytes(Op.Output.Offset, Before);
            EXPECT_FALSE(Emu.step(Op));
            EXPECT_EQ(Emu.getRegisterBytes(Op.Output.Offset), Before);
            EXPECT_FALSE(Emu.skips().any());
          }
        NdOpEmulator Emu(Img);
        Emu.setStrictMode(Strict);
        std::vector<uint8_t> A(Bytes), B(Bytes), Expected(Bytes);
        for (unsigned I = 0; I != Bytes; ++I) {
          A[I] = uint8_t(0x91 + I * 13);
          B[I] = uint8_t(0xe5 - I * 7);
          Expected[I] = Opcode == NdOp::INT_AND   ? A[I] & B[I]
                        : Opcode == NdOp::INT_OR  ? A[I] | B[I]
                        : Opcode == NdOp::INT_XOR ? A[I] ^ B[I]
                                                  : uint8_t(~A[I]);
        }
        Emu.setRegisterBytes(0x100, A);
        Emu.setRegisterBytes(0x200, B);
        Op.Output = Op.Inputs[0];
        ASSERT_TRUE(Emu.step(Op));
        EXPECT_EQ(Emu.getRegisterBytes(Op.Output.Offset), Expected);
      }
}

TEST_F(NdOpEmulatorTest, NegateAnd2Comp) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 0xFF);

  LowOp Neg;
  Neg.Opcode = NdOp::INT_NEGATE;
  Neg.Output = NdVar::reg(8, 8);
  Neg.addInput(NdVar::reg(0, 8));
  ASSERT_TRUE(Emu.step(Neg));
  EXPECT_EQ(Emu.getRegister(8).value_or(0), ~uint64_t(0xFF));

  LowOp Comp;
  Comp.Opcode = NdOp::INT_NEG2;
  Comp.Output = NdVar::reg(16, 8);
  Comp.addInput(NdVar::reg(0, 8));
  ASSERT_TRUE(Emu.step(Comp));
  EXPECT_EQ(static_cast<int64_t>(Emu.getRegister(16).value_or(0)), -0xFF);
}

TEST_F(NdOpEmulatorTest, SubpieceExtract) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 0xDEADBEEFCAFE1234ULL);

  LowOp Sub;
  Sub.Opcode = NdOp::SUBBYTES;
  Sub.Output = NdVar::reg(8, 2);
  Sub.addInput(NdVar::reg(0, 8));
  Sub.addInput(NdVar::cst(2, 4));
  ASSERT_TRUE(Emu.step(Sub));
  EXPECT_EQ(Emu.getRegister(8).value_or(0), 0xCAFEu);
}

TEST_F(NdOpEmulatorTest, SubpieceWritePreservesWideDestinationBytes) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, UINT64_C(0xdeadbeefcafe1234));
  std::vector<uint8_t> Expected(16, 0xa5);
  Emu.setRegisterBytes(8, Expected);

  LowOp Sub;
  Sub.Opcode = NdOp::SUBBYTES;
  Sub.Output = NdVar::reg(8, 2);
  Sub.addInput(NdVar::reg(0, 8));
  Sub.addInput(NdVar::cst(2, 4));
  ASSERT_TRUE(Emu.step(Sub));
  Expected[0] = 0xfe;
  Expected[1] = 0xca;
  EXPECT_EQ(Emu.getRegisterBytes(8), Expected);
}

TEST_F(NdOpEmulatorTest, ScalarLowSliceRequiresTheRequestedBytes) {
  LowOp Slice;
  Slice.Opcode = NdOp::SUBBYTES;
  Slice.Output = NdVar::tmp(8, 2);
  Slice.addInput(NdVar::reg(0, 4));
  Slice.addInput(NdVar::cst(0, 4));

  for (bool Strict : {false, true}) {
    NdOpEmulator Emu(Img);
    Emu.setStrictMode(Strict);
    Emu.setRegister(8, 42);
    EXPECT_FALSE(Emu.step(Slice));
    EXPECT_EQ(Emu.getRegister(8), 42u);

    Emu.setRegister(0, UINT64_C(0xabcdef0123456789));
    ASSERT_TRUE(Emu.step(Slice));
    EXPECT_EQ(Emu.getRegister(8), 0x6789u);

    LowOp Oversized = Slice;
    Oversized.Inputs[0].Size = 1;
    EXPECT_FALSE(Emu.step(Oversized));
    EXPECT_EQ(Emu.getRegister(8), 0x6789u);

    Emu.setRegisterBytes(0, {0xaa});
    EXPECT_FALSE(Emu.step(Slice));
    EXPECT_EQ(Emu.getRegister(8), 0x6789u);
  }
}

TEST_F(NdOpEmulatorTest, WideSliceChecksDynamicOffsetBeforeAliasedWrite) {
  NdOpEmulator Emu(Img);
  Emu.setStrictMode(true);
  const std::vector<uint8_t> Source{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  Emu.setRegisterBytes(0, Source);
  LowOp Slice;
  Slice.Opcode = NdOp::SUBBYTES;
  Slice.Output = NdVar::tmp(0, 2);
  Slice.addInput(NdVar::reg(0, 16));
  Slice.addInput(NdVar::reg(16, 8));
  EXPECT_FALSE(Emu.step(Slice));
  Emu.setRegister(16, 9);
  EXPECT_FALSE(Emu.step(Slice));
  EXPECT_EQ(Emu.getRegisterBytes(0), Source);

  Emu.setRegister(16, 8);
  ASSERT_TRUE(Emu.step(Slice));
  EXPECT_EQ(Emu.getRegister(0), 0x0908u);
}

TEST_F(NdOpEmulatorTest, SelectOp) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 1); // condition true
  Emu.setRegister(8, 42);
  Emu.setRegister(16, 99);

  LowOp Sel;
  Sel.Opcode = NdOp::SELECT;
  Sel.Output = NdVar::reg(24, 8);
  Sel.addInput(NdVar::reg(0, 1));
  Sel.addInput(NdVar::reg(8, 8));
  Sel.addInput(NdVar::reg(16, 8));
  ASSERT_TRUE(Emu.step(Sel));
  EXPECT_EQ(Emu.getRegister(24).value_or(0), 42u);

  Emu.setRegister(0, 0); // condition false
  ASSERT_TRUE(Emu.step(Sel));
  EXPECT_EQ(Emu.getRegister(24).value_or(0), 99u);
}

TEST_F(NdOpEmulatorTest, IntNot) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 0xFF00FF00);

  LowOp Not;
  Not.Opcode = NdOp::INT_NOT;
  Not.Output = NdVar::reg(8, 4);
  Not.addInput(NdVar::reg(0, 4));
  ASSERT_TRUE(Emu.step(Not));
  EXPECT_EQ(Emu.getRegister(8).value_or(0), 0x00FF00FFu);
}

TEST_F(NdOpEmulatorTest, PopcountOp) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 0xFF);

  LowOp Pop;
  Pop.Opcode = NdOp::POPCOUNT;
  Pop.Output = NdVar::reg(8, 8);
  Pop.addInput(NdVar::reg(0, 8));
  ASSERT_TRUE(Emu.step(Pop));
  EXPECT_EQ(Emu.getRegister(8).value_or(0), 8u);

  Emu.setRegister(0, 0);
  ASSERT_TRUE(Emu.step(Pop));
  EXPECT_EQ(Emu.getRegister(8).value_or(~0ULL), 0u);
}

TEST_F(NdOpEmulatorTest, PopcountCountsOnlyTheBytesTheOperandNames) {
  // A register slot holds whatever the widest write to it left behind, and a
  // narrow operand names part of that.  Counting the whole slot answers for
  // bits this operation cannot see.
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 0xFFFFFFFFFFFFFF0FULL);

  LowOp Pop;
  Pop.Opcode = NdOp::POPCOUNT;
  Pop.Output = NdVar::reg(8, 1);
  Pop.addInput(NdVar::reg(0, 1));
  ASSERT_TRUE(Emu.step(Pop));
  EXPECT_EQ(Emu.getRegister(8).value_or(0), 4u);
}

TEST_F(NdOpEmulatorTest, LzcountOp) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 1);

  LowOp Lz;
  Lz.Opcode = NdOp::LZCOUNT;
  Lz.Output = NdVar::reg(8, 8);
  Lz.addInput(NdVar::reg(0, 8));
  ASSERT_TRUE(Emu.step(Lz));
  EXPECT_EQ(Emu.getRegister(8).value_or(~0ULL), 63u);

  Emu.setRegister(0, 0);
  ASSERT_TRUE(Emu.step(Lz));
  EXPECT_EQ(Emu.getRegister(8).value_or(0), 64u);
}

TEST_F(NdOpEmulatorTest, InsertExtractOp) {
  NdOpEmulator Emu(Img);
  Emu.setRegister(0, 0xF000);
  Emu.setRegister(8, 0xAB);

  // INSERT(base=0xF000, val=0xAB, pos=4, len=8) -> clears bits [4..11],
  // inserts low 8 bits of 0xAB shifted left by 4.
  // Mask = 0xFF0, base & ~mask = 0xF000, val<<4 & mask = 0xAB0
  // Result = 0xF000 | 0xAB0 = 0xFAB0
  LowOp Ins;
  Ins.Opcode = NdOp::INSERT;
  Ins.Output = NdVar::reg(16, 8);
  Ins.addInput(NdVar::reg(0, 8));
  Ins.addInput(NdVar::reg(8, 8));
  Ins.addInput(NdVar::cst(4, 4));
  Ins.addInput(NdVar::cst(8, 4));
  ASSERT_TRUE(Emu.step(Ins));
  EXPECT_EQ(Emu.getRegister(16).value_or(0), 0xFAB0u);

  // EXTRACT(0xDEAD, pos=8, len=8) -> (0xDEAD >> 8) & 0xFF = 0xDE
  LowOp Ext;
  Ext.Opcode = NdOp::EXTRACT;
  Ext.Output = NdVar::reg(24, 8);
  Ext.addInput(NdVar::cst(0xDEAD, 8));
  Ext.addInput(NdVar::cst(8, 4));
  Ext.addInput(NdVar::cst(8, 4));
  ASSERT_TRUE(Emu.step(Ext));
  EXPECT_EQ(Emu.getRegister(24).value_or(0), 0xDEu);
}

TEST_F(NdOpEmulatorTest, SignExtInChain) {
  std::vector<LowOp> Ops;

  // switch_var (1 byte) -> LOAD -> INT_SEXT -> INT_ADD base -> INDIR_BR
  LowOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Output = NdVar::reg(8, 1);
  Load.addInput(NdVar::cst(0, 8));
  Load.addInput(NdVar::reg(0, 8));
  Ops.push_back(Load);

  LowOp Sext;
  Sext.Opcode = NdOp::INT_SEXT;
  Sext.Output = NdVar::reg(16, 8);
  Sext.Inputs[0] = NdVar::reg(8, 1);
  Sext.NumInputs = 1;
  Ops.push_back(Sext);

  Ops.push_back(makeArith(NdOp::INT_ADD, 24, 16, 0x1000));
  Ops.push_back(makeBranchInd(24));

  BinaryImage ImgWithData = makeDummyImage();
  // Write signed byte values at 0x1000: 0, 2, 4, -2 (0xFE)
  ImgWithData.Segments[0].Data[0] = 0;
  ImgWithData.Segments[0].Data[1] = 2;
  ImgWithData.Segments[0].Data[2] = 4;
  ImgWithData.Segments[0].Data[3] = 0xFE;

  NdOpEmulator Emu(ImgWithData);
  // Index addr 0x1000: loads byte 0 -> sext -> 0 + 0x1000 = 0x1000
  auto T0 = Emu.computeTarget(Ops, 0, 0x1000);
  ASSERT_TRUE(T0.has_value());
  EXPECT_EQ(*T0, 0x1000u);

  // Index addr 0x1001: loads byte 2 -> sext -> 2 + 0x1000 = 0x1002
  auto T1 = Emu.computeTarget(Ops, 0, 0x1001);
  ASSERT_TRUE(T1.has_value());
  EXPECT_EQ(*T1, 0x1002u);
}

TEST_F(NdOpEmulatorTest, CopiesAndConcatenationsPreserveUnknownSourceBytes) {
  for (uint16_t Bytes : {2, 16, 64})
    for (auto Code :
         {NdOp::COPY, NdOp::INT_ZEXT, NdOp::INT_SEXT, NdOp::CONCAT}) {
      NdOpEmulator E(Img);
      E.setStrictMode(true);
      LowOp Op;
      Op.Opcode = Code;
      Op.Output = NdVar::reg(0x800, Code == NdOp::CONCAT ? Bytes * 2 : Bytes);
      Op.addInput(NdVar::reg(0x700, Bytes));
      if (Code == NdOp::CONCAT)
        Op.addInput(NdVar::cst(7, Bytes));
      E.setRegisterBytes(Op.Output.Offset,
                         std::vector<uint8_t>(Op.Output.Size, 0x5a));
      EXPECT_TRUE(E.step(Op));
      EXPECT_FALSE(E.getRegisterBytes(Op.Output.Offset));
      LowOp Copy;
      Copy.Opcode = NdOp::COPY;
      Copy.Output = NdVar::reg(0x900, Op.Output.Size);
      Copy.addInput(Op.Output);
      EXPECT_TRUE(E.step(Copy));
      EXPECT_FALSE(E.getRegisterBytes(Copy.Output.Offset));
    }
}

TEST_F(NdOpEmulatorTest, ScalarExtensionsReadTheSourceWidthBeforeWriting) {
  NdOpEmulator E(Img);
  E.setStrictMode(true);
  for (NdOp Code : {NdOp::COPY, NdOp::INT_ZEXT, NdOp::INT_SEXT}) {
    LowOp Op;
    Op.Opcode = Code;
    Op.Output = NdVar::reg(8, 8);
    Op.addInput(NdVar::reg(8, 4));
    E.setRegister(8, UINT64_C(0x1122334480000001));
    ASSERT_TRUE(E.step(Op));
    EXPECT_EQ(E.getRegister(8), Code == NdOp::INT_SEXT
                                    ? UINT64_C(0xffffffff80000001)
                                    : UINT64_C(0x80000001));
  }
}

TEST_F(NdOpEmulatorTest, NarrowReshapesOnlyObserveTheRetainedBytes) {
  NdOpEmulator E(Img);
  E.setRegister(0x700, UINT64_C(0x123456789abcdef0));
  for (auto Code : {NdOp::COPY, NdOp::SUBBYTES}) {
    LowOp Op;
    Op.Opcode = Code;
    Op.Output = NdVar::reg(0x800, 4);
    Op.addInput(NdVar::reg(0x700, 16)); // only the low eight bytes are known
    if (Code == NdOp::SUBBYTES)
      Op.addInput(NdVar::cst(4, 4));
    EXPECT_TRUE(E.step(Op));
    EXPECT_EQ(E.getRegister(0x800),
              Code == NdOp::COPY ? UINT64_C(0x9abcdef0) : UINT64_C(0x12345678));
  }
}

} // namespace
