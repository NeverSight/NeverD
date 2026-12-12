//===- AArch64_NativeDecodeParityFPTests.cpp - scalar floating point parity -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64_NativeDecodeParityTestsDetail.h"
#include "gtest/gtest.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/NdOpEmulator.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/support/BinaryEncoding.h"

#include <bit>

namespace {

using namespace neverd;
using namespace neverd::a64_parity_test;

TEST_F(A64NativeParity, ScalableStateTransfers) {
  for (uint32_t Base : {0x85800000u, 0xe5800000u}) {
    for (unsigned Imm : {0u, 1u, 7u, 8u, 255u, 256u, 511u}) {
      const uint32_t Offset = ((Imm >> 3) << 16) | ((Imm & 7) << 10);
      expectNative(Base | Offset | 0x3efu);  // P15, SP
      expectNative(Base | Offset | 0x43ffu); // Z31, SP
    }
    cs_insn Native{};
    cs_detail Detail{};
    EXPECT_FALSE(a64native::tryDecode(Base | 16u, kParityOutcomeAddress, Native,
                                      Detail));
  }
  for (unsigned P = 0; P < 16; ++P) {
    expectNative(0x2518e400u | P);
    expectNative(0x2519f000u | P);
    expectNative(0x25289000u | (P << 5));
  }
  for (unsigned Imm = 0; Imm < 64; ++Imm)
    expectNative(0x04bf5001u | (Imm << 5));
}

TEST_F(A64NativeParity, MatrixTransfersRetainTheirOperandClass) {
  const auto Check = [&](uint32_t Word, unsigned Rn, unsigned Selector) {
    SCOPED_TRACE(Word);
    expectNative(Word);
    cs_insn Insn{};
    cs_detail Detail{};
    ASSERT_TRUE(
        a64native::tryDecode(Word, kParityOutcomeAddress, Insn, Detail));
    const bool Table = Selector == 0;
    ASSERT_EQ(Detail.aarch64.operands[0].type,
              Table ? AARCH64_OP_REG : AARCH64_OP_SME);
    std::vector<LowOp> Ops;
    ASSERT_NO_THROW(nativeLift(Word, kParityOutcomeAddress, Insn, Ops));
    ASSERT_EQ(Ops.size(), 1u);
    const auto &Op = Ops.front();
    ASSERT_EQ(Op.Opcode, NdOp::INTRINSIC);
    ASSERT_EQ(Op.NumInputs, Table ? 3u : 4u);
    EXPECT_EQ(Op.Inputs[0].Offset,
              static_cast<unsigned>(Intrinsic::A64_SmeStateTransfer));
    EXPECT_EQ(Op.Inputs[1], NdVar::scalar(Word, 4));
    EXPECT_EQ(Op.Inputs[2], NdVar::reg(Rn == 31 ? a64reg::SP : Rn * 8, 8));
    if (!Table)
      EXPECT_EQ(Op.Inputs[3], NdVar::reg(Selector * 8, 4));
  };
  for (uint32_t Base : {0xe1000000u, 0xe1200000u})
    for (unsigned Rn = 0; Rn < 32; ++Rn) {
      Check(Base | 0x1f8000u | (Rn << 5), Rn, 0); // ZT0
      for (unsigned Slice = 0; Slice < 4; ++Slice)
        for (unsigned Offset = 0; Offset < 16; ++Offset)
          Check(Base | (Slice << 13) | (Rn << 5) | Offset, Rn, 12 + Slice);
    }
}

TEST_F(A64NativeParity, SHA3UsesEveryInputAndRotatesWithinLanes) {
  constexpr uint64_t A[] = {0x8000000000000001ULL, 0x3436353029305832ULL};
  constexpr uint64_t B[] = {0x7312041939072279ULL, 0x8000000000000002ULL};
  constexpr uint64_t C[] = {0xf5f6f7f8f9fafbfcULL, 0xc2c4c6c8caccced0ULL};
  const auto Check = [&](uint32_t Word, uint64_t Lo, uint64_t Hi) {
    SCOPED_TRACE(Word);
    expectNative(Word);
    std::vector<LowOp> Ops;
    ASSERT_TRUE(O.lift(Word, kParityOutcomeAddress, Ops));
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    NdOpEmulator Emu(Img);
    unsigned Register = 1;
    for (auto *Lanes : {A, B, C}) {
      uint8_t Bytes[16];
      writeLE<uint64_t>(Bytes, Lanes[0]);
      writeLE<uint64_t>(Bytes + 8, Lanes[1]);
      Emu.setRegisterBytes(a64reg::V(Register++), Bytes);
    }
    for (const LowOp &Op : Ops)
      ASSERT_TRUE(Emu.step(Op));
    const auto Output = Emu.getRegisterBytes(a64reg::V(Word & 31));
    ASSERT_TRUE(Output && Output->size() == 16);
    EXPECT_EQ(readLE<uint64_t>(Output->data()), Lo);
    EXPECT_EQ(readLE<uint64_t>(Output->data() + 8), Hi);
  };
  // Overlap each destination with a different input.
  Check(0xce020c23u, A[0] ^ B[0] ^ C[0], A[1] ^ B[1] ^ C[1]);
  Check(0xce628c22u, A[0] ^ std::rotl(B[0], 1), A[1] ^ std::rotl(B[1], 1));
  for (unsigned N = 0; N != 64; ++N)
    Check(0xce820021u | (N << 10), std::rotr(A[0] ^ B[0], N),
          std::rotr(A[1] ^ B[1], N));
}

TEST_F(A64NativeParity, VectorCryptoAndPermutations) {
  for (uint32_t Word :
       {0x5e0400ecu, 0x5e0411acu, 0x5e0421acu, 0x5e08316au, 0x5e28098du,
        0x5e281909u, 0xce608423u, 0xce65898du, 0xce6780c0u, 0xcec08193u,
        0x0e20e0c6u, 0x4ee0e0c0u, 0x4ed02801u, 0x4ed06802u, 0x4e200842u,
        0x6e2058c6u, 0x6e288cc6u, 0x6eeb1cc5u, 0x4e31a8c0u, 0x0e012c00u})
    expectNative(Word);
}

TEST_F(A64NativeParity, ReplicateListsAndDestructiveImmediates) {
  for (uint32_t Q : {0u, 1u << 30}) {
    for (unsigned Size = 0; Size != 4; ++Size) {
      for (uint32_t Base : {0x0d40c01fu, 0x0d60c01fu, 0x0d40e01fu, 0x0d60e01fu})
        for (uint32_t Post : {0u, 0x00820000u, 0x009f0000u})
          expectNative(Base | Q | (Size << 10) | Post);
      if (Q || Size != 3)
        expectNative(0x2e228420u | Q | (Size << 22)); // SUB
    }
    for (unsigned Mode = 1; Mode < 12; Mode += 2)
      expectNative(0x0f000420u | (Mode << 12) | Q); // ORR (immediate)
    for (uint32_t Base : {0x2e229c20u, 0x2e621c20u, 0x2ea21c20u})
      expectNative(Base | Q); // PMUL, BSL, BIT
  }
  expectNative(0xce3623f4u); // BCAX
}

TEST_F(A64NativeParity, VectorOperandsAndWriteback) {
  // AES and SHA scalar Q vs vector, long products with and without an
  // indexed lane, destructive inserts and the ORR-as-MOV alias.
  for (uint32_t Word :
       {0x4e284821u, 0x4e285820u, 0x4e286820u, 0x4e287820u, 0x5e024020u,
        0x5e025020u, 0x5e282820u, 0x5e026020u, 0x2f702821u, 0x2fa52821u,
        0x2f87a9d7u, 0x6ea081d3u, 0x6ea6c213u, 0x6e180421u, 0x4e181c21u,
        0x4e183c21u, 0x0e043c21u, 0x5e180421u, 0x4e040c21u, 0x4e0c0421u,
        0x4ea11c20u, 0x4e221c20u, 0x6e221c20u, 0x4e228420u, 0x4ee2bc20u,
        0x4e823820u, 0x4e827820u, 0x4e821820u, 0x4e0263e0u, 0x4e0273e0u,
        0x6e024020u, 0x6e200820u, 0x0ea12820u, 0x0f000420u, 0x6f07e7e0u,
        0x2f07779bu, 0x6f390486u, 0x4f410488u, 0x4f2c5481u, 0x6f395486u,
        0x6f2c4481u, 0x0f2686beu})
    expectNative(Word);

  // Consecutive lists wrap from V31 to V0. Distinguish a register
  // post-index from its implicit byte count and from no writeback.
  for (uint32_t Word :
       {0x4c40681fu, 0x4cdf781fu, 0x4cc3205fu, 0x0cdf701fu, 0x4c9f7a1fu,
        0x4d60e81fu, 0x4dffe81fu, 0x0d00801fu, 0x0dbfa01fu})
    expectNative(Word);

  cs_insn Native{};
  cs_detail Detail{};
  for (uint32_t Word :
       {0x0ee08420u, 0x0e080400u, 0x0d00881au, 0x4c417000u, 0x2e004020u})
    EXPECT_FALSE(
        a64native::tryDecode(Word, kParityOutcomeAddress, Native, Detail));
}

// FMOV scalar: register (Vd,Vn), general (GPR<->FP), and the 8-bit scalar
// immediate, over ptype (S/D/H + the UNALLOCATED 10), the rmode/opcode selector
// (top-half rmode!=0 declined) and every imm8 for the immediate form.
TEST_F(A64NativeParity, FmovScalarSweep) {
  const va_t A = 0xF00000;
  // Register + general: sweep M(sf), ptype, rmode, opcode, and reg fields.
  for (uint32_t M = 0; M < 2; ++M)
    for (uint32_t Ptype = 0; Ptype < 4; ++Ptype)
      for (uint32_t Rmode = 0; Rmode < 4; ++Rmode)
        for (uint32_t Opcode = 0; Opcode < 8; ++Opcode)
          for (uint32_t Rn : {0u, 1u, 31u})
            for (uint32_t Rd : {0u, 2u, 31u}) {
              uint32_t W = (M << 31) | (0x1Eu << 24) | (Ptype << 22) |
                           (1u << 21) | (Rmode << 19) | (Opcode << 16) |
                           (Rn << 5) | Rd;
              std::string D = checkOne(O, W, A);
              EXPECT_TRUE(D.empty()) << D;
            }
  // FP data-processing 1-source (opcode(20:15)==0, bits[14:10]==0b10000) hits
  // the FMOV-register form; sweep ptype and registers.
  for (uint32_t Ptype = 0; Ptype < 4; ++Ptype)
    for (uint32_t Rn = 0; Rn < 32; ++Rn)
      for (uint32_t Rd : {0u, 31u}) {
        uint32_t W = (0x1Eu << 24) | (Ptype << 22) | (1u << 21) | (0x10u << 10) |
                     (Rn << 5) | Rd;
        std::string D = checkOne(O, W, A);
        EXPECT_TRUE(D.empty()) << D;
      }
  // Scalar immediate: ptype x every imm8 x a couple of Rd (+ a nonzero imm5
  // field, which must be declined).
  for (uint32_t Ptype = 0; Ptype < 4; ++Ptype)
    for (uint32_t Imm8 = 0; Imm8 < 256; ++Imm8)
      for (uint32_t Imm5 : {0u, 1u})
        for (uint32_t Rd : {0u, 5u, 31u}) {
          uint32_t W = (0x1Eu << 24) | (Ptype << 22) | (1u << 21) |
                       (Imm8 << 13) | (0x4u << 10) | (Imm5 << 5) | Rd;
          std::string D = checkOne(O, W, A);
          EXPECT_TRUE(D.empty()) << D;
        }
}
// Scalar FP data-processing: 1-source (FABS/FNEG/FSQRT/FCVT), 2-source
// (FMUL/FDIV/FADD/FSUB/FMAX/FMIN/FMAXNM/FMINNM/FNMUL), and FCMP/FCMPE (register
// and zero forms) across ptype (S/D/H + the UNALLOCATED 10) and the opcode
// fields, so every taken/declined boundary is lifted both ways.
TEST_F(A64NativeParity, FpScalarDataProcSweep) {
  const va_t A = 0xF80000;
  for (uint32_t Ptype = 0; Ptype < 4; ++Ptype) {
    // 1-source: opcode(20:15) 0..0x0F covers FMOV/FABS/FNEG/FSQRT + the FCVT
    // targets (0001TT) and some FRINT declines.
    for (uint32_t Opcode = 0; Opcode < 0x10; ++Opcode)
      for (uint32_t Rn : {0u, 31u})
        for (uint32_t Rd : {0u, 31u}) {
          uint32_t W = (0x1Eu << 24) | (Ptype << 22) | (1u << 21) |
                       (Opcode << 15) | (0x10u << 10) | (Rn << 5) | Rd;
          EXPECT_TRUE(checkOne(O, W, A).empty());
        }
    // 2-source: opcode(15:12) 0..0x0F (9..15 declined).
    for (uint32_t Opcode = 0; Opcode < 0x10; ++Opcode)
      for (uint32_t Rm : {1u, 31u})
        for (uint32_t Rn : {2u, 31u}) {
          uint32_t W = (0x1Eu << 24) | (Ptype << 22) | (1u << 21) | (Rm << 16) |
                       (Opcode << 12) | (2u << 10) | (Rn << 5) | 0u;
          EXPECT_TRUE(checkOne(O, W, A).empty());
        }
    // FP compare: op(15:14) x opcode2(4:0) x Rm x Rn.
    for (uint32_t Op = 0; Op < 2; ++Op)
      for (uint32_t Opcode2 = 0; Opcode2 < 0x20; ++Opcode2)
        for (uint32_t Rm : {0u, 2u})
          for (uint32_t Rn : {0u, 3u}) {
            uint32_t W = (0x1Eu << 24) | (Ptype << 22) | (1u << 21) |
                         (Rm << 16) | (Op << 14) | (0x8u << 10) | (Rn << 5) |
                         Opcode2;
            EXPECT_TRUE(checkOne(O, W, A).empty());
          }
  }
}

TEST_F(A64NativeParity, FpZeroCompareUsesRegisterWidth) {
  for (const auto &[Ptype, Bytes] :
       {std::pair{0U, 4U}, std::pair{1U, 8U}, std::pair{3U, 2U}}) {
    for (bool Signaling : {false, true}) {
      for (unsigned Register : {0U, 31U}) {
        const uint32_t Word =
            0x1e202008 | (Ptype << 22) | (Register << 5) | (Signaling ? 16 : 0);
        SCOPED_TRACE(Word);
        cs_insn Insn{};
        cs_detail Detail{};
        ASSERT_TRUE(a64native::tryDecode(Word, 0x1000, Insn, Detail));
        std::vector<LowOp> CapstoneOps;
        ASSERT_TRUE(O.lift(Word, 0x1000, CapstoneOps));
        // The current decoders use XZR. Decoded clients can supply a numeric
        // zero too; all three representations have the same floating width.
        for (unsigned Representation = 0; Representation < 3;
             ++Representation) {
          auto &Right = Detail.aarch64.operands[1];
          if (Representation == 0) {
            Right.type = AARCH64_OP_REG;
            Right.reg = AARCH64_REG_XZR;
          } else if (Representation == 1) {
            Right.type = AARCH64_OP_FP;
            Detail.aarch64.operands[1].fp = 0.0;
          } else {
            Right.type = AARCH64_OP_IMM;
            Right.imm = 0;
          }
          std::vector<LowOp> Ops;
          nativeLift(Word, 0x1000, Insn, Ops);
          ASSERT_EQ(Ops.size(), CapstoneOps.size());
          EXPECT_TRUE(
              std::equal(Ops.begin(), Ops.end(), CapstoneOps.begin(), lowOpEq));
          unsigned Comparisons = 0;
          for (const auto &Op : Ops) {
            if (Op.Opcode != NdOp::FLOAT_EQUAL && Op.Opcode != NdOp::FLOAT_LESS)
              continue;
            ++Comparisons;
            ASSERT_EQ(Op.NumInputs, 2U);
            EXPECT_EQ(Op.Inputs[0].Size, Bytes);
            EXPECT_EQ(Op.Inputs[1].Size, Bytes);
            const auto &Zero =
                Op.Inputs[0].isConst() ? Op.Inputs[0] : Op.Inputs[1];
            EXPECT_TRUE(Zero.isConst());
            EXPECT_EQ(Zero.Offset, 0U);
          }
          EXPECT_EQ(Comparisons, 3U);
        }
      }
    }
  }
}

} // namespace
