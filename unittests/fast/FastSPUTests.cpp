//===- FastSPUTests.cpp - Fast SPU source recovery ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The four independent word operations share a single scalar ABI result.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <string>

using namespace neverd;

namespace {

BinaryImage spuImage(llvm::ArrayRef<uint8_t> Code) {
  BinaryImage Image;
  Image.Arch = Arch::SPU;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  return Image;
}

TEST(FastSPU, ScalarRoutinesUseOnlyPreferredWords) {
  // a $3,$3,$4; bi $0
  // brz $3,.+12; ai $3,$4,-7; bi $0; il $3,42; bi $0
  const uint8_t Code[] = {0x18, 0x01, 0x01, 0x83, 0x35, 0x00, 0x00,
                          0x00, 0x20, 0x00, 0x01, 0x83, 0x1c, 0xfe,
                          0x42, 0x03, 0x35, 0x00, 0x00, 0x00, 0x40,
                          0x80, 0x15, 0x03, 0x35, 0x00, 0x00, 0x00};
  const auto Image = spuImage(Code);
  const auto Refusal = fast::fastDecompileRefusal(Image);
  ASSERT_FALSE(Refusal) << *Refusal;
  fast::FastDecompileStats Stats;
  const std::string Out =
      fasttest::decompile(Image, {{0, "sum"}, {8, "choose"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 7u) << Out;
  const std::string Sum = fasttest::functionText(Out, "sum");
  const std::string Choose = fasttest::functionText(Out, "choose");
  EXPECT_NE(Sum.find("return r3 + r4;"), std::string::npos) << Out;
  EXPECT_NE(Choose.find("return 0x2a;"), std::string::npos) << Out;
  EXPECT_NE(Choose.find("return r4 - 7;"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__builtin_trap"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Out)) << Out;
}

TEST(FastSPU, ReturnCarryIsAnUnsignedWordComparison) {
  // cg $3,$3,$4; bi $0
  const uint8_t Code[] = {0x18, 0x41, 0x01, 0x83, 0x35, 0, 0, 0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "carry"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Out.find("__int_carry"), std::string::npos) << Out;
  EXPECT_NE(Out.find(" < "), std::string::npos) << Out;
}

TEST(FastSPU, DeclinesAnUntrackedArgumentInsteadOfReturningZero) {
  // a $3,$3,$74; bi $0
  const uint8_t Code[] = {0x18, 0x12, 0x81, 0x83, 0x35, 0, 0, 0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "wide"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 1u) << Out;
  EXPECT_EQ(Out.find("return 0;"), std::string::npos) << Out;
}

TEST(FastSPU, DeclinesAnIncomingVectorInsteadOfClearingItsOtherWords) {
  // orx $3,$3; bi $0
  const uint8_t Code[] = {0x3e, 0, 0x01, 0x83, 0x35, 0, 0, 0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "reduce"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 1u) << Out;
}

TEST(FastSPU, LastArgumentRegisterCanBeALocal) {
  // a $74,$3,$4; ai $3,$74,1; bi $0
  const uint8_t Code[] = {0x18, 0x01, 0x01, 0xca, 0x1c, 0x00,
                          0x65, 0x03, 0x35, 0,    0,    0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "local"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_NE(Out.find("r3 + r4"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("r74"), std::string::npos) << Out;
}

TEST(FastSPU, ConditionalLinkReturnKeepsItsFallthrough) {
  // biz $3,$0; ai $3,$4,9; bi $0
  const uint8_t Code[] = {0x25, 0, 0, 3, 0x1c, 0x02, 0x42, 0x03, 0x35, 0, 0, 0};
  const auto Image = spuImage(Code);
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image, {{0, "early"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 3u) << Out;
  EXPECT_NE(Out.find("uint32_t early(uint32_t r3, uint32_t r4)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("r4 + 9"), std::string::npos) << Out;
  EXPECT_NE(Out.find("return r3;"), std::string::npos) << Out;
}

} // namespace
