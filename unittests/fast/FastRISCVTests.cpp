//===- FastRISCVTests.cpp - Fast decompile route on RISC-V ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on small hand-assembled RISC-V images, one of
/// 64-bit code and one of 32-bit code: what differs there from the other
/// machines. A jump through a register
/// goes to the address without its lowest bit; the loader's reads of
/// immutable memory do not take the machine, so the route reads a jump
/// table's offsets itself; a stub of an import need not be one of the
/// functions written; and the registers a variadic function saves end where
/// its stack arguments begin.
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

// The image's code, at 0x401000, with compressed instructions:
//
//   add_one:    addiw a0, a0, 1; ret
//   keeps:      addi sp, sp, -16; sd ra, 8(sp); sd s0, 0(sp); mv s0, a1;
//               call add_one; add a0, a0, s0; ld ra, 8(sp); ld s0, 0(sp);
//               addi sp, sp, 16; ret
//   through:    addi a0, a0, 5; jr a1
//   classify:   li a5, 3; bltu a5, a0, other; slli a0, a0, 2;
//               lla a5, table; add a0, a0, a5; lw a0, 0(a0);
//               add a0, a0, a5; jr a0
//               four cases: li a0, 10/20/30/40; ret
//               other: li a0, 0; ret
//   writable:   the same with two cases, through wtable
//   patched:    the same with two cases, through ptable
//   format:     addi sp, sp, -64; sd a2, 16(sp); sd a3, 24(sp);
//               sd a4, 32(sp); sd a5, 40(sp); sd a6, 48(sp); sd a7, 56(sp);
//               addi a5, sp, 16; sd a5, 8(sp); ld a5, 8(sp); ld a5, 0(a5);
//               add a0, a5, a1; addi sp, sp, 64; ret
//   half:       lla a0, number; fld fa0, 0(a0); ret
//   leaves:     addi a0, a0, 7; tail ext_stub
//   ext_stub:   lla t3, ext_slot; ld t3, 0(t3); jalr t1, t3; nop
//   die:        j die
//   ends:       addi sp, sp, -16; sd ra, 8(sp); call die; li a0, 5;
//               ld ra, 8(sp); addi sp, sp, 16; ret
//
// Nothing is relaxed, so each call is the pair of instructions that makes
// the callee's address in ra and jumps through it.
//
// its read-only data, at 0x402000: table, four offsets from the table to
// the cases of classify; ptable, two such offsets for patched; and the
// number 0.5. At 0x403000, in memory the image can write: wtable, two such
// offsets for writable, and the slot the loader binds to the import ext.
constexpr uint8_t Code[] = {
    0x05, 0x25, 0x82, 0x80, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x41, 0x11, 0x06, 0xe4, 0x22, 0xe0, 0x2e, 0x84,
    0x97, 0x00, 0x00, 0x00, 0xe7, 0x80, 0x80, 0xfe, 0x22, 0x95, 0xa2, 0x60,
    0x02, 0x64, 0x41, 0x01, 0x82, 0x80, 0x01, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x15, 0x05, 0x82, 0x85, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x8d, 0x47, 0x63, 0xe4, 0xa7, 0x02, 0x0a, 0x05,
    0x97, 0x17, 0x00, 0x00, 0x93, 0x87, 0x87, 0xfb, 0x3e, 0x95, 0x08, 0x41,
    0x3e, 0x95, 0x02, 0x85, 0x29, 0x45, 0x82, 0x80, 0x51, 0x45, 0x82, 0x80,
    0x79, 0x45, 0x82, 0x80, 0x13, 0x05, 0x80, 0x02, 0x82, 0x80, 0x01, 0x45,
    0x82, 0x80, 0x01, 0x00, 0x85, 0x47, 0x63, 0xef, 0xa7, 0x00, 0x0a, 0x05,
    0x97, 0x27, 0x00, 0x00, 0x93, 0x87, 0x87, 0xf8, 0x3e, 0x95, 0x08, 0x41,
    0x3e, 0x95, 0x02, 0x85, 0x05, 0x45, 0x82, 0x80, 0x09, 0x45, 0x82, 0x80,
    0x01, 0x45, 0x82, 0x80, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x85, 0x47, 0x63, 0xef, 0xa7, 0x00, 0x0a, 0x05,
    0x97, 0x17, 0x00, 0x00, 0x93, 0x87, 0x87, 0xf6, 0x3e, 0x95, 0x08, 0x41,
    0x3e, 0x95, 0x02, 0x85, 0x05, 0x45, 0x82, 0x80, 0x09, 0x45, 0x82, 0x80,
    0x01, 0x45, 0x82, 0x80, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x39, 0x71, 0x32, 0xe8, 0x36, 0xec, 0x3a, 0xf0,
    0x3e, 0xf4, 0x42, 0xf8, 0x46, 0xfc, 0x1c, 0x08, 0x3e, 0xe4, 0xa2, 0x67,
    0x9c, 0x63, 0x33, 0x85, 0xb7, 0x00, 0x21, 0x61, 0x82, 0x80, 0x01, 0x00,
    0x17, 0x15, 0x00, 0x00, 0x13, 0x05, 0x85, 0xf2, 0x08, 0x21, 0x82, 0x80,
    0x13, 0x00, 0x00, 0x00, 0x1d, 0x05, 0x17, 0x03, 0x00, 0x00, 0x67, 0x00,
    0xe3, 0x00, 0x01, 0x00, 0x13, 0x00, 0x00, 0x00, 0x17, 0x2e, 0x00, 0x00,
    0x13, 0x0e, 0x8e, 0xef, 0x03, 0x3e, 0x0e, 0x00, 0x67, 0x03, 0x0e, 0x00,
    0x01, 0x00, 0x01, 0x00, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x6f, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00, 0x41, 0x11, 0x06, 0xe4,
    0x97, 0x00, 0x00, 0x00, 0xe7, 0x80, 0xc0, 0xfe, 0x15, 0x45, 0xa2, 0x60,
    0x41, 0x01, 0x82, 0x80,
};
constexpr uint8_t ReadOnly[] = {
    0x58, 0xf0, 0xff, 0xff, 0x5c, 0xf0, 0xff, 0xff, 0x60, 0xf0, 0xff,
    0xff, 0x64, 0xf0, 0xff, 0xff, 0xa8, 0xf0, 0xff, 0xff, 0xac, 0xf0,
    0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe0, 0x3f,
};
constexpr uint8_t Writable[] = {
    0x88, 0xe0, 0xff, 0xff, 0x8c, 0xe0, 0xff, 0xff,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

constexpr va_t AddOne = 0x401000, Keeps = 0x401010, Through = 0x401030,
               Classify = 0x401040, WritableTable = 0x401070,
               Patched = 0x4010a0, Format = 0x4010d0, Half = 0x4010f0,
               Leaves = 0x401100, ExtStub = 0x401110, Die = 0x401130,
               Ends = 0x401140;

/// The second entry of ptable, and the slot bound to ext.
constexpr va_t PatchedEntry = 0x402014, ExtSlot = 0x403008;

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::RISCV64D;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  Image.RISCV.Multiply = Image.RISCV.Atomic = Image.RISCV.Compressed = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     std::begin(ReadOnly), std::end(ReadOnly));
  fasttest::mapBytes(Image, ".data", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Writable), std::end(Writable));
  fasttest::bindImport(Image, "ext", ExtSlot);
  EXPECT_TRUE(Image.recordImportStub(ExtStub, Image.Imports.size() - 1));
  // The loader relocates something over the second entry of ptable.
  Image.BaseRelocations.push_back(BaseRelocation{PatchedEntry, 0});
  return Image;
}

// The stub is no function of the list, as the loader leaves it out.
std::vector<std::pair<va_t, std::string>> fixtureFunctions() {
  return {{AddOne, "add_one"},
          {Keeps, "keeps"},
          {Through, "through"},
          {Classify, "classify"},
          {WritableTable, "writable"},
          {Patched, "patched"},
          {Format, "format"},
          {Half, "half"},
          {Leaves, "leaves"},
          {Die, "die"},
          {Ends, "ends"}};
}

std::string decompile() {
  return fasttest::decompile(fixtureImage(), fixtureFunctions());
}

// RV32 passes the arguments past its registers in words of four bytes and
// aligns one of two words: a word a function does not read below its last
// is none it takes, and its calls pass nothing in it. A raw image whose
// loader gives it the ELF conventions, as an ESP app image's does, takes
// them as an ELF file does.
TEST(FastRISCV, A32BitFunctionTakesOnlyTheStackWordsItReads) {
  constexpr uint32_t Words[] = {
      0x00012503, // 0x401000 takes: lw a0, 0(sp)
      0x00812583, //   lw a1, 8(sp)
      0x00b50533, //   add a0, a0, a1
      0x00008067, //   ret
      0xff010113, // 0x401010 calls: addi sp, sp, -16
      0x00112623, //   sw ra, 12(sp)
      0x00500293, //   li t0, 5
      0x00512023, //   sw t0, 0(sp)
      0x00700293, //   li t0, 7
      0x00512423, //   sw t0, 8(sp)
      0xfd9ff0ef, //   jal takes
      0x00c12083, //   lw ra, 12(sp)
      0x01010113, //   addi sp, sp, 16
      0x00008067, //   ret
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  for (const BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::Raw}) {
    BinaryImage Image;
    Image.Arch = Arch::RISCV32D;
    Image.Bits = Bitness::Bits32;
    Image.Format = Format;
    Image.ConventionFormat = BinaryFormat::ELF;
    Image.Base = 0x400000;
    Image.Entry = 0x401000;
    Image.RISCV.Multiply = Image.RISCV.Atomic = Image.RISCV.Compressed = true;
    Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
    fasttest::mapBytes(Image, ".text", 0x401000,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    const std::string Out =
        fasttest::decompile(Image, {{0x401000, "takes"}, {0x401010, "calls"}});
    EXPECT_NE(Out.find("takes(uint32_t stack_0, uint32_t stack_8)"),
              std::string::npos)
        << Out;
    const std::string Calls = functionText(Out, "calls");
    EXPECT_NE(Calls.find("takes(5, /* stack_8 */ 7)"), std::string::npos)
        << Out;
    EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
  }
}

// RV64's convention passes the arguments past its registers in words from
// where the call leaves the stack pointer: a function of the image names
// those it reads, each as wide as it reads it, and a call that stores one
// passes it.
TEST(FastRISCV, AFunctionNamesTheStackWordsItReads) {
  constexpr uint32_t Words[] = {
      0x00012503, // 0x401000 adds: lw a0, 0(sp)
      0x00b5053b, //   addw a0, a0, a1
      0x00008067, //   ret
      0x00000013, //   nop
      0xff010113, // 0x401010 calls: addi sp, sp, -16
      0x00113423, //   sd ra, 8(sp)
      0x00700293, //   li t0, 7
      0x00512023, //   sw t0, 0(sp)
      0x00100513, //   li a0, 1
      0x00200593, //   li a1, 2
      0xfd9ff0ef, //   jal adds
      0x00813083, //   ld ra, 8(sp)
      0x01010113, //   addi sp, sp, 16
      0x00008067, //   ret
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::RISCV64D;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.RISCV.Multiply = Image.RISCV.Atomic = Image.RISCV.Compressed = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "adds"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find("adds(uint64_t a0, uint32_t a1, uint32_t stack_0)"),
            std::string::npos)
      << Out;
  const std::string Calls = functionText(Out, "calls");
  EXPECT_NE(Calls.find("adds(1, 2, 7)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
}

// A stack pointer moved through a work register leaves the address it
// comes back to in that register at the return, where the caller reads
// nothing of it: no address of the words passed on the stack gets out.
TEST(FastRISCV, AWorkRegisterLeftWithTheEntryStackPointerHidesNoStackWord) {
  constexpr uint32_t Words[] = {
      0xff010293, // 0x401000 scratch: addi t0, sp, -16
      0x00028113, //   mv sp, t0
      0x01012503, //   lw a0, 16(sp)
      0x00b5053b, //   addw a0, a0, a1
      0x01010293, //   addi t0, sp, 16
      0x00028113, //   mv sp, t0
      0x00008067, //   ret
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::RISCV64D;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.RISCV.Multiply = Image.RISCV.Atomic = Image.RISCV.Compressed = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::string Out = fasttest::decompile(Image, {{0x401000, "scratch"}});
  EXPECT_NE(Out.find("scratch(uint64_t a0, uint32_t a1, uint32_t stack_0)"),
            std::string::npos)
      << Out;
}

// The convention widens an int to the register by its sign, so a function
// that fills the register with one may return an int, and so may one whose
// caller reads all of the register: only an address or a number no int holds
// says more.
TEST(FastRISCV, AnIntWidenedByItsSignIsReturnedAsAnInt) {
  constexpr uint32_t Words[] = {
      0x00052503, // 0x401000 count: lw a0, 0(a0)
      0x00008067, //   ret
      0x00053503, // 0x401008 whole: ld a0, 0(a0)
      0x00008067, //   ret
      0x00054603, // 0x401010 find: lbu a2, 0(a0)
      0x00b60663, //   beq a2, a1, 1f
      0xfff00513, //   li a0, -1
      0x00008067, //   ret
      0x00700513, //   1: li a0, 7
      0x00008067, //   ret
      0xff010113, // 0x401028 calls: addi sp, sp, -16
      0x00113423, //   sd ra, 8(sp)
      0x00813023, //   sd s0, 0(sp)
      0x00058413, //   mv s0, a1
      0xfd9ff0ef, //   jal find
      0x00054463, //   bltz a0, 1f
      0x00a43023, //   sd a0, 0(s0)
      0x00813083, //   1: ld ra, 8(sp)
      0x00013403, //   ld s0, 0(sp)
      0x01010113, //   addi sp, sp, 16
      0x00008067, //   ret
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::RISCV64D;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401028;
  Image.RISCV.Multiply = Image.RISCV.Atomic = Image.RISCV.Compressed = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::string Out = fasttest::decompile(Image, {{0x401000, "count"},
                                                      {0x401008, "whole"},
                                                      {0x401010, "find"},
                                                      {0x401028, "calls"}});
  EXPECT_NE(Out.find("uint32_t count("), std::string::npos) << Out;
  EXPECT_NE(Out.find("uint64_t whole("), std::string::npos) << Out;
  const std::string Find = functionText(Out, "find");
  EXPECT_NE(Out.find("uint32_t find("), std::string::npos) << Out;
  EXPECT_NE(Find.find("return 0xffffffff;"), std::string::npos) << Find;
  EXPECT_NE(Find.find("return 7;"), std::string::npos) << Find;
}

TEST(FastRISCV, ReturnsThroughTheLinkRegister) {
  const std::string Function = functionText(decompile(), "add_one");
  EXPECT_NE(Function.find("add_one(uint32_t a0)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return a0 + 1;"), std::string::npos) << Function;
}

TEST(FastRISCV, LeavesTheSavedLinkRegisterOut) {
  // The return goes to the masked value of the register put back: a value
  // nothing else reads, which does not make the save a use of the slot.
  const std::string Function = functionText(decompile(), "keeps");
  EXPECT_NE(Function.find("keeps(uint32_t a0, uint64_t a1)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("add_one(a0)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("+ a1;"), std::string::npos) << Function;
  for (const char *Absent : {"ra", "local_", "var_", "s0"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

TEST(FastRISCV, NamesAComputedJumpWithoutTheMaskTheMachineApplies) {
  const std::string Function = functionText(decompile(), "through");
  EXPECT_NE(Function.find("return (*a1)(a0 + 5); // jumps there"),
            std::string::npos)
      << Function;
}

TEST(FastRISCV, ReadsAJumpTableFromMemoryTheLoaderLeavesAlone) {
  const std::string Function = functionText(decompile(), "classify");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Line : {"case 0:", "case 3:", "return 0xa;", "return 0x14;",
                           "return 0x1e;", "return 0x28;", "return 0;"})
    EXPECT_NE(Function.find(Line), std::string::npos) << Function;
  EXPECT_EQ(Function.find("case 4:"), std::string::npos) << Function;
}

TEST(FastRISCV, LeavesOutATableTheImageOrTheLoaderCanChange) {
  const std::string Text = decompile();
  // A table in writable memory, and one with a relocation over an entry.
  EXPECT_NE(Text.find("// writable at 0x401070 is left out: the computed "
                      "jump at 0x401086: an entry of its jump table at "
                      "0x403000 is not in memory that is read-only once "
                      "loaded"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("// patched at 0x4010A0 is left out: the computed "
                      "jump at 0x4010B6: an entry of its jump table at "
                      "0x402014 is not in memory that is read-only once "
                      "loaded"),
            std::string::npos)
      << Text;
  EXPECT_EQ(functionText(Text, "writable"), "");
  EXPECT_EQ(functionText(Text, "patched"), "");
}

TEST(FastRISCV, NamesTheParametersOfAVariadicFunction) {
  // format saves a2 to a7 in order, the last right below where its stack
  // pointer starts, so that they run on into the stack arguments.
  const std::string Function = functionText(decompile(), "format");
  EXPECT_NE(Function.find("format(uint64_t a0, uint64_t a1, ...)"),
            std::string::npos)
      << Function;
}

TEST(FastRISCV, ReturnsAFloatingResultReadThroughAWorkRegister) {
  const std::string Function = functionText(decompile(), "half");
  EXPECT_NE(Function.find("half()"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return dbl_402018;"), std::string::npos) << Function;
}

TEST(FastRISCV, LeavesThroughAStubThatIsNoFunctionOfTheList) {
  // The jump to the stub leaves the function: the stub's own instructions
  // are no part of it.
  const std::string Function = functionText(decompile(), "leaves");
  EXPECT_NE(Function.find("return ext(a0 + 7); // jumps there"),
            std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("t3"), std::string::npos) << Function;
}

TEST(FastRISCV, EndsAPathAtAFarCallOfWhatNeverReturns) {
  // The walk sees a call through ra. The values show it to be a call of
  // die, which only loops: the function is walked again and ends there.
  const std::string Function = functionText(decompile(), "ends");
  EXPECT_NE(Function.find("die(); // does not return"), std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("return 5"), std::string::npos) << Function;
}

// The 32-bit image's code, at 0x401000, with compressed instructions:
//
//   add_one:    addi a0, a0, 1; ret
//   keeps:      addi sp, sp, -16; sw ra, 12(sp); sw s0, 8(sp); mv s0, a1;
//               call add_one; add a0, a0, s0; lw ra, 12(sp); lw s0, 8(sp);
//               addi sp, sp, 16; ret
//   classify:   li a5, 3; bltu a5, a0, other; slli a0, a0, 2;
//               lla a5, table; add a0, a0, a5; lw a0, 0(a0);
//               add a0, a0, a5; jr a0
//               four cases: li a0, 10/20/30/40; ret
//               other: li a0, 0; ret
//   format:     addi sp, sp, -32; sw a2, 8(sp); sw a3, 12(sp);
//               sw a4, 16(sp); sw a5, 20(sp); sw a6, 24(sp); sw a7, 28(sp);
//               addi a5, sp, 8; sw a5, 4(sp); lw a5, 4(sp); lw a5, 0(a5);
//               add a0, a5, a1; addi sp, sp, 32; ret
//   wide:       addi sp, sp, -16; sw ra, 12(sp); lw a6, 8(a0); lw a2, 0(a0);
//               lw a3, 4(a0); li a0, 7; jalr a6; lw ra, 12(sp);
//               addi sp, sp, 16; ret
//   passes:     the same, with sw a1, 12(a0) before li a0, 7
//
// and at 0x402000 the table of classify: four offsets from the table to
// the cases, each as wide as an address.
constexpr uint8_t Code32[] = {
    0x05, 0x05, 0x82, 0x80, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x41, 0x11, 0x06, 0xc6, 0x22, 0xc4, 0x2e, 0x84,
    0x97, 0x00, 0x00, 0x00, 0xe7, 0x80, 0x80, 0xfe, 0x22, 0x95, 0xb2, 0x40,
    0x22, 0x44, 0x41, 0x01, 0x82, 0x80, 0x01, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x8d, 0x47, 0x63, 0xe4, 0xa7, 0x02, 0x0a, 0x05, 0x97, 0x17, 0x00, 0x00,
    0x93, 0x87, 0x87, 0xfc, 0x3e, 0x95, 0x08, 0x41, 0x3e, 0x95, 0x02, 0x85,
    0x29, 0x45, 0x82, 0x80, 0x51, 0x45, 0x82, 0x80, 0x79, 0x45, 0x82, 0x80,
    0x13, 0x05, 0x80, 0x02, 0x82, 0x80, 0x01, 0x45, 0x82, 0x80, 0x01, 0x00,
    0x01, 0x11, 0x32, 0xc4, 0x36, 0xc6, 0x3a, 0xc8, 0x3e, 0xca, 0x42, 0xcc,
    0x46, 0xce, 0x3c, 0x00, 0x3e, 0xc2, 0x92, 0x47, 0x9c, 0x43, 0x33, 0x85,
    0xb7, 0x00, 0x05, 0x61, 0x82, 0x80, 0x01, 0x00, 0x41, 0x11, 0x06, 0xc6,
    0x03, 0x28, 0x85, 0x00, 0x10, 0x41, 0x54, 0x41, 0x1d, 0x45, 0x02, 0x98,
    0xb2, 0x40, 0x41, 0x01, 0x82, 0x80, 0x01, 0x00, 0x13, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x41, 0x11, 0x06, 0xc6, 0x03, 0x28, 0x85, 0x00,
    0x10, 0x41, 0x54, 0x41, 0x4c, 0xc5, 0x1d, 0x45, 0x02, 0x98, 0xb2, 0x40,
    0x41, 0x01, 0x82, 0x80,
};
constexpr uint8_t ReadOnly32[] = {
    0x48, 0xf0, 0xff, 0xff, 0x4c, 0xf0, 0xff, 0xff,
    0x50, 0xf0, 0xff, 0xff, 0x54, 0xf0, 0xff, 0xff,
};

constexpr va_t Keeps32 = 0x401010, Classify32 = 0x401030, Format32 = 0x401060;
constexpr va_t Wide32 = 0x401080, Passes32 = 0x4010a0;

std::string decompile32() {
  BinaryImage Image;
  Image.Arch = Arch::RISCV32D;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  Image.RISCV.Multiply = Image.RISCV.Atomic = Image.RISCV.Compressed = true;
  Image.RISCV.SingleFloat = Image.RISCV.DoubleFloat = true;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code32), std::end(Code32));
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     std::begin(ReadOnly32), std::end(ReadOnly32));
  return fasttest::decompile(Image, {{AddOne, "add_one"},
                                     {Keeps32, "keeps"},
                                     {Classify32, "classify"},
                                     {Format32, "format"},
                                     {Wide32, "wide"},
                                     {Passes32, "passes"}});
}

TEST(FastRISCV, WritesRegistersOfFourBytesAsTheirOwnWidth) {
  const std::string Text = decompile32();
  const std::string Callee = functionText(Text, "add_one");
  EXPECT_NE(Callee.find("add_one(uint32_t a0)"), std::string::npos) << Callee;
  EXPECT_NE(Callee.find("return a0 + 1;"), std::string::npos) << Callee;
  const std::string Caller = functionText(Text, "keeps");
  EXPECT_NE(Caller.find("keeps(uint32_t a0, uint32_t a1)"), std::string::npos)
      << Caller;
  EXPECT_NE(Caller.find("add_one(a0)"), std::string::npos) << Caller;
  for (const char *Absent : {"ra", "local_", "var_", "uint64_t"})
    EXPECT_EQ(Caller.find(Absent), std::string::npos) << Caller;
}

TEST(FastRISCV, ReadsATableOfOffsetsAsWideAsAnAddress) {
  const std::string Function = functionText(decompile32(), "classify");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Line : {"case 0:", "case 3:", "return 0xa;", "return 0x14;",
                           "return 0x1e;", "return 0x28;", "return 0;"})
    EXPECT_NE(Function.find(Line), std::string::npos) << Function;
}

TEST(FastRISCV, NamesTheParametersOfAVariadicFunctionOfFourByteRegisters) {
  const std::string Function = functionText(decompile32(), "format");
  EXPECT_NE(Function.find("format(uint32_t a0, uint32_t a1, ...)"),
            std::string::npos)
      << Function;
}

// A call that sets a1's neighbours a2 and a3 and not a1 passes an argument
// of two registers there, which starts at an even one: a1 is the padding
// before it, and reading it would make it an argument of the caller.
TEST(FastRISCV, LeavesOutThePaddingBeforeAnArgumentOfTwoRegisters) {
  const std::string Function = functionText(decompile32(), "wide");
  EXPECT_NE(Function.find("wide(uint32_t a0)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("(7, /* a2 */ "), std::string::npos) << Function;
}

// Where the function reads the argument it was passed in a1 anyway, a1 as
// it was passed is an argument the call passes on.
TEST(FastRISCV, PassesOnAnArgumentWhereThePaddingWouldBe) {
  const std::string Function = functionText(decompile32(), "passes");
  EXPECT_NE(Function.find("passes(uint32_t a0, uint32_t a1)"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("(7, a1, "), std::string::npos) << Function;
  EXPECT_EQ(Function.find("/* a2 */"), std::string::npos) << Function;
}

TEST(FastRISCV, AcceptsTheRegisterModelOfTheLoadedImage) {
  EXPECT_EQ(fast::fastDecompileRefusal(fixtureImage()), std::nullopt);
  BinaryImage Other = fixtureImage();
  Other.Format = BinaryFormat::COFF;
  EXPECT_EQ(fast::fastDecompileRefusal(Other), std::nullopt);
}

} // namespace
