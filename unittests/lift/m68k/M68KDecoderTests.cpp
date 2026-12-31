//===- M68KDecoderTests.cpp - 68000 physical instruction records ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the base 68000 formats without requiring a Capstone backend.
//===----------------------------------------------------------------------===//

#include "../../../lib/decode/M68K/M68KDecoder.h"
#include "gtest/gtest.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace {
using namespace neverd;

class M68KDecoder : public testing::Test {
protected:
  cs_insn I{};
  cs_detail Detail{};

  void SetUp() override { I.detail = &Detail; }

  bool later(llvm::ArrayRef<uint8_t> Bytes,
             m68k::Core CPU = m68k::Core::M68020) {
    return m68k::decode(Bytes, 0x1000, I, true, CPU);
  }

  bool decode(llvm::ArrayRef<uint8_t> Bytes, uint32_t Address = 0x1000,
              bool Text = true) {
    return m68k::decode(Bytes, Address, I, Text);
  }
};

TEST_F(M68KDecoder, ChecksBothOperandsBeforePublishing) {
  const uint8_t Bytes[] = {0x23, 0xfc, 0x12, 0x34, 0x56,
                           0x78, 0x98, 0x76, 0x54, 0x32};
  ASSERT_TRUE(decode(Bytes));
  EXPECT_EQ(I.id, M68K_INS_MOVE);
  EXPECT_EQ(I.size, sizeof(Bytes));
  EXPECT_STREQ(I.mnemonic, "move.l");
  EXPECT_STREQ(I.op_str, "#$12345678, $98765432.l");
  const auto &D = Detail.m68k;
  ASSERT_EQ(D.op_count, 2);
  EXPECT_EQ(D.operands[0].imm, 0x12345678u);
  EXPECT_EQ(D.operands[1].mem.address, 0x98765432u);
  for (size_t N = 0; N < sizeof(Bytes); ++N) {
    EXPECT_FALSE(decode({Bytes, N})) << N;
    EXPECT_EQ(I.size, 0);
    EXPECT_EQ(I.id, M68K_INS_INVALID);
  }
  EXPECT_FALSE(decode(Bytes, 1));
  EXPECT_FALSE(decode(Bytes, UINT32_MAX - 7));
  EXPECT_TRUE(decode(Bytes, UINT32_MAX - 9));
  I.detail = nullptr;
  EXPECT_FALSE(decode(Bytes));
}

TEST_F(M68KDecoder, KeepsBaseCoreDisplacementsAndRejectsLaterExtensions) {
  ASSERT_TRUE(decode({0x60, 0xff, 0, 0, 0, 2}));
  EXPECT_EQ(I.size, 2);
  EXPECT_EQ(Detail.m68k.operands[0].br_disp.disp, -1);
  EXPECT_STREQ(I.op_str, "$1001");

  ASSERT_TRUE(decode({0x4e, 0xfb, 0x98, 0x80}));
  const auto &Indexed = Detail.m68k.operands[0];
  EXPECT_EQ(Indexed.address_mode, M68K_AM_PCI_INDEX_8_BIT_DISP);
  EXPECT_EQ(Indexed.mem.base_reg, M68K_REG_PC);
  EXPECT_EQ(Indexed.mem.index_reg, M68K_REG_A1);
  EXPECT_EQ(Indexed.mem.index_size, 1);
  EXPECT_EQ(Indexed.mem.disp, -128);
  EXPECT_STREQ(I.op_str, "-128(pc,a1.l)");
  EXPECT_FALSE(decode({0x4e, 0xfb, 0x9a, 0x80})); // scaled
  EXPECT_FALSE(decode({0x4e, 0xfb, 0x99, 0x10})); // full extension
  EXPECT_FALSE(decode({0x4e, 0x74, 0, 2}));       // RTD
}

TEST_F(M68KDecoder, RejectsImpossibleAddressesBeforeLifting) {
  EXPECT_FALSE(decode({0x10, 0x08}));             // MOVE.B A0,D0
  EXPECT_FALSE(decode({0x51, 0x08}));             // SUBQ.B #8,A0
  EXPECT_FALSE(decode({0x50, 0x08}));             // ADDQ.B #8,A0
  EXPECT_FALSE(decode({0x4e, 0x9f}));             // JSR (SP)+
  EXPECT_FALSE(decode({0x08, 0x3c, 0, 1, 0, 1})); // static BTST of immediate
  EXPECT_FALSE(decode({0x4c, 0xe0, 0, 1})); // MOVEM load with predecrement
  EXPECT_FALSE(decode({0x48, 0xd8, 0, 1})); // MOVEM store with postincrement
  EXPECT_TRUE(decode({0x51, 0x48}));        // SUBQ.W #8,A0
  EXPECT_TRUE(decode({0x01, 0x3c, 0, 1}));  // dynamic BTST of immediate
  EXPECT_TRUE(decode({0x4e, 0x90}));        // JSR (A0)
}

TEST_F(M68KDecoder, SignedImmediatesKeepTheirEncodedBits) {
  for (int Value = INT8_MIN; Value <= INT8_MAX; ++Value) {
    const auto Encoded = static_cast<uint8_t>(Value);
    ASSERT_TRUE(decode({0x76, Encoded}));
    ASSERT_EQ(I.id, M68K_INS_MOVEQ);
    EXPECT_EQ(Detail.m68k.operands[0].imm, Encoded);
    EXPECT_EQ(I.op_str, "#" + std::to_string(Value) + ", d3");
  }
  ASSERT_TRUE(decode({0x4e, 0x56, 0xff, 0xf0}));
  EXPECT_STREQ(I.op_str, "a6, #-16");
  EXPECT_EQ(Detail.m68k.operands[1].imm, 0xfff0u);
  ASSERT_TRUE(decode({0x4e, 0x50, 0x80, 0x00}));
  EXPECT_STREQ(I.op_str, "a0, #-32768");
  ASSERT_TRUE(decode({0x00, 0x00, 0x00, 0xff}));
  EXPECT_STREQ(I.op_str, "#$ff, d0");
}

TEST_F(M68KDecoder, NormalizesMasksAndPreservesAddressSideEffects) {
  ASSERT_TRUE(decode({0x48, 0xe7, 0xc0, 0x40}));
  EXPECT_STREQ(I.op_str, "d0/d1/a1, -(a7)");
  const auto &D = Detail.m68k;
  EXPECT_EQ(D.operands[0].register_bits, 0x203u);
  ASSERT_TRUE(decode({0x4c, 0xdf, 0x02, 0x03}));
  EXPECT_EQ(D.operands[1].register_bits, 0x203u);
  EXPECT_STREQ(I.op_str, "(a7)+, d0/d1/a1");
  ASSERT_TRUE(decode({0xdf, 0x0f}));
  EXPECT_EQ(I.id, M68K_INS_ADDX);
  for (const auto &O : llvm::ArrayRef(D.operands).take_front(2)) {
    EXPECT_EQ(O.type, M68K_OP_MEM);
    EXPECT_EQ(O.mem.base_reg, M68K_REG_A7);
    EXPECT_EQ(O.address_mode, M68K_AM_REGI_ADDR_PRE_DEC);
  }
  ASSERT_TRUE(decode({0x08, 0x00, 0, 31}));
  EXPECT_EQ(D.op_size.cpu_size, M68K_CPU_SIZE_LONG);
  ASSERT_TRUE(decode({0x08, 0x10, 0, 31}));
  EXPECT_EQ(D.op_size.cpu_size, M68K_CPU_SIZE_BYTE);
}

TEST_F(M68KDecoder, ReuseDoesNotLeakPrintedOrImplicitOperands) {
  ASSERT_TRUE(decode({0x4e, 0xfb, 0x98, 0x80}));
  I.alias_id = 1;
  I.usesAliasDetails = I.is_alias = I.illegal = true;
  Detail.writeback = true;
  Detail.groups_count = Detail.regs_read_count = Detail.regs_write_count = 1;
  ASSERT_TRUE(decode({0x70, 0xff}, 0x1002, false));
  EXPECT_EQ(I.id, M68K_INS_MOVEQ);
  EXPECT_EQ(I.address, 0x1002u);
  EXPECT_EQ(I.alias_id, 0u);
  EXPECT_FALSE(I.usesAliasDetails || I.is_alias || I.illegal);
  EXPECT_STREQ(I.mnemonic, "");
  EXPECT_STREQ(I.op_str, "");
  EXPECT_FALSE(Detail.writeback);
  EXPECT_EQ(Detail.groups_count, 0);
  EXPECT_EQ(Detail.regs_read_count, 0);
  EXPECT_EQ(Detail.regs_write_count, 0);
  EXPECT_EQ(Detail.m68k.operands[0].imm, 0xffu);
  EXPECT_EQ(Detail.m68k.operands[1].reg, M68K_REG_D0);
}

TEST_F(M68KDecoder, EmulatorLinesKeepTheirWordAndDoNotReadExtensions) {
  std::array<uint8_t, 6> Code = {0, 0, 0x4e, 0x75, 0xff, 0xff};
  for (const auto Line : {0xa000u, 0xf000u}) {
    for (unsigned Word = Line; Word <= Line + 0xfff; ++Word) {
      llvm::support::endian::write16be(Code.data(), Word);
      ASSERT_TRUE(decode(Code, 0x1000, false)) << Word;
      ASSERT_EQ(I.size, 2u);
      ASSERT_EQ(I.id, Line == 0xa000 ? m68k::LineAId : m68k::LineFId);
      ASSERT_EQ(Detail.m68k.op_count, 1);
      const auto &Field = Detail.m68k.operands[0];
      EXPECT_EQ(Field.type, M68K_OP_IMM);
      EXPECT_EQ(Field.imm, Word);
      EXPECT_EQ(Detail.m68k.op_size.cpu_size, M68K_CPU_SIZE_NONE);
      EXPECT_TRUE(decode({Code.data(), 2}, 0xfffffffeu, false));
      EXPECT_FALSE(decode({Code.data(), 1}, 0xfffffffeu, false));
    }
  }
  ASSERT_TRUE(decode({0xa0, 0x01}));
  EXPECT_EQ(I.id, m68k::LineAId);
  EXPECT_STREQ(I.mnemonic, "linea");
  EXPECT_STREQ(I.op_str, "$a001");
  ASSERT_TRUE(decode({0xf2, 0x00, 0, 0}));
  EXPECT_EQ(I.id, m68k::LineFId);
  EXPECT_STREQ(I.mnemonic, "linef");
  EXPECT_STREQ(I.op_str, "$f200");
  ASSERT_TRUE(decode({0x4a, 0xfc}));
  EXPECT_EQ(I.id, M68K_INS_ILLEGAL);
}

TEST_F(M68KDecoder, ProcessorSelectsTheBranchWidthBeforeReadingMoreBytes) {
  for (unsigned CC = 0; CC != 16; ++CC) {
    const uint8_t Code[] = {uint8_t(0x60 | CC), 0xff, 0xff, 0xff, 0xff, 0xfa};
    for (auto CPU : {m68k::Core::M68000, m68k::Core::M68010}) {
      ASSERT_TRUE(m68k::decode(Code, 0x1000, I, true, CPU));
      EXPECT_EQ(I.size, 2u);
      EXPECT_EQ(Detail.m68k.operands[0].br_disp.disp, -1);
      EXPECT_STREQ(I.op_str, "$1001");
    }
    ASSERT_TRUE(later(Code));
    EXPECT_EQ(I.size, 6u);
    EXPECT_EQ(Detail.m68k.operands[0].br_disp.disp, -6);
    EXPECT_EQ(Detail.m68k.operands[0].br_disp.disp_size, 4);
    EXPECT_STREQ(I.op_str, "$ffc");
    for (size_t Size = 0; Size < sizeof(Code); ++Size) {
      EXPECT_FALSE(later({Code, Size}));
      EXPECT_EQ(I.size, 0u);
    }
    EXPECT_FALSE(m68k::decode(Code, 0xfffffffc, I, false, m68k::Core::M68020));
  }
  EXPECT_FALSE(
      m68k::decode({0x4e, 0x71}, 0, I, false, static_cast<m68k::Core>(0xff)));
  ASSERT_TRUE(later({0x60, 0xff, 0xff, 0xff, 0xef, 0xfc}));
  EXPECT_STREQ(I.op_str, "$fffffffe");
}

TEST_F(M68KDecoder, DistinguishesControlRegistersAndAlternateSpaceMoves) {
  constexpr auto CPU = m68k::Core::M68010;
  EXPECT_FALSE(decode({0x4e, 0x7b, 0x98, 0x01}));
  ASSERT_TRUE(later({0x4e, 0x7b, 0x98, 0x01}, CPU));
  EXPECT_EQ(I.id, M68K_INS_MOVEC);
  EXPECT_STREQ(I.op_str, "a1, vbr");
  ASSERT_TRUE(later({0x4e, 0x7a, 0x30, 0x01}, CPU));
  EXPECT_STREQ(I.op_str, "dfc, d3");
  EXPECT_FALSE(later({0x4e, 0x7a, 0x08, 0x04}, CPU));
  ASSERT_TRUE(later({0x4e, 0x7a, 0x08, 0x04}));
  EXPECT_STREQ(I.op_str, "isp, d0");
  EXPECT_FALSE(later({0x4e, 0x7a, 0x00, 0x03}));
  EXPECT_FALSE(later({0x4e, 0x7a, 0x00}));
  ASSERT_TRUE(later({0x0e, 0x90, 0x20, 0x00}, CPU));
  EXPECT_STREQ(I.mnemonic, "moves.l");
  EXPECT_STREQ(I.op_str, "(a0), d2");
  ASSERT_TRUE(later({0x0e, 0x61, 0xf8, 0x00}, CPU));
  EXPECT_STREQ(I.op_str, "a7, -(a1)");
  EXPECT_FALSE(later({0x0e, 0x90, 0x20, 0x01}));
  EXPECT_FALSE(later({0x0e, 0xba, 0x10, 0x00, 0, 2}));
  EXPECT_FALSE(later({0x0e, 0x01, 0x10, 0x00}));
}

TEST_F(M68KDecoder, RejectsReservedControlSelectorsAndAlternateSpaceBits) {
  std::array<uint8_t, 4> Code = {0x4e, 0x7a, 0, 0};
  for (unsigned Ext = 0; Ext <= UINT16_MAX; ++Ext) {
    llvm::support::endian::write16be(Code.data() + 2, Ext);
    Code[0] = 0x4e;
    Code[1] = 0x7a;
    const auto Control = Ext & 0xfff;
    const bool Early = Control < 2 || Control == 0x800 || Control == 0x801;
    const bool Later = Control < 3 || (Control >= 0x800 && Control <= 0x804);
    ASSERT_EQ(m68k::decode(Code, 0, I, false, m68k::Core::M68010), Early)
        << Ext;
    Code[1] = 0x7b;
    ASSERT_EQ(m68k::decode(Code, 0, I, false, m68k::Core::M68020), Later)
        << Ext;
    Code[0] = 0x0e;
    Code[1] = 0x90;
    const bool Move = (Ext % 2048) == 0;
    ASSERT_EQ(m68k::decode(Code, 0, I, false, m68k::Core::M68010), Move) << Ext;
    ASSERT_EQ(m68k::decode(Code, 0, I, false, m68k::Core::M68020), Move) << Ext;
  }
}

TEST_F(M68KDecoder, SelectsLaterIntegerFormatsWithoutChangingTheBaseCore) {
  constexpr auto CPU = m68k::Core::M68010;
  ASSERT_TRUE(later({0x48, 0x4f}, CPU));
  EXPECT_EQ(I.id, M68K_INS_BKPT);
  EXPECT_EQ(Detail.m68k.operands[0].imm, 7u);
  ASSERT_TRUE(later({0x4e, 0x74, 0xff, 0xfc}, CPU));
  EXPECT_STREQ(I.mnemonic, "rtd");
  EXPECT_STREQ(I.op_str, "#-4");
  ASSERT_TRUE(later({0x42, 0xc2}, CPU));
  EXPECT_STREQ(I.op_str, "ccr, d2");
  for (auto Bytes :
       std::array<std::array<uint8_t, 6>, 6>{{{0x48, 0x0e, 0xff, 0xfe, 0, 0},
                                              {0x49, 0xc7},
                                              {0x41, 0x01},
                                              {0x4a, 0x48},
                                              {0x4a, 0x7c, 0, 2},
                                              {0x0c, 0x7a, 0, 1, 0, 8}}}) {
    EXPECT_FALSE(decode(Bytes));
    EXPECT_FALSE(later(Bytes, CPU));
    EXPECT_TRUE(later(Bytes));
  }
  ASSERT_TRUE(later({0x48, 0x0e, 0xff, 0xfe, 0, 0}));
  EXPECT_STREQ(I.mnemonic, "link.l");
  EXPECT_STREQ(I.op_str, "a6, #-131072");
  EXPECT_EQ(Detail.m68k.operands[1].imm, 0xfffe0000u);
  ASSERT_TRUE(later({0x49, 0xc7}));
  EXPECT_STREQ(I.mnemonic, "extb.l");
  ASSERT_TRUE(later({0x41, 0x01}));
  EXPECT_STREQ(I.mnemonic, "chk.l");
  EXPECT_FALSE(later({0x4a, 0x08}));
  EXPECT_FALSE(later({0xf2, 0, 0, 0}));
  EXPECT_TRUE(later({0xf2, 0}, CPU));
  EXPECT_TRUE(later({0xa1, 0x22}));
}

TEST_F(M68KDecoder, TrapConditionsConsumeOnlyTheSelectedImmediate) {
  for (unsigned CC = 0; CC < 16; ++CC) {
    const auto High = uint8_t(0x50 | CC);
    EXPECT_FALSE(decode({High, 0xfc}));
    EXPECT_FALSE(later({High, 0xfc}, m68k::Core::M68010));
    ASSERT_TRUE(later({High, 0xfc}));
    EXPECT_EQ(Detail.m68k.op_count, 0);
    EXPECT_EQ(I.size, 2u);
    const auto Id = I.id;
    ASSERT_TRUE(later({High, 0xfa, 0x12, 0x34}));
    EXPECT_EQ(I.id, Id);
    EXPECT_EQ(Detail.m68k.operands[0].imm, 0x1234u);
    EXPECT_EQ(I.size, 4u);
    ASSERT_TRUE(later({High, 0xfb, 0x12, 0x34, 0x56, 0x78}));
    EXPECT_EQ(I.id, Id);
    EXPECT_EQ(Detail.m68k.operands[0].imm, 0x12345678u);
    EXPECT_EQ(I.size, 6u);
    EXPECT_FALSE(later({High, 0xfb, 0x12, 0x34}));
    EXPECT_FALSE(later({High, 0xfd, 0x12, 0x34}));
  }
  ASSERT_TRUE(later({0x56, 0xfc}));
  EXPECT_EQ(I.id, M68K_INS_TRAPNE);
  EXPECT_STREQ(I.mnemonic, "trapne");
}

TEST_F(M68KDecoder, ScalesOnlyTheSelected68020IndexRegister) {
  for (unsigned Reg = 0; Reg < 16; ++Reg) {
    for (unsigned Size = 0; Size < 2; ++Size) {
      for (unsigned Scale = 0; Scale < 4; ++Scale) {
        const uint8_t Ext = (Reg << 4) | (Size << 3) | (Scale << 1);
        const uint8_t Code[] = {0x4e, 0xfb, Ext, 0x80};
        ASSERT_TRUE(later(Code));
        const auto &M = Detail.m68k.operands[0].mem;
        EXPECT_EQ(M.base_reg, M68K_REG_PC);
        EXPECT_EQ(M.index_reg, M68K_REG_D0 + Reg);
        EXPECT_EQ(M.scale, 1u << Scale);
        EXPECT_EQ(M.index_size, Size);
        EXPECT_EQ(M.disp, -128);
        EXPECT_EQ(later(Code, m68k::Core::M68010), Scale == 0);
        EXPECT_EQ(decode(Code), Scale == 0);
      }
    }
  }
  ASSERT_TRUE(later({0x4e, 0xfb, 0x9a, 0x80}));
  EXPECT_STREQ(I.op_str, "-128(pc,a1.l*2)");
}

TEST_F(M68KDecoder, PreservesPreindexPostindexAndSuppression) {
  ASSERT_TRUE(later({0x4e, 0xf0, 0x3d, 0x23, 0, 16, 0xff, 0xff, 0xff, 0xfc}));
  const auto &O = Detail.m68k.operands[0];
  EXPECT_EQ(O.address_mode, M68K_AM_MEMI_PRE_INDEX);
  EXPECT_EQ(O.mem.in_disp, 16);
  EXPECT_EQ(O.mem.out_disp, -4);
  EXPECT_EQ(O.mem.index_reg, M68K_REG_D3);
  EXPECT_EQ(O.mem.scale, 4u);
  EXPECT_STREQ(I.op_str, "([16.w,a0,d3.l*4],-4.l)");
  ASSERT_TRUE(later({0x4e, 0xfb, 0x3d, 0x27, 0, 16, 0xff, 0xff, 0xff, 0xfc}));
  EXPECT_EQ(O.address_mode, M68K_AM_PC_MEMI_POST_INDEX);
  EXPECT_STREQ(I.op_str, "([16.w,pc],d3.l*4,-4.l)");
  ASSERT_TRUE(later({0x4e, 0xf0, 0x3d, 0xa7, 0, 16, 0xff, 0xff, 0xff, 0xfc}));
  EXPECT_EQ(O.mem.base_reg, M68K_REG_INVALID);
  EXPECT_STREQ(I.op_str, "([16.w],d3.l*4,-4.l)");
  ASSERT_TRUE(later({0x4e, 0xf0, 0x01, 0x61, 0, 16}));
  EXPECT_EQ(O.mem.index_reg, M68K_REG_INVALID);
  EXPECT_STREQ(I.op_str, "([16.w,a0])");
  ASSERT_TRUE(later({0x4e, 0xf0, 0x01, 0x62, 0, 16, 0, 0}));
  EXPECT_STREQ(I.op_str, "([16.w,a0],0.w)");
  ASSERT_TRUE(later({0x4e, 0xf0, 0x3d, 0x20, 0, 16}));
  EXPECT_EQ(O.address_mode, M68K_AM_AREGI_INDEX_BASE_DISP);
  EXPECT_STREQ(I.op_str, "(16.w,a0,d3.l*4)");
}

TEST_F(M68KDecoder, ChecksAllFullExtensionLengthsAndReservedForms) {
  // Table 2-2: no post-index form exists with the index suppressed.
  std::array<uint8_t, 12> Code = {0x4e, 0xf0, 0x01, 0};
  for (unsigned Selector = 0; Selector <= UINT8_MAX; ++Selector) {
    Code[3] = Selector;
    const auto Base = (Selector >> 4) & 3;
    const auto Action = Selector & 7;
    const bool Suppress = Selector & 0x40;
    const bool Accepted =
        Base && !(Selector & 8) && Action != 4 && !(Suppress && Action >= 4);
    EXPECT_FALSE(decode(Code));
    EXPECT_FALSE(later(Code, m68k::Core::M68010));
    ASSERT_EQ(later(Code), Accepted) << Selector;
    if (!Accepted)
      continue;
    const unsigned Outer = Action % 4;
    const size_t Bytes = 4 + 2 * (Base - 1) + (Outer ? 2 * (Outer - 1) : 0);
    EXPECT_EQ(I.size, Bytes);
    EXPECT_FALSE(later({Code.data(), Bytes - 1}));
    EXPECT_EQ(I.size, 0u);
    EXPECT_TRUE(later({Code.data(), Bytes}));
  }
}

TEST_F(M68KDecoder, BothMoveOperandsCanCarryALongBaseAndOuterDisplacement) {
  const uint8_t Code[] = {0x23, 0xb0, 0x1d, 0x33, 0x11, 0x22, 0x33, 0x44,
                          1,    0,    0,    4,    0x2d, 0x37, 0xff, 0xff,
                          0xff, 0xe0, 0xff, 0xff, 0xfe, 0};
  ASSERT_TRUE(later(Code));
  EXPECT_EQ(I.size, 22u);
  EXPECT_EQ(Detail.m68k.operands[0].mem.in_disp, 0x11223344);
  EXPECT_EQ(Detail.m68k.operands[0].mem.out_disp, 0x1000004);
  EXPECT_EQ(Detail.m68k.operands[1].mem.in_disp, -32);
  EXPECT_EQ(Detail.m68k.operands[1].mem.out_disp, -512);
  EXPECT_STREQ(
      I.op_str,
      "([287454020.l,a0,d1.l*4],16777220.l), ([-32.l,a1],d2.l*4,-512.l)");
  for (size_t Size = 0; Size < sizeof(Code); ++Size)
    EXPECT_FALSE(later({Code, Size})) << Size;
  EXPECT_TRUE(
      m68k::decode(Code, UINT32_MAX - 21, I, false, m68k::Core::M68020));
  EXPECT_FALSE(
      m68k::decode(Code, UINT32_MAX - 19, I, false, m68k::Core::M68020));
}

TEST_F(M68KDecoder, BitFieldsRetainStaticAndRegisterSelectors) {
  ASSERT_TRUE(later({0xe8, 0xc0, 0, 0}));
  EXPECT_EQ(I.id, M68K_INS_BFTST);
  EXPECT_EQ(Detail.m68k.op_count, 1);
  const auto &Field = Detail.m68k.operands[0];
  EXPECT_EQ(Field.reg, M68K_REG_D0);
  EXPECT_TRUE(Field.mem.bitfield);
  EXPECT_EQ(Field.mem.offset, 0);
  EXPECT_EQ(Field.mem.width, 32);
  EXPECT_STREQ(I.op_str, "d0{#0:#32}");

  ASSERT_TRUE(later({0xe9, 0xd1, 0x37, 0xe2}));
  EXPECT_EQ(I.id, M68K_INS_BFEXTU);
  EXPECT_EQ(Field.mem.offset, 31);
  EXPECT_EQ(Field.mem.width, M68K_BF_REG_FLAG | 2);
  EXPECT_EQ(Detail.m68k.operands[1].reg, M68K_REG_D3);
  EXPECT_STREQ(I.op_str, "(a1){#31:d2}, d3");
  ASSERT_TRUE(later({0xea, 0xc6, 8, 0x62}));
  EXPECT_EQ(I.id, M68K_INS_BFCHG);
  EXPECT_STREQ(I.op_str, "d6{d1:d2}");
  ASSERT_TRUE(later({0xeb, 0xfa, 0x69, 0xcd, 0, 8}));
  EXPECT_EQ(I.id, M68K_INS_BFEXTS);
  EXPECT_STREQ(I.op_str, "8(pc){d7:#13}, d6");
  ASSERT_TRUE(later({0xec, 0xd3, 8, 1}));
  EXPECT_EQ(I.id, M68K_INS_BFCLR);
  EXPECT_STREQ(I.op_str, "(a3){d0:#1}");
  ASSERT_TRUE(later({0xed, 0xf1, 0x41, 0x50, 0x3f, 0x22, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(I.id, M68K_INS_BFFFO);
  EXPECT_EQ(I.size, 10u);
  EXPECT_STREQ(I.op_str, "([4.w,a1,d3.l*8],-8.w){#5:#16}, d4");
  ASSERT_TRUE(later({0xee, 0xf9, 2, 7, 0, 0x12, 0x34, 0x56}));
  EXPECT_EQ(I.id, M68K_INS_BFSET);
  EXPECT_STREQ(I.op_str, "$123456.l{#8:#7}");
  ASSERT_TRUE(later({0xef, 0xd4, 0x59, 0xe0}));
  EXPECT_EQ(I.id, M68K_INS_BFINS);
  EXPECT_EQ(Field.reg, M68K_REG_D5);
  EXPECT_FALSE(Field.mem.bitfield);
  EXPECT_EQ(Detail.m68k.operands[1].mem.width, M68K_BF_REG_FLAG);
  EXPECT_STREQ(I.op_str, "d5, (a4){d7:d0}");
}

TEST_F(M68KDecoder, BitFieldsRejectReservedWordsAndInvalidLocations) {
  EXPECT_FALSE(decode({0xe8, 0xc0, 0, 0}));
  EXPECT_FALSE(later({0xe8, 0xc0, 0, 0}, m68k::Core::M68010));
  EXPECT_FALSE(later({0xe9, 0xc0, 0x80, 0}));
  EXPECT_FALSE(later({0xe8, 0xc0, 0x10, 0}));
  EXPECT_FALSE(later({0xeb, 0xc0, 0x0a, 0}));
  EXPECT_FALSE(later({0xef, 0xc0, 0, 0x28}));
  EXPECT_FALSE(later({0xe8, 0xc8, 0, 0}));
  EXPECT_FALSE(later({0xe8, 0xd8, 0, 0}));
  EXPECT_FALSE(later({0xe8, 0xe0, 0, 0}));
  EXPECT_FALSE(later({0xe8, 0xfc, 0, 0, 0, 0, 0, 0}));
  for (uint8_t Op : {0xea, 0xec, 0xee, 0xef})
    EXPECT_FALSE(later({Op, 0xfa, 0, 0, 0, 8}));
  EXPECT_FALSE(later({0xed, 0xf1, 0x41, 0x50, 0x3f, 0x22, 0, 4, 0xff}));
}

TEST_F(M68KDecoder, ComparesAndSwapsKeepUpdateAndAddressPairsSeparate) {
  ASSERT_TRUE(later({0x0a, 0xdb, 1, 1}));
  EXPECT_EQ(I.id, M68K_INS_CAS);
  EXPECT_STREQ(I.mnemonic, "cas.b");
  EXPECT_STREQ(I.op_str, "d1, d4, (a3)+");
  ASSERT_TRUE(later({0x0c, 0xe5, 1, 0xc0}));
  EXPECT_STREQ(I.mnemonic, "cas.w");
  EXPECT_STREQ(I.op_str, "d0, d7, -(a5)");
  ASSERT_TRUE(later({0x0e, 0xea, 0, 7, 0xff, 0xfc}));
  EXPECT_STREQ(I.mnemonic, "cas.l");
  EXPECT_STREQ(I.op_str, "d7, d0, -4(a2)");
  ASSERT_TRUE(later({0x0c, 0xfc, 0xc0, 0x80, 0xd0, 0xc1}));
  EXPECT_EQ(I.id, M68K_INS_CAS2);
  EXPECT_EQ(I.size, 6u);
  EXPECT_STREQ(I.mnemonic, "cas2.w");
  EXPECT_STREQ(I.op_str, "d0:d1, d2:d3, (a4):(a5)");
  ASSERT_TRUE(later({0x0e, 0xfc, 0x21, 0xc0, 0xf0, 0x46}));
  EXPECT_STREQ(I.mnemonic, "cas2.l");
  EXPECT_STREQ(I.op_str, "d0:d6, d7:d1, (d2):(a7)");
  ASSERT_EQ(Detail.m68k.op_count, 3);
  for (unsigned I = 0; I < 3; ++I)
    EXPECT_EQ(Detail.m68k.operands[I].type, M68K_OP_REG_PAIR);
  const auto &Addresses = Detail.m68k.operands[2].reg_pair;
  EXPECT_EQ(Addresses.reg_0, M68K_REG_D2);
  EXPECT_EQ(Addresses.reg_1, M68K_REG_A7);
}

TEST_F(M68KDecoder, BoundsComparisonsUseControlAddressesAfterTheExtension) {
  ASSERT_TRUE(later({0, 0xd7, 0xc0, 0}));
  EXPECT_EQ(I.id, M68K_INS_CMP2);
  EXPECT_STREQ(I.mnemonic, "cmp2.b");
  EXPECT_STREQ(I.op_str, "(a7), a4");
  ASSERT_TRUE(later({2, 0xfa, 0x70, 0, 0, 8}));
  EXPECT_STREQ(I.mnemonic, "cmp2.w");
  EXPECT_STREQ(I.op_str, "8(pc), d7");
  ASSERT_TRUE(later({4, 0xf1, 0xd8, 0, 0x3f, 0x22, 0, 4, 0xff, 0xf8}));
  EXPECT_EQ(I.id, M68K_INS_CHK2);
  EXPECT_EQ(I.size, 10u);
  EXPECT_STREQ(I.mnemonic, "chk2.l");
  EXPECT_STREQ(I.op_str, "([4.w,a1,d3.l*8],-8.w), a5");
}

TEST_F(M68KDecoder, ValidatesBothCompareAndSwapExtensionsAndCore) {
  EXPECT_FALSE(decode({0, 0xd7, 0xc0, 0}));
  EXPECT_FALSE(later({0x0c, 0xfc, 0, 0, 0, 0}, m68k::Core::M68010));
  EXPECT_FALSE(later({0x0a, 0xfc, 0, 0, 0, 0}));
  EXPECT_FALSE(later({0x0e, 0xfc, 0, 0, 0}));
  EXPECT_FALSE(later({0x0c, 0xfc, 2, 0, 0, 0}));
  EXPECT_FALSE(later({0x0e, 0xfc, 0, 0, 0, 8}));
  EXPECT_FALSE(later({0x0a, 0xd0, 0x10, 0}));
  EXPECT_FALSE(later({0x0e, 0xc1, 0, 0}));
  EXPECT_FALSE(later({0x0c, 0xfa, 0, 0, 0, 8}));
  EXPECT_FALSE(later({0, 0xd7, 0xc0, 1}));
  EXPECT_FALSE(later({2, 0xdf, 0x18, 0}));
  EXPECT_FALSE(later({4, 0xc0, 8, 0}));
}

TEST_F(M68KDecoder, LongMultiplyPreservesTheHighAndLowProductRegisters) {
  ASSERT_TRUE(later({0x4c, 0, 0x20, 0}));
  EXPECT_EQ(I.id, M68K_INS_MULU);
  EXPECT_STREQ(I.mnemonic, "mulu.l");
  EXPECT_STREQ(I.op_str, "d0, d2");
  // Dh is unused when only the low half of the product is requested.
  ASSERT_TRUE(later({0x4c, 0x10, 0x48, 7}));
  EXPECT_EQ(I.id, M68K_INS_MULS);
  EXPECT_STREQ(I.op_str, "(a0), d4");
  ASSERT_TRUE(later({0x4c, 0x1f, 0x64, 5}));
  const auto &Result = Detail.m68k.operands[1];
  EXPECT_EQ(Result.type, M68K_OP_REG_PAIR);
  EXPECT_EQ(Result.reg_pair.reg_0, M68K_REG_D5);
  EXPECT_EQ(Result.reg_pair.reg_1, M68K_REG_D6);
  EXPECT_STREQ(I.op_str, "(a7)+, d5:d6");
  ASSERT_TRUE(later({0x4c, 0x3a, 0x1c, 7, 0, 4}));
  EXPECT_STREQ(I.mnemonic, "muls.l");
  EXPECT_STREQ(I.op_str, "4(pc), d7:d1");
}

TEST_F(M68KDecoder, LongDivideDistinguishesDividendWidthAndRemainder) {
  ASSERT_TRUE(later({0x4c, 0x41, 0x30, 3}));
  EXPECT_EQ(I.id, M68K_INS_DIVU);
  EXPECT_STREQ(I.mnemonic, "divu.l");
  EXPECT_STREQ(I.op_str, "d1, d3");
  ASSERT_TRUE(later({0x4c, 0x42, 0x48, 4}));
  EXPECT_EQ(I.id, M68K_INS_DIVS);
  EXPECT_STREQ(I.op_str, "d2, d4");
  ASSERT_TRUE(later({0x4c, 0x43, 0x14, 0}));
  EXPECT_EQ(I.id, M68K_INS_DIVU);
  EXPECT_STREQ(I.op_str, "d3, d0:d1");
  ASSERT_TRUE(later({0x4c, 0x7c, 0x5c, 4, 0x80, 0, 0, 0}));
  EXPECT_EQ(I.size, 8u);
  EXPECT_STREQ(I.mnemonic, "divs.l");
  EXPECT_STREQ(I.op_str, "#$80000000, d4:d5");
  ASSERT_TRUE(later({0x4c, 0x45, 0x70, 2}));
  EXPECT_EQ(I.id, M68K_INS_DIVUL);
  EXPECT_STREQ(I.mnemonic, "divul.l");
  EXPECT_STREQ(I.op_str, "d5, d2:d7");
  ASSERT_TRUE(later({0x4c, 0x68, 0x68, 3, 0xff, 0xfe}));
  EXPECT_EQ(I.id, M68K_INS_DIVSL);
  EXPECT_STREQ(I.mnemonic, "divsl.l");
  EXPECT_STREQ(I.op_str, "-2(a0), d3:d6");
  // A repeated register still supplies both halves of a wide dividend.
  ASSERT_TRUE(later({0x4c, 0x40, 0x3c, 3}));
  EXPECT_EQ(I.id, M68K_INS_DIVS);
  EXPECT_STREQ(I.op_str, "d0, d3:d3");
}

TEST_F(M68KDecoder, RejectsInvalidLongMultiplyAndDivideExtensions) {
  EXPECT_FALSE(decode({0x4c, 0, 0, 0}));
  EXPECT_FALSE(later({0x4c, 0x40, 0, 0}, m68k::Core::M68010));
  EXPECT_FALSE(later({0x4c, 0, 0x80, 0}));
  EXPECT_FALSE(later({0x4c, 0x40, 2, 0}));
  EXPECT_FALSE(later({0x4c, 0x40, 0, 8}));
  EXPECT_FALSE(later({0x4c, 8, 0, 0}));
  EXPECT_FALSE(later({0x4c, 0x7c, 0, 0, 1, 2, 3}));
}

TEST_F(M68KDecoder, SeparatesModuleReturnsFromCallsWithArgumentCounts) {
  ASSERT_TRUE(later({6, 0xc4, 0x4e, 0x75}));
  EXPECT_EQ(I.id, M68K_INS_RTM);
  EXPECT_EQ(I.size, 2u);
  EXPECT_STREQ(I.op_str, "d4");
  ASSERT_TRUE(later({6, 0xcf}));
  EXPECT_STREQ(I.op_str, "a7");
  ASSERT_TRUE(later({6, 0xd1, 0, 0xff}));
  EXPECT_EQ(I.id, M68K_INS_CALLM);
  EXPECT_EQ(I.size, 4u);
  EXPECT_EQ(Detail.m68k.operands[0].imm, 255u);
  EXPECT_STREQ(I.mnemonic, "callm");
  EXPECT_STREQ(I.op_str, "#255, (a1)");
  ASSERT_TRUE(later({6, 0xfa, 0, 31, 0, 12}));
  EXPECT_STREQ(I.op_str, "#31, 12(pc)");
  ASSERT_TRUE(later({6, 0xf0, 0, 0, 0x2d, 0x26, 0xff, 0xfe, 0xff, 0xf8}));
  EXPECT_STREQ(I.op_str, "#0, ([-2.w,a0],d2.l*4,-8.w)");
  EXPECT_FALSE(later({6, 0xd1, 1, 0}));
  EXPECT_FALSE(later({6, 0xd8, 0, 0}));
  EXPECT_FALSE(later({6, 0xe0, 0, 0}));
  EXPECT_FALSE(later({6, 0xfa, 0, 1, 0}));
  EXPECT_FALSE(later({6, 0xcf}, m68k::Core::M68010));
  EXPECT_FALSE(decode({6, 0xd1, 0, 0xff}));
}

TEST_F(M68KDecoder, PackedDigitsCarryAnAdjustmentAfterBothLocations) {
  ASSERT_TRUE(later({0x81, 0x45, 0x30, 0x30}));
  EXPECT_EQ(I.id, M68K_INS_PACK);
  EXPECT_STREQ(I.mnemonic, "pack");
  EXPECT_STREQ(I.op_str, "d5, d0, #12336");
  ASSERT_TRUE(later({0x83, 0x48, 0xff, 0xfe}));
  EXPECT_STREQ(I.op_str, "-(a0), -(a1), #-2");
  ASSERT_EQ(Detail.m68k.op_count, 3);
  EXPECT_EQ(Detail.m68k.operands[2].imm, 0xfffeu);
  ASSERT_TRUE(later({0x8f, 0x83, 0x80, 0x80}));
  EXPECT_EQ(I.id, M68K_INS_UNPK);
  EXPECT_STREQ(I.op_str, "d3, d7, #-32640");
  ASSERT_TRUE(later({0x87, 0x8e, 0, 1}));
  EXPECT_STREQ(I.op_str, "-(a6), -(a3), #1");
  EXPECT_FALSE(later({0x87, 0x8e, 0}));
  EXPECT_FALSE(later({0x81, 0x45, 0, 0}, m68k::Core::M68010));
  EXPECT_FALSE(decode({0x8f, 0x83, 0, 0}));
  ASSERT_TRUE(later({0x81, 0x05}));
  EXPECT_EQ(I.id, M68K_INS_SBCD);
  ASSERT_TRUE(later({0x81, 0x51}));
  EXPECT_EQ(I.id, M68K_INS_OR);
}

TEST_F(M68KDecoder, EveryAcceptedPrefixRequiresItsExactExtensionBytes) {
  // $0012 is a legal brief extension, nonempty mask and immediate. For each
  // primary word, truncation by even a single byte must invalidate the result.
  std::array<uint8_t, 10> Code = {0, 0, 0, 18, 0, 18, 0, 18, 0, 18};
  for (unsigned Word = 0; Word <= UINT16_MAX; ++Word) {
    llvm::support::endian::write16be(Code.data(), Word);
    if (!decode(Code, 0, false))
      continue;
    const unsigned Width = I.size;
    ASSERT_GE(Width, 2u) << Word;
    ASSERT_LE(Width, Code.size()) << Word;
    ASSERT_EQ(Width & 1, 0u) << Word;
    EXPECT_FALSE(decode({Code.data(), Width - 1}, 0, false)) << Word;
    EXPECT_TRUE(decode({Code.data(), Width}, 0, false)) << Word;
  }
}

} // namespace
