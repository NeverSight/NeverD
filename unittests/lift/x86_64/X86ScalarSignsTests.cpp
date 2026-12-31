//===- X86ScalarSignsTests.cpp - Masks read as a scalar's sign ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Compilers take a scalar's magnitude with `andps xmm0, [~sign]` and negate
/// it with `xorps xmm0, [sign]`, on the whole vector register. Each mask here
/// runs over a register that holds one scalar, over one whose upper lanes
/// somebody reads, and over masks that are none.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/X86/X86ScalarSigns.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace {
using namespace neverd;

constexpr va_t MaskAddress = 0x140002000;
constexpr uint16_t Vector = 16;
using Words = std::array<uint32_t, 4>;

BinaryImage imageWith(const Words &Mask, bool Writable = false) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x140000000;
  Segment Data;
  Data.Name = ".rdata";
  Data.VA = MaskAddress;
  Data.Size = Data.FileSz = Vector;
  Data.Flags = SegmentFlags::Readable;
  if (Writable)
    Data.Flags = Data.Flags | SegmentFlags::Writable;
  for (const uint32_t Word : Mask)
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Data.Data.push_back(static_cast<uint8_t>(Word >> (8 * Byte)));
  Section Holder;
  Holder.Name = Data.Name;
  Holder.VA = Data.VA;
  Holder.Size = Holder.FileSz = Data.Size;
  Holder.Flags = Data.Flags;
  Image.Segments.push_back(std::move(Data));
  Image.Sections.push_back(std::move(Holder));
  return Image;
}

MedVar temp(int Id, uint16_t Size) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = Size;
  return V;
}

/// One block that ends in a return.
struct Body {
  MedFunc Func;
  int Temps = 100;

  Body() {
    Func.Blocks.resize(1);
    Func.Blocks.front().Id = 0;
  }
  MedVar op(NdOp Opcode, MedVar Output, std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    for (const MedVar &Input : Inputs)
      Op.addInput(Input);
    Func.Blocks.front().Ops.push_back(Op);
    return Output;
  }
  MedVar slice(int Id, const MedVar &From, unsigned Start, uint16_t Size) {
    return op(NdOp::SUBBYTES, temp(Id, Size),
              {From, MedVar::makeConst(Start, 4)});
  }
  /// The register after a scalar operation of \p Bytes: its result below what
  /// the register held.
  MedVar scalar(uint16_t Bytes) {
    MedVar Before = temp(1, Vector);
    const MedVar Low = slice(2, Before, 0, Bytes);
    const MedVar Sum = op(NdOp::FLOAT_ADD, temp(3, Bytes), {Low, Low});
    const MedVar Above = slice(4, Before, Bytes, Vector - Bytes);
    return op(NdOp::CONCAT, temp(5, Vector), {Above, Sum});
  }
  MedVar mask() {
    return op(NdOp::LOAD, temp(6, Vector), {MedVar::makeConst(MaskAddress, 8)});
  }
  bool rewrite(const BinaryImage &Image) {
    return readX86SignMasks(Func, Arch::X64, BinaryFormat::COFF, Image,
                            [&] { return Temps++; });
  }
  unsigned count(NdOp Opcode, uint16_t Size) const {
    unsigned N = 0;
    for (const MedOp &Op : Func.Blocks.front().Ops)
      N += Op.Opcode == Opcode && Op.Output.Size == Size;
    return N;
  }
};

constexpr uint32_t Sign = 0x80000000, Rest = 0x7fffffff, All = 0xffffffff;

TEST(X86ScalarSigns, AMaskOfTheSignIsTheScalarsOwnOperation) {
  struct Case {
    NdOp Opcode;
    Words Mask;
    uint16_t Bytes;
    bool Magnitude, Negated;
  };
  const Case Cases[] = {
      {NdOp::INT_AND, {Rest, Rest, Rest, Rest}, 4, true, false},
      {NdOp::INT_AND, {Rest, All, All, All}, 4, true, false},
      {NdOp::INT_XOR, {Sign, Sign, Sign, Sign}, 4, false, true},
      {NdOp::INT_XOR, {Sign, 0, 0, 0}, 4, false, true},
      {NdOp::INT_OR, {Sign, Sign, Sign, Sign}, 4, true, true},
      {NdOp::INT_AND, {All, Rest, All, Rest}, 8, true, false},
      {NdOp::INT_XOR, {0, Sign, 0, Sign}, 8, false, true},
      {NdOp::INT_XOR, {0, Sign, 0, 0}, 8, false, true},
      {NdOp::INT_OR, {0, Sign, 0, Sign}, 8, true, true},
  };
  for (const Case &C : Cases)
    for (const bool MaskFirst : {false, true}) {
      SCOPED_TRACE(testing::Message() << ndOpName(C.Opcode) << " of " << C.Bytes
                                      << " bytes, mask first " << MaskFirst);
      Body B;
      const MedVar Value = B.scalar(C.Bytes), Mask = B.mask();
      const MedVar Result = temp(7, Vector);
      if (MaskFirst)
        B.op(C.Opcode, Result, {Mask, Value});
      else
        B.op(C.Opcode, Result, {Value, Mask});
      // Another scalar operation keeps the lanes above, which a store reads:
      // they hold what the mask made of them, as before.
      B.op(NdOp::STORE, MedVar(), {temp(8, 8), Result});
      ASSERT_TRUE(B.rewrite(imageWith(C.Mask)));
      EXPECT_EQ(B.count(NdOp::FLOAT_ABS, C.Bytes), C.Magnitude ? 1u : 0u);
      EXPECT_EQ(B.count(NdOp::FLOAT_NEG, C.Bytes), C.Negated ? 1u : 0u);
      EXPECT_EQ(B.count(C.Opcode, Vector), 0u);
      EXPECT_EQ(B.count(C.Opcode, Vector - C.Bytes), 1u);
      const MedOp &Join = B.Func.Blocks.front().Ops.end()[-2];
      EXPECT_EQ(Join.Opcode, NdOp::CONCAT);
      EXPECT_EQ(Join.Output, Result);
      // A second look finds nothing left to read.
      EXPECT_FALSE(B.rewrite(imageWith(C.Mask)));
    }
}

TEST(X86ScalarSigns, OtherMasksAndBytesStayBitwise) {
  struct Case {
    const char *Name;
    NdOp Opcode;
    Words Mask;
  };
  const Case Cases[] = {
      {"keeps the sign alone", NdOp::INT_AND, {Sign, Sign, Sign, Sign}},
      {"flips every bit but the sign", NdOp::INT_XOR, {Rest, Rest, Rest, Rest}},
      {"clears an exponent", NdOp::INT_AND, {0x807fffff, All, All, All}},
      {"flips a mantissa bit", NdOp::INT_XOR, {1, Sign, 0, 0}},
      {"clears a low word", NdOp::INT_AND, {0, Rest, All, Rest}},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    Body B;
    const MedVar Value = B.scalar(4), Mask = B.mask();
    B.op(C.Opcode, temp(7, Vector), {Value, Mask});
    EXPECT_FALSE(B.rewrite(imageWith(C.Mask)));
    EXPECT_EQ(B.count(C.Opcode, Vector), 1u);
  }
  // Memory the program can write holds no constant.
  Body B;
  const MedVar Value = B.scalar(4), Mask = B.mask();
  B.op(NdOp::INT_XOR, temp(7, Vector), {Value, Mask});
  EXPECT_FALSE(B.rewrite(imageWith({Sign, Sign, Sign, Sign}, true)));
}

TEST(X86ScalarSigns, APackedValueIsReadAsOneOnlyWhereItsLanesAre) {
  // `xorps xmm0, [sign x 4]` negates four floats where four are read, and one
  // where the code goes on with the lowest.
  for (const bool Whole : {false, true}) {
    SCOPED_TRACE(Whole);
    Body B;
    const MedVar Packed =
        B.op(NdOp::LOAD, temp(1, Vector), {MedVar::makeConst(0x140003000, 8)});
    const MedVar Mask = B.mask();
    const MedVar Result = B.op(NdOp::INT_XOR, temp(7, Vector), {Packed, Mask});
    if (Whole) {
      B.op(NdOp::STORE, MedVar(), {temp(8, 8), Result});
    } else {
      const MedVar Low = B.slice(9, Result, 0, 4);
      B.op(NdOp::STORE, MedVar(), {temp(8, 8), Low});
    }
    EXPECT_EQ(B.rewrite(imageWith({Sign, Sign, Sign, Sign})), !Whole);
    EXPECT_EQ(B.count(NdOp::FLOAT_NEG, 4), Whole ? 0u : 1u);
  }
}

TEST(X86ScalarSigns, OnlyWindowsPassesAScalarInAVectorRegister) {
  // A System V caller may pass four floats in XMM0; a Windows caller passes
  // the address of them.
  for (const BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF}) {
    SCOPED_TRACE(static_cast<int>(Format));
    Body B;
    MedVar Argument;
    Argument.Kind = MedVar::Reg;
    Argument.RegOff = x86reg::XMM0;
    Argument.Size = Vector;
    const MedVar Mask = B.mask();
    const MedVar Result =
        B.op(NdOp::INT_AND, temp(7, Vector), {Argument, Mask});
    B.op(NdOp::STORE, MedVar(), {temp(8, 8), Result});
    BinaryImage Image = imageWith({Rest, Rest, Rest, Rest});
    Image.Format = Format;
    EXPECT_EQ(readX86SignMasks(B.Func, Arch::X64, Format, Image,
                               [&] { return B.Temps++; }),
              Format == BinaryFormat::COFF);
  }
}

} // namespace
