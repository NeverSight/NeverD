//===- AArch64_NativeDecodeParityControlTests.cpp - control flow and condition parity -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "AArch64_NativeDecodeParityTestsDetail.h"

namespace {

using namespace neverd;
using namespace neverd::a64_parity_test;

// Alias identity is observable even when two HINTs lift to the same LowIR.
// Compare the live operands with full decoding, including the BTI landing kind.
TEST_F(A64NativeParity, HintAliasIdentityAndLift) {
  Decoder Reference;
  ASSERT_TRUE(Reference.init(Arch::AArch64));
  cs_insn Native{};
  cs_detail Detail{};
  for (unsigned Imm = 0; Imm < 128; ++Imm) {
    SCOPED_TRACE(Imm);
    const uint32_t Word = 0xd503201fu | (Imm << 5);
    const bool Accepted =
        a64native::tryDecode(Word, kParityOutcomeAddress, Native, Detail);
    // NOP, PAuth prologue/epilogue and all four BTI forms are hot paths.
    if (Imm <= 5 || (Imm >= 16 && Imm <= 18) || Imm == 20 || Imm == 22 ||
        Imm == 25 || Imm == 29 || Imm == 32 || Imm == 34 || Imm == 36 ||
        Imm == 38)
      ASSERT_TRUE(Accepted);
    if (!Accepted)
      continue;

    DecodedInsn Full;
    ASSERT_EQ(Reference.decodeOne(Native.bytes, Native.size,
                                  kParityOutcomeAddress, Full),
              4);
    ASSERT_EQ(Full.Id, Native.id);
    ASSERT_EQ(Full.Raw->is_alias, Native.is_alias);
    EXPECT_EQ(Full.Raw->alias_id, Native.alias_id);
    const auto &Expected = Full.Raw->detail->aarch64;
    ASSERT_EQ(Expected.op_count, Detail.aarch64.op_count);
    if (Expected.op_count) {
      const auto &Op = Detail.aarch64.operands[0];
      ASSERT_EQ(Expected.operands[0].type, Op.type);
      ASSERT_EQ(Expected.operands[0].sysop.sub_type, Op.sysop.sub_type);
      EXPECT_EQ(Expected.operands[0].sysop.alias.raw_val,
                Op.sysop.alias.raw_val);
    }
    EXPECT_EQ(checkOneReuse(O, Native, Detail, Word, kParityOutcomeAddress),
              "");
  }
}

TEST_F(A64NativeParity, SystemStateBarriersAndExceptions) {
  for (uint32_t Read : {0u, 1u << 21})
    for (uint32_t Field :
         {0x8000u, 0xc684u, 0xda10u, 0xda20u, 0xda21u, 0xdce3u, 0xffffu})
      for (uint32_t Rt : {0u, 29u, 30u, 31u})
        expectNative(0xd5100000u | Read | (Field << 5) | Rt);
  for (uint32_t Base : {0xd503309fu, 0xd50330bfu, 0xd50330dfu, 0xd50340dfu,
                        0xd50340ffu, 0xd500409fu})
    for (unsigned CRm = 0; CRm < 16; ++CRm)
      expectNative(Base | (CRm << 8));
  for (uint32_t Word : {0xd50b7a20u, 0xd508711fu, 0xd5087801u, 0xd508831fu,
                        0xd50883e2u, 0xd50330ffu, 0xd69f03e0u})
    expectNative(Word);
  for (unsigned Imm : {0u, 1u, 0x800u, 0xffffu}) {
    expectNative(Imm); // UDF uses bits [15:0].
    for (uint32_t Base : {0xd4000001u, 0xd4000002u, 0xd4000003u, 0xd4200000u})
      expectNative(Base | (Imm << 5));
  }
}

TEST_F(A64NativeParity, ExtendedSystemAndRegisterAliases) {
  for (uint32_t Word :
       {0xd50320dfu, 0xd503227fu, 0xd503427fu, 0xd503457fu, 0xd503467fu,
        0xd503477fu, 0xd503101fu, 0xd503103fu, 0xd509729fu, 0xd50972bfu,
        0xd508c01fu, 0xd508c109u, 0xd528c313u, 0x04bf5820u, 0x9adf33ffu,
        0xb34023e1u, 0xb34a13e0u, 0xeb4003ffu, 0x6b8003ffu})
    expectNative(Word);
}

TEST_F(A64NativeParity, CarryAndTwoSourceVariants) {
  for (unsigned Op = 0; Op < 8; ++Op)
    for (uint32_t Regs : {0x20020u, 0x1f03e1u, 0x303ffu})
      expectNative(0x1a000000u | (Op << 29) | Regs);
  for (unsigned Op = 0; Op < 8; ++Op)
    expectNative(0x1ac24020u | (Op << 10) | ((Op & 3) == 3 ? 1u << 31 : 0));
  for (uint32_t Word : {0xeb0103ffu, 0x6b827fffu, 0x9adf13ffu, 0x9ac213e1u})
    expectNative(Word);
}

// Control flow: B/BL immediate range, B.cond over every condition (+ the BC.cond
// decline), CBZ/CBNZ, TBZ/TBNZ over the bit-position range, and RET/BR/BLR over
// the register field.
TEST_F(A64NativeParity, ControlFlowSweep) {
  const va_t A = 0x800000;
  const uint32_t Imm26[] = {0u, 1u, 0x21u, 0x1FFFFFFu, 0x2000000u, 0x3FFFFFFu};
  for (uint32_t Imm : Imm26) {
    EXPECT_TRUE(checkOne(O, 0x14000000u | (Imm & 0x3FFFFFF), A).empty());
    EXPECT_TRUE(checkOne(O, 0x94000000u | (Imm & 0x3FFFFFF), A).empty());
  }
  // B.cond / BC.cond across cond (bits[3:0]) and o0 (bit4).
  for (uint32_t Cond = 0; Cond < 16; ++Cond)
    for (uint32_t O0 = 0; O0 < 2; ++O0)
      for (uint32_t Imm19 : {0u, 1u, 0x3FFFFu, 0x7FFFFu}) {
        uint32_t W = 0x54000000u | ((Imm19 & 0x7FFFF) << 5) | (O0 << 4) | Cond;
        EXPECT_TRUE(checkOne(O, W, A).empty());
      }
  // CBZ/CBNZ (sf, op) x register x imm19 samples.
  for (uint32_t Sf = 0; Sf < 2; ++Sf)
    for (uint32_t Op = 0; Op < 2; ++Op)
      for (uint32_t Rt : {0u, 1u, 31u})
        for (uint32_t Imm19 : {0u, 1u, 0x7FFFFu}) {
          uint32_t W = (Sf << 31) | 0x34000000u | (Op << 24) |
                       ((Imm19 & 0x7FFFF) << 5) | Rt;
          EXPECT_TRUE(checkOne(O, W, A).empty());
        }
  // TBZ/TBNZ (b5, op) x bit-low x register x imm14 samples.
  for (uint32_t B5 = 0; B5 < 2; ++B5)
    for (uint32_t Op = 0; Op < 2; ++Op)
      for (uint32_t B40 = 0; B40 < 32; B40 += 7)
        for (uint32_t Rt : {0u, 31u})
          for (uint32_t Imm14 : {0u, 1u, 0x3FFFu}) {
            uint32_t W = (B5 << 31) | 0x36000000u | (Op << 24) | (B40 << 19) |
                         ((Imm14 & 0x3FFF) << 5) | Rt;
            EXPECT_TRUE(checkOne(O, W, A).empty());
          }
  // RET/BR/BLR over Rn.
  for (uint32_t Rn = 0; Rn < 32; ++Rn) {
    EXPECT_TRUE(checkOne(O, 0xD65F0000u | (Rn << 5), A).empty());
    EXPECT_TRUE(checkOne(O, 0xD61F0000u | (Rn << 5), A).empty());
    EXPECT_TRUE(checkOne(O, 0xD63F0000u | (Rn << 5), A).empty());
  }
}
// Conditional compare (CCMP/CCMN, register and immediate) over sf/op/o2 x cond
// x Rn/Rm/imm5 x nzcv, plus the reserved o3/o1 bits (must be declined).
TEST_F(A64NativeParity, CondCompareSweep) {
  const va_t A = 0xC80000;
  for (uint32_t Sf = 0; Sf < 2; ++Sf)
    for (uint32_t Op = 0; Op < 2; ++Op)
      for (uint32_t O2 = 0; O2 < 2; ++O2)     // reg / imm form
        for (uint32_t O3 = 0; O3 < 2; ++O3)   // reserved bit10
          for (uint32_t O1 = 0; O1 < 2; ++O1) // reserved bit4
            for (uint32_t Cond = 0; Cond < 16; ++Cond)
              for (uint32_t RmImm : {0u, 5u, 31u})
                for (uint32_t Rn : {0u, 31u})
                  for (uint32_t Nzcv : {0u, 0xFu}) {
                    uint32_t W = (Sf << 31) | (Op << 30) | (1u << 29) |
                                 (0xD2u << 21) | (RmImm << 16) | (Cond << 12) |
                                 (O2 << 11) | (O3 << 10) | (Rn << 5) | (O1 << 4) |
                                 Nzcv;
                    std::string D = checkOne(O, W, A);
                    EXPECT_TRUE(D.empty()) << D;
                  }
}

// BRK #imm16 over a range of immediates (id-only lift, but the strict-subset
// and single-operand detail are still locked).
TEST_F(A64NativeParity, BrkSweep) {
  const va_t A = 0xD80000;
  for (uint32_t Imm : {0u, 1u, 0x100u, 0x800u, 0xDEADu, 0xFFFFu}) {
    expectNative(0xd4400000u | (Imm << 5)); // HLT, including #0 and #0xffff
    uint32_t W = 0xD4200000u | (Imm << 5);
    std::string D = checkOne(O, W, A);
    EXPECT_TRUE(D.empty()) << D;
  }
}

} // namespace
