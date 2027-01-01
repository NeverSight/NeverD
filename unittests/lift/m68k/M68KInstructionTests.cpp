//===- M68KInstructionTests.cpp - Motorola 68000 integer effects ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the decoded operation and its state transitions independently of
/// source recovery. All instruction bytes are assembled here.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/decode/InstructionRelocations.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/ir/intrinsics/M68K/IntegerTrap.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowUndefinedEffects.h"
#include "neverd/ir/low/M68K/IntegerTrap.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/ir/med/M68K/TestAndSet.h"
#include "neverd/lift/M68K/M68KLifter.h"
#include "neverd/lift/M68K/M68KRegisters.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <vector>

using namespace neverd;

namespace {

constexpr va_t PC = 0x1000;
constexpr va_t Base = 0x2000;
constexpr auto D0 = m68k::data(0);
constexpr auto D1 = m68k::data(1);
constexpr auto A0 = m68k::address(0);

class M68KInstruction : public testing::Test {
protected:
  BinaryImage Image;
  Decoder Dec;
  NdOpEmulator CPU{Image};
  std::vector<LowOp> Ops;

  void SetUp() override {
    Image.Arch = Arch::M68K;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    auto &Data = Image.addSegment(
        ".data", Base, 64, SegmentFlags::Readable | SegmentFlags::Writable);
    Data.Data.resize(Data.Size);
    CPU.setStrictMode(true);
    ASSERT_TRUE(Dec.init(Image));
  }

  void lift(llvm::ArrayRef<uint8_t> Bytes) {
    Ops.clear();
    DecodedInsn Insn;
    ASSERT_EQ(Dec.decodeOne(Bytes.data(), Bytes.size(), PC, Insn),
              Bytes.size());
    Dec.liftToLow(Insn, Ops);
    ASSERT_FALSE(Ops.empty());
  }

  bool execute(llvm::ArrayRef<uint8_t> Bytes) {
    lift(Bytes);
    if (Ops.empty())
      return false;
    for (const auto &Op : Ops)
      if (!CPU.step(Op))
        return false;
    return true;
  }

  std::optional<uint64_t> read(NdVar V, unsigned Bytes = 0) {
    LowOp Op;
    Op.Opcode = Bytes ? NdOp::LOAD : NdOp::COPY;
    // Reserve D7 as an observation register outside the instruction's temps.
    CPU.setRegister(m68k::data(7), 0);
    Op.Output = NdVar::reg(m68k::data(7), Bytes ? Bytes : V.Size);
    Op.addInput(V);
    if (!CPU.step(Op))
      return std::nullopt;
    return CPU.getRegister(Op.Output.Offset);
  }

  std::optional<uint64_t> branchTaken() {
    for (const auto &Op : Ops) {
      if (Op.Opcode == NdOp::COND_BR)
        return read(Op.Inputs[1]);
      if (!CPU.step(Op))
        return std::nullopt;
    }
    return std::nullopt;
  }
};

TEST_F(M68KInstruction, AbsolutePushRequiresItsOwnUnrelocatedField) {
  using P = ConstantAddressProvenance;
  const auto Check = [&](llvm::ArrayRef<uint8_t> Bytes, uint32_t Bits, P Kind) {
    DecodedInsn Insn;
    ASSERT_EQ(Dec.decodeOne(Bytes.data(), Bytes.size(), PC, Insn),
              Bytes.size());
    auto Fields = instructionRelocations(Image, Insn);
    const auto Read = [&](P Expected) {
      Ops.clear();
      Dec.liftToLow(Insn, Ops, Fields.Addresses, Fields.Scalars);
      ASSERT_FALSE(Ops.empty());
      ASSERT_EQ(Ops.back().Opcode, NdOp::STORE);
      const auto &V = Ops.back().Inputs[1];
      EXPECT_EQ(V.Size, 4);
      EXPECT_EQ(V.Offset, Bits);
      EXPECT_EQ(V.Provenance, Expected);
    };
    Read(Kind);
    if (Kind != P::Scalar) {
      EXPECT_TRUE(Fields.Scalars.empty());
      return;
    }
    ASSERT_EQ(Fields.Scalars.size(), 1u);
    auto &F = Fields.Scalars.front();
    ++F.FieldVA;
    Read(P::DataAddress);
    --F.FieldVA;
    ++F.Width;
    Read(P::DataAddress);
    --F.Width;
    F.EncodedValue ^= 1;
    Read(P::DataAddress);
  };
  Check({0x48, 0x78, 0xff, 0xf3}, 0xfffffff3, P::Scalar);
  Check({0x48, 0x79, 0, 0, 0, 13}, 13, P::Scalar);
  Check({0x48, 0x78, 0x20, 0}, Base, P::DataAddress);
  Check({0x48, 0x7a, 0, 0x12}, PC + 20, P::DataAddress);
  Image.UnappliedCodeRelocations.emplace(PC + 2, 2);
  Check({0x48, 0x78, 0, 13}, 13, P::DataAddress);
  Image.UnappliedCodeRelocations.clear();
  Image.DataPtrRelocSlots.insert(PC + 2);
  Check({0x48, 0x79, 0, 0, 0, 13}, 13, P::DataAddress);
  Image.DataPtrRelocSlots.clear();
  // An address field with no surviving owner still contradicts a
  // classification as an unrelocated immediate.
  Image.DataAddressRelocOperands[PC + 2] = {13, 13, 2, Base};
  Check({0x48, 0x78, 0, 13}, 13, P::DataAddress);
  Image.DataAddressRelocOperands.clear();
  Image.IsRelocatable = true;
  Check({0x48, 0x78, 0, 13}, 13, P::DataAddress);
  Image.ObjectRelocationWriteBytes.emplace();
  Check({0x48, 0x78, 0, 13}, 13, P::Scalar);
  Image.ObjectRelocationWriteBytes->insert(PC + 3);
  Check({0x48, 0x78, 0, 13}, 13, P::DataAddress);
}

TEST_F(M68KInstruction, LaterCoreSelectionIsExplicitForBothDecodePaths) {
  DecodedInsn Insn;
  const uint8_t LongBranch[] = {0x60, 0xff, 0, 0, 0, 8};
  const uint8_t Return[] = {0x4e, 0x74, 0, 4};
  for (auto Mode : {InstructionMode::M68010, InstructionMode::M68020,
                    InstructionMode::Default}) {
    Image.Mode = Mode;
    ASSERT_TRUE(Dec.init(Image));
    EXPECT_EQ(Dec.currentMode(), Mode);
    EXPECT_TRUE(Dec.selectMode(Image, PC));
    EXPECT_FALSE(Dec.selectMode(Image, PC + 1));
    const int Size = Mode == InstructionMode::M68020 ? 6 : 2;
    EXPECT_EQ(Dec.decodeOneLight(LongBranch, 6, PC, Insn), Size);
    EXPECT_EQ(Dec.decodeOne(LongBranch, 6, PC, Insn), Size);
    EXPECT_EQ(Dec.decodeOne(Return, 4, PC, Insn),
              Mode == InstructionMode::Default ? 0 : 4);
    EXPECT_EQ(Dec.decodeOne(LongBranch, 6, PC + 1, Insn), 0);
    EXPECT_EQ(Dec.decodeOne(LongBranch, 6, uint64_t{1} << 32, Insn), 0);
    if (Mode == InstructionMode::M68020) {
      ASSERT_NO_FATAL_FAILURE(lift(LongBranch));
      ASSERT_EQ(Ops.back().Opcode, NdOp::BRANCH);
      EXPECT_EQ(Ops.back().Inputs[0].Offset, PC + 10);
    }
  }
  EXPECT_FALSE(Dec.init(Arch::X64, InstructionMode::M68020));
  EXPECT_FALSE(Dec.init(Arch::M68K, InstructionMode::Thumb));
}

TEST_F(M68KInstruction, CoreControlsDataAlignmentAndSavedMovemBase) {
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write32be(Data.data() + 1, 0x81020304);
  for (auto Mode : {InstructionMode::M68020, InstructionMode::M68010,
                    InstructionMode::Default}) {
    const bool Later = Mode == InstructionMode::M68020;
    ASSERT_TRUE(Dec.init(Arch::M68K, Mode));
    CPU.setRegister(A0, Base + 1);
    EXPECT_EQ(execute({0x20, 0x10}), Later);
    if (Later)
      EXPECT_EQ(CPU.getRegister(D0), 0x81020304u);
    CPU.setRegister(A0, Base + 32);
    CPU.setRegister(m68k::SP, Base + 56);
    // MOVEM.L A0/A7,-(A0) stores the base second. The 68020 stores
    // the original base minus one transfer, independent of its position.
    ASSERT_TRUE(execute({0x48, 0xe0, 0, 0x81}));
    EXPECT_EQ(CPU.getRegister(A0), Base + 24);
    EXPECT_EQ(read(NdVar::cst(Base + 24, 4), 4), Base + (Later ? 28 : 32));
    EXPECT_EQ(read(NdVar::cst(Base + 28, 4), 4), Base + 56);
  }
}

TEST_F(M68KInstruction, KeepsLaterModeTargetsEvenAndWithinTheAddressSpace) {
  for (auto Mode : {InstructionMode::M68010, InstructionMode::M68020}) {
    const auto Preserve = LowInstructionTargetMode::Preserve;
    auto Target = canonicalizeLowControlTarget(0xfffffffeu, Mode, Preserve);
    ASSERT_TRUE(bool(Target));
    EXPECT_EQ(Target->Address, 0xfffffffeu);
    EXPECT_EQ(Target->Mode, Mode);
    for (uint64_t Bad : {uint64_t(PC + 1), uint64_t{1} << 32}) {
      auto Result = canonicalizeLowControlTarget(Bad, Mode, Preserve);
      EXPECT_FALSE(bool(Result));
      llvm::consumeError(Result.takeError());
    }
    auto Exchange = canonicalizeLowControlTarget(
        PC, Mode, LowInstructionTargetMode::FromTargetBit0);
    EXPECT_FALSE(bool(Exchange));
    llvm::consumeError(Exchange.takeError());
  }
}

TEST_F(M68KInstruction, LaterScaledIndexesExtendBeforeScaling) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  CPU.setRegister(A0, Base);
  CPU.setRegister(D1, 0x8000fffe);
  const auto A1 = m68k::address(1);
  ASSERT_TRUE(execute({0x43, 0xf0, 0x14, 3})); // 3(A0,D1.W*4)
  EXPECT_EQ(CPU.getRegister(A1), Base - 5);
  ASSERT_TRUE(execute({0x45, 0xf0, 0x1b, 0x20, 0, 4}));
  EXPECT_EQ(CPU.getRegister(m68k::address(2)), Base + 0x20000);
  ASSERT_TRUE(execute({0x43, 0xfb, 0x13, 0x20, 0, 8}));
  EXPECT_EQ(CPU.getRegister(A1), PC + 6);
  CPU.setRegister(D1, 4);
  ASSERT_TRUE(execute({0x43, 0xf0, 0x1d, 0xa0, 0, 32}));
  EXPECT_EQ(CPU.getRegister(A1), 48u);
}

TEST_F(M68KInstruction, FullIndirectModesReadThePointerAtDifferentOffsets) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write32be(Data.data() + 4, Base + 24);
  llvm::support::endian::write32be(Data.data() + 12, Base + 48);
  llvm::support::endian::write32be(Data.data() + 40, 0x12345678);
  CPU.setRegister(A0, Base);
  CPU.setRegister(D1, 2);
  const auto A1 = m68k::address(1);
  // LEA itself reads the 32-bit pointer. The outer displacement is -8.
  ASSERT_TRUE(execute({0x43, 0xf0, 0x1d, 0x22, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(CPU.getRegister(A1), Base + 40);
  ASSERT_TRUE(execute({0x43, 0xf0, 0x1d, 0x26, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(CPU.getRegister(A1), Base + 24);
  ASSERT_TRUE(execute({0x43, 0xf0, 1, 0x62, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(CPU.getRegister(A1), Base + 16);
  ASSERT_TRUE(execute({0x43, 0xfb, 0x1d, 0x26, 0x10, 2, 0xff, 0xf8}));
  EXPECT_EQ(CPU.getRegister(A1), Base + 24);
  ASSERT_TRUE(execute({0x20, 0x30, 0x1d, 0x22, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(CPU.getRegister(D0), 0x12345678u);
}

TEST_F(M68KInstruction, PCRelativeOperandFollowsEveryPrefixWord) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  Data[4] = 0x33;
  llvm::support::endian::write32be(Data.data() + 6, 0x12345678);
  llvm::support::endian::write32be(Data.data() + 12, 0xfeedface);
  ASSERT_TRUE(execute({0x0c, 0x3a, 0, 0x33, 0x10, 0}));
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  ASSERT_TRUE(execute({0x0c, 0xba, 0x12, 0x34, 0x56, 0x78, 0x10, 0}));
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  CPU.setRegister(D1, 2);
  ASSERT_TRUE(execute({0x4c, 0xfb, 0, 1, 0x1d, 0x20, 0x10, 0}));
  EXPECT_EQ(CPU.getRegister(D0), 0xfeedfaceu);
}

TEST_F(M68KInstruction, FullModeSuppressionCanRecoverDirectJumpTargets) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  ASSERT_NO_FATAL_FAILURE(lift({0x4e, 0xfb, 1, 0x60, 0, 32}));
  EXPECT_EQ(Ops.back().Opcode, NdOp::BRANCH);
  EXPECT_EQ(Ops.back().Inputs[0].Offset, PC + 34);
  ASSERT_NO_FATAL_FAILURE(lift({0x4e, 0xf0, 1, 0xf0, 0, 0, 0x20, 0}));
  EXPECT_EQ(Ops.back().Opcode, NdOp::BRANCH);
  EXPECT_EQ(Ops.back().Inputs[0].Offset, Base);
  ASSERT_NO_FATAL_FAILURE(lift({0x4e, 0xf0, 0x1d, 0x26, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(Ops.back().Opcode, NdOp::INDIR_BR);
}

TEST_F(M68KInstruction, PostincrementPrecedesIndirectDestinationEvaluation) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write32be(Data.data(), 0x10203040);
  llvm::support::endian::write32be(Data.data() + 12, Base + 40);
  llvm::support::endian::write32be(Data.data() + 16, Base + 56);
  CPU.setRegister(A0, Base);
  CPU.setRegister(D1, 2);
  ASSERT_TRUE(execute({0x21, 0x98, 0x1d, 0x22, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(CPU.getRegister(A0), Base + 4);
  EXPECT_EQ(read(NdVar::cst(Base + 48, 4), 4), 0x10203040u);
  EXPECT_EQ(read(NdVar::cst(Base + 32, 4), 4), 0u);
}

TEST_F(M68KInstruction, ReadConditionCodesZeroExtendsFiveBitsToAWord) {
  const uint64_t Flags[] = {m68k::C, m68k::V, m68k::Z, m68k::N, m68k::X};
  for (auto Mode : {InstructionMode::M68010, InstructionMode::M68020}) {
    ASSERT_TRUE(Dec.init(Arch::M68K, Mode));
    for (unsigned Bits = 0; Bits < 32; ++Bits) {
      CPU.setRegister(D0, 0x1234ffff);
      CPU.setRegister(m68k::address(1), Base);
      for (unsigned I = 0; I < 5; ++I)
        CPU.setRegister(Flags[I], (Bits >> I) & 1);
      ASSERT_TRUE(execute({0x42, 0xc0})); // MOVE.W CCR,D0
      EXPECT_EQ(CPU.getRegister(D0), 0x12340000u + Bits);
      ASSERT_TRUE(execute({0x42, 0xd9})); // MOVE.W CCR,(A1)+
      EXPECT_EQ(read(NdVar::cst(Base, 4), 2), Bits);
      EXPECT_EQ(CPU.getRegister(m68k::address(1)), Base + 2);
      for (unsigned I = 0; I < 5; ++I)
        EXPECT_EQ(CPU.getRegister(Flags[I]), (Bits >> I) & 1);
    }
  }
}

TEST_F(M68KInstruction, ExtbAndLongTestsUseTheSelectedOperandWidth) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  CPU.setRegister(D0, 0x12340080);
  CPU.setRegister(m68k::X, 1);
  ASSERT_TRUE(execute({0x49, 0xc0})); // EXTB.L D0
  EXPECT_EQ(CPU.getRegister(D0), 0xffffff80u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  CPU.setRegister(A0, 0x7fff8000);
  ASSERT_TRUE(execute({0x4a, 0x88})); // TST.L A0
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
  ASSERT_TRUE(execute({0x4a, 0x48})); // TST.W A0
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  ASSERT_TRUE(execute({0x4a, 0xbc, 0, 0, 0, 0}));
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
}

TEST_F(M68KInstruction, LongLinkAndCheckKeepTheUpperWord) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  CPU.setRegister(A0, 0x81234567);
  CPU.setRegister(m68k::SP, Base + 32);
  ASSERT_TRUE(execute({0x48, 8, 0xff, 0xfe, 0xff, 0xfc}));
  EXPECT_EQ(CPU.getRegister(A0), Base + 28);
  EXPECT_EQ(CPU.getRegister(m68k::SP), uint32_t(Base + 28 - 65540));
  EXPECT_EQ(read(NdVar::cst(Base + 28, 4), 4), 0x81234567u);
  CPU.setRegister(D0, 0x18000);
  CPU.setRegister(D1, 0x18000);
  ASSERT_TRUE(execute({0x41, 1})); // CHK.L D1,D0
  CPU.setRegister(D0, 0x20001);
  EXPECT_FALSE(execute({0x41, 1}));
  CPU.setRegister(D0, 0x80000001);
  EXPECT_FALSE(execute({0x41, 1}));
}

TEST_F(M68KInstruction, LongProductsUseTheReturnedWidthForTheirFlags) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  CPU.setRegister(m68k::X, 1);
  CPU.setRegister(D0, 0x10000);
  CPU.setRegister(D1, 0x10000);
  ASSERT_TRUE(execute({0x4c, 1, 0, 0})); // MULU.L D1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  CPU.setRegister(D0, 0x10000);
  ASSERT_TRUE(execute({0x4c, 1, 4, 2})); // MULU.L D1,D2:D0
  EXPECT_EQ(CPU.getRegister(m68k::data(2)), 1u);
  EXPECT_EQ(CPU.getRegister(D0), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);

  CPU.setRegister(D0, 0xffffffff);
  CPU.setRegister(D1, 3);
  ASSERT_TRUE(execute({0x4c, 1, 8, 0})); // MULS.L D1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0xfffffffdu);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
  CPU.setRegister(D0, 0x80000000);
  CPU.setRegister(D1, 0xffffffff);
  ASSERT_TRUE(execute({0x4c, 1, 8, 0}));
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  ASSERT_TRUE(execute({0x4c, 1, 0x0c, 1})); // MULS.L D1,D1:D0
  EXPECT_EQ(CPU.getRegister(D1), 0u);
  EXPECT_EQ(CPU.getRegister(D0), 0x80000000u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
}

TEST_F(M68KInstruction, AmbiguousProductDestinationLeavesNoPartialEffects) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  // MULU.L (A0)+,D0:D0 has an architecturally undefined result.
  const uint8_t Code[] = {0x4c, 0x18, 4, 0};
  DecodedInsn Insn;
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, Insn), sizeof(Code));
  EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
  EXPECT_TRUE(Ops.empty());
}

TEST_F(M68KInstruction, LongDivideSeparatesTheDividendFromTheRemainder) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const auto D2 = m68k::data(2);
  CPU.setRegister(D0, 19);
  CPU.setRegister(D1, 4);
  CPU.setRegister(D2, 0x12345678);
  CPU.setRegister(m68k::X, 1);
  ASSERT_TRUE(execute({0x4c, 0x41, 0, 2})); // DIVUL.L D1,D2:D0
  EXPECT_EQ(CPU.getRegister(D0), 4u);
  EXPECT_EQ(CPU.getRegister(D2), 3u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  CPU.setRegister(D0, 3);
  CPU.setRegister(D2, 1);
  ASSERT_TRUE(execute({0x4c, 0x41, 4, 2})); // DIVU.L D1,D2:D0
  EXPECT_EQ(CPU.getRegister(D0), 0x40000000u);
  EXPECT_EQ(CPU.getRegister(D2), 3u);
  CPU.setRegister(D0, 0xffffffed);
  ASSERT_TRUE(execute({0x4c, 0x41, 8, 2})); // DIVSL.L D1,D2:D0
  EXPECT_EQ(CPU.getRegister(D0), 0xfffffffcu);
  EXPECT_EQ(CPU.getRegister(D2), 0xfffffffdu);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  CPU.setRegister(D0, 2);
  ASSERT_TRUE(execute({0x4c, 0x41, 4, 0})); // DIVU.L D1,D0:D0
  EXPECT_EQ(CPU.getRegister(D0), 0x80000000u);
  CPU.setRegister(D1, 0);
  EXPECT_FALSE(execute({0x4c, 0x41, 0, 0}));
  EXPECT_EQ(CPU.getRegister(D0), 0x80000000u);
}

TEST_F(M68KInstruction, LongDivisionOverflowPreservesBothDestinationWords) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const auto D2 = m68k::data(2);
  CPU.setRegister(m68k::X, 1);
  CPU.setRegister(m68k::C, 1);
  CPU.setRegister(D0, 0);
  CPU.setRegister(D1, 0xffffffff);
  CPU.setRegister(D2, 0x80000000);
  // The mathematical quotient of INT64_MIN / -1 exceeds even int64_t.
  ASSERT_TRUE(execute({0x4c, 0x41, 0x0c, 2}));
  EXPECT_EQ(CPU.getRegister(D0), 0u);
  EXPECT_EQ(CPU.getRegister(D2), 0x80000000u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  CPU.setRegister(D0, 0x80000000);
  ASSERT_TRUE(execute({0x4c, 0x41, 8, 0}));
  EXPECT_EQ(CPU.getRegister(D0), 0x80000000u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  CPU.setRegister(D1, 3);
  CPU.setRegister(D2, 4);
  ASSERT_TRUE(execute({0x4c, 0x41, 4, 2}));
  EXPECT_EQ(CPU.getRegister(D0), 0x80000000u);
  EXPECT_EQ(CPU.getRegister(D2), 4u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
}

TEST_F(M68KInstruction, WrappedRegisterFieldsStartAtTheMostSignificantBit) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const auto D2 = m68k::data(2);
  CPU.setRegister(D0, 0xa0000005);
  CPU.setRegister(m68k::X, 1);
  // D0{29:8} combines 101 at the low end with 10100 at the high end.
  ASSERT_TRUE(execute({0xe9, 0xc0, 0x27, 0x48}));
  EXPECT_EQ(CPU.getRegister(D2), 0xb4u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  ASSERT_TRUE(execute({0xeb, 0xc0, 0x27, 0x48}));
  EXPECT_EQ(CPU.getRegister(D2), 0xffffffb4u);
  ASSERT_TRUE(execute({0xea, 0xc0, 7, 0x48}));
  EXPECT_EQ(CPU.getRegister(D0), 0x58000002u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  ASSERT_TRUE(execute({0xec, 0xc0, 7, 0x48}));
  EXPECT_EQ(CPU.getRegister(D0), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  ASSERT_TRUE(execute({0xe8, 0xc0, 7, 0x48}));
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  ASSERT_TRUE(execute({0xee, 0xc0, 7, 0x48}));
  EXPECT_EQ(CPU.getRegister(D0), 0xf8000007u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
}

TEST_F(M68KInstruction, BitSelectorsAreReadBeforeAliasedDestinations) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const auto D2 = m68k::data(2);
  CPU.setRegister(D0, 0x00fffff8);
  CPU.setRegister(D1, 0xfffffffd);
  CPU.setRegister(D2, 0xc8);
  ASSERT_TRUE(execute({0xef, 0xc0, 0x28, 0x62})); // BFINS D2,D0{D1:D2}
  EXPECT_EQ(CPU.getRegister(D0), 0x40fffffeu);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  CPU.setRegister(D0, 0x40000000);
  ASSERT_TRUE(execute({0xed, 0xc0, 0x28, 0x62})); // BFFFO D0{D1:D2},D2
  EXPECT_EQ(CPU.getRegister(D2), 33u);
  CPU.setRegister(D0, 0);
  CPU.setRegister(D2, 32);
  ASSERT_TRUE(execute({0xed, 0xc0, 0x28, 0x62}));
  EXPECT_EQ(CPU.getRegister(D2), 61u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  CPU.setRegister(D0, 0x12345678);
  CPU.setRegister(D1, 4);
  CPU.setRegister(D2, 0);
  ASSERT_TRUE(execute({0xe9, 0xc0, 8, 0x62}));
  EXPECT_EQ(CPU.getRegister(D0), 0x23456781u);
}

TEST_F(M68KInstruction, MemoryFieldsTouchOnlyCoveredBytesInBigEndianOrder) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const auto D2 = m68k::data(2);
  auto &Data = Image.Segments.front().Data;
  // Start at the low bit of the first byte. A 32-bit field spans exactly
  // five bytes, ending one bit before the mapped data ends.
  Data[59] = 0xab;
  llvm::support::endian::write32be(Data.data() + 60, 0x2468acf1);
  CPU.setRegister(A0, Base + 59);
  ASSERT_TRUE(execute({0xe9, 0xd0, 0x21, 0xc0}));
  EXPECT_EQ(CPU.getRegister(D2), 0x92345678u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  CPU.setRegister(D2, 0x01234567u);
  ASSERT_TRUE(execute({0xef, 0xd0, 0x21, 0xc0}));
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
  EXPECT_EQ(read(NdVar::cst(Base + 59, 4), 1), 0xaau);
  EXPECT_EQ(read(NdVar::cst(Base + 60, 4), 4), 0x02468acfu);
  CPU.setRegister(A0, Base + 63);
  ASSERT_TRUE(execute({0xec, 0xd0, 1, 0xc1}));
  EXPECT_EQ(read(NdVar::cst(Base + 63, 4), 1), 0xceu);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
}

TEST_F(M68KInstruction, MemoryFieldsCountFromTheOriginalOperand) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  Data[6] = 0x40;
  // BFFFO 4096(PC){10:21},D2. The displacement follows its field word.
  ASSERT_TRUE(execute({0xed, 0xfa, 0x22, 0x95, 0x10, 0}));
  EXPECT_EQ(CPU.getRegister(m68k::data(2)), 17u);
  CPU.setRegister(A0, Base + 4);
  ASSERT_TRUE(execute({0xee, 0xd0, 2, 0x95}));
  EXPECT_EQ(read(NdVar::cst(Base + 4, 4), 4), 0x003ffffeu);
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
}

TEST_F(M68KInstruction, NegativeFieldOffsetUsesThePreviousByte) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const auto D2 = m68k::data(2);
  auto &Data = Image.Segments.front().Data;
  Data[62] = 1;
  Data[63] = 0x5a;
  CPU.setRegister(A0, Base + 63);
  CPU.setRegister(D1, 0xffffffff);
  // (A0){D1:9} starts at the low bit of byte 62, then covers byte 63.
  ASSERT_TRUE(execute({0xe9, 0xd0, 0x28, 0x49}));
  EXPECT_EQ(CPU.getRegister(D2), 0x15au);
  ASSERT_TRUE(execute({0xed, 0xd0, 0x28, 0x49}));
  EXPECT_EQ(CPU.getRegister(D2), 0xffffffffu);
  ASSERT_TRUE(execute({0xec, 0xd0, 8, 0x41}));
  EXPECT_EQ(read(NdVar::cst(Base + 62, 4), 2), 0x005au);
  ASSERT_TRUE(execute({0xed, 0xd0, 0x28, 0x49}));
  EXPECT_EQ(CPU.getRegister(D2), 1u);
  CPU.setRegister(D1, 7);
  ASSERT_TRUE(execute({0xee, 0xd0, 8, 0x41}));
  EXPECT_EQ(read(NdVar::cst(Base + 63, 4), 1), 0x5bu);
}

TEST_F(M68KInstruction, VariableMemoryExtentCannotSpeculateAnExtraRead) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  Data.back() = 0x81;
  CPU.setRegister(A0, Base + 63);
  CPU.setRegister(D1, 0);
  ASSERT_TRUE(execute({0xe8, 0xd0, 8, 0x48})); // BFTST (A0){D1:8}
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  CPU.setRegister(D1, 1);
  EXPECT_FALSE(execute({0xe8, 0xd0, 8, 0x48}));
  ASSERT_TRUE(execute({0xe8, 0xd0, 0, 0x21})); // BFTST (A0){0:D1}
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  CPU.setRegister(D1, 0);
  EXPECT_FALSE(execute({0xe8, 0xd0, 0, 0x21}));
  CPU.setRegister(D1, 8);
  ASSERT_TRUE(execute({0xec, 0xd0, 0, 0x21})); // BFCLR (A0){0:D1}
  EXPECT_EQ(read(NdVar::dataAddress(Base + 63, 4), 1), 0u);
  CPU.setRegister(D1, 9);
  EXPECT_FALSE(execute({0xee, 0xd0, 0, 0x21}));
  EXPECT_EQ(read(NdVar::dataAddress(Base + 63, 4), 1), 0u);
}

TEST_F(M68KInstruction, DisabledFieldBytesSkipAccessButStillValidateOperands) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  ASSERT_NO_FATAL_FAILURE(lift({0xec, 0xd0, 0, 0x21}));
  unsigned Loads = 0, Stores = 0;
  for (auto Op : Ops) {
    if (Op.Opcode != NdOp::INTRINSIC)
      continue;
    const bool Load =
        Op.Inputs[0].Offset == uint64_t(Intrinsic::M68KLoadFieldByte);
    if (Load)
      ++Loads;
    else
      ++Stores;
    Op.Inputs[1] = NdVar::dataAddress(Base + 64, 4);
    Op.Inputs[2] = NdVar::scalar(0, 1);
    if (!Load)
      Op.Inputs[3] = NdVar::scalar(0x55, 1);
    ASSERT_TRUE(CPU.step(Op));
    Op.Inputs[2] = NdVar::scalar(1, 1);
    EXPECT_FALSE(CPU.step(Op));
    Op.Inputs[2] = NdVar::scalar(2, 1);
    EXPECT_FALSE(CPU.step(Op));
    Op.Inputs[2] = NdVar::scalar(0, 1);
    Op.Inputs[1] = NdVar::addressFragment(Base, 4);
    EXPECT_FALSE(CPU.step(Op));
    Op.Inputs[1] = NdVar::dataAddress(Base, 8);
    EXPECT_FALSE(CPU.step(Op));
    EXPECT_EQ(read(NdVar::dataAddress(Base, 4), 1), 0u);
  }
  EXPECT_EQ(Loads, 3u);
  EXPECT_EQ(Stores, 3u);
}

TEST_F(M68KInstruction, VariableFieldsPreserveEveryBitOutsideTheSelectedRange) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  const auto D2 = m68k::data(2);
  CPU.setRegister(A0, Base + 1);
  for (unsigned Bit = 0; Bit < 8; ++Bit) {
    for (unsigned Width = 1; Width <= 32; ++Width) {
      const unsigned Shift = 64 - Bit - Width;
      const uint64_t Mask = (UINT64_C(1) << Width) - 1;
      const uint64_t Original = UINT64_C(0xF10121416181A1C1);
      llvm::support::endian::write64be(Data.data(), Original);
      CPU.setRegister(D1, uint32_t(Bit - 8));
      CPU.setRegister(D2, 32 + Width);
      ASSERT_TRUE(execute({0xe9, 0xd0, 8, 0x62})); // BFEXTU (A0){D1:D2},D0
      EXPECT_EQ(CPU.getRegister(D0), (Original >> Shift) & Mask);
      CPU.setRegister(m68k::X, 1);
      ASSERT_TRUE(execute({0xea, 0xd0, 8, 0x62})); // BFCHG (A0){D1:D2}
      EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
      EXPECT_EQ(read(NdVar::dataAddress(Base, 4), 8),
                Original ^ (Mask << Shift));
      ASSERT_TRUE(execute({0xea, 0xd0, 8, 0x62}));
      EXPECT_EQ(read(NdVar::dataAddress(Base, 4), 8), Original);
    }
  }
}

TEST_F(M68KInstruction, PackingAddsBeforeSelectingDigitsAndPreservesFlags) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  CPU.setRegister(D0, 0x123401ff);
  CPU.setRegister(D1, 0xfeedbeef);
  CPU.setRegister(m68k::C, 1);
  CPU.setRegister(m68k::Z, 1);
  CPU.setRegister(m68k::X, 1);
  ASSERT_TRUE(execute({0x83, 0x40, 0, 1})); // PACK D0,D1,#1
  EXPECT_EQ(CPU.getRegister(D1), 0xfeedbe20u);
  EXPECT_EQ(CPU.getRegister(D0), 0x123401ffu);
  ASSERT_TRUE(execute({0x83, 0x81, 0x30, 0x30})); // UNPK D1,D1,#$3030
  EXPECT_EQ(CPU.getRegister(D1), 0xfeed3230u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
}

TEST_F(M68KInstruction, PackedMemoryOperandsDecrementInSourceOrder) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  Data[19] = 0x39;
  Data[20] = 0x35;
  CPU.setRegister(A0, Base + 21);
  ASSERT_TRUE(execute({0x81, 0x48, 0xcf, 0xd0})); // PACK -(A0),-(A0),#-$3030
  EXPECT_EQ(CPU.getRegister(A0), Base + 18);
  EXPECT_EQ(read(NdVar::cst(Base + 18, 4), 1), 0x95u);
  CPU.setRegister(A0, Base + 19);
  ASSERT_TRUE(execute({0x81, 0x88, 0x30, 0x30})); // UNPK -(A0),-(A0),#$3030
  EXPECT_EQ(CPU.getRegister(A0), Base + 16);
  EXPECT_EQ(read(NdVar::cst(Base + 16, 4), 2), 0x3935u);
}

TEST_F(M68KInstruction, ConditionalTrapsUseOnlyTheConditionAndPreserveCCR) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const uint64_t Flags[] = {m68k::C, m68k::V, m68k::Z, m68k::N, m68k::X};
  for (unsigned Bits = 0; Bits < 32; ++Bits) {
    const bool C = Bits & 1, V = Bits & 2, Z = Bits & 4, N = Bits & 8;
    const bool Traps[] = {true,   false,  !C && !Z,     C || Z,     !C, C,
                          !Z,     Z,      !V,           V,          !N, N,
                          N == V, N != V, !Z && N == V, Z || N != V};
    for (unsigned CC = 0; CC < 16; ++CC) {
      for (unsigned L : {2u, 4u, 6u}) {
        SCOPED_TRACE(Bits * 256 + CC * 8 + L);
        uint8_t Code[] = {uint8_t(0x50 | CC),
                          uint8_t(L == 2   ? 0xfc
                                  : L == 4 ? 0xfa
                                           : 0xfb),
                          0x80,
                          0x01,
                          0xff,
                          0x00};
        for (unsigned I = 0; I < 5; ++I)
          CPU.setRegister(Flags[I], (Bits >> I) & 1);
        const auto Body = llvm::ArrayRef<uint8_t>(Code).take_front(L);
        DecodedInsn Insn;
        ASSERT_EQ(Dec.decodeOneForLift(Code, L, PC, Insn), L);
        EXPECT_EQ(Dec.isFunctionTerminator(Insn), CC == 0);
        ASSERT_EQ(execute(Body), !Traps[CC]);
        ASSERT_FALSE(Ops.empty());
        ASSERT_TRUE(m68k::validTrap(Ops.back(), Arch::M68K));
        EXPECT_EQ(m68k::exceptionVector(
                      static_cast<Intrinsic>(Ops.back().Inputs[0].Offset)),
                  7u);
        for (unsigned I = 0; I < 5; ++I)
          EXPECT_EQ(CPU.getRegister(Flags[I]), (Bits >> I) & 1);
      }
    }
  }
}

TEST_F(M68KInstruction, ConditionalTrapsRejectMismatchedPhysicalDetails) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  const uint8_t Code[] = {0x57, 0xfa, 0x12, 0x34};
  DecodedInsn Insn;
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, Insn), sizeof(Code));
  auto &A = Insn.Raw->detail->m68k.operands[0];
  ++A.imm;
  EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
  EXPECT_TRUE(Ops.empty());
  --A.imm;
  Insn.Raw->id = M68K_INS_TRAPT;
  EXPECT_FALSE(Dec.isFunctionTerminator(Insn));
  EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
  EXPECT_TRUE(Ops.empty());
}

TEST_F(M68KInstruction, ComparePairsAcceptBothBoundsAndWrappedIntervals) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  CPU.setRegister(A0, Base + 1);
  CPU.setRegister(m68k::X, 1);
  for (const auto &Pair :
       {std::pair{0xfe, 2}, std::pair{2, 0xfe}, std::pair{0x80, 0x80}}) {
    const auto [Lower, Upper] = Pair;
    Data[1] = Lower;
    Data[2] = Upper;
    for (int I = 0; I < 256; ++I) {
      SCOPED_TRACE(I);
      const bool Inside =
          Lower <= Upper ? I >= Lower && I <= Upper : I >= Lower || I <= Upper;
      const auto Value = 0x12340000u + I;
      CPU.setRegister(D0, Value);
      ASSERT_TRUE(execute({0, 0xd0, 0, 0})); // CMP2.B (A0),D0
      ASSERT_EQ(CPU.getRegister(m68k::Z), I == Lower || I == Upper);
      ASSERT_EQ(CPU.getRegister(m68k::C), !Inside);
      ASSERT_EQ(CPU.getRegister(m68k::X), 1u);
      ASSERT_EQ(execute({0, 0xd0, 8, 0}), Inside); // CHK2.B (A0),D0
      EXPECT_EQ(CPU.getRegister(m68k::C), !Inside);
      EXPECT_EQ(CPU.getRegister(D0), Value);
      EXPECT_EQ(CPU.getRegister(A0), Base + 1);
    }
  }
}

TEST_F(M68KInstruction, AddressBoundsSignExtendAndReadTheUpperBoundOnce) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write16be(Data.data() + 60, 0xfffe);
  llvm::support::endian::write16be(Data.data() + 62, 2);
  CPU.setRegister(A0, Base + 60);
  const auto A1 = m68k::address(1);
  for (uint32_t Value : {0xfffffffeu, 0xffffffffu, 0u, 2u, 0xfffeu, 0x10001u}) {
    CPU.setRegister(A1, Value);
    ASSERT_TRUE(execute({2, 0xd0, 0x90, 0})); // CMP2.W (A0),A1
    EXPECT_EQ(CPU.getRegister(m68k::C), Value > 2 && Value < 0xfffffffeu);
    EXPECT_EQ(CPU.getRegister(m68k::Z), Value == 2 || Value == 0xfffffffeu);
    unsigned Loads = 0;
    for (const auto &Op : Ops)
      if (Op.Opcode == NdOp::LOAD) {
        ++Loads;
        EXPECT_EQ(Op.Output.Size, 2u);
      }
    EXPECT_EQ(Loads, 2u);
  }
  CPU.setRegister(A0, Base + 62);
  EXPECT_FALSE(execute({2, 0xd0, 0x90, 0}));
}

TEST_F(M68KInstruction, BoundsExposeOnlyNVAsUndefinedAndUseExtensionPC) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write32be(Data.data(), 0x7fffffff);
  llvm::support::endian::write32be(Data.data() + 4, 0x80000000);
  CPU.setRegister(D1, 0x80000000);
  for (uint8_t Form : {0x10, 0x18}) {
    const uint8_t Code[] = {4, 0xfa, Form, 0, 0x0f, 0xfc};
    ASSERT_TRUE(execute(Code));
    EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
    EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
    DecodedInsn Insn;
    ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, Insn), sizeof(Code));
    Ops.clear();
    LowUndefinedTransfer Transfer;
    Dec.liftWithUndefinedTransfer(Insn, Ops, {}, {}, Transfer);
    ASSERT_TRUE(Transfer.Complete);
    ASSERT_EQ(Transfer.Effects.size(), 2u);
    for (unsigned K = 0; K < 2; ++K) {
      const auto &E = Transfer.Effects[K];
      EXPECT_EQ(E.Output, NdVar::reg(K ? m68k::V : m68k::N, 1));
      EXPECT_EQ(E.AfterOp, Ops.size());
      EXPECT_FALSE(E.When);
    }
  }
}

TEST_F(M68KInstruction, RegisterTestAndSetObservesTheOriginalByte) {
  for (auto Mode : {InstructionMode::Default, InstructionMode::M68010,
                    InstructionMode::M68020}) {
    ASSERT_TRUE(Dec.init(Arch::M68K, Mode));
    for (unsigned Byte = 0; Byte < 256; ++Byte) {
      CPU.setRegister(D1, 0x12340000 | Byte);
      CPU.setRegister(m68k::C, 1);
      CPU.setRegister(m68k::V, 1);
      CPU.setRegister(m68k::X, Byte & 1);
      ASSERT_TRUE(execute({0x4a, 0xc1})); // TAS D1
      EXPECT_EQ(CPU.getRegister(D1), 0x12340080u | Byte);
      EXPECT_EQ(CPU.getRegister(m68k::N), Byte >> 7);
      EXPECT_EQ(CPU.getRegister(m68k::Z), Byte == 0);
      EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
      EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
      EXPECT_EQ(CPU.getRegister(m68k::X), Byte & 1);
    }
  }
}

TEST_F(M68KInstruction, MemoryTestAndSetIsOneAtomicByteAndUsesTheOldValue) {
  auto &Data = Image.Segments.front().Data;
  for (auto Mode : {InstructionMode::Default, InstructionMode::M68010,
                    InstructionMode::M68020}) {
    ASSERT_TRUE(Dec.init(Arch::M68K, Mode));
    for (unsigned Byte : {0u, 1u, 0x7fu, 0x80u, 0xffu}) {
      CPU.reset();
      CPU.setStrictMode(true);
      Data[2] = Data[4] = 0x5a;
      Data[3] = Byte;
      CPU.setRegister(A0, Base + 3);
      CPU.setRegister(m68k::X, 1);
      ASSERT_TRUE(execute({0x4a, 0xd8})); // TAS (A0)+
      EXPECT_EQ(CPU.getRegister(A0), Base + 4);
      EXPECT_EQ(CPU.getRegister(m68k::N), Byte >> 7);
      EXPECT_EQ(CPU.getRegister(m68k::Z), Byte == 0);
      EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
      EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
      EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
      unsigned RMWs = 0;
      for (const auto &Op : Ops) {
        ASSERT_NE(Op.Opcode, NdOp::LOAD);
        ASSERT_NE(Op.Opcode, NdOp::STORE);
        if (Op.Opcode == NdOp::INTRINSIC) {
          ++RMWs;
          EXPECT_EQ(Op.MemoryOrdering,
                    NdMemoryOrdering::SequentiallyConsistent);
          EXPECT_EQ(Op.Output.Size, 1u);
        }
      }
      EXPECT_EQ(RMWs, 1u);
      EXPECT_EQ(read(NdVar::dataAddress(Base + 2, 4), 1), 0x5au);
      EXPECT_EQ(read(NdVar::dataAddress(Base + 3, 4), 1), Byte | 0x80u);
      EXPECT_EQ(read(NdVar::dataAddress(Base + 4, 4), 1), 0x5au);
      CPU.setRegister(m68k::SP, Base + 5);
      ASSERT_TRUE(execute({0x4a, 0xe7})); // TAS -(SP)
      EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 3);
      EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
      EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
    }
  }
}

TEST(M68KInstructionShape, TestAndSetUsesNativeAddressAndResultValues) {
  MedOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.NumInputs = 4;
  Op.Inputs = {
      MedVar::makeConst(uint64_t(Intrinsic::M68KTestAndSet), sizeof(Intrinsic)),
      MedVar::makeConst(0x80, 1), MedVar::makeConst(Base, 4),
      MedVar::makeConst(1, 2)};
  Op.Output.Size = 1;
  Op.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  const auto Valid = [&] { return m68k::validTestAndSet(Op, Arch::M68K); };
  ASSERT_TRUE(Valid());
  EXPECT_FALSE(m68k::validTestAndSet(Op, Arch::X64));
  Op.Output.TheArch = Arch::ARM;
  EXPECT_FALSE(Valid());
  Op.Output.TheArch = Arch::M68K;
  for (auto Kind : {MedVar::Temp, MedVar::Reg, MedVar::Param, MedVar::Stack}) {
    Op.Inputs[2].Kind = Kind;
    Op.Inputs[2].TheArch = Arch::M68K;
    EXPECT_TRUE(Valid());
    Op.Inputs[2].TheArch = Arch::ARM;
    EXPECT_FALSE(Valid());
  }
  Op.Inputs[2].TheArch = Arch::Unknown;
  for (auto Kind : {MedVar::Flag, MedVar::Unspecified, MedVar::EHSelector,
                    MedVar::SEHExceptionCode}) {
    Op.Inputs[2].Kind = Kind;
    EXPECT_FALSE(Valid());
  }
  Op.Inputs[2] =
      MedVar::makeConst(Base, 4, ConstantAddressProvenance::AddressFragment);
  EXPECT_FALSE(Valid());
  Op.Inputs[2] = MedVar::makeConst(UINT64_C(0x100002000), 4);
  EXPECT_FALSE(Valid());
}

TEST_F(M68KInstruction, MalformedTestAndSetCannotCommitAWrite) {
  CPU.setRegister(A0, Base);
  ASSERT_NO_FATAL_FAILURE(lift({0x4a, 0xd0})); // TAS (A0)
  ASSERT_EQ(Ops.front().Opcode, NdOp::INTRINSIC);
  const auto Valid = Ops.front();
  ASSERT_EQ(Valid.NumInputs, 4u);
  auto Changed = Valid;
  Changed.MemoryOrdering = NdMemoryOrdering::None;
  EXPECT_FALSE(CPU.step(Changed));
  Changed = Valid;
  Changed.Inputs[1] = NdVar::scalar(1, 1);
  EXPECT_FALSE(CPU.step(Changed));
  Changed = Valid;
  Changed.Inputs[3] = NdVar::scalar(2, 2);
  EXPECT_FALSE(CPU.step(Changed));
  Changed = Valid;
  Changed.Inputs[2] = NdVar::addressFragment(Base, 4);
  EXPECT_FALSE(CPU.step(Changed));
  Changed = Valid;
  Changed.Inputs[2] = NdVar::dataAddress(UINT64_C(0x100002000), 4);
  EXPECT_FALSE(CPU.step(Changed));
  Changed = Valid;
  Changed.Inputs[2] = NdVar::reg(m68k::address(1), 4);
  EXPECT_FALSE(CPU.step(Changed));
  CPU.setStrictMode(false);
  EXPECT_FALSE(CPU.step(Changed));
  EXPECT_EQ(read(NdVar::dataAddress(Base, 4), 1), 0u);
  CPU.setRegister(A0, Base + Image.Segments.front().Size);
  EXPECT_FALSE(execute({0x4a, 0xd8}));
  EXPECT_EQ(CPU.getRegister(A0), Base + Image.Segments.front().Size);
}

TEST_F(M68KInstruction, CompareSwapSetsFlagsFromMemoryMinusTheCompareRegister) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  auto &Data = Image.Segments.front().Data;
  for (const auto Size : {1u, 2u, 4u}) {
    const auto Sign = uint32_t{1} << (8 * Size - 1);
    const auto Mask = Sign | (Sign - 1);
    for (uint32_t Original : {0u, 1u, Sign - 1, Sign, Mask}) {
      for (uint32_t Expected : {0u, 1u, Sign - 1, Sign, Mask}) {
        CPU.reset();
        CPU.setStrictMode(true);
        const auto Compare = (0xabba1234u & ~Mask) | Expected;
        CPU.setRegister(D0, Compare);
        CPU.setRegister(D1, 0x3456789a);
        CPU.setRegister(A0, Base + 1);
        CPU.setRegister(m68k::X, 1);
        for (unsigned J = 0; J < Size; ++J)
          Data[J + 1] = Original >> ((Size - J - 1) * 8);
        // CAS.B/W/L D0,D1,(A0)+. Unaligned operands are valid on a 68020.
        ASSERT_TRUE(execute({uint8_t(Size == 1   ? 10
                                     : Size == 2 ? 12
                                                 : 14),
                             0xd8, 0, 0x40}));
        const bool Equal = Original == Expected;
        const auto Difference = (Original - Expected) & Mask;
        EXPECT_EQ(CPU.getRegister(D0), (Compare & ~Mask) | Original);
        EXPECT_EQ(CPU.getRegister(D1), 0x3456789au);
        EXPECT_EQ(CPU.getRegister(A0), Base + 1 + Size);
        EXPECT_EQ(CPU.getRegister(m68k::C), Original < Expected);
        EXPECT_EQ(CPU.getRegister(m68k::N), bool(Difference & Sign));
        EXPECT_EQ(CPU.getRegister(m68k::Z), Equal);
        EXPECT_EQ(CPU.getRegister(m68k::V),
                  bool((Original ^ Expected) & (Original ^ Difference) & Sign));
        EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
        EXPECT_EQ(read(NdVar::dataAddress(Base + 1, 4), Size),
                  Equal ? 0x3456789au & Mask : Original);
        unsigned Atomic = 0;
        for (const auto &Op : Ops) {
          ASSERT_NE(Op.Opcode, NdOp::LOAD);
          ASSERT_NE(Op.Opcode, NdOp::STORE);
          if (Op.Opcode == NdOp::ATOMIC_CMPXCHG) {
            ++Atomic;
            EXPECT_EQ(Op.MemoryOrdering,
                      NdMemoryOrdering::SequentiallyConsistent);
            EXPECT_EQ(Op.Output.Size, Size);
          }
        }
        EXPECT_EQ(Atomic, 1u);
      }
    }
  }
}

TEST_F(M68KInstruction,
       CompareSwapRetainsAliasesAndRefusesTwoAddressTransfers) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  Image.Segments.front().Data[4] = 0x80;
  CPU.setRegister(D0, 0x11223300);
  CPU.setRegister(m68k::SP, Base + 4);
  ASSERT_TRUE(execute({0x0a, 0xdf, 0, 0})); // CAS.B D0,D0,(SP)+
  EXPECT_EQ(CPU.getRegister(D0), 0x11223380u);
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 6);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  EXPECT_EQ(read(NdVar::dataAddress(Base + 4, 4), 1), 0x80u);
  // The two addresses of CAS2 cannot be two independent atomic operations.
  const uint8_t Pair[] = {0x0c, 0xfc, 0x80, 0x40, 0x90, 0xc2};
  DecodedInsn Insn;
  ASSERT_EQ(Dec.decodeOne(Pair, sizeof(Pair), PC, Insn), sizeof(Pair));
  const auto Before = Ops;
  EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
  EXPECT_EQ(Ops, Before);
}

TEST_F(M68KInstruction, ReturnRecordsStopDiscoveryBeforeTheFollowingWord) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68020));
  for (const auto &Bytes :
       std::vector<std::vector<uint8_t>>{{0x4e, 0x75},
                                         {0x4e, 0x77},
                                         {0x4e, 0x74, 0, 0},
                                         {0x4e, 0x74, 0xff, 0xfc},
                                         {0x4e, 0x73},
                                         {6, 0xc0},
                                         {6, 0xcf}}) {
    auto ImageBytes = Bytes;
    ImageBytes.insert(ImageBytes.end(), {0x70, 1});
    DecodedInsn Insn;
    ASSERT_EQ(
        Dec.decodeOneForLift(ImageBytes.data(), ImageBytes.size(), PC, Insn),
        Bytes.size());
    const bool Special = Bytes[0] == 6 || Bytes[1] == 0x73;
    EXPECT_TRUE(Dec.isFunctionTerminator(Insn)) << Insn.Raw->mnemonic;
    EXPECT_EQ(Dec.returnsToCaller(Insn), Bytes[1] != 0x73);
    EXPECT_EQ(Dec.isTerminalStateTransfer(Insn), Bytes[1] == 0x73);
    const auto Before = Ops;
    if (Special || (Bytes.size() == 4 && Bytes[3])) {
      EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
      EXPECT_EQ(Ops, Before);
    } else {
      ASSERT_NO_THROW(Dec.liftToLow(Insn, Ops));
      ASSERT_GT(Ops.size(), Before.size());
      EXPECT_EQ(Ops.back().Opcode, NdOp::RETURN);
    }
  }
}

TEST_F(M68KInstruction, RestoreReturnReadsOneWordBeforeTheReturnAddress) {
  auto &Data = Image.Segments.front().Data;
  const uint64_t Flags[] = {m68k::C, m68k::V, m68k::Z, m68k::N, m68k::X};
  for (unsigned CCR = 0; CCR < 32; ++CCR) {
    llvm::support::endian::write16be(Data.data(), 0xffe0 | CCR);
    CPU.setRegister(m68k::SP, Base);
    CPU.setRegister(D0, 0xfedcba98);
    ASSERT_NO_FATAL_FAILURE(lift({0x4e, 0x77}));
    ASSERT_EQ(Ops.back().Opcode, NdOp::RETURN);
    ASSERT_EQ(Ops.back().Inputs[0], NdVar::reg(D0, 4));
    unsigned Loads = 0;
    for (const auto &Op : llvm::ArrayRef<LowOp>(Ops).drop_back()) {
      if (Op.Opcode == NdOp::LOAD) {
        ++Loads;
        EXPECT_EQ(Op.Output.Size, 2u);
      }
      ASSERT_TRUE(CPU.step(Op));
    }
    EXPECT_EQ(Loads, 1u);
    EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 2);
    EXPECT_EQ(CPU.getRegister(D0), 0xfedcba98u);
    for (unsigned I = 0; I < 5; ++I)
      EXPECT_EQ(CPU.getRegister(Flags[I]), (CCR >> I) & 1);
  }
}

TEST_F(M68KInstruction, AlteredReturnDetailCannotCloseAFunction) {
  ASSERT_TRUE(Dec.init(Arch::M68K, InstructionMode::M68010));
  const uint8_t Code[] = {0x4e, 0x74, 0, 4};
  DecodedInsn Insn;
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, Insn), sizeof(Code));
  Insn.Raw->detail->m68k.operands[0].imm = 0;
  EXPECT_FALSE(Dec.isFunctionTerminator(Insn));
  EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
  Insn.Raw->id = M68K_INS_RTS;
  EXPECT_FALSE(Dec.isFunctionTerminator(Insn));
  EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
  EXPECT_TRUE(Ops.empty());
}

TEST_F(M68KInstruction, DecimalArithmeticChainsCarryAndStickyZero) {
  const auto Packed = [](unsigned V) { return (V / 10) * 16 + V % 10; };
  for (uint8_t Opcode : {0xc3, 0x83, 0x48}) {
    const bool Negate = Opcode == 0x48;
    const uint8_t Code[] = {Opcode, uint8_t(Negate ? 1 : 0)};
    DecodedInsn Insn;
    ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, Insn), sizeof(Code));
    Ops.clear();
    LowUndefinedTransfer Transfer;
    ASSERT_NO_THROW(Dec.liftWithUndefinedTransfer(Insn, Ops, {}, {}, Transfer));
    ASSERT_TRUE(Transfer.Complete);
    ASSERT_EQ(Transfer.Effects.size(), 2u);
    for (unsigned K = 0; K < 2; ++K) {
      const auto &E = Transfer.Effects[K];
      EXPECT_EQ(E.Output, NdVar::reg(K ? m68k::V : m68k::N, 1));
      EXPECT_EQ(E.AfterOp, Ops.size());
      EXPECT_FALSE(E.When);
    }
    for (int L = 0; L < 100; ++L)
      for (int R = 0; R < (Negate ? 1 : 100); ++R)
        for (int X : {0, 1})
          for (int Z : {0, 1}) {
            CPU.setRegister(D0, Packed(R));
            CPU.setRegister(D1, 0x12345600 | Packed(L));
            CPU.setRegister(m68k::X, X);
            CPU.setRegister(m68k::Z, Z);
            for (const auto &Op : Ops)
              ASSERT_TRUE(CPU.step(Op));
            const int Total = Negate           ? -L - X
                              : Opcode == 0xc3 ? L + R + X
                                               : L - R - X;
            const bool Carry = Total < 0 || Total >= 100;
            const auto Value = Packed((Total + 100) % 100);
            ASSERT_EQ(CPU.getRegister(D1), 0x12345600 | Value)
                << L << ' ' << R << ' ' << X;
            ASSERT_EQ(CPU.getRegister(m68k::X), Carry);
            ASSERT_EQ(CPU.getRegister(m68k::C), Carry);
            ASSERT_EQ(CPU.getRegister(m68k::Z), Z && Value == 0);
          }
  }
}

TEST_F(M68KInstruction, DecimalPredecrementsAreOrderedEvenOnTheSameStack) {
  auto &Data = Image.Segments.front().Data;
  Data[0] = 0x55;
  Data[2] = 0x45;
  CPU.setRegister(m68k::SP, Base + 4);
  CPU.setRegister(m68k::X, 0);
  CPU.setRegister(m68k::Z, 1);
  ASSERT_TRUE(execute({0xcf, 0x0f})); // ABCD -(SP),-(SP)
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base);
  EXPECT_EQ(read(NdVar::dataAddress(Base, 4), 1), 0u);
  EXPECT_EQ(read(NdVar::dataAddress(Base + 2, 4), 1), 0x45u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  ASSERT_TRUE(execute({0x48, 0x1f})); // NBCD (SP)+
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 2);
  EXPECT_EQ(read(NdVar::dataAddress(Base, 4), 1), 0x99u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
}

TEST_F(M68KInstruction, NonDecimalDigitsStopWithoutInventingAProcessorVector) {
  for (unsigned Value = 0; Value < 256; ++Value) {
    if ((Value >> 4) < 10 && (Value & 15) < 10)
      continue;
    CPU.setRegister(D0, Value);
    CPU.setRegister(D1, 0x23);
    CPU.setRegister(m68k::X, 1);
    CPU.setRegister(m68k::Z, 1);
    EXPECT_FALSE(execute({0x83, 0x00})); // SBCD D0,D1
    EXPECT_EQ(CPU.getRegister(D1), 0x23u);
    EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
    EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
    EXPECT_FALSE(execute({0x48, 0x00})); // NBCD D0
    EXPECT_EQ(CPU.getRegister(D0), Value);
  }
  unsigned Checks = 0;
  for (const auto &Op : Ops)
    if (Op.Opcode == NdOp::INTRINSIC) {
      ++Checks;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
      EXPECT_FALSE(m68k::exceptionVector(Id));
      EXPECT_TRUE(m68k::validTrap(Op, Arch::M68K));
      EXPECT_FALSE(m68k::validTrap(Op, Arch::X86));
      EXPECT_TRUE(intrinsicNeverReturns(Id, 1));
      EXPECT_FALSE(intrinsicNeverReturns(Id, 0));
    }
  EXPECT_EQ(Checks, 1u);
}

TEST_F(M68KInstruction, BothDecodersRequireEveryExtensionWord) {
  DecodedInsn Insn;
  // MOVE.L #$12345678,$123456.l has two long extension fields.
  const uint8_t Code[] = {0x23, 0xfc, 0x12, 0x34, 0x56,
                          0x78, 0,    0x12, 0x34, 0x56};
  for (bool Light : {false, true}) {
    const auto Decode = [&](unsigned Length, va_t At) {
      return Light ? Dec.decodeOneLight(Code, Length, At, Insn)
                   : Dec.decodeOne(Code, Length, At, Insn);
    };
    for (unsigned I = 0; I < sizeof(Code); ++I)
      EXPECT_EQ(Decode(I, PC), 0) << I;
    EXPECT_EQ(Decode(sizeof(Code), PC + 1), 0);
    EXPECT_EQ(Decode(sizeof(Code), UINT32_MAX - 1), 0);
    EXPECT_EQ(Decode(sizeof(Code), uint64_t{1} << 32), 0);
    EXPECT_EQ(Decode(sizeof(Code), PC), sizeof(Code));
  }
}

TEST_F(M68KInstruction, EffectiveAddressPCNamesItsOwnExtensionWord) {
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write32be(Data.data() + 4, 0x81020304);

  // MOVEM.L 4096(PC),D0 and BTST #0,4096(PC) have a mask or a bit
  // number before the displacement. The displacement is relative to PC+4.
  ASSERT_TRUE(execute({0x4c, 0xfa, 0x00, 0x01, 0x10, 0x00}));
  EXPECT_EQ(CPU.getRegister(D0), 0x81020304u);
  ASSERT_TRUE(execute({0x08, 0x3a, 0x00, 0x00, 0x10, 0x00}));
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);

  // MOVEM.W 0(PC,D1.W),D0 uses the same base and sign extends the word.
  CPU.setRegister(D1, 0xa0001000);
  ASSERT_TRUE(execute({0x4c, 0xbb, 0x00, 0x01, 0x10, 0x00}));
  EXPECT_EQ(CPU.getRegister(D0), 0xffff8102u);

  // MOVE.W 4098(PC),($2010).L has trailing extensions for the destination.
  // Its source still uses PC+2, independent of the length of the instruction.
  ASSERT_TRUE(execute({0x33, 0xfa, 0x10, 0x02, 0, 0, 0x20, 0x10}));
  EXPECT_EQ(read(NdVar::dataAddress(Base + 16, 4), 2), 0x8102u);
}

TEST_F(M68KInstruction, EnforcesBaseCoreAddressingRestrictions) {
  DecodedInsn I;
  for (const std::vector<uint8_t> &Code : std::vector<std::vector<uint8_t>>{
           {0x10, 0x08},             // MOVE.B A0,D0
           {0x51, 0x08},             // SUBQ.B #8,A0
           {0x50, 0x08},             // ADDQ.B #8,A0
           {0x4e, 0x9f},             // JSR (SP)+
           {0x08, 0x3c, 0, 1, 0, 1}, // two immediate operands of BTST
           {0x4c, 0xe0, 0, 1},       // MOVEM load with predecrement
           {0x48, 0xd8, 0, 1},       // MOVEM store with postincrement
           {0x4e, 0xfb, 0x02, 0},    // scaled index on a later core
           {0x4e, 0xfb, 0x01, 0x10}, // full extension on a later core
           {0x4e, 0x74, 0, 4},       // RTD on a later core
       }) {
    EXPECT_EQ(Dec.decodeOne(Code.data(), Code.size(), PC, I), 0);
    EXPECT_EQ(Dec.decodeOneLight(Code.data(), Code.size(), PC, I), 0);
    EXPECT_EQ(Dec.decodeOneForLift(Code.data(), Code.size(), PC, I), 0);
  }

  const uint8_t Short[] = {0x60, 0xff, 0, 0, 0, 2};
  ASSERT_EQ(Dec.decodeOne(Short, sizeof(Short), PC, I), 2);
  EXPECT_EQ(I.Raw->detail->m68k.operands[0].br_disp.disp, -1);
  EXPECT_THROW(Dec.liftToLow(I, Ops), UnliftedInstruction);
}

TEST_F(M68KInstruction, TextlessDecodeRetainsThePhysicalOperands) {
  DecodedInsn I;
  const uint8_t Code[] = {0x48, 0xe7, 0xc0, 0x40};
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, I), 4);
  EXPECT_STREQ(I.Raw->mnemonic, "movem.l");
  EXPECT_STREQ(I.Raw->op_str, "d0/d1/a1, -(a7)");
  Dec.setText(false);
  ASSERT_EQ(Dec.decodeOneForLift(Code, sizeof(Code), PC, I), 4);
  EXPECT_STREQ(I.Raw->mnemonic, "");
  EXPECT_STREQ(I.Raw->op_str, "");
  EXPECT_EQ(I.Raw->detail->m68k.operands[0].register_bits, 0x203u);
  Dec.setText(true);
  ASSERT_EQ(Dec.decodeOneLight(Code, sizeof(Code), PC, I), 4);
  EXPECT_STREQ(I.Raw->mnemonic, "movem.l");
}

TEST_F(M68KInstruction, UnsupportedAndMisalignedTransfersLeaveNoPartialLift) {
  DecodedInsn Insn;
  // RESET is privileged. BRA.S +1 names an odd PC.
  for (const std::vector<uint8_t> Code :
       {std::vector<uint8_t>{0x4e, 0x70}, std::vector<uint8_t>{0x60, 0x01}}) {
    ASSERT_EQ(Dec.decodeOne(Code.data(), Code.size(), PC, Insn), 2);
    Ops.assign(1, LowOp{});
    Ops.front().Addr = PC - 2;
    const auto Before = Ops;
    EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
    EXPECT_EQ(Ops, Before);
  }
}

TEST_F(M68KInstruction, SignedOverflowAndCarryUseTheOperationWidth) {
  CPU.setRegister(D0, 0xabcd7fff);
  ASSERT_TRUE(execute({0x52, 0x40})); // ADDQ.W #1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0xabcd8000u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 0u);
  CPU.setRegister(D0, 0xffffff);
  ASSERT_TRUE(execute({0x52, 0x00})); // ADDQ.B #1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0xffff00u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  ASSERT_TRUE(execute({0x70, 0x80})); // MOVEQ #-128,D0
  EXPECT_EQ(CPU.getRegister(D0), 0xffffff80u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
}

TEST_F(M68KInstruction, RegisterShiftMasksCountAndHandlesTheWidthBoundary) {
  for (unsigned N : {0, 1, 31, 32, 33, 63, 64}) {
    CPU.setRegister(D0, 1);
    CPU.setRegister(D1, N);
    CPU.setRegister(m68k::X, 1);
    ASSERT_TRUE(execute({0xe3, 0xa8})); // LSL.L D1,D0
    const auto Count = N & 63u;
    EXPECT_EQ(CPU.getRegister(D0), Count < 32 ? 1u << Count : 0u) << N;
    EXPECT_EQ(CPU.getRegister(m68k::C), unsigned(Count == 32)) << N;
    EXPECT_EQ(CPU.getRegister(m68k::X), unsigned(!Count || Count == 32)) << N;
  }
}

TEST_F(M68KInstruction, BitIndexUsesTheDestinationWidthAndTestsTheOldBit) {
  const uint8_t Code[] = {0x08, 0xc0, 0, 31}; // BSET #31,D0
  DecodedInsn Insn;
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, Insn), sizeof(Code));
  ASSERT_TRUE(Insn.Raw && Insn.Raw->detail);
  EXPECT_EQ(Insn.Raw->detail->m68k.op_size.cpu_size, M68K_CPU_SIZE_LONG);
  CPU.setRegister(D0, 0);
  CPU.setRegister(m68k::X, 1);
  ASSERT_TRUE(execute(Code));
  EXPECT_EQ(CPU.getRegister(D0), 0x80000000u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  CPU.setRegister(D1, 63);
  ASSERT_TRUE(execute({0x03, 0x80})); // BCLR D1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  CPU.setRegister(m68k::SP, Base);
  ASSERT_TRUE(execute({0x03, 0x5f})); // BCHG D1,(A7)+
  EXPECT_EQ(read(NdVar::cst(Base, 4), 1), 0x80u);
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 2);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
}

TEST_F(M68KInstruction, ExtendedOperationsChainZeroAndIncludeTheIncomingCarry) {
  for (unsigned Z : {0, 1}) {
    CPU.setRegister(D0, 0x1234ff);
    CPU.setRegister(D1, 0);
    CPU.setRegister(m68k::Z, Z);
    CPU.setRegister(m68k::X, 1);
    ASSERT_TRUE(execute({0xd1, 0x01})); // ADDX.B D1,D0
    EXPECT_EQ(CPU.getRegister(D0), 0x123400u);
    EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
    EXPECT_EQ(CPU.getRegister(m68k::Z), Z);
    ASSERT_TRUE(execute({0x91, 0x01})); // SUBX.B D1,D0
    EXPECT_EQ(CPU.getRegister(D0), 0x1234ffu);
    EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
    EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  }
  CPU.setRegister(D0, 0x80);
  ASSERT_TRUE(execute({0x40, 0x00})); // NEGX.B D0: 0 - (-128) - 1
  EXPECT_EQ(CPU.getRegister(D0), 0x7fu);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
}

TEST_F(M68KInstruction, DualPredecrementStepsTheStackTwice) {
  auto &Data = Image.Segments.front().Data;
  Data[2] = 1;
  Data[0] = 0xfe;
  CPU.setRegister(m68k::SP, Base + 4);
  CPU.setRegister(m68k::Z, 1);
  CPU.setRegister(m68k::X, 1);
  ASSERT_TRUE(execute({0xdf, 0x0f})); // ADDX.B -(A7),-(A7)
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base);
  EXPECT_EQ(read(NdVar::cst(Base, 4), 1), 0u);
  EXPECT_EQ(read(NdVar::cst(Base + 2, 4), 1), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
}

TEST_F(M68KInstruction,
       MoveToCCRDefinesFiveBitsWithoutAffectingTheDataRegister) {
  CPU.setRegister(D0, 0xffffffe9);
  ASSERT_TRUE(execute({0x44, 0xc0})); // MOVE.W D0,CCR
  EXPECT_EQ(CPU.getRegister(D0), 0xffffffe9u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
  ASSERT_TRUE(execute({0x0a, 0x3c, 0, 0x1a})); // EORI #$1A,CCR
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
}

TEST_F(M68KInstruction, RotateWithExtendHasAnExtraBit) {
  CPU.setRegister(D0, 0x1202);
  CPU.setRegister(m68k::X, 1);
  for (unsigned Count : {0, 9, 63, 64}) {
    CPU.setRegister(D1, Count);
    ASSERT_TRUE(execute({0xe2, 0x30})); // ROXR.B D1,D0
    EXPECT_EQ(CPU.getRegister(D0), 0x1202u);
    EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
    EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  }
  CPU.setRegister(D1, 1);
  ASSERT_TRUE(execute({0xe2, 0x30}));
  EXPECT_EQ(CPU.getRegister(D0), 0x1281u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
}

TEST_F(M68KInstruction, WordDivisionPacksRemainderAboveQuotient) {
  CPU.setRegister(D0, 0x10000);
  CPU.setRegister(D1, 0xffff0003);
  CPU.setRegister(m68k::X, 1);
  ASSERT_TRUE(execute({0x80, 0xc1})); // DIVU.W D1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0x00015555u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
  CPU.setRegister(D0, uint32_t(-17));
  ASSERT_TRUE(execute({0x81, 0xfc, 0, 5})); // DIVS.W #5,D0
  EXPECT_EQ(CPU.getRegister(D0), 0xfffefffdu);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
  CPU.setRegister(D0, 7);
  ASSERT_TRUE(execute({0x80, 0xc0})); // DIVU.W D0,D0
  EXPECT_EQ(CPU.getRegister(D0), 1u);
  CPU.setRegister(D0, 2);
  ASSERT_TRUE(execute({0x81, 0xfc, 0xff, 0xfb})); // DIVS.W #-5,D0
  EXPECT_EQ(CPU.getRegister(D0), 0x00020000u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
}

TEST_F(M68KInstruction, WordDivisionSeparatesOverflowFromZeroDivisor) {
  CPU.setRegister(D0, 0x80000000);
  CPU.setRegister(D1, 0xffff);
  CPU.setRegister(m68k::X, 1);
  CPU.setRegister(m68k::C, 1);
  ASSERT_TRUE(execute({0x81, 0xc1})); // DIVS.W D1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0x80000000u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  CPU.setRegister(D0, 0x10000);
  ASSERT_TRUE(execute({0x80, 0xfc, 0, 1})); // DIVU.W #1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0x10000u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  CPU.setRegister(D1, 0x12340000);
  EXPECT_FALSE(execute({0x80, 0xc1}));
  EXPECT_EQ(CPU.getRegister(D0), 0x10000u);
}

TEST_F(M68KInstruction, BoundsAndOverflowExceptionsTestSignedConditions) {
  CPU.setRegister(D0, 0xfffe0005);
  CPU.setRegister(D1, 5);
  CPU.setRegister(m68k::X, 1);
  ASSERT_TRUE(execute({0x41, 0x81})); // CHK.W D1,D0
  EXPECT_EQ(CPU.getRegister(D0), 0xfffe0005u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  CPU.setRegister(D0, 6);
  EXPECT_FALSE(execute({0x41, 0x81}));
  CPU.setRegister(D0, 0xffff);
  EXPECT_FALSE(execute({0x41, 0x81}));
  CPU.setRegister(D0, 0);
  CPU.setRegister(D1, 0xffff);
  EXPECT_FALSE(execute({0x41, 0x81}));
  CPU.setRegister(m68k::V, 0);
  EXPECT_TRUE(execute({0x4e, 0x76})); // TRAPV
  CPU.setRegister(m68k::V, 1);
  EXPECT_FALSE(execute({0x4e, 0x76}));
}

TEST_F(M68KInstruction, ExplicitExceptionsStopAtTheirOpcodeWord) {
  for (unsigned Word = 0; Word <= UINT16_MAX; ++Word) {
    const auto Id = Intrinsic::M68KInstructionException;
    std::optional<unsigned> Vector;
    if (Word == 0x4afc)
      Vector = 4;
    else if (Word >= 0x4e40 && Word <= 0x4e4f)
      Vector = 32 + Word - 0x4e40;
    else if (Word >= 0xa000 && Word <= 0xafff)
      Vector = 10;
    else if (Word >= 0xf000)
      Vector = 11;
    ASSERT_EQ(m68k::exceptionVector(Id, Word), Vector) << Word;
    ASSERT_EQ(intrinsicNeverReturns(Id, Word), Vector.has_value()) << Word;
    if (!Vector)
      continue;
    const uint8_t Bytes[] = {uint8_t(Word >> 8), uint8_t(Word), 0x70, 0x01};
    DecodedInsn Insn;
    ASSERT_EQ(Dec.decodeOneForLift(Bytes, sizeof(Bytes), PC, Insn), 2);
    ASSERT_TRUE(Dec.isFunctionTerminator(Insn)) << Word;
    Ops.clear();
    LowUndefinedTransfer Transfer;
    Dec.liftWithUndefinedTransfer(Insn, Ops, {}, {}, Transfer);
    ASSERT_TRUE(Transfer.Complete);
    ASSERT_TRUE(Transfer.Effects.empty());
    ASSERT_EQ(Ops.size(), 1u);
    const auto &Trap = Ops.front();
    EXPECT_EQ(Trap.Opcode, NdOp::INTRINSIC);
    EXPECT_EQ(Trap.Addr, PC);
    ASSERT_EQ(Trap.NumInputs, 2u);
    EXPECT_EQ(Trap.Inputs[0].Offset, uint64_t(Id));
    EXPECT_EQ(Trap.Inputs[1], NdVar::scalar(Word, 2));
    ASSERT_TRUE(m68k::validTrap(Trap, Arch::M68K));
    EXPECT_FALSE(CPU.step(Trap));
  }
}

TEST_F(M68KInstruction, ExceptionWordsCannotBePredicatesOrAddresses) {
  lift({0xa0, 0x12});
  ASSERT_EQ(Ops.size(), 1u);
  auto Trap = Ops.front();
  EXPECT_FALSE(m68k::validTrap(Trap, Arch::ARM));
  EXPECT_FALSE(
      intrinsicNeverReturns(Intrinsic::M68KInstructionException, std::nullopt));
  for (const auto Field :
       {NdVar::reg(D0, 2), NdVar::scalar(1, 1), NdVar::scalar(0xa012, 4),
        NdVar::scalar(0, 2), NdVar::scalar(0x4e76, 2),
        NdVar::scalar(0x14e40, 2), NdVar::address(0xa012, 2)}) {
    Trap.Inputs[1] = Field;
    EXPECT_FALSE(m68k::validTrap(Trap, Arch::M68K));
    EXPECT_FALSE(CPU.step(Trap));
  }

  const uint8_t Code[] = {0xf0, 0x00};
  DecodedInsn Insn;
  ASSERT_EQ(Dec.decodeOne(Code, sizeof(Code), PC, Insn), 2);
  Insn.Raw->detail->m68k.operands[0].imm = 0xa000;
  EXPECT_FALSE(Dec.isFunctionTerminator(Insn));
  const auto Before = Ops;
  EXPECT_THROW(Dec.liftToLow(Insn, Ops), UnliftedInstruction);
  EXPECT_EQ(Ops, Before);
}

TEST_F(M68KInstruction, ExceptionGuardsRequireAnExactPredicate) {
  lift({0x4e, 0x76}); // TRAPV
  ASSERT_EQ(Ops.size(), 1u);
  auto Guard = Ops.front();
  ASSERT_EQ(Guard.NumInputs, 2u);
  EXPECT_EQ(m68k::exceptionVector(Intrinsic::M68KTrapOverflow), 7u);
  EXPECT_EQ(m68k::exceptionVector(Intrinsic::M68KCheckBounds), 6u);
  EXPECT_EQ(m68k::exceptionVector(Intrinsic::M68KDivideByZero), 5u);
  EXPECT_TRUE(m68k::validTrap(Guard, Arch::M68K));
  EXPECT_FALSE(m68k::validTrap(Guard, Arch::X86));
  EXPECT_FALSE(CPU.step(Guard)); // V has no concrete value.
  CPU.setStrictMode(false);
  EXPECT_FALSE(CPU.step(Guard));
  Guard.Inputs[1] = NdVar::scalar(0, 1);
  EXPECT_TRUE(CPU.step(Guard));
  Guard.Inputs[1] = NdVar::scalar(2, 1);
  EXPECT_FALSE(m68k::validTrap(Guard, Arch::M68K));
  Guard.Inputs[1] = NdVar::scalar(0, 4);
  EXPECT_FALSE(CPU.step(Guard));
  Guard.Inputs[1] = NdVar::scalar(0, 1);
  Guard.Output = NdVar::reg(D0, 4);
  EXPECT_FALSE(CPU.step(Guard));
  Guard.Output = {};
  Guard.MemoryOrdering = NdMemoryOrdering::Acquire;
  EXPECT_FALSE(CPU.step(Guard));
  Guard.MemoryOrdering = NdMemoryOrdering::None;
  Guard.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  EXPECT_FALSE(CPU.step(Guard));
  Guard.MemoryAddressSpace = NdMemoryAddressSpace::Default;
  Guard.NumInputs = 1;
  EXPECT_FALSE(CPU.step(Guard));
}

TEST_F(M68KInstruction, OverflowMakesOnlyNZArbitraryOnTheNormalPath) {
  DecodedInsn I;
  const uint8_t Div[] = {0x81, 0xc1};
  ASSERT_EQ(Dec.decodeOne(Div, sizeof(Div), PC, I), sizeof(Div));
  LowInstructionUndefinedEffects Effects;
  Ops.emplace_back();
  Dec.liftToLow(I, Ops, {}, {}, &Effects);
  const auto Body = llvm::ArrayRef<LowOp>(Ops).drop_front();
  EXPECT_EQ(Effects.Coverage, LowUndefinedCoverage::Complete);
  EXPECT_EQ(Effects.OpCount, Body.size());
  EXPECT_EQ(Effects.OperationDigest, lowUndefinedOperationDigest(Body));
  ASSERT_EQ(Effects.Effects.size(), 2u);
  const auto When = Effects.Effects.front().When;
  ASSERT_TRUE(When);
  ASSERT_TRUE(When->isTemp());
  EXPECT_EQ(When->Size, 1u);
  bool Saved = false;
  for (const auto &Op : Body)
    if (Op.Output == *When)
      Saved = Op.Opcode == NdOp::INT_NOTEQUAL;
  EXPECT_TRUE(Saved);
  for (unsigned K = 0; K < 2; ++K) {
    const auto &E = Effects.Effects[K];
    EXPECT_EQ(E.Output, NdVar::reg(K ? m68k::Z : m68k::N, 1));
    EXPECT_EQ(E.When, When);
    EXPECT_EQ(E.AfterOp, Effects.OpCount);
    EXPECT_EQ(E.BitCount, 1u);
    EXPECT_EQ(E.BitOffset, 0u);
  }

  const uint8_t Check[] = {0x41, 0x81}; // CHK.W D1,D0
  ASSERT_EQ(Dec.decodeOne(Check, sizeof(Check), PC, I), sizeof(Check));
  LowUndefinedTransfer Transfer;
  Ops.clear();
  Dec.liftWithUndefinedTransfer(I, Ops, {}, {}, Transfer);
  EXPECT_TRUE(Transfer.Complete);
  ASSERT_EQ(Transfer.Effects.size(), 4u);
  for (const auto &E : Transfer.Effects) {
    EXPECT_FALSE(E.When);
    EXPECT_EQ(E.AfterOp, Ops.size());
    EXPECT_NE(E.Output.Offset, m68k::X);
  }
  const uint8_t Trap[] = {0x4e, 0x76};
  ASSERT_EQ(Dec.decodeOne(Trap, sizeof(Trap), PC, I), sizeof(Trap));
  Ops.clear();
  Dec.liftWithUndefinedTransfer(I, Ops, {}, {}, Transfer);
  EXPECT_TRUE(Transfer.Complete);
  EXPECT_TRUE(Transfer.Effects.empty());
}

TEST_F(M68KInstruction, MemoryShiftsUpdateOneWordAndItsFlags) {
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write16be(Data.data(), 0x4000);
  llvm::support::endian::write16be(Data.data() + 2, 0x8001);
  llvm::support::endian::write16be(Data.data() + 4, 0x8001);
  CPU.setRegister(A0, Base);
  ASSERT_TRUE(execute({0xe1, 0xd8})); // ASL.W (A0)+
  EXPECT_EQ(read(NdVar::cst(Base, 4), 2), 0x8000u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 1u);
  ASSERT_TRUE(execute({0xe0, 0xd8})); // ASR.W (A0)+
  EXPECT_EQ(read(NdVar::cst(Base + 2, 4), 2), 0xc000u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  ASSERT_TRUE(execute({0xe2, 0xd0})); // LSR.W (A0)
  EXPECT_EQ(read(NdVar::cst(Base + 4, 4), 2), 0x4000u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
  EXPECT_EQ(CPU.getRegister(A0), Base + 4);
}

TEST_F(M68KInstruction, DataIsBigEndianAndMemoryWordNeedsOnlyEvenAlignment) {
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write32be(Data.data() + 2, 0xfedcba98);
  CPU.setRegister(A0, Base + 2);
  ASSERT_TRUE(execute({0x20, 0x10})); // MOVE.L (A0),D0
  EXPECT_EQ(CPU.getRegister(D0), 0xfedcba98u);
  CPU.setRegister(A0, Base + 1);
  EXPECT_FALSE(execute({0x30, 0x10})); // MOVE.W (A0),D0
  CPU.setRegister(A0, Base + 3);
  ASSERT_TRUE(execute({0x10, 0x10})); // MOVE.B (A0),D0
  EXPECT_EQ(CPU.getRegister(D0), 0xfedcbadcu);
}

TEST_F(M68KInstruction, PeripheralMovesVisitAlternateBytesInAddressOrder) {
  auto &Data = Image.Segments.front().Data;
  llvm::support::endian::write32be(Data.data(), 0x129a34bc);
  llvm::support::endian::write32be(Data.data() + 4, 0x56de78f0);
  CPU.setRegister(A0, Base + 2);
  CPU.setRegister(D0, 0xabcd0000);
  CPU.setRegister(m68k::C, 1);
  CPU.setRegister(m68k::V, 0);
  CPU.setRegister(m68k::N, 0);
  CPU.setRegister(m68k::X, 1);
  CPU.setRegister(m68k::Z, 1);
  ASSERT_TRUE(execute({0x01, 0x08, 0xff, 0xff})); // MOVEP.W -1(A0),D0
  EXPECT_EQ(CPU.getRegister(D0), 0xabcd9abcu);
  ASSERT_TRUE(execute({0x01, 0x48, 0xff, 0xfe})); // MOVEP.L -2(A0),D0
  EXPECT_EQ(CPU.getRegister(D0), 0x12345678u);

  CPU.setRegister(D1, 0x11223344);
  ASSERT_NO_FATAL_FAILURE(lift({0x03, 0xc8, 0xff, 0xff})); // MOVEP.L D1,-1(A0)
  va_t Next = Base + 1;
  for (const auto &Op : Ops) {
    if (Op.Opcode == NdOp::STORE) {
      EXPECT_EQ(Op.Inputs[1].Size, 1);
      EXPECT_EQ(read(Op.Inputs[0]), Next);
      Next += 2;
    }
    ASSERT_TRUE(CPU.step(Op));
  }
  EXPECT_EQ(Next, Base + 9);
  EXPECT_EQ(read(NdVar::cst(Base, 4), 4), 0x12113422u);
  EXPECT_EQ(read(NdVar::cst(Base + 4, 4), 4), 0x56337844u);
  ASSERT_TRUE(execute({0x03, 0x88, 0x00, 0x02})); // MOVEP.W D1,2(A0)
  EXPECT_EQ(read(NdVar::cst(Base + 4, 4), 4), 0x33334444u);
  EXPECT_EQ(CPU.getRegister(A0), Base + 2);
  EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::V), 0u);
  EXPECT_EQ(CPU.getRegister(m68k::X), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::N), 0u);
}

TEST_F(M68KInstruction, EffectiveAddressesAreEvaluatedOnceInOrder) {
  auto &Data = Image.Segments.front().Data;
  Data[0] = 0xff;
  CPU.setRegister(m68k::SP, Base);
  ASSERT_TRUE(execute({0x52, 0x1f})); // ADDQ.B #1,(A7)+
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 2);
  EXPECT_EQ(read(NdVar::cst(Base, 4), 1), 0u);
  llvm::support::endian::write32be(Data.data() + 4, 0x00030001);
  CPU.setRegister(A0, Base + 4);
  ASSERT_TRUE(execute({0xb1, 0x48})); // CMPM.W (A0)+,(A0)+
  EXPECT_EQ(CPU.getRegister(A0), Base + 8);
  EXPECT_EQ(CPU.getRegister(m68k::C), 1u);
  EXPECT_EQ(CPU.getRegister(m68k::Z), 0u);
}

TEST_F(M68KInstruction, MemoryClearAndSetReadBeforeWritingOnlyOn68000) {
  for (auto Mode : {InstructionMode::M68020, InstructionMode::M68010,
                    InstructionMode::Default}) {
    ASSERT_TRUE(Dec.init(Arch::M68K, Mode));
    for (const uint8_t First : {0x42, 0x50}) {
      // CLR.B (A0)+ and ST (A0)+ have different size fields.
      const uint8_t Code[] = {First, uint8_t(First == 0x42 ? 0x18 : 0xd8)};
      CPU.setRegister(A0, Base);
      ASSERT_NO_FATAL_FAILURE(lift(Code));
      bool Loaded = false, Stored = false;
      for (const auto &Op : Ops) {
        if (Op.Opcode == NdOp::LOAD)
          Loaded = true;
        if (Op.Opcode == NdOp::STORE) {
          EXPECT_EQ(Loaded, Mode == InstructionMode::Default);
          Stored = true;
        }
        ASSERT_TRUE(CPU.step(Op));
      }
      EXPECT_TRUE(Stored);
      EXPECT_EQ(CPU.getRegister(A0), Base + 1);
      EXPECT_EQ(read(NdVar::cst(Base, 4), 1), First == 0x42 ? 0u : 0xffu);
    }
  }
}

TEST_F(M68KInstruction, MoveMultipleUsesThe68000InitialBase) {
  CPU.setRegister(m68k::SP, Base + 16);
  CPU.setRegister(D0, 0x87654321);
  ASSERT_TRUE(execute({0x48, 0xe7, 0x80, 0x01})); // MOVEM.L D0/A7,-(A7)
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 8);
  EXPECT_EQ(read(NdVar::cst(Base + 8, 4), 4), 0x87654321u);
  EXPECT_EQ(read(NdVar::cst(Base + 12, 4), 4), Base + 16);
  CPU.setRegister(D0, 0);
  ASSERT_TRUE(execute({0x4c, 0xdf, 0x80, 0x01})); // MOVEM.L (A7)+,D0/A7
  EXPECT_EQ(CPU.getRegister(m68k::SP), Base + 16);
  EXPECT_EQ(CPU.getRegister(D0), 0x87654321u);
}

TEST_F(M68KInstruction, ConditionalCounterKeepsUpperHalfAndStopsAtMinusOne) {
  for (bool Zero : {false, true}) {
    for (uint32_t Lower : {0u, 1u, 0xffffu}) {
      CPU.setRegister(D0, 0xabcd0000 | Lower);
      CPU.setRegister(m68k::Z, Zero);
      ASSERT_NO_FATAL_FAILURE(lift({0x57, 0xc8, 0xff, 0xfc})); // DBEQ D0,PC-2
      ASSERT_EQ(Ops.back().Opcode, NdOp::COND_BR);
      EXPECT_EQ(Ops.back().Inputs[0].Offset, PC - 2);
      EXPECT_EQ(branchTaken(), unsigned(!Zero && Lower));
      EXPECT_EQ(CPU.getRegister(D0),
                0xabcd0000u | uint16_t(Zero ? Lower : Lower - 1));
      EXPECT_EQ(CPU.getRegister(m68k::Z), unsigned(Zero));
    }
  }
}

TEST_F(M68KInstruction, CallsDefineD0AndBranchesAreRelativeToTheNextWord) {
  ASSERT_NO_FATAL_FAILURE(lift({0x4e, 0xba, 0xff, 0xfa})); // JSR (-6,PC)
  ASSERT_EQ(Ops.back().Opcode, NdOp::CALL);
  EXPECT_EQ(Ops.back().Output, NdVar::reg(D0, 4));
  EXPECT_EQ(Ops.back().Inputs[0].Offset, PC - 4);
  ASSERT_NO_FATAL_FAILURE(lift({0x4e, 0x90})); // JSR (A0)
  ASSERT_EQ(Ops.back().Opcode, NdOp::INDIR_CALL);
  EXPECT_EQ(Ops.back().Output, NdVar::reg(D0, 4));
  ASSERT_NO_FATAL_FAILURE(lift({0x66, 0xfc})); // BNE.S -4
  ASSERT_EQ(Ops.back().Opcode, NdOp::COND_BR);
  EXPECT_EQ(Ops.back().Inputs[0].Offset, PC - 2);
  ASSERT_NO_FATAL_FAILURE(lift({0x4e, 0x75})); // RTS
  ASSERT_EQ(Ops.back().Opcode, NdOp::RETURN);
  EXPECT_EQ(Ops.back().Inputs[0], NdVar::reg(D0, 4));
}

} // namespace
