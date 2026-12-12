//===- AArch64_NativeDecodeParityLoadStoreTests.cpp - load/store parity -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "AArch64_NativeDecodeParityTestsDetail.h"

namespace {

using namespace neverd;
using namespace neverd::a64_parity_test;

TEST_F(A64NativeParity, OrderedGprTransfers) {
  cs_insn Native{};
  cs_detail Detail{};
  // LDAR, STLR and LDAPR have no displacement or writeback. Exercise every
  // Rn/Rt combination, including SP, ZR, register overlap and the W/X views.
  for (uint32_t Base : {0x08dffc00u, 0x089ffc00u, 0x38bfc000u})
    for (unsigned Size = 0; Size != 4; ++Size)
      for (unsigned Regs = 0; Regs != 1024; ++Regs) {
        const uint32_t Word = Base | (Size << 30) | Regs;
        const bool Accepted =
            a64native::tryDecode(Word, kParityOutcomeAddress, Native, Detail);
        ASSERT_TRUE(Accepted) << std::hex << Word;
        EXPECT_FALSE(Detail.writeback);
        ASSERT_EQ(checkOneReuse(O, Native, Detail, Word, kParityOutcomeAddress),
                  "");
      }
}

TEST_F(A64NativeParity, ExclusiveAndLSEOperands) {
  for (unsigned Size = 0; Size < 4; ++Size) {
    const uint32_t Width = Size << 30;
    for (uint32_t Base : {0x085f7c00u, 0x08047c00u})
      for (uint32_t Order : {0u, 0x8000u})
        expectNative(Width | Base | Order | 0x3e1u);
    for (unsigned Order = 0; Order < 4; ++Order) {
      // Cross all ordering suffixes with Rt=ZR: acquire operations and
      // SWP retain their result operand, unlike the ST* aliases.
      for (unsigned Op = 0; Op <= 8; ++Op)
        for (uint32_t Regs : {0x10021u, 0x203ffu})
          expectNative(0x38200000u | Width | (Op << 12) | (Order << 22) | Regs);
      const uint32_t AR = ((Order >> 1) << 22) | ((Order & 1) << 15);
      expectNative(0x08a27fe1u | Width | AR); // CAS
      if (Size < 2)
        expectNative(0x083e7fe2u | Width | AR); // CASP, ending in ZR
    }
  }
  for (uint32_t Word : {0x887f0be1u, 0xc87f8be1u, 0x88240be1u, 0xc8248be1u,
                        0xd503305fu, 0xd5033f5fu})
    expectNative(Word);

  cs_insn Native{};
  cs_detail Detail{};
  // Noncanonical LDAPR, odd CASP pairs, and overlapping LDXP results.
  for (uint32_t Word : {0xf83fc000u, 0x48217c82u, 0x48207c83u, 0xc87f0020u})
    EXPECT_FALSE(
        a64native::tryDecode(Word, kParityOutcomeAddress, Native, Detail));
}

TEST_F(A64NativeParity, MemoryOperationPhasesAndOverlap) {
  // All valid copy and set phases, with distinct pointer/count registers.
  for (uint32_t Phase = 0; Phase < 3; ++Phase) {
    for (uint32_t Options = 0; Options < 16; ++Options)
      for (uint32_t Base : {0x19010440u, 0x1d010440u})
        expectNative(Base | (Phase << 22) | (Options << 12));
    for (uint32_t Options = 0; Options < 4; ++Options)
      expectNative(0x19df0420u | (Phase << 14) | (Options << 12));
  }
  cs_insn Native{};
  cs_detail Detail{};
  for (uint32_t Word : {0x1d010441u, 0x1d010420u, 0x19c00420u, 0x19df07e0u})
    EXPECT_FALSE(
        a64native::tryDecode(Word, kParityOutcomeAddress, Native, Detail));
  // LDTR with the same Rn/Rt has a decoder soft failure for L=1 but
  // no base writeback. Compare both the flag and the actual load.
  for (uint32_t Word : {0x38400821u, 0x38800821u, 0x38c00821u, 0x78400821u,
                        0xb8400821u, 0xf8400821u, 0xf8400bffu, 0xd91f1fffu,
                        0xf89ff0e0u, 0xf8a16840u, 0xf8a1f840u})
    expectNative(Word);
}

TEST_F(A64NativeParity, LiteralUnprivilegedAndTagTransfers) {
  cs_insn Insn{};
  cs_detail Detail{};
  EXPECT_FALSE(
      a64native::tryDecode(0xdc000011u, kParityOutcomeAddress, Insn, Detail));
  for (uint32_t Base : {0x18000000u, 0x58000000u, 0x98000000u, 0xd8000000u,
                        0x1c000000u, 0x5c000000u, 0x9c000000u})
    for (uint32_t Imm : {1u, 0x3ffffu, 0x40000u, 0x7ffffu})
      expectNative(Base | (Imm << 5) | 17u, 0xffffffc010000000ULL);
  for (unsigned Hint = 0; Hint < 32; ++Hint)
    for (uint32_t Base : {0xf98003e0u, 0xf9bfffe0u})
      expectNative(Base | Hint);
  for (uint32_t Base :
       {0x38000841u, 0x38400841u, 0x38800841u, 0x78c00841u, 0xb8800841u,
        0xf8400841u, 0xd9201441u, 0xd9600041u, 0xd9600c41u, 0xd9e00441u})
    for (unsigned Imm : {0u, 255u, 256u, 511u})
      expectNative(Base | (Imm << 12));
  for (uint32_t Word :
       {0x283f0be1u, 0xa8400be1u, 0x697f0be1u, 0xd9a0003fu, 0xd9e00021u})
    expectNative(Word);
}

// Load/store register (unsigned immediate offset): all size x opc combinations
// (covering the byte/half/word/dword widths, the sign-extending loads, and the
// PRFM and unallocated slots), crossed with base/transfer register and
// scaled-displacement samples.  V==1 (FP/SIMD) has a separate sweep.
TEST_F(A64NativeParity, LoadStoreUImmSweep) {
  const va_t A = 0x700000;
  const uint32_t Imm12Samples[] = {0u, 1u, 2u, 8u, 0x555u, 0xFFFu};
  for (uint32_t Size = 0; Size < 4; ++Size)
    for (uint32_t Opc = 0; Opc < 4; ++Opc)
      for (uint32_t Rt : {0u, 1u, 30u, 31u})
        for (uint32_t Rn : {0u, 9u, 31u})
          for (uint32_t Imm : Imm12Samples) {
            uint32_t W = (Size << 30) | 0x39000000u | (Opc << 22) |
                         ((Imm & 0xFFF) << 10) | (Rn << 5) | Rt;
            std::string D = checkOne(O, W, A);
            EXPECT_TRUE(D.empty()) << D;
          }
}
// Load/store pair: opc (32/64/LDPSW/reserved) x addressing mode x
// load-store x register x signed imm7 samples.
TEST_F(A64NativeParity, LoadStorePairSweep) {
  const va_t A = 0x900000;
  const uint32_t Imm7[] = {0u, 1u, 2u, 0x3Fu, 0x40u, 0x7Eu, 0x7Fu};
  for (uint32_t Opc = 0; Opc < 4; ++Opc)
    for (uint32_t Mode = 0; Mode < 4; ++Mode) // 0=STNP/LDNP,1,2,3
      for (uint32_t L = 0; L < 2; ++L)
        for (uint32_t Rt : {0u, 1u, 31u})
          for (uint32_t Rt2 : {2u, 30u})
            for (uint32_t Rn : {0u, 31u})
              for (uint32_t Imm : Imm7) {
                uint32_t W = (Opc << 30) | (0x5u << 27) | (Mode << 23) |
                             (L << 22) | ((Imm & 0x7F) << 15) | (Rt2 << 10) |
                             (Rn << 5) | Rt;
                std::string D = checkOne(O, W, A);
                EXPECT_TRUE(D.empty()) << D;
              }
}
// FP/SIMD load/store (unsigned immediate offset): size x opc (covering the
// B/H/S/D scalar widths, the Q form, load/store, and the declined size!=0 Q
// slots) x transfer register x displacement.
TEST_F(A64NativeParity, FpLoadStoreSweep) {
  const va_t A = 0xD00000;
  const uint32_t Imm12Samples[] = {0u, 1u, 2u, 8u, 0xFFFu};
  for (uint32_t Size = 0; Size < 4; ++Size)
    for (uint32_t Opc = 0; Opc < 4; ++Opc)
      for (uint32_t Rt : {0u, 1u, 31u})
        for (uint32_t Rn : {0u, 9u, 31u})
          for (uint32_t Imm : Imm12Samples) {
            uint32_t W = (Size << 30) | 0x3D000000u | (Opc << 22) |
                         ((Imm & 0xFFF) << 10) | (Rn << 5) | Rt;
            std::string D = checkOne(O, W, A);
            EXPECT_TRUE(D.empty()) << D;
          }
}
// FP/SIMD load/store register, non-unsigned-offset forms: register-offset,
// unscaled (LDUR/STUR), and pre/post-index, over size x opc (B/H/S/D/Q widths,
// the Q-with-size!=0 declines) x sub-form.
TEST_F(A64NativeParity, FpLoadStoreMiscSweep) {
  const va_t A = 0xE80000;
  // Register offset (bit21==1, [11:10]==10): sweep size, opc, option, S.
  for (uint32_t Size = 0; Size < 4; ++Size)
    for (uint32_t Opc = 0; Opc < 4; ++Opc)
      for (uint32_t Option = 0; Option < 8; ++Option)
        for (uint32_t S = 0; S < 2; ++S)
          for (uint32_t Rt : {0u, 31u}) {
            uint32_t W = (Size << 30) | (0x1Cu << 24) | (Opc << 22) |
                         (1u << 21) | (2u << 16) | (Option << 13) | (S << 12) |
                         (2u << 10) | (1u << 5) | Rt;
            std::string D = checkOne(O, W, A);
            EXPECT_TRUE(D.empty()) << D;
          }
  // Unscaled / pre / post (bit21==0, [11:10] in 00/01/11): sweep size, opc,
  // sub-form, imm9 samples.
  for (uint32_t Size = 0; Size < 4; ++Size)
    for (uint32_t Opc = 0; Opc < 4; ++Opc)
      for (uint32_t Op4 : {0u, 1u, 2u, 3u})
        for (uint32_t Imm9 : {0u, 1u, 0xFFu, 0x100u, 0x1FFu})
          for (uint32_t Rt : {0u, 31u}) {
            uint32_t W = (Size << 30) | (0x1Cu << 24) | (Opc << 22) |
                         ((Imm9 & 0x1FF) << 12) | (Op4 << 10) | (1u << 5) | Rt;
            std::string D = checkOne(O, W, A);
            EXPECT_TRUE(D.empty()) << D;
          }
}

// FP/SIMD load/store pair (S/D/Q) over opc x mode x load-store x imm7 samples.
TEST_F(A64NativeParity, FpLoadStorePairSweep) {
  const va_t A = 0x980000;
  const uint32_t Imm7[] = {0u, 1u, 2u, 0x3Fu, 0x40u, 0x7Eu, 0x7Fu};
  for (uint32_t Opc = 0; Opc < 4; ++Opc)         // 11 declined
    for (uint32_t Mode = 0; Mode < 4; ++Mode)    // 0=STNP/LDNP declined
      for (uint32_t L = 0; L < 2; ++L)
        for (uint32_t Rt : {0u, 31u})
          for (uint32_t Rt2 : {2u, 30u})
            for (uint32_t Rn : {0u, 31u})
              for (uint32_t Imm : Imm7) {
                uint32_t W = (Opc << 30) | (0x5u << 27) | (1u << 26) |
                             (Mode << 23) | (L << 22) | ((Imm & 0x7F) << 15) |
                             (Rt2 << 10) | (Rn << 5) | Rt;
                std::string D = checkOne(O, W, A);
                EXPECT_TRUE(D.empty()) << D;
              }
}

} // namespace
