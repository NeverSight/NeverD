//===- FastRISCVTests.cpp - Fast decompile route on RISC-V ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled 64-bit RISC-V image:
/// what differs there from the other machines. A jump through a register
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

TEST(FastRISCV, ReturnsThroughTheLinkRegister) {
  const std::string Function = functionText(decompile(), "add_one");
  EXPECT_NE(Function.find("add_one(uint64_t a0)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return (int32_t)((uint32_t)a0 + 1);"),
            std::string::npos)
      << Function;
}

TEST(FastRISCV, LeavesTheSavedLinkRegisterOut) {
  // The return goes to the masked value of the register put back: a value
  // nothing else reads, which does not make the save a use of the slot.
  const std::string Function = functionText(decompile(), "keeps");
  EXPECT_NE(Function.find("keeps(uint64_t a0, uint64_t a1)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("add_one(a0)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("+ a1;"), std::string::npos) << Function;
  for (const char *Absent : {"ra", "local_", "s0"})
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
  EXPECT_NE(Function.find("return *(uint64_t *)&g_402018;"), std::string::npos)
      << Function;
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

TEST(FastRISCV, ReadsItsCodeInELFImagesOnly) {
  EXPECT_EQ(fast::fastDecompileRefusal(fixtureImage()), std::nullopt);
  BinaryImage Other = fixtureImage();
  Other.Format = BinaryFormat::COFF;
  EXPECT_EQ(fast::fastDecompileRefusal(Other),
            std::optional<std::string>(
                "fast decompile reads 64-bit RISC-V code in ELF images only"));
}

} // namespace
