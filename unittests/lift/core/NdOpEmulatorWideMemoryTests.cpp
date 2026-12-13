//===- NdOpEmulatorWideMemoryTests.cpp - exact wide memory semantics ------===//

#include "gtest/gtest.h"

#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numeric>
#include <vector>

using namespace neverd;

namespace {

BinaryImage imageWithSegment(uint64_t Address, uint64_t Size,
                             SegmentFlags Flags, uint8_t Fill = 0) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Segment Memory;
  Memory.VA = Address;
  Memory.Size = Size;
  Memory.Flags = Flags;
  Memory.Data.assign(Size, Fill);
  Image.Segments.push_back(std::move(Memory));
  return Image;
}

LowOp load(uint64_t Address, uint64_t Output, uint16_t Size) {
  LowOp Op;
  Op.Opcode = NdOp::LOAD;
  Op.Output = NdVar::reg(Output, Size);
  Op.addInput(NdVar::cst(0, 8));
  Op.addInput(NdVar::cst(Address, 8));
  return Op;
}

LowOp store(uint64_t Address, uint64_t Source, uint16_t Size) {
  LowOp Op;
  Op.Opcode = NdOp::STORE;
  Op.addInput(NdVar::cst(0, 8));
  Op.addInput(NdVar::cst(Address, 8));
  Op.addInput(NdVar::reg(Source, Size));
  return Op;
}

std::vector<uint8_t> sequence(uint16_t Size, uint8_t First) {
  std::vector<uint8_t> Bytes(Size);
  std::iota(Bytes.begin(), Bytes.end(), First);
  return Bytes;
}

TEST(NdOpEmulatorWideMemory, X86PermutesEachLaneBeforeOverwritingTheSource) {
  auto Image = imageWithSegment(
      0x4000, 64, SegmentFlags::Readable | SegmentFlags::Writable);
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  constexpr uint64_t Left = 0x100, Right = 0x200;
  auto Run = [&](Intrinsic Id, std::vector<uint8_t> B, int Immediate = -1) {
    const uint16_t Width = B.size();
    Emulator.setRegisterBytes(Left, sequence(Width, 0));
    Emulator.setRegisterBytes(Right, B);
    LowOp Op;
    Op.Opcode = NdOp::INTRINSIC;
    Op.Output = NdVar::reg(Left, Width);
    Op.addInput(NdVar::cst(static_cast<uint64_t>(Id), 2));
    Op.addInput(Op.Output);
    Op.addInput(NdVar::reg(Right, Width));
    if (Immediate >= 0)
      Op.addInput(NdVar::cst(Immediate, 1));
    EXPECT_TRUE(Emulator.step(Op));
    EXPECT_FALSE(Emulator.skips().any());
    return Emulator.getRegisterBytes(Left).value_or(std::vector<uint8_t>());
  };
  using Bytes = std::vector<uint8_t>;
  // PERMD takes indices first. The low bits select the source word.
  Bytes Words;
  for (unsigned I = 0; I != 8; ++I) {
    const auto Word = sequence(4, I % 2 ? 48 : 32);
    Words.insert(Words.end(), Word.begin(), Word.end());
  }
  EXPECT_EQ(Run(Intrinsic::Permd, sequence(32, 32)), Words);
  Bytes Halves = sequence(16, 48);
  Halves.resize(32, 0);
  EXPECT_EQ(Run(Intrinsic::Perm2f128, sequence(32, 32), 0x83), Halves);
  EXPECT_EQ(Run(Intrinsic::Unpcklps, sequence(16, 16)),
            (Bytes{0, 1, 2, 3, 16, 17, 18, 19, 4, 5, 6, 7, 20, 21, 22, 23}));
  EXPECT_EQ(
      Run(Intrinsic::Unpckhps, sequence(16, 16)),
      (Bytes{8, 9, 10, 11, 24, 25, 26, 27, 12, 13, 14, 15, 28, 29, 30, 31}));
  EXPECT_EQ(Run(Intrinsic::Unpcklpd, sequence(16, 16)),
            (Bytes{0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23}));
  EXPECT_EQ(
      Run(Intrinsic::Unpckhpd, sequence(16, 16)),
      (Bytes{8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 26, 27, 28, 29, 30, 31}));
  EXPECT_EQ(
      Run(Intrinsic::Shufps, sequence(16, 16), 0x1b),
      (Bytes{12, 13, 14, 15, 8, 9, 10, 11, 20, 21, 22, 23, 16, 17, 18, 19}));
  EXPECT_EQ(Run(Intrinsic::Palignr, sequence(16, 16), 14),
            (Bytes{30, 31, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}));
  EXPECT_EQ(Run(Intrinsic::Palignr, sequence(16, 16), 32), Bytes(16, 0));
  Bytes Mask(64, 0x8f);
  for (unsigned I = 0; I < 64; I += 16)
    Mask[I] = 0x7f;
  Bytes Expected(64, 0);
  Expected[0] = 15;
  Expected[16] = 31;
  Expected[32] = 47;
  Expected[48] = 63;
  EXPECT_EQ(Run(Intrinsic::Pshufb, Mask), Expected);
  ASSERT_TRUE(Emulator.step(store(0x4000, Left, 64)));
  ASSERT_TRUE(Emulator.step(load(0x4000, Right, 64)));
  EXPECT_EQ(Emulator.getRegisterBytes(Right), Expected);
}

TEST(NdOpEmulatorWideMemory, X86LockedLogicCommitsBeforePublishingFlags) {
  auto Image = imageWithSegment(
      0x4000, 8, SegmentFlags::Readable | SegmentFlags::Writable, 0);
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  LowOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.Output = NdVar::tmp(TmpBase, 4);
  Op.addInput(NdVar::cst(static_cast<uint64_t>(Intrinsic::X86LockedOr), 2));
  Op.addInput(NdVar::cst(0x4000, 8));
  Op.addInput(NdVar::cst(0x80, 1));
  EXPECT_FALSE(Emulator.step(Op));
  Op.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  EXPECT_FALSE(Emulator.step(Op));
  ASSERT_TRUE(Emulator.setX86LinearAddressBits(48));
  ASSERT_TRUE(Emulator.setStoreLimit(0));
  EXPECT_FALSE(Emulator.step(Op));
  EXPECT_FALSE(Emulator.getRegister(TmpBase));
  ASSERT_TRUE(Emulator.setStoreLimit(1));
  ASSERT_TRUE(Emulator.step(Op));
  EXPECT_EQ(Emulator.getRegister(TmpBase), 0x10000u);
  ASSERT_TRUE(Emulator.step(load(0x4000, 0x100, 1)));
  EXPECT_EQ(Emulator.getRegister(0x100), 0x80u);
  Op.Inputs[0] = NdVar::cst(static_cast<uint64_t>(Intrinsic::X86LockedXor), 2);
  ASSERT_TRUE(Emulator.step(Op));
  EXPECT_EQ(Emulator.getRegister(TmpBase), 0x101u);
  Op.Inputs[1] = NdVar::cst(0x4008, 8);
  EXPECT_FALSE(Emulator.step(Op));
  EXPECT_EQ(Emulator.getRegister(TmpBase), 0x101u);
}

TEST(NdOpEmulatorWideMemory, X86ShuffleRejectsMissingBytesAndMalformedShapes) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  LowOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.Output = NdVar::reg(0x100, 16);
  Op.addInput(NdVar::cst(static_cast<uint64_t>(Intrinsic::Pshufb), 2));
  Op.addInput(Op.Output);
  Op.addInput(NdVar::tmp(0x200, 16));
  const auto Before = sequence(16, 0x40);
  Emulator.setRegisterBytes(0x100, Before);
  Emulator.setRegister(0x200, 1);
  EXPECT_FALSE(Emulator.step(Op));
  Emulator.setRegisterBytes(0x200, Before);
  Op.Inputs[0] = NdVar::cst(static_cast<uint64_t>(Intrinsic::Permd), 2);
  EXPECT_FALSE(Emulator.step(Op));
  Op.Inputs[0] = NdVar::cst(static_cast<uint64_t>(Intrinsic::Pshufb), 2);
  Op.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  EXPECT_FALSE(Emulator.step(Op));
  Op.MemoryAddressSpace = NdMemoryAddressSpace::Default;
  Op.Inputs[2].Size = 8;
  EXPECT_FALSE(Emulator.step(Op));
  Op.Inputs[2].Size = 16;
  Op.Inputs[0].Offset = static_cast<uint64_t>(Intrinsic::Palignr);
  EXPECT_FALSE(Emulator.step(Op));
  Op.addInput(NdVar::cst(256, 1));
  EXPECT_FALSE(Emulator.step(Op));
  EXPECT_EQ(Emulator.getRegisterBytes(0x100), Before);
}

TEST(NdOpEmulatorWideMemory, StoresAndReloads16_32_64BytesExactly) {
  constexpr uint64_t Base = 0x4000;
  BinaryImage Image = imageWithSegment(
      Base, 0x200, SegmentFlags::Readable | SegmentFlags::Writable, 0xa5);

  for (uint16_t Size : {uint16_t(16), uint16_t(32), uint16_t(64)}) {
    NdOpEmulator Emulator(Image);
    Emulator.setStrictMode(true);
    const std::vector<uint8_t> Expected = sequence(Size, uint8_t(Size));
    Emulator.setRegisterBytes(0x100, Expected);

    ASSERT_TRUE(Emulator.step(store(Base + 0x40, 0x100, Size))) << Size;
    ASSERT_TRUE(Emulator.step(load(Base + 0x40, 0x200, Size))) << Size;
    const auto Actual = Emulator.getRegisterBytes(0x200);
    ASSERT_TRUE(Actual.has_value()) << Size;
    EXPECT_EQ(*Actual, Expected) << Size;
    EXPECT_FALSE(Emulator.skips().any());
  }
}

TEST(NdOpEmulatorWideMemory, FaultingWideStoreCommitsNoPrefixBytes) {
  constexpr uint64_t Base = 0x5000;
  BinaryImage Image = imageWithSegment(
      Base, 8, SegmentFlags::Readable | SegmentFlags::Writable, 0x5a);
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  Emulator.setRegisterBytes(0x100, sequence(16, 0x80));

  EXPECT_FALSE(Emulator.step(store(Base, 0x100, 16)));
  ASSERT_TRUE(Emulator.step(load(Base, 0x200, 8)));
  EXPECT_EQ(Emulator.getRegister(0x200).value_or(0),
            UINT64_C(0x5a5a5a5a5a5a5a5a));
}

TEST(NdOpEmulatorWideMemory, WideAccessCannotWrapIntoLowMemory) {
  constexpr uint64_t High = std::numeric_limits<uint64_t>::max() - 7;
  BinaryImage Image = imageWithSegment(
      High, 8, SegmentFlags::Readable | SegmentFlags::Writable, 0x11);
  Segment Low;
  Low.VA = 0;
  Low.Size = 64;
  Low.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Low.Data.assign(64, 0x22);
  Image.Segments.push_back(std::move(Low));

  NdOpEmulator LoadEmulator(Image);
  LoadEmulator.setStrictMode(true);
  LoadEmulator.setRegisterBytes(0x200, std::vector<uint8_t>(16, 0xcc));
  EXPECT_FALSE(LoadEmulator.step(load(High, 0x200, 16)));
  EXPECT_EQ(
      LoadEmulator.getRegisterBytes(0x200),
      std::optional<std::vector<uint8_t>>(std::vector<uint8_t>(16, 0xcc)));

  NdOpEmulator StoreEmulator(Image);
  StoreEmulator.setStrictMode(true);
  StoreEmulator.setRegisterBytes(0x100, sequence(16, 0x40));
  EXPECT_FALSE(StoreEmulator.step(store(High, 0x100, 16)));
  ASSERT_TRUE(StoreEmulator.step(load(High, 0x300, 8)));
  ASSERT_TRUE(StoreEmulator.step(load(0, 0x308, 8)));
  EXPECT_EQ(StoreEmulator.getRegister(0x300).value_or(0),
            UINT64_C(0x1111111111111111));
  EXPECT_EQ(StoreEmulator.getRegister(0x308).value_or(0),
            UINT64_C(0x2222222222222222));
}

// x64 adds an FS/GS base to the offset modulo 2^64, as a negative TLS offset
// needs, but the bytes an access then covers must still stay below 2^64.
TEST(NdOpEmulatorWideMemory, SegmentBaseAdditionWrapsButAccessRangeCannot) {
  constexpr uint64_t High = std::numeric_limits<uint64_t>::max() - 3;
  BinaryImage Image = imageWithSegment(
      High, 4, SegmentFlags::Readable | SegmentFlags::Writable, 0x11);
  Segment Low;
  Low.VA = 0;
  Low.Size = 64;
  Low.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Low.Data = sequence(64, 0);
  Image.Segments.push_back(std::move(Low));
  NdOpEmulator Emulator(Image);
  Emulator.setStrictMode(true);
  ASSERT_TRUE(
      Emulator.setMemoryAddressSpaceBase(NdMemoryAddressSpace::X86GS, High));

  LowOp Wrapped = load(8, 0x200, 8);
  Wrapped.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  ASSERT_TRUE(Emulator.step(Wrapped));
  EXPECT_EQ(Emulator.getRegister(0x200).value_or(0),
            UINT64_C(0x0b0a090807060504));

  LowOp Straddling = load(0, 0x208, 8);
  Straddling.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  EXPECT_FALSE(Emulator.step(Straddling));
  EXPECT_FALSE(Emulator.getRegister(0x208).has_value());

  ASSERT_TRUE(
      Emulator.setMemoryAddressSpaceBase(NdMemoryAddressSpace::X86GS, 0x40));
  LowOp Negative = load(UINT64_C(0xfffffffffffffff8), 0x210, 8);
  Negative.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  ASSERT_TRUE(Emulator.step(Negative));
  EXPECT_EQ(Emulator.getRegister(0x210).value_or(0),
            UINT64_C(0x3f3e3d3c3b3a3938));
}

} // namespace
