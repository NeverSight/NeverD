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
           Sample{0x00000102, "stop", "0x102"},
           Sample{0x00600000, "dsync", ""},
           Sample{0x01a00d84, "rdch", "$4, $ch27"},
           Sample{0x01e00e83, "rchcnt", "$3, $ch29"},
           Sample{0x21a00e03, "wrch", "$ch28, $3"},
           Sample{0x762b4203, "cflts", "$3, $4, 0"},
           Sample{0x764b8203, "cfltu", "$3, $4, 127"},
           Sample{0x76a6c203, "csflt", "$3, $4, 0"},
           Sample{0x76c70203, "cuflt", "$3, $4, 127"},
           Sample{0x77000203, "fesd", "$3, $4"},
           Sample{0xf0614206, "fms", "$3, $4, $5, $6"},
           Sample{0xffffffff, "fms", "$127, $127, $127, $127"},
           Sample{0x3580c1fe, "hbr", "0x3fff8, $3"},
           Sample{0x10002002, "hbra", "0x8, 0x100"},
           Sample{0x127fff83, "hbrr", "0xc, 0x3fffc"},
           Sample{0x35600203, "bisled", "$3, $4"},
           Sample{0x35080180, "bid", "$3"},
           Sample{0x35640182, "bislede", "$2, $3"},
           Sample{0x35400200, "iret", "$4"},
           Sample{0x25480182, "bihzd", "$2, $3"},
           Sample{0x35900000, "hbrp", ""},
           Sample{0x35903f80, "hbrp", ""},
           Sample{0x00400000, "sync", ""},
           Sample{0x00500000, "syncc", ""},
           Sample{0x28014203, "stopd", "$3, $4, $5"},
           Sample{0x01800283, "mfspr", "$3, $sp5"},
           Sample{0x21800283, "mtspr", "$sp5, $3"},
           Sample{0x7f800200, "heqi", "$0, $4, -512"},
           Sample{0x5b014203, "hlgt", "$3, $4, $5"},
           Sample{0x73000003, "fscrrd", "$3"},
           Sample{0x77400203, "fscrwr", "$3, $4"},
           Sample{0x77ffc203, "dftsv", "$3, $4, 127"},
           Sample{0x58614203, "dfcgt", "$3, $4, $5"},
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
           Sample{0x13800003, 8, 8, "0x3fe14, 0x8"},
           Sample{0x10ffffff, 0x3fffc, 0x3fffc, "0x3f8, 0x3fffc"},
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
  for (uint32_t Word :
       {0x35000001u, 0x35004000u, 0x350c0000u, 0x356c0080u, 0x35908000u,
        0x35900001u, 0x00500001u, 0x01804000u, 0x73000080u, 0x77404000u,
        0x32000001u, 0x00200001u, 0x40200080u, 0x00004000u, 0x00600001u,
        0x35810001u, 0x01a04000u, 0x76000203u, 0x76e74203u}) {
    std::array<uint8_t, 4> Bytes;
    llvm::support::endian::write32be(Bytes.data(), Word);
    EXPECT_FALSE(spu::decode(Bytes, 0, I, true));
    EXPECT_EQ(I.id, 0u);
    EXPECT_EQ(I.size, 0u);
  }
}
} // namespace
