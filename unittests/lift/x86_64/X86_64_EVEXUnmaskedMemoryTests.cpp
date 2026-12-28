//===- X86_64_EVEXUnmaskedMemoryTests.cpp - EVEX loads without a mask -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// An EVEX instruction without a writemask reads the whole tuple its memory
/// operand names, or the one element it broadcasts. That is one ordinary load,
/// and not one under a mask with every bit set.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"

#include <cstdint>
#include <vector>

using namespace neverd;

namespace {

struct Form {
  const char *Name;
  std::vector<uint8_t> Bytes;
  /// Of the one load.
  uint16_t Size;
};

const std::vector<Form> Forms = {
    {"vpaddd (%rax), %zmm2, %zmm1", {0x62, 0xf1, 0x6d, 0x48, 0xfe, 0x08}, 64},
    {"vpaddd (%rax), %ymm18, %ymm1", {0x62, 0xf1, 0x6d, 0x20, 0xfe, 0x08}, 32},
    {"vpaddd (%rax){1to16}, %zmm2, %zmm1",
     {0x62, 0xf1, 0x6d, 0x58, 0xfe, 0x08},
     4},
    {"vpaddq (%rax){1to4}, %ymm18, %ymm1",
     {0x62, 0xf1, 0xed, 0x30, 0xd4, 0x08},
     8},
    {"vcvtdq2pd (%rax), %zmm1", {0x62, 0xf1, 0x7e, 0x48, 0xe6, 0x08}, 32},
    {"vcvtdq2pd (%rax){1to8}, %zmm1", {0x62, 0xf1, 0x7e, 0x58, 0xe6, 0x08}, 4},
    {"vpconflictd (%rax), %zmm1", {0x62, 0xf2, 0x7d, 0x48, 0xc4, 0x08}, 64},
    {"vpabsq (%rax){1to8}, %zmm1", {0x62, 0xf2, 0xfd, 0x58, 0x1f, 0x08}, 8},
    {"vrcp14ss (%rax), %xmm2, %xmm1", {0x62, 0xf2, 0x6d, 0x08, 0x4d, 0x08}, 4},
    {"vrsqrt14pd (%rax), %zmm1", {0x62, 0xf2, 0xfd, 0x48, 0x4e, 0x08}, 64},
    {"vfpclassss $1, (%rax), %k1",
     {0x62, 0xf3, 0x7d, 0x08, 0x67, 0x08, 0x01},
     4},
    {"vpblendmd (%rax), %zmm2, %zmm1",
     {0x62, 0xf2, 0x6d, 0x48, 0x64, 0x08},
     64},
    {"vpermd (%rax), %zmm2, %zmm1", {0x62, 0xf2, 0x6d, 0x48, 0x36, 0x08}, 64},
    {"vpternlogd $0x96, (%rax), %zmm2, %zmm1",
     {0x62, 0xf3, 0x6d, 0x48, 0x25, 0x08, 0x96},
     64},
    {"vpmullq (%rax), %zmm2, %zmm1", {0x62, 0xf2, 0xed, 0x48, 0x40, 0x08}, 64},
    {"vpcmpequb (%rax), %zmm2, %k1",
     {0x62, 0xf3, 0x6d, 0x48, 0x3e, 0x08, 0x00},
     64},
    {"vunpcklps (%rax){1to16}, %zmm2, %zmm1",
     {0x62, 0xf1, 0x6c, 0x58, 0x14, 0x08},
     4},
};

bool isMaskedAccess(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs)
    return false;
  switch (static_cast<Intrinsic>(Op.Inputs[0].Offset)) {
  case Intrinsic::MaskedLoadB:
  case Intrinsic::MaskedLoadW:
  case Intrinsic::MaskedLoadD:
  case Intrinsic::MaskedLoadQ:
    return true;
  default:
    return false;
  }
}

} // namespace

TEST(X86EVEXUnmaskedMemory, LoadsTheTupleOnce) {
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  for (const Form &F : Forms) {
    SCOPED_TRACE(F.Name);
    DecodedInsn Insn{};
    ASSERT_EQ(
        Dec.decodeOneForLift(F.Bytes.data(), F.Bytes.size(), 0x1000, Insn),
        static_cast<int>(F.Bytes.size()));
    std::vector<LowOp> Ops;
    ASSERT_NO_THROW(Dec.liftToLow(Insn, Ops));
    std::vector<uint16_t> Sizes;
    for (const LowOp &Op : Ops) {
      EXPECT_FALSE(isMaskedAccess(Op));
      if (Op.Opcode == NdOp::LOAD)
        Sizes.push_back(Op.Output.Size);
    }
    EXPECT_EQ(Sizes, std::vector<uint16_t>{F.Size});
  }
}
