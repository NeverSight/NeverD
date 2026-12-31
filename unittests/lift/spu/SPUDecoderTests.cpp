//===- SPUDecoderTests.cpp - Cell SPU instruction decoding --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check real big-endian words, local-store coordinates and reserved fields.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/decode/SPU/SPUDecoder.h"
#include "gtest/gtest.h"

#include "neverd/decode/SPU/Instruction.h"

#include "capstone/capstone.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <cstdint>
#include <cstring>

namespace {
using namespace neverd;

TEST(SPUDecoder, DistinguishesThePhysicalOperands) {
  // GNU as for spu-elf. A fourth register moves the destination field.
  struct Sample {
    uint32_t Word;
    const char *Name;
    const char *Operands;
  };
  for (const auto &Case : {
           Sample{0x18010183, "a", "$3, $3, $4"},
           Sample{0x1cfe4203, "ai", "$3, $4, -7"},
           Sample{0x40801503, "il", "$3, 42"},
           Sample{0x08200050, "or", "$80, $0, $0"},
           Sample{0x80614206, "selb", "$3, $4, $5, $6"},
           Sample{0x34ff4203, "lqd", "$3, -48($4)"},
           Sample{0x35002800, "bi", "$80"},
           Sample{0x40200000, "nop", "$0"},
           Sample{0x00200000, "lnop", ""},
       }) {
    SCOPED_TRACE(Case.Name);
    cs_insn I{};
    std::array<uint8_t, 4> Bytes;
    llvm::support::endian::write32be(Bytes.data(), Case.Word);
    ASSERT_TRUE(spu::decode(Bytes, 0, I, true));
    EXPECT_EQ(I.size, Bytes.size());
    EXPECT_EQ(std::memcmp(I.bytes, Bytes.data(), Bytes.size()), 0);
    EXPECT_STREQ(I.mnemonic, Case.Name);
    EXPECT_STREQ(I.op_str, Case.Operands);
    const auto ID = I.id;
    ASSERT_TRUE(spu::decode(Bytes, 4, I, false));
    EXPECT_EQ(I.id, ID);
    EXPECT_EQ(I.address, 4u);
    EXPECT_STREQ(I.mnemonic, "");
    EXPECT_STREQ(I.op_str, "");
  }
}

TEST(SPUDecoder, TransfersUseTheAddressOfTheCurrentInstruction) {
  struct Sample {
    uint32_t Word;
    uint32_t PC;
    uint32_t Target;
    const char *Operands;
  };
  for (const auto &Case : {
           Sample{0x337ffc00, 0x20, 0, "$0, 0x0"},
           Sample{0x20000183, 8, 20, "$3, 0x14"},
           Sample{0x327fff80, 0, 0x3fffc, "0x3fffc"},
           Sample{0x32000080, 0x3fffc, 0, "0x0"},
           Sample{0x307fff80, 0x100, 0x3fffc, "0x3fffc"},
       }) {
    cs_insn I{};
    std::array<uint8_t, 4> Bytes;
    llvm::support::endian::write32be(Bytes.data(), Case.Word);
    ASSERT_TRUE(spu::decode(Bytes, Case.PC, I, true));
    EXPECT_EQ(spu::Instruction(Case.Word).target(Case.PC), Case.Target);
    EXPECT_STREQ(I.op_str, Case.Operands);
  }
}

TEST(SPUDecoder, RefusesReservedAndUnsupportedFields) {
  cs_insn I{};
  const std::array<uint8_t, 4> Good{0x35, 0, 0, 0};
  ASSERT_TRUE(spu::decode(Good, 0, I, true));
  for (unsigned Size = 0; Size < Good.size(); ++Size) {
    EXPECT_FALSE(spu::decode({Good.data(), Size}, 0, I, true));
    EXPECT_EQ(I.size, 0u);
  }
  for (uint64_t Addr : {2ull, 0x40000ull, 0x100000000ull})
    EXPECT_FALSE(spu::decode(Good, Addr, I, false));
  for (uint32_t Word : {0x35000001u, 0x35004000u, 0x35080000u, 0x32000001u,
                        0x00200001u, 0x40200080u, 0xffffffffu}) {
    std::array<uint8_t, 4> Bytes;
    llvm::support::endian::write32be(Bytes.data(), Word);
    EXPECT_FALSE(spu::decode(Bytes, 0, I, true));
    EXPECT_EQ(I.id, 0u);
    EXPECT_EQ(I.size, 0u);
  }
}
} // namespace
