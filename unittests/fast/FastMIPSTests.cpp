//===- FastMIPSTests.cpp - Fast decompile route on MIPS -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled image of little-endian
/// 32-bit MIPS code: what differs there from the other machines. A transfer
/// carries the instruction after it along; a function is called with its
/// own address in t9 and takes the addresses it needs from the global
/// offset table; a call may link under a condition; every memory access
/// traps on an address that is not aligned, which the text leaves out; and
/// the result registers are named as the text's own variables are
/// elsewhere.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The image's code, at 0x401000:
//
//   add_one:    jr ra; addiu v0, a0, 1
//   keeps:      addiu sp, sp, -24; sw ra, 20(sp); sw s0, 16(sp);
//               jal add_one; move s0, a1; addu v0, v0, s0; lw ra, 20(sp);
//               lw s0, 16(sp); jr ra; addiu sp, sp, 24
//   slot:       addiu sp, sp, -24; sw ra, 20(sp); jal add_one;
//               addiu a0, a0, 5; lw ra, 20(sp); jr ra; addiu sp, sp, 24
//   through:    lui gp, 1; addiu gp, gp, -0x7070; addu gp, gp, t9;
//               lw t9, -0x7fe8(gp); jr t9; nop
//   links:      addiu sp, sp, -24; sw ra, 20(sp); bgezal a0, add_one; nop;
//               bal add_one; move a0, v0; lw ra, 20(sp); jr ra;
//               addiu sp, sp, 24
//   loads:      lw v0, 4(a0); jr ra; nop
//
// and at 0x402000 the global offset table: its two reserved entries, then
// the address of add_one, which through reads at gp - 0x7fe8 once it has
// made gp from its own address.
constexpr uint8_t Code[] = {
    0x08, 0x00, 0xe0, 0x03, 0x01, 0x00, 0x82, 0x24, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xe8, 0xff, 0xbd, 0x27, 0x14, 0x00, 0xbf, 0xaf,
    0x10, 0x00, 0xb0, 0xaf, 0x28, 0x80, 0x99, 0x8f, 0xf7, 0xff, 0x11, 0x04,
    0x25, 0x80, 0xa0, 0x00, 0x21, 0x10, 0x50, 0x00, 0x14, 0x00, 0xbf, 0x8f,
    0x10, 0x00, 0xb0, 0x8f, 0x08, 0x00, 0xe0, 0x03, 0x18, 0x00, 0xbd, 0x27,
    0x00, 0x00, 0x00, 0x00, 0xe8, 0xff, 0xbd, 0x27, 0x14, 0x00, 0xbf, 0xaf,
    0x28, 0x80, 0x99, 0x8f, 0xec, 0xff, 0x11, 0x04, 0x05, 0x00, 0x84, 0x24,
    0x14, 0x00, 0xbf, 0x8f, 0x08, 0x00, 0xe0, 0x03, 0x18, 0x00, 0xbd, 0x27,
    0x01, 0x00, 0x1c, 0x3c, 0x90, 0x8f, 0x9c, 0x27, 0x21, 0xe0, 0x99, 0x03,
    0x18, 0x80, 0x99, 0x8f, 0x08, 0x00, 0x20, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe8, 0xff, 0xbd, 0x27,
    0x14, 0x00, 0xbf, 0xaf, 0xdd, 0xff, 0x91, 0x04, 0x00, 0x00, 0x00, 0x00,
    0xdb, 0xff, 0x11, 0x04, 0x25, 0x20, 0x40, 0x00, 0x14, 0x00, 0xbf, 0x8f,
    0x08, 0x00, 0xe0, 0x03, 0x18, 0x00, 0xbd, 0x27, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x82, 0x8c,
    0x08, 0x00, 0xe0, 0x03, 0x00, 0x00, 0x00, 0x00,
};
constexpr uint8_t Table[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x10, 0x40, 0x00,
};

constexpr va_t AddOne = 0x401000, Keeps = 0x401010, Slot = 0x401040;
constexpr va_t Through = 0x401060, Links = 0x401080, Loads = 0x4010b0;

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::MIPS32EL;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".got", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Table), std::end(Table));
  return Image;
}

std::string decompile() {
  return fasttest::decompile(fixtureImage(), {{AddOne, "add_one"},
                                              {Keeps, "keeps"},
                                              {Slot, "slot"},
                                              {Through, "through"},
                                              {Links, "links"},
                                              {Loads, "loads"}});
}

// The instruction after a return or a call runs before the transfer does.
TEST(FastMIPS, RunsTheInstructionAfterATransferBeforeIt) {
  const std::string Text = decompile();
  const std::string Callee = functionText(Text, "add_one");
  EXPECT_NE(Callee.find("add_one(uint32_t a0)"), std::string::npos) << Callee;
  EXPECT_NE(Callee.find("return a0 + 1;"), std::string::npos) << Callee;
  const std::string Caller = functionText(Text, "slot");
  EXPECT_NE(Caller.find("add_one(a0 + 5)"), std::string::npos) << Caller;
}

// v0 and v1 are registers here: the text's own variables are named with
// another letter.
TEST(FastMIPS, NamesItsOwnVariablesApartFromTheResultRegisters) {
  const std::string Function = functionText(decompile(), "keeps");
  EXPECT_NE(Function.find("keeps(uint32_t a0, uint32_t a1)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("uint32_t u1 = add_one(a0);"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return u1 + "), std::string::npos) << Function;
  for (const char *Absent : {"ra", "local_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// The function makes gp from the address it is called with, in t9, and
// reads where it goes from the global offset table: a slot no import is
// bound to holds the address the file gives it.
TEST(FastMIPS, ReadsAnAddressFromTheGlobalOffsetTable) {
  const std::string Function = functionText(decompile(), "through");
  EXPECT_NE(Function.find("return add_one(a0); // jumps there"),
            std::string::npos)
      << Function;
}

// A call that links under a condition is a call under a test; one whose
// condition is written with constants is a plain call.
TEST(FastMIPS, ReadsACallThatLinksUnderACondition) {
  const std::string Function = functionText(decompile(), "links");
  const size_t Test = Function.find("if ((int32_t)a0 >= 0) {");
  const size_t First = Function.find("add_one(", Test);
  const size_t End = Function.find("}", Test);
  const size_t Second = Function.find("add_one(", End);
  ASSERT_NE(Test, std::string::npos) << Function;
  ASSERT_NE(First, std::string::npos) << Function;
  ASSERT_NE(Second, std::string::npos) << Function;
  EXPECT_LT(First, End) << Function;
  EXPECT_EQ(Function.find("if (", End), std::string::npos) << Function;
}

// Every memory access traps on an address that is not aligned: the text
// leaves the checks out and says so once.
TEST(FastMIPS, LeavesOutTheAlignmentTrapsAndSaysSo) {
  const std::string Text = decompile();
  EXPECT_NE(Text.find("// The trap of a memory access whose address is not "
                      "aligned is left out"),
            std::string::npos)
      << Text;
  const std::string Function = functionText(Text, "loads");
  EXPECT_NE(Function.find("return *(uint32_t *)(a0 + 4);"), std::string::npos)
      << Function;
  EXPECT_EQ(Text.find("__neverd_require_aligned"), std::string::npos) << Text;
}

TEST(FastMIPS, ReadsLittleEndianCodeInELFImagesOnly) {
  EXPECT_EQ(fast::fastDecompileRefusal(fixtureImage()), std::nullopt);
  BinaryImage Other = fixtureImage();
  Other.Format = BinaryFormat::COFF;
  EXPECT_EQ(fast::fastDecompileRefusal(Other),
            std::optional<std::string>("fast decompile reads little-endian "
                                       "MIPS code in ELF images only"));
  BinaryImage Big = fixtureImage();
  Big.Arch = Arch::MIPS32;
  EXPECT_EQ(fast::fastDecompileRefusal(Big),
            std::optional<std::string>(
                "fast decompile reads x86-64, AArch64, ARM, little-endian "
                "MIPS and RISC-V code only"));
}

} // namespace
