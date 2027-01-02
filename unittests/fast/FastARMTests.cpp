//===- FastARMTests.cpp - Fast decompile route on 32-bit ARM --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled 32-bit ARM image with
/// ARM and Thumb code: what differs there from the other machines. An
/// instruction may run under a condition, and several in a row under one
/// condition or its opposite; constants and jump tables lie among the code;
/// an argument of two registers starts at an even one; a register may be
/// pushed only for the room; and a shift by a register may shift by more
/// than the width.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/FastViewPages.h"
#include "neverd/fast/Limits.h"

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The image's code, at 0x401000. ARM code:
//
//   add_one:    add r0, r0, #1; bx lr
//   keeps:      push {r4, lr}; mov r4, r1; bl add_one; add r0, r0, r4;
//               pop {r4, pc}
//   either:     cmp r0, #0; strne r1, [r2]; streq r1, [r3]; bx lr
//   pooled:     ldr r0, pool; bx lr; pool: .word 0x12345678
//   classify:   cmp r0, #3; bhi other; adr r1, table;
//               ldr r2, [r1, r0, lsl #2]; add pc, r1, r2
//               table: four offsets from the table to the cases
//               four cases: mov r0, #10/#20/#30/#40; bx lr
//               other: mov r0, #0; bx lr
//   wide:       str r2, [r0]; str r3, [r0, #4]; bx lr
//   calls_wide: push {r4, lr}; mov r2, #5; mov r3, #0; bl wide;
//               pop {r4, pc}
//   shifts:     lsl r0, r0, r1; bx lr
//   spare:      push {r3, lr}; bl add_one; pop {r3, pc}
//
// and Thumb code from 0x4010f0:
//
//   both:       cmp r0, #0; itt ne; strne r1, [r2]; strne r1, [r3]; bx lr
//   last:       cmp r0, #0; itt eq; streq r1, [r2]; bxeq lr; movs r0, #9;
//               bx lr
constexpr uint8_t Code[] = {
    0x01, 0x00, 0x80, 0xe2, 0x1e, 0xff, 0x2f, 0xe1, 0x00, 0xf0, 0x20, 0xe3,
    0x00, 0xf0, 0x20, 0xe3, 0x10, 0x40, 0x2d, 0xe9, 0x01, 0x40, 0xa0, 0xe1,
    0xf8, 0xff, 0xff, 0xeb, 0x04, 0x00, 0x80, 0xe0, 0x10, 0x80, 0xbd, 0xe8,
    0x00, 0xf0, 0x20, 0xe3, 0x00, 0xf0, 0x20, 0xe3, 0x00, 0xf0, 0x20, 0xe3,
    0x00, 0x00, 0x50, 0xe3, 0x00, 0x10, 0x82, 0x15, 0x00, 0x10, 0x83, 0x05,
    0x1e, 0xff, 0x2f, 0xe1, 0x00, 0x00, 0x9f, 0xe5, 0x1e, 0xff, 0x2f, 0xe1,
    0x78, 0x56, 0x34, 0x12, 0x00, 0xf0, 0x20, 0xe3, 0x03, 0x00, 0x50, 0xe3,
    0x0e, 0x00, 0x00, 0x8a, 0x04, 0x10, 0x8f, 0xe2, 0x00, 0x21, 0x91, 0xe7,
    0x02, 0xf0, 0x81, 0xe0, 0x10, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x0a, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x14, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1,
    0x1e, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x28, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x00, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1,
    0x00, 0xf0, 0x20, 0xe3, 0x00, 0x20, 0x80, 0xe5, 0x04, 0x30, 0x80, 0xe5,
    0x1e, 0xff, 0x2f, 0xe1, 0x00, 0xf0, 0x20, 0xe3, 0x10, 0x40, 0x2d, 0xe9,
    0x05, 0x20, 0xa0, 0xe3, 0x00, 0x30, 0xa0, 0xe3, 0xf7, 0xff, 0xff, 0xeb,
    0x10, 0x80, 0xbd, 0xe8, 0x00, 0xf0, 0x20, 0xe3, 0x00, 0xf0, 0x20, 0xe3,
    0x00, 0xf0, 0x20, 0xe3, 0x10, 0x01, 0xa0, 0xe1, 0x1e, 0xff, 0x2f, 0xe1,
    0x00, 0xf0, 0x20, 0xe3, 0x00, 0xf0, 0x20, 0xe3, 0x08, 0x40, 0x2d, 0xe9,
    0xc5, 0xff, 0xff, 0xeb, 0x08, 0x80, 0xbd, 0xe8, 0x00, 0xf0, 0x20, 0xe3,
    0x00, 0x28, 0x1c, 0xbf, 0x11, 0x60, 0x19, 0x60, 0x70, 0x47, 0x00, 0xbf,
    0x00, 0xbf, 0x00, 0xbf, 0x00, 0x28, 0x04, 0xbf, 0x11, 0x60, 0x70, 0x47,
    0x09, 0x20, 0x70, 0x47,
};

constexpr va_t AddOne = 0x401000, Keeps = 0x401010, Either = 0x401030;
constexpr va_t Pooled = 0x401040, Classify = 0x401050, Wide = 0x4010a0;
constexpr va_t CallsWide = 0x4010b0, Shifts = 0x4010d0, Spare = 0x4010e0;
constexpr va_t Both = 0x4010f0, Last = 0x401100;

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::MixedARMThumb;
  Image.Base = 0x400000;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  // What the image's mapping symbols say each run of the section holds.
  Image.ARMCodeRegions = {
      {0x401000, 0x401048, ARMCodeRegionKind::ARM},
      {0x401048, 0x401050, ARMCodeRegionKind::Data},
      {0x401050, 0x401064, ARMCodeRegionKind::ARM},
      {0x401064, 0x401074, ARMCodeRegionKind::Data},
      {0x401074, 0x4010f0, ARMCodeRegionKind::ARM},
      {0x4010f0, 0x401000 + sizeof(Code), ARMCodeRegionKind::Thumb},
  };
  return Image;
}

std::string decompile() {
  return fasttest::decompile(fixtureImage(), {{AddOne, "add_one"},
                                              {Keeps, "keeps"},
                                              {Either, "either"},
                                              {Pooled, "pooled"},
                                              {Classify, "classify"},
                                              {Wide, "wide"},
                                              {CallsWide, "calls_wide"},
                                              {Shifts, "shifts"},
                                              {Spare, "spare"},
                                              {Both, "both"},
                                              {Last, "last"}});
}

/// An ARM image of \p Words at 0x401000, in \p Format.
BinaryImage armWordsImage(llvm::ArrayRef<uint32_t> Words,
                          BinaryFormat Format = BinaryFormat::ELF) {
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = Format;
  Image.Mode = InstructionMode::MixedARMThumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  Image.ARMCodeRegions = {
      {0x401000, 0x401000 + Code.size(), ARMCodeRegionKind::ARM}};
  return Image;
}

// AAPCS has the caller widen an argument narrower than a register, so a
// function that keeps one or passes it on reads the register whole. All its
// callers together say how wide the argument is: where each gives it a number
// of a byte, and one cuts a value to that or two read one, it is a byte.
TEST(FastARM, AParameterIsAsWideAsEveryCallerMakesIt) {
  BinaryImage Image = armWordsImage({
      0xe2800001, // 0x401000 tick: add r0, r0, #1
      0xe12fff1e, //   bx lr
      0xe92d4010, // 0x401008 send: push {r4, lr}
      0xe5820000, //   str r0, [r2]
      0xe5821004, //   str r1, [r2, #0x4]
      0xe3a00005, //   mov r0, #5
      0xebfffff8, //   bl tick
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x401020 reads_one: push {r4, lr}
      0xe6ff1071, //   uxth r1, r1
      0xe5d00000, //   ldrb r0, [r0]
      0xebfffff5, //   bl send
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x401034 cuts_one: push {r4, lr}
      0xe20100ff, //   and r0, r1, #255
      0xe3a01c03, //   mov r1, #768
      0xebfffff0, //   bl send
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x401048 relay: push {r4, lr}
      0xe3a01005, //   mov r1, #5
      0xebffffec, //   bl send
      0xe2800001, //   add r0, r0, #1
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x40105c calls_relay: push {r4, lr}
      0xe6ef0070, //   uxtb r0, r0
      0xebfffff7, //   bl relay
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x40106c mixes: push {r4, lr}
      0xe5810000, //   str r0, [r1]
      0xebffffe1, //   bl tick
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x40107c mixes_byte: push {r4, lr}
      0xe6ef0070, //   uxtb r0, r0
      0xebfffff8, //   bl mixes
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x40108c mixes_word: push {r4, lr}
      0xe5900000, //   ldr r0, [r0]
      0xebfffff4, //   bl mixes
      0xe8bd8010, //   pop {r4, pc}
      0xe5810000, // 0x40109c keeps: str r0, [r1]
      0xe12fff1e, //   bx lr
      0xe92d4010, // 0x4010a4 keeps_byte: push {r4, lr}
      0xe6ef0070, //   uxtb r0, r0
      0xebfffffa, //   bl keeps
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x4010b4 reads_byte: push {r4, lr}
      0xe5d00000, //   ldrb r0, [r0]
      0xeb000000, //   bl counts
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x4010c4 counts: push {r4, lr}
      0xe5810000, //   str r0, [r1]
      0xe3a00000, //   mov r0, #0
      0xebffffca, //   bl tick
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x4010d8 entry: push {r4, lr}
      0xe5810000, //   str r0, [r1]
      0xe3a00000, //   mov r0, #0
      0xebffffc5, //   bl tick
      0xe8bd8010, //   pop {r4, pc}
      0xe92d4010, // 0x4010ec calls_entry: push {r4, lr}
      0xe6ef0070, //   uxtb r0, r0
      0xebfffff7, //   bl entry
      0xe8bd8010, //   pop {r4, pc}
  });
  Image.Entry = 0x4010d8;
  const std::vector<std::pair<va_t, std::string>> Functions = {
      {0x401000, "tick"},        {0x401008, "send"},
      {0x401020, "reads_one"},   {0x401034, "cuts_one"},
      {0x401048, "relay"},       {0x40105c, "calls_relay"},
      {0x40106c, "mixes"},       {0x40107c, "mixes_byte"},
      {0x40108c, "mixes_word"},  {0x40109c, "keeps"},
      {0x4010a4, "keeps_byte"},  {0x4010b4, "reads_byte"},
      {0x4010c4, "counts"},      {0x4010d8, "entry"},
      {0x4010ec, "calls_entry"},
  };
  const std::string Text = fasttest::decompile(Image, Functions);
  for (const char *Heading : {
           // One caller cuts the first argument to a byte, others read one
           // or were given one; the second fits in two bytes in every call.
           "send(uint8_t r0, uint16_t r1, uint32_t r2)",
           // Its caller cuts what it gives.
           "relay(uint8_t r0, ",
           // One caller gives it a whole word.
           "mixes(uint32_t r0, uint32_t r1)",
           // One that calls nothing is told by its own code.
           "keeps(uint32_t r0, uint32_t r1)",
           // A byte a single caller reads may become any number.
           "counts(uint32_t r0, uint32_t r1)",
           // What callers the image does not show give is not known.
           "entry(uint32_t r0, uint32_t r1)",
       })
    EXPECT_NE(Text.find(std::string(" ") + Heading), std::string::npos)
        << Heading << '\n'
        << Text;
  // The text reads the narrower parameter as the whole number.
  EXPECT_NE(functionText(Text, "send").find("*(uint32_t *)r2 = r0;"),
            std::string::npos)
      << Text;
  // One whose address is held somewhere may be called from there with
  // anything.
  static constexpr uint8_t Table[] = {0x08, 0x10, 0x40, 0x00};
  fasttest::mapBytes(Image, ".data", 0x403000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Table), std::end(Table));
  const std::string Held = fasttest::decompile(Image, Functions);
  EXPECT_NE(Held.find(" send(uint32_t r0, uint32_t r1, uint32_t r2)"),
            std::string::npos)
      << Held;
  EXPECT_NE(Held.find(" relay(uint8_t r0, "), std::string::npos) << Held;
}

// Both ways an ARM function sets up r11 leave it at the word right below
// the stack pointer the function starts with, whether or not that word is
// the link register's, and its operands count from there.
TEST(FastARM, SlotsAreCountedFromWhereTheFramePointerPoints) {
  const std::string Out = fasttest::decompile(
      armWordsImage({
          0xe92d4800, // 0x401000 calls: push {r11, lr}
          0xe28db004, //   add r11, sp, #4
          0xe24dd008, //   sub sp, sp, #8
          0xe24b0008, //   sub r0, r11, #8
          0xeb00000e, //   bl h
          0xe51b0008, //   ldr r0, [r11, #-8]
          0xe24bd004, //   sub sp, r11, #4
          0xe8bd8800, //   pop {r11, pc}
          0xe52db004, // 0x401020 leaf: str r11, [sp, #-4]!
          0xe28db000, //   add r11, sp, #0
          0xe24dd00c, //   sub sp, sp, #12
          0xe3a03000, //   mov r3, #0
          0xe50b3008, //   str r3, [r11, #-8]
          0xe24b0008, //   sub r0, r11, #8
          0xe3a03001, //   mov r3, #1
          0xe5803000, //   str r3, [r0]
          0xe51b0008, //   ldr r0, [r11, #-8]
          0xe28bd000, //   add sp, r11, #0
          0xe49db004, //   ldr r11, [sp], #4
          0xe12fff1e, //   bx lr
          0xe3a03001, // 0x401050 h: mov r3, #1
          0xe5803000, //   str r3, [r0]
          0xe12fff1e, //   bx lr
      }),
      {{0x401000, "calls"}, {0x401020, "leaf"}, {0x401050, "h"}});
  const std::string Calls = functionText(Out, "calls");
  EXPECT_NE(Calls.find("h(&var_8);"), std::string::npos) << Out;
  EXPECT_NE(Calls.find("return var_8;"), std::string::npos) << Out;
  const std::string Leaf = functionText(Out, "leaf");
  EXPECT_NE(Leaf.find("    var_8 = 1;\n"), std::string::npos) << Out;
}

// A landing pad that stores the exception object it starts with into a
// slot nothing reads stores no value of the program's, as a store of an
// argument as it was passed is not: in every pad, though each starts with
// the exception object the first pad names.
TEST(FastARM, ALandingPadStoringTheExceptionUnreadStoresNothing) {
  BinaryImage Image = armWordsImage({
      0xe92d4010, // 0x401000 f: push {r4, lr}
      0xe24dd008, //   sub sp, sp, #8
      0xeb000006, //   bl g
      0xeb000005, //   bl g
      0xe28dd008, //   add sp, sp, #8
      0xe8bd8010, //   pop {r4, pc}
      0xe58d0000, // 0x401018 pad: str r0, [sp]
      0xe7f000f0, //   udf #0
      0xe58d0000, // 0x401020 pad: str r0, [sp]
      0xe7f000f0, //   udf #0
      0xe12fff1e, // 0x401028 g: bx lr
  });
  ExceptionFunction Unwind;
  Unwind.CodeRange = {0x401000, 0x401028};
  Unwind.Personality = ExceptionPersonality::GxxPersonalityV0;
  ItaniumEHInfo Table;
  Table.IsCallSiteAddressForm = true;
  for (const auto &[Call, Pad] :
       {std::pair<va_t, va_t>{0x401008, 0x401018}, {0x40100c, 0x401020}}) {
    ItaniumCallSite Site;
    Site.GuardedRange = {Call, Call + 4};
    Site.LandingPadVA = Pad;
    Table.CallSites.push_back(Site);
  }
  Unwind.Itanium = Table;
  Image.ExceptionMetadata.Functions.push_back(Unwind);
  Image.ExceptionMetadata.rebuildIndex();
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "f"}, {0x401028, "g"}});
  const std::string F = functionText(Out, "f");
  EXPECT_NE(F.find("unwinding enters here"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(F)) << Out;
}

// AAPCS, and Windows on ARM, pass the arguments past r3 in words from the
// stack pointer, an argument of two words from an even one: a word a
// function does not read below its last is no argument, which its heading
// names none of and its calls pass nothing in. The call says which word
// the one after it is.
TEST(FastARM, AFunctionTakesOnlyTheStackWordsItReads) {
  for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF}) {
    SCOPED_TRACE(Format == BinaryFormat::ELF ? "ELF" : "COFF");
    const BinaryImage Image = armWordsImage(
        {
            0xe59d0000, // 0x401000 takes: ldr r0, [sp]
            0xe59d1008, //   ldr r1, [sp, #8]
            0xe0800001, //   add r0, r0, r1
            0xe12fff1e, //   bx lr
            0xe92d4010, // 0x401010 calls: push {r4, lr}
            0xe24dd010, //   sub sp, sp, #16
            0xe3a04005, //   mov r4, #5
            0xe58d4000, //   str r4, [sp]
            0xe3a04007, //   mov r4, #7
            0xe58d4008, //   str r4, [sp, #8]
            0xebfffff4, //   bl takes
            0xe28dd010, //   add sp, sp, #16
            0xe8bd8010, //   pop {r4, pc}
        },
        Format);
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

// A word the callee does not take, which the caller stores anyway, stays
// the caller's store; the words on either side are the call's.
TEST(FastARM, ACallPassesTheWordsAroundOneItsCalleeDoesNotTake) {
  const BinaryImage Image = armWordsImage({
      0xe59d0000, // 0x401000 takes: ldr r0, [sp]
      0xe59d1008, //   ldr r1, [sp, #8]
      0xe0800001, //   add r0, r0, r1
      0xe12fff1e, //   bx lr
      0xe92d4010, // 0x401010 calls: push {r4, lr}
      0xe24dd010, //   sub sp, sp, #16
      0xe3a04005, //   mov r4, #5
      0xe58d4000, //   str r4, [sp]
      0xe3a04006, //   mov r4, #6
      0xe58d4004, //   str r4, [sp, #4]
      0xe3a04007, //   mov r4, #7
      0xe58d4008, //   str r4, [sp, #8]
      0xebfffff2, //   bl takes
      0xe28dd010, //   add sp, sp, #16
      0xe8bd8010, //   pop {r4, pc}
  });
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "takes"}, {0x401010, "calls"}});
  const std::string Calls = functionText(Out, "calls");
  EXPECT_NE(Calls.find("takes(5, /* stack_8 */ 7)"), std::string::npos) << Out;
  EXPECT_NE(Calls.find(" = 6;"), std::string::npos) << Out;
  EXPECT_EQ(Calls.find(" = 5;"), std::string::npos) << Out;
  EXPECT_EQ(Calls.find(" = 7;"), std::string::npos) << Out;
}

// A function that stores a word for the function it jumps to takes the
// words around it that it leaves in place, and not that one.
TEST(FastARM, AJumpTakesTheWordsItLeavesInPlace) {
  const BinaryImage Image = armWordsImage({
      0xe59d0000, // 0x401000 sums: ldr r0, [sp]
      0xe59d1004, //   ldr r1, [sp, #4]
      0xe59d2008, //   ldr r2, [sp, #8]
      0xe0800001, //   add r0, r0, r1
      0xe0800002, //   add r0, r0, r2
      0xe12fff1e, //   bx lr
      0xe320f000, //   nop
      0xe320f000, //   nop
      0xe3a0c009, // 0x401020 passes: mov r12, #9
      0xe58dc004, //   str r12, [sp, #4]
      0xeafffff4, //   b sums
  });
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "sums"}, {0x401020, "passes"}});
  EXPECT_NE(Out.find("sums(uint32_t stack_0, uint32_t stack_4, "
                     "uint32_t stack_8)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("passes(uint32_t stack_0, uint32_t stack_8)"),
            std::string::npos)
      << Out;
  EXPECT_NE(functionText(Out, "passes").find("sums(stack_0, 9, stack_8)"),
            std::string::npos)
      << Out;
}

TEST(FastARM, CartridgeWaitCannotReuseAnOldBranchAddress) {
  BinaryImage Image = armWordsImage(
      {
          0xe28f3008, // adr r3,0x401010
          0xef050000, // swi VBlankIntrWait
          0xe12fff13, // bx r3
          0xe12fff1e, // bx lr
          0xe2800007, // add r0,r0,#7
          0xe12fff1e, // bx lr
      },
      BinaryFormat::Raw);
  Image.ARMGameBoyAdvance = true;
  const auto Out = fasttest::decompile(Image, {{0x401000, "entry"}});
  EXPECT_NE(Out.find("__gba_swi_vblank_intr_wait()"), std::string::npos) << Out;
  EXPECT_NE(Out.find("__gba_swi_unspecified(5, 3)"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("return r0 + 7;"), std::string::npos) << Out;
}

TEST(FastARM, CodeAfterACartridgeResetCallCannotSupplyAResult) {
  for (const bool Conditional : {false, true}) {
    SCOPED_TRACE(Conditional);
    BinaryImage Image = armWordsImage(
        {
            0xe92d4010,                              // 0x401000 push {r4, lr}
            0xeb000001,                              // bl restart
            0xe3a0003d,                              // mov r0, #61
            0xe8bd8010,                              // pop {r4, pc}
            0xe3500009,                              // 0x401010 cmp r0, #9
            Conditional ? 0x0f000000u : 0xef000000u, // swieq or swi SoftReset
            0xe12fff1e,                              // bx lr
        },
        BinaryFormat::Raw);
    Image.ARMGameBoyAdvance = true;
    const auto Out = fasttest::decompile(
        Image, {{0x401000, "entry"}, {0x401010, "restart"}});
    const auto Text = functionText(Out, "entry");
    EXPECT_NE(Text.find("restart("), std::string::npos) << Out;
    EXPECT_EQ(Text.find("return 0x3d;") != std::string::npos, Conditional)
        << Out;
  }
}

TEST(FastARM, AJumpToANonReturningTargetHasNoResult) {
  BinaryImage Image = armWordsImage(
      {
          0xea000000, // 0x401000 enter: b restart
          0xeaffffff, // 0x401004 relay: b restart
          0xef000000, // 0x401008 restart: swi SoftReset
      },
      BinaryFormat::Raw);
  Image.ARMGameBoyAdvance = true;
  const auto Out = fasttest::decompile(
      Image, {{0x401000, "enter"}, {0x401004, "relay"}, {0x401008, "restart"}});
  EXPECT_NE(Out.find("__gba_swi_soft_reset();"), std::string::npos) << Out;
  for (auto Name : {"enter", "relay"}) {
    const auto Text = functionText(Out, Name);
    EXPECT_NE(Text.find("restart();"), std::string::npos) << Out;
    EXPECT_EQ(Text.find("return"), std::string::npos) << Out;
  }
}

TEST(FastARM, CartridgeDataPortIsNotAnImmutableNumber) {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::Raw;
  Image.Mode = InstructionMode::ARM;
  Image.Base = 0x08000000;
  Image.Entry = Image.Base + 0xd0;
  Image.ARMCodeModeEntries[Image.Entry] = InstructionMode::ARM;
  // ldr r0, [pc, #-20] reads a word at 0x080000c4, then bx lr.
  constexpr uint8_t Bytes[] = {0x78, 0x56, 0x34, 0x12, 0,    0,    0,
                               0,    0,    0,    0,    0,    0x14, 0x00,
                               0x1f, 0xe5, 0x1e, 0xff, 0x2f, 0xe1};
  fasttest::mapBytes(Image, "rom", Image.Base + 0xc4,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const auto Decompile = [&] {
    return fasttest::decompile(Image, {{Image.Entry, "sample"}});
  };
  const auto Flat = Decompile();
  EXPECT_NE(Flat.find("return 0x12345678;"), std::string::npos) << Flat;
  Image.ARMGameBoyAdvance = true;
  const auto GBA = Decompile();
  EXPECT_NE(GBA.find("return "), std::string::npos) << GBA;
  EXPECT_EQ(GBA.find("0x12345678"), std::string::npos) << GBA;
  EXPECT_NE(GBA.find("80000C4"), std::string::npos) << GBA;
  EXPECT_NE(GBA.find("volatile uint32_t"), std::string::npos) << GBA;
}

TEST(FastARM, AVariableDeviceAddressKeepsTheIndexAndBothReads) {
  // r0 & 7 can select either word in the register pair. Both reads also
  // use the low two bits for rotation. The difference is not always zero.
  const auto Read = [](uint32_t Base) {
    auto Image = armWordsImage({0xe59f3010, 0xe2001007, 0xe7930001, 0xe7933001,
                                0xe0400003, 0xe12fff1e, Base},
                               BinaryFormat::Raw);
    Image.ARMGameBoyAdvance = true;
    return fasttest::decompile(Image, {{Image.Entry, "difference"}});
  };
  const auto Text = Read(0x040000a0);
  EXPECT_EQ(llvm::StringRef(Text).count("volatile uint32_t"), 2u) << Text;
  EXPECT_NE(Text.find("r0 & 7"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("return 0;"), std::string::npos) << Text;
  EXPECT_EQ(Read(0x02000088).find("volatile"), std::string::npos);
}

TEST(FastARM, AVariableLaneKeepsEachDeviceRead) {
  // r1 = r0 & 1. Both r3+0 and r3+1 lie in the word at 0x040000a0.
  auto Image = armWordsImage({0xe59f3010, 0xe2001001, 0xe7930001, 0xe7933001,
                              0xe0400003, 0xe12fff1e, 0x040000a1},
                             BinaryFormat::Raw);
  Image.ARMGameBoyAdvance = true;
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "diff"}});
  EXPECT_EQ(llvm::StringRef(Text).count("volatile uint32_t"), 2u) << Text;
  EXPECT_EQ(llvm::StringRef(Text).count("0x40000A0"), 2u) << Text;
  EXPECT_EQ(Text.find("return 0;"), std::string::npos) << Text;
}

TEST(FastARM, SignedHalfwordUsesOneByteAtAnOddAddress) {
  const auto Read = [](uint32_t Port) {
    auto Image = armWordsImage({0xe59f3004, 0xe1d300f0, 0xe12fff1e, Port},
                               BinaryFormat::Raw);
    Image.ARMGameBoyAdvance = true;
    return fasttest::decompile(Image, {{Image.Entry, "sample"}});
  };
  const auto Odd = Read(0x040000a1);
  EXPECT_NE(Odd.find("volatile uint8_t"), std::string::npos) << Odd;
  EXPECT_NE(Odd.find("return (int8_t)"), std::string::npos) << Odd;
  const auto Even = Read(0x040000a0);
  EXPECT_NE(Even.find("volatile uint16_t"), std::string::npos) << Even;
  EXPECT_NE(Even.find("return (int16_t)"), std::string::npos) << Even;
}

TEST(FastARM, OnlyARM7RotatesTheAlignedWord) {
  // ldr r0,[pc,#1] points at the second byte of the first word.
  auto Image = armWordsImage({0xe59f0001, 0xe12fff1e, 0x4f4e4d4c, 0x53525150},
                             BinaryFormat::Raw);
  const auto Run = [&] {
    return fasttest::decompile(Image, {{Image.Entry, "read_word"}});
  };
  const auto Flat = Run();
  EXPECT_NE(Flat.find("return 0x504f4e4d;"), std::string::npos) << Flat;
  Image.ARMGameBoyAdvance = true;
  const auto Cartridge = Run();
  EXPECT_NE(Cartridge.find("return 0x4c4f4e4d;"), std::string::npos)
      << Cartridge;
}

TEST(FastARM, DeviceReadsAndWritesAreSeparateStatements) {
  // Read the same halfword twice and subtract, discard an input sample,
  // or write two halfwords before reading the register back.
  const auto Run = [](llvm::ArrayRef<uint32_t> Words, bool Cartridge) {
    BinaryImage Image = armWordsImage(Words, BinaryFormat::Raw);
    Image.ARMGameBoyAdvance = Cartridge;
    return fasttest::decompile(Image, {{Image.Entry, "sample"}});
  };
  constexpr uint32_t Diff[] = {0xe59f300c, 0xe1d300b0, 0xe1d310b0,
                               0xe0500001, 0xe12fff1e, 0x04000130};
  constexpr uint32_t Discard[] = {0xe59f3008, 0xe1d310b0, 0xe3b00007,
                                  0xe12fff1e, 0x04000130};
  constexpr uint32_t Store[] = {0xe59f300c, 0xe1c300b0, 0xe1c310b0,
                                0xe1d300b0, 0xe12fff1e, 0x04000000};
  const auto Difference = Run(Diff, true);
  EXPECT_EQ(llvm::StringRef(Difference).count("volatile uint16_t"), 2u)
      << Difference;
  EXPECT_EQ(Difference.find("return 0;"), std::string::npos) << Difference;
  const auto Dead = Run(Discard, true);
  EXPECT_EQ(llvm::StringRef(Dead).count("volatile uint16_t"), 1u) << Dead;
  EXPECT_NE(Dead.find("return 7;"), std::string::npos) << Dead;
  const auto Writes = Run(Store, true);
  EXPECT_EQ(llvm::StringRef(Writes).count("volatile uint16_t"), 3u) << Writes;
  const auto Flat = Run(Diff, false);
  EXPECT_EQ(Flat.find("volatile"), std::string::npos) << Flat;
}

TEST(FastARM, DirectBranchCarriesTheProvenEntryState) {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Mode = InstructionMode::MixedARMThumb;
  Image.Entry = AddOne;
  // b target; .word data; target: add r0,r0,#7; bx lr
  constexpr uint8_t Bytes[] = {0x00, 0x00, 0x00, 0xea, 0xff, 0xff, 0xff, 0xff,
                               0x07, 0x00, 0x80, 0xe2, 0x1e, 0xff, 0x2f, 0xe1};
  fasttest::mapBytes(Image, ".text", AddOne,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  fasttest::setFormat(Image, BinaryFormat::MachO);
  Image.ARMCodeModeEntries[AddOne] = InstructionMode::ARM;
  const auto Text = fasttest::decompile(Image, {{AddOne, "branch"}});
  EXPECT_NE(Text.find("return r0 + 7;"), std::string::npos) << Text;

  Image.ARMCodeModeEntries[AddOne + 8] = InstructionMode::Thumb;
  const auto Conflict = fasttest::decompile(Image, {{AddOne, "branch"}});
  EXPECT_NE(Conflict.find("left out"), std::string::npos) << Conflict;
  EXPECT_EQ(Conflict.find("return r0 + 7;"), std::string::npos) << Conflict;
}

TEST(FastARM, ReadsACallAndWhatItKeeps) {
  const std::string Text = decompile();
  const std::string Callee = functionText(Text, "add_one");
  EXPECT_NE(Callee.find("add_one(uint32_t r0)"), std::string::npos) << Callee;
  EXPECT_NE(Callee.find("return r0 + 1;"), std::string::npos) << Callee;
  const std::string Caller = functionText(Text, "keeps");
  EXPECT_NE(Caller.find("keeps(uint32_t r0, uint32_t r1)"), std::string::npos)
      << Caller;
  EXPECT_NE(Caller.find("add_one(r0)"), std::string::npos) << Caller;
  for (const char *Absent : {"lr", "local_", "var_", "pc"})
    EXPECT_EQ(Caller.find(Absent), std::string::npos) << Caller;
}

// Two instructions in a row, one under a condition and one under its
// opposite, are the two arms of one test: no flag is kept for the second.
TEST(FastARM, WritesInstructionsUnderOppositeConditionsAsOneTest) {
  const std::string Function = functionText(decompile(), "either");
  // One store where the test holds and the other where it does not, in
  // the order the code has them.
  const size_t Test = Function.find("if (r0 != 0) {");
  const size_t Under = Function.find("*(uint32_t *)r2 = r1;");
  const size_t Else = Function.find("else {", Test);
  const size_t After = Function.find("*(uint32_t *)r3 = r1;");
  ASSERT_NE(Test, std::string::npos) << Function;
  ASSERT_NE(Under, std::string::npos) << Function;
  ASSERT_NE(Else, std::string::npos) << Function;
  ASSERT_NE(After, std::string::npos) << Function;
  EXPECT_LT(Test, Under) << Function;
  EXPECT_LT(Under, Else) << Function;
  EXPECT_LT(Else, After) << Function;
  EXPECT_EQ(Function.find("if (", Test + 1), std::string::npos) << Function;
  EXPECT_EQ(Function.find("z = "), std::string::npos) << Function;
}

// Each store extends the path of the earlier stores under the same
// condition, even when the walk has started a new chunk since then.
TEST(FastARM, JoinsConditionalStoresAcrossOperationChunks) {
  constexpr size_t Pairs = fast::limits::kWalkChunkOperations / 4;
  std::vector<uint32_t> Words = {0xe3500000}; // cmp r0, #0
  for (size_t I = 0; I < Pairs; ++I) {
    Words.push_back(0x15821000); // strne r1, [r2]
    Words.push_back(0x05831000); // streq r1, [r3]
  }
  Words.push_back(0xe12fff1e); // bx lr
  fast::FastDecompileStats Stats;
  const auto Text =
      fasttest::decompile(armWordsImage(Words), {{0x401000, "stores"}}, &Stats);
  ASSERT_EQ(Stats.LeftOut, 0u) << Text;
  ASSERT_GT(Stats.Operations, fast::limits::kWalkChunkOperations);
  const llvm::StringRef Body(Text);
  EXPECT_EQ(Body.count("if ("), 1u);
  EXPECT_EQ(Body.count("*(uint32_t *)r2 = r1;"), Pairs);
  EXPECT_EQ(Body.count("*(uint32_t *)r3 = r1;"), Pairs);
  EXPECT_LT(Body.rfind("*(uint32_t *)r2"), Body.find("*(uint32_t *)r3"));
}

TEST(FastARM, ReadsAConstantKeptAmongTheCode) {
  const std::string Function = functionText(decompile(), "pooled");
  EXPECT_NE(Function.find("return 0x12345678;"), std::string::npos) << Function;
}

TEST(FastARM, ReadsAJumpTableKeptAmongTheCode) {
  const std::string Function = functionText(decompile(), "classify");
  EXPECT_NE(Function.find("switch ("), std::string::npos) << Function;
  for (const char *Line : {"case 0:", "case 3:", "return 0xa;", "return 0x14;",
                           "return 0x1e;", "return 0x28;", "return 0;"})
    EXPECT_NE(Function.find(Line), std::string::npos) << Function;
}

// The 64-bit argument of wide is in r2 and r3: r1, which nothing reads, is
// the padding before it, in the heading and at the call.
TEST(FastARM, LeavesOutThePaddingBeforeANamedArgumentOfTwoRegisters) {
  const std::string Text = decompile();
  const std::string Callee = functionText(Text, "wide");
  EXPECT_NE(Callee.find("wide(uint32_t r0, uint32_t r2, uint32_t r3)"),
            std::string::npos)
      << Callee;
  const std::string Caller = functionText(Text, "calls_wide");
  EXPECT_NE(Caller.find("calls_wide(uint32_t r0)"), std::string::npos)
      << Caller;
  EXPECT_NE(Caller.find("wide(r0, /* r2 */ 5, 0)"), std::string::npos)
      << Caller;
}

// A register below one that is read, itself read only past a call, looks
// like the padding before an argument of two registers until the call is
// known to leave it alone: the heading names it once the text reads it.
//
//   0x00 next:   add r0, r0, #4; bx lr
//   0x08 stores: push {r4, r5, r6, lr}; mov r5, r2; bl next; cmp r0, #8;
//                beq 1f; str r1, [r0]; str r5, [r0, #4];
//                1: pop {r4, r5, r6, pc}
TEST(FastARM, NamesARegisterReadPastACallThatLeavesItAlone) {
  const std::string Text = fasttest::decompile(
      armWordsImage({0xe2800004, 0xe12fff1e, 0xe92d4070, 0xe1a05002, 0xebfffffa,
                     0xe3500008, 0x0a000001, 0xe5801000, 0xe5805004,
                     0xe8bd8070}),
      {{0x401000, "next"}, {0x401008, "stores"}});
  const std::string Function = functionText(Text, "stores");
  EXPECT_NE(Function.find("stores(uint32_t r0, uint32_t r1, uint32_t r2)"),
            std::string::npos)
      << Function;
}

// Nor is one that nothing but a later call reads, past a call that leaves it
// alone.
//
//   0x00 line:   mov r0, #32; bx lr
//   0x08 flush:  str r1, [r0]; str r2, [r0, #4]; bx lr
//   0x14 ranges: push {r4, lr}; mov r4, r0; bl line; cmp r2, #2;
//                lsl r2, r0, #1; bne 1f; mov r0, r4; bl flush;
//                1: pop {r4, pc}
TEST(FastARM, NamesARegisterPassedOnPastACallThatLeavesItAlone) {
  const std::string Text = fasttest::decompile(
      armWordsImage({0xe3a00020, 0xe12fff1e, 0xe5801000, 0xe5802004, 0xe12fff1e,
                     0xe92d4010, 0xe1a04000, 0xebfffff7, 0xe3520002, 0xe1a02080,
                     0x1a000001, 0xe1a00004, 0xebfffff4, 0xe8bd8010}),
      {{0x401000, "line"}, {0x401008, "flush"}, {0x401014, "ranges"}});
  const std::string Function = functionText(Text, "ranges");
  EXPECT_NE(Function.find("ranges(uint32_t r0, uint32_t r1, uint32_t r2)"),
            std::string::npos)
      << Function;
}

// AAPCS passes the floating arguments of a variable argument list in the
// integer registers: a function that reads all eight floating argument
// registers takes eight arguments, and none of them is such a list's.
//
//   sums: vadd.f64 d0, d0, d1; ... vadd.f64 d0, d0, d7; bx lr
TEST(FastARM, AFunctionThatReadsEveryFloatingArgumentHasNoVariableList) {
  const std::string Function = functionText(
      fasttest::decompile(
          armWordsImage({0xee300b01, 0xee300b02, 0xee300b03, 0xee300b04,
                         0xee300b05, 0xee300b06, 0xee300b07, 0xe12fff1e}),
          {{0x401000, "sums"}}),
      "sums");
  EXPECT_EQ(Function.find("..."), std::string::npos) << Function;
  EXPECT_NE(Function.find("s14_0)"), std::string::npos) << Function;
}

// A shift by a register shifts by its low byte, which may be the width or
// more; C leaves that undefined.
TEST(FastARM, TestsAShiftCountThatMayReachTheWidth) {
  const std::string Function = functionText(decompile(), "shifts");
  EXPECT_NE(Function.find("(r1 & 0xff) < 32 ? r0 << (r1 & 0xff) : 0"),
            std::string::npos)
      << Function;
}

// r3 is pushed beside the return address to keep the stack aligned: the
// function does not take it.
TEST(FastARM, TakesNoArgumentItOnlyPushesForTheRoom) {
  const std::string Function = functionText(decompile(), "spare");
  EXPECT_NE(Function.find("spare(uint32_t r0)"), std::string::npos) << Function;
  EXPECT_FALSE(fasttest::namesFrameSlot(Function)) << Function;
}

// The instructions an IT instruction makes conditional are read in its
// light, and two under one condition are one test.
TEST(FastARM, ReadsThumbInstructionsUnderOneCondition) {
  const std::string Function = functionText(decompile(), "both");
  EXPECT_NE(Function.find("both(uint32_t r0, uint32_t r1, uint32_t r2, "
                          "uint32_t r3)"),
            std::string::npos)
      << Function;
  const size_t Test = Function.find("if (r0 != 0) {");
  const size_t First = Function.find("*(uint32_t *)r2 = r1;");
  const size_t Second = Function.find("*(uint32_t *)r3 = r1;");
  const size_t End = Function.find("}", Test);
  ASSERT_NE(Test, std::string::npos) << Function;
  ASSERT_NE(First, std::string::npos) << Function;
  ASSERT_NE(Second, std::string::npos) << Function;
  EXPECT_LT(Test, First) << Function;
  EXPECT_LT(First, Second) << Function;
  EXPECT_LT(Second, End) << Function;
  EXPECT_EQ(Function.find("z = "), std::string::npos) << Function;
}

// A return under a condition leaves the code after it to run where the
// condition fails.
TEST(FastARM, ReadsAReturnUnderACondition) {
  const std::string Function = functionText(decompile(), "last");
  // The store and the return, of what the function was passed, are under
  // the test; where it fails the function goes on to return 9.
  EXPECT_NE(Function.find("if (r0 != 0) {\n        return 9;"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("*(uint32_t *)r2 = r1;\n    return r0;"),
            std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("z = "), std::string::npos) << Function;
}

// The lifter gives the program counter, before each instruction, the value
// it holds while that instruction runs: the address two instructions on.
// That constant is no address the function keeps, though it is the address
// of the function that starts there: a function another one ends eight
// bytes before still has only the callers the image shows, and returns
// nothing where none of them reads what it leaves.
//
//   first:  mov r0, #1; bx lr
//   second: ldr r0, [r1]; cmp r0, #0; strne r0, [r2]; bx lr
//   caller: push {r4, lr}; bl second; bl first; mov r0, #0; pop {r4, pc}
TEST(FastARM, TheProgramCountersValueIsNoAddressTheFunctionKeeps) {
  const uint8_t Text[] = {0x01, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x00,
                          0x00, 0x91, 0xe5, 0x00, 0x00, 0x50, 0xe3, 0x00, 0x00,
                          0x82, 0x15, 0x1e, 0xff, 0x2f, 0xe1, 0x10, 0x40, 0x2d,
                          0xe9, 0xf9, 0xff, 0xff, 0xeb, 0xf6, 0xff, 0xff, 0xeb,
                          0x00, 0x00, 0xa0, 0xe3, 0x10, 0x80, 0xbd, 0xe8};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::ARM;
  Image.Base = 0x400000;
  Image.Entry = 0x401018;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Listing = fasttest::decompile(
      Image, {{0x401000, "first"}, {0x401008, "second"}, {0x401018, "caller"}});
  const std::string Second = functionText(Listing, "second");
  EXPECT_NE(Second.find("*(uint32_t *)r2 = "), std::string::npos) << Second;
  EXPECT_EQ(Second.find("return"), std::string::npos) << Second;
  EXPECT_NE(functionText(Listing, "first").find("return 1;"), std::string::npos)
      << Listing;
}

// The remainder of a signed division by a power of two is computed without
// dividing: the low bits of the number where it is positive, and otherwise
// the low bits of its negation, negated. It is written as the remainder.
//
//   wrap: rsbs r2, r0, #0; and r0, r0, #127; and r2, r2, #127; it pl;
//         rsbpl r0, r2, #0; bx lr
//   user: push {r4, lr}; bl wrap; adds r0, #1; pop {r4, pc}
TEST(FastARM, WritesASignedRemainderByAPowerOfTwoAsOne) {
  const uint8_t Text[] = {0x42, 0x42, 0x00, 0xf0, 0x7f, 0x00, 0x02, 0xf0, 0x7f,
                          0x02, 0x58, 0xbf, 0x50, 0x42, 0x70, 0x47, 0x10, 0xb5,
                          0xff, 0xf7, 0xf5, 0xff, 0x01, 0x30, 0x10, 0xbd};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401010;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Wrap = functionText(
      fasttest::decompile(Image, {{0x401000, "wrap"}, {0x401010, "user"}}),
      "wrap");
  EXPECT_NE(Wrap.find("return (int32_t)r0 % 0x80;"), std::string::npos) << Wrap;
  EXPECT_EQ(Wrap.find("?"), std::string::npos) << Wrap;
}

// One register carries the first argument and the result. A way out that
// leaves it as the function was entered leaves there what the caller had:
// no result, though a pointer may call the function. So the function takes
// no argument for it, and a caller that set the register before the call
// neither passes it nor hands it back.
//
//   outer: push {r4, lr}; movs r0, #5; bl inner; pop {r4, pc}
//   inner: movw r3, #0x2000; movt r3, #0x40; movs r2, #1; str r2, [r3];
//          bx lr
//   entry: bx lr
//   data:  .word outer + 1, inner + 1
TEST(FastARM, WhatAFunctionWasEnteredWithIsNoResultOfIt) {
  const uint8_t Text[] = {0x10, 0xb5, 0x05, 0x20, 0x00, 0xf0, 0x04, 0xf8, 0x10,
                          0xbd, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x42, 0xf2,
                          0x00, 0x03, 0xc0, 0xf2, 0x40, 0x03, 0x01, 0x22, 0x1a,
                          0x60, 0x70, 0x47, 0x00, 0xbf, 0x70, 0x47};
  const uint8_t Data[] = {0x01, 0x10, 0x40, 0x00, 0x11, 0x10, 0x40, 0x00,
                          0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401020;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  fasttest::mapBytes(Image, ".data", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Data), std::end(Data));
  const std::string Whole = fasttest::decompile(
      Image, {{0x401000, "outer"}, {0x401010, "inner"}, {0x401020, "entry"}});
  const std::string Inner = functionText(Whole, "inner");
  EXPECT_NE(Inner.find("void inner()\n"), std::string::npos) << Whole;
  EXPECT_EQ(Inner.find("return"), std::string::npos) << Whole;
  const std::string Outer = functionText(Whole, "outer");
  EXPECT_NE(Outer.find("void outer()\n"), std::string::npos) << Whole;
  EXPECT_NE(Outer.find("    inner();\n"), std::string::npos) << Whole;
  EXPECT_EQ(Outer.find("return"), std::string::npos) << Whole;
}

// Many functions return a number of two registers here. The second word goes
// on to the function that takes both from the register the call left it in,
// in a later block too, where the first one was kept elsewhere meanwhile.
//
//   0x00 wide:   umull r0, r1, r0, r1; bx lr
//   0x08 take:   str r0, [r2]; str r1, [r2, #4]; bx lr
//   0x14 passes: push {r4, r5, r6, lr}; mov r4, r2; bl wide; mov r5, r0;
//                cmp r4, #0; beq 1f; mov r2, r4; mov r0, r5; bl take;
//                1: pop {r4, r5, r6, pc}
TEST(FastARM, TheSecondWordOfAResultIsPassedOnWhereItWasLeft) {
  const uint8_t Text[] = {
      0x90, 0x01, 0x81, 0xe0, 0x1e, 0xff, 0x2f, 0xe1, 0x00, 0x00, 0x82, 0xe5,
      0x04, 0x10, 0x82, 0xe5, 0x1e, 0xff, 0x2f, 0xe1, 0x70, 0x40, 0x2d, 0xe9,
      0x02, 0x40, 0xa0, 0xe1, 0xf7, 0xff, 0xff, 0xeb, 0x00, 0x50, 0xa0, 0xe1,
      0x00, 0x00, 0x54, 0xe3, 0x02, 0x00, 0x00, 0x0a, 0x04, 0x20, 0xa0, 0xe1,
      0x05, 0x00, 0xa0, 0xe1, 0xf3, 0xff, 0xff, 0xeb, 0x70, 0x80, 0xbd, 0xe8};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Whole = fasttest::decompile(
      Image, {{0x401000, "wide"}, {0x401008, "take"}, {0x401014, "passes"}});
  EXPECT_NE(functionText(Whole, "wide").find("uint64_t wide("),
            std::string::npos)
      << Whole;
  EXPECT_EQ(functionText(Whole, "passes").find("__second_result"),
            std::string::npos)
      << Whole;
}

// What a call was passed in the register of a result's second word, and
// left alone, is no second word of what the function returns, though a
// caller passes that register on.
//
//   0x00 differ: ldrb r2, [r0]; ldrb r3, [r1]; sub r0, r2, r3; bx lr
//   0x10 finds:  push {r4, r5, r6, lr}; mov r4, r0; mov r5, r1;
//                1: mov r1, r5; mov r0, r4; bl differ; cmp r0, #0;
//                addne r4, r4, #1; bne 1b; mov r0, r4; pop {r4, r5, r6, pc}
//   0x3c uses:   push {r4, lr}; bl finds; bl differ; pop {r4, pc}
TEST(FastARM, AnArgumentACallLeavesAloneIsNoSecondWordOfAResult) {
  const std::string Text = fasttest::decompile(
      armWordsImage({0xe5d02000, 0xe5d13000, 0xe0420003, 0xe12fff1e, 0xe92d4070,
                     0xe1a04000, 0xe1a05001, 0xe1a01005, 0xe1a00004, 0xebfffff5,
                     0xe3500000, 0x12844001, 0x1afffff9, 0xe1a00004, 0xe8bd8070,
                     0xe92d4010, 0xebfffff2, 0xebffffed, 0xe8bd8010}),
      {{0x401000, "differ"}, {0x401010, "finds"}, {0x40103c, "uses"}});
  const std::string Function = functionText(Text, "finds");
  EXPECT_NE(Function.find("uint32_t finds("), std::string::npos) << Function;
}

// Kept there past a call that does not take it, it is one: a compiler that
// sees what the call writes keeps both words of a result where they are.
//
//   0x00 digit:  sub r0, r0, #48; bx lr
//   0x08 number: push {r4, lr}; mov r4, r0; mov r2, #0; mov r1, #0;
//                1: ldrb r0, [r4], #1; bl digit; cmp r0, #10; bhs 2f;
//                adds r2, r2, r0; adc r1, r1, #0; b 1b;
//                2: mov r0, r2; pop {r4, pc}
//   0x3c stores: push {r4, lr}; mov r4, r1; bl number; str r0, [r4];
//                str r1, [r4, #4]; pop {r4, pc}
TEST(FastARM, TheSecondWordOfAResultIsKeptPastACallThatDoesNotTakeIt) {
  const std::string Text = fasttest::decompile(
      armWordsImage({0xe2400030, 0xe12fff1e, 0xe92d4010, 0xe1a04000, 0xe3a02000,
                     0xe3a01000, 0xe4d40001, 0xebfffff7, 0xe350000a, 0x2a000002,
                     0xe0922000, 0xe2a11000, 0xeafffff8, 0xe1a00002, 0xe8bd8010,
                     0xe92d4010, 0xe1a04001, 0xebffffef, 0xe5840000, 0xe5841004,
                     0xe8bd8010}),
      {{0x401000, "digit"}, {0x401008, "number"}, {0x40103c, "stores"}});
  const std::string Function = functionText(Text, "number");
  EXPECT_NE(Function.find("uint64_t number("), std::string::npos) << Function;
}

// ARM code keeps the words its instructions read by an offset from the
// program counter among them, past a return or a call that does not come
// back. A call followed by such a word of the function, at once or past
// the bytes that align it, is one that does not return, whether or not
// the function called is known for that: nothing is read from the word,
// and the function is not left out for bytes that decode as nothing.
//
//   stops: ldr r0, =0x1234b8b8; cbz r1, 1f; bx lr; 1: bl other;
//          .balign 4; .word 0x1234b8b8
//   other: movs r3, #1; str r3, [r0]; bx lr
//   entry: bx lr
TEST(FastARM, ACallFollowedByTheFunctionsOwnLiteralDoesNotReturn) {
  const uint8_t Text[] = {0x02, 0x48, 0x01, 0xb1, 0x70, 0x47, 0x00, 0xf0, 0x03,
                          0xf8, 0x00, 0x00, 0xb8, 0xb8, 0x34, 0x12, 0x01, 0x23,
                          0x03, 0x60, 0x70, 0x47, 0x00, 0xbf, 0x00, 0xbf, 0x00,
                          0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401020;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Whole = fasttest::decompile(
      Image, {{0x401000, "stops"}, {0x401010, "other"}, {0x401020, "entry"}});
  EXPECT_NE(Whole.find("3 functions, 0 left out"), std::string::npos) << Whole;
  const std::string Stops = functionText(Whole, "stops");
  EXPECT_NE(Stops.find("other(0x1234b8b8); // does not return"),
            std::string::npos)
      << Whole;
}

// The same word after a call of a function found never to return: the
// compiler knew the call does not come back, and the zeros that align the
// word are no code of the caller's.
//
//   stops: ldr r0, =0x1234b8b8; cbz r1, 1f; bx lr; 1: bl other;
//          .balign 4; .word 0x1234b8b8
//   other: b other
//   entry: bx lr
TEST(FastARM, ACallFoundNeverToReturnBeforeTheFunctionsOwnLiteralEndsThere) {
  const uint8_t Text[] = {0x02, 0x48, 0x01, 0xb1, 0x70, 0x47, 0x00, 0xf0, 0x03,
                          0xf8, 0x00, 0x00, 0xb8, 0xb8, 0x34, 0x12, 0xfe, 0xe7,
                          0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00,
                          0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401020;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Whole = fasttest::decompile(
      Image, {{0x401000, "stops"}, {0x401010, "other"}, {0x401020, "entry"}});
  // stops reads four instructions, other and entry one each.
  EXPECT_NE(Whole.find("3 functions, 0 left out; 6 instructions."),
            std::string::npos)
      << Whole;
  const std::string Stops = functionText(Whole, "stops");
  EXPECT_NE(Stops.find("other(); // does not return"), std::string::npos)
      << Whole;
}

// A no-op and the zeros that fill up to the next function after a call of
// a function found never to return are no code of the caller's.
//
//   forever: b forever; 7 x nop
//   caller:  push {r3, lr}; bl forever; nop; .hword 0
//   next:    bx lr
TEST(FastARM, FillerAfterACallFoundNeverToReturnEndsThere) {
  const uint8_t Text[] = {0xfe, 0xe7, 0x00, 0xbf, 0x00, 0xbf, 0x00,
                          0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf,
                          0x00, 0xbf, 0x08, 0xb5, 0xff, 0xf7, 0xf5,
                          0xff, 0x00, 0xbf, 0x00, 0x00, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x40101a;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Whole = fasttest::decompile(
      Image, {{0x401000, "forever"}, {0x401010, "caller"}, {0x40101a, "next"}});
  const std::string Caller = functionText(Whole, "caller");
  EXPECT_NE(Caller.find("forever(); // does not return"), std::string::npos)
      << Whole;
  EXPECT_EQ(Caller.find("next"), std::string::npos) << Whole;
}

// LLD fills up to the next function with halfwords of 0xd4d4, which decode
// as conditional jumps to where they please. What cannot be read as code of
// the caller is none the compiler put after the call.
//
//   forever: b forever; 7 x nop
//   caller:  push {r3, lr}; bl forever; 5 x .hword 0xd4d4
//   next:    bx lr
TEST(FastARM, WhatDoesNotReadAsCodeAfterACallFoundNeverToReturnIsNone) {
  const uint8_t Text[] = {0xfe, 0xe7, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00,
                          0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x08, 0xb5,
                          0xff, 0xf7, 0xf5, 0xff, 0xd4, 0xd4, 0xd4, 0xd4, 0xd4,
                          0xd4, 0xd4, 0xd4, 0xd4, 0xd4, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401020;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Whole = fasttest::decompile(
      Image, {{0x401000, "forever"}, {0x401010, "caller"}, {0x401020, "next"}});
  EXPECT_NE(Whole.find("3 functions, 0 left out; 4 instructions."),
            std::string::npos)
      << Whole;
  EXPECT_NE(functionText(Whole, "caller").find("forever(); // does not return"),
            std::string::npos)
      << Whole;
}

// The code the compiler put after a call of a function found never to
// return is the caller's own.
//
//   forever: b forever; 7 x nop
//   starter: push {r3, lr}; bl forever; bl after; pop {r3, pc}; 2 x nop
//   after:   bx lr
TEST(FastARM, CodeAfterACallFoundNeverToReturnIsTheCallersOwn) {
  const uint8_t Text[] = {0xfe, 0xe7, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00,
                          0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x08, 0xb5,
                          0xff, 0xf7, 0xf5, 0xff, 0x00, 0xf0, 0x03, 0xf8, 0x08,
                          0xbd, 0x00, 0xbf, 0x00, 0xbf, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401020;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Whole = fasttest::decompile(
      Image,
      {{0x401000, "forever"}, {0x401010, "starter"}, {0x401020, "after"}});
  const std::string Starter = functionText(Whole, "starter");
  EXPECT_NE(Starter.find("    forever();\n    after();\n"), std::string::npos)
      << Whole;
  EXPECT_EQ(Starter.find("does not return"), std::string::npos) << Whole;
}

// A call after which only a no-op comes before what the image says is
// data does not come back, whatever it calls.
//
//   caller: push {r3, lr}; bl value; nop; .hword 0x1234 ($d); 3 x nop
//   value:  movs r0, #5; bx lr
TEST(FastARM, ACallBeforeDataDoesNotComeBack) {
  const uint8_t Text[] = {0x08, 0xb5, 0x00, 0xf0, 0x05, 0xf8, 0x00,
                          0xbf, 0x34, 0x12, 0x00, 0xbf, 0x00, 0xbf,
                          0x00, 0xbf, 0x05, 0x20, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401010;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  Image.ARMCodeRegions = {{0x401000, 0x401008, ARMCodeRegionKind::Thumb},
                          {0x401008, 0x40100a, ARMCodeRegionKind::Data},
                          {0x40100a, 0x401014, ARMCodeRegionKind::Thumb}};
  const std::string Whole =
      fasttest::decompile(Image, {{0x401000, "caller"}, {0x401010, "value"}});
  EXPECT_NE(functionText(Whole, "caller").find("value(); // does not return"),
            std::string::npos)
      << Whole;
}

// An M-profile processor leaves reset for the image's entry with a return
// address that faults: no one reads what the entry hands back, and it
// returns nothing, unless a call of it in the image reads it. Another
// processor's entry keeps the result its callee gives it.
//
//   reset: push {r3, lr}; bl value; pop {r3, pc}; 4 x nop
//   value: movs r0, #5; bx lr
//   again: push {r3, lr}; bl reset; str r0, [r2]; movs r0, #0;
//          pop {r3, pc}
TEST(FastARM, AnMProfileEntryReturnsNothing) {
  const uint8_t Text[] = {0x08, 0xb5, 0x00, 0xf0, 0x05, 0xf8, 0x08, 0xbd,
                          0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf,
                          0x05, 0x20, 0x70, 0x47, 0x08, 0xb5, 0xff, 0xf7,
                          0xf3, 0xff, 0x10, 0x60, 0x00, 0x20, 0x08, 0xbd};
  const auto Reset = [&](bool Microcontroller, bool Again = false) {
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    Image.Mode = InstructionMode::Thumb;
    Image.ARMMicrocontrollerProfile = Microcontroller;
    Image.Base = 0x400000;
    Image.Entry = 0x401000;
    fasttest::mapBytes(Image, ".text", 0x401000,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Text), std::end(Text));
    std::vector<std::pair<va_t, std::string>> Functions = {{0x401000, "reset"},
                                                           {0x401010, "value"}};
    if (Again)
      Functions.push_back({0x401014, "again"});
    return functionText(fasttest::decompile(Image, Functions), "reset");
  };
  const std::string Micro = Reset(true);
  EXPECT_NE(Micro.find("void reset()"), std::string::npos) << Micro;
  EXPECT_NE(Micro.find("    value();\n"), std::string::npos) << Micro;
  const std::string Other = Reset(false);
  EXPECT_NE(Other.find("return value();"), std::string::npos) << Other;
  const std::string Read = Reset(true, true);
  EXPECT_NE(Read.find("return value();"), std::string::npos) << Read;
}

// The processor calls what its vector table names, and puts r0 back when
// the handler returns: that one returns nothing, unless code of the image
// reads what it leaves or something else holds its address.
//
//   0x00 reset:   push {r3, lr}; bl again; pop {r3, pc}
//   0x10 adds:    adds r0, #1; bx lr
//   0x20 handler: ldr r3, =0x20001000; ldr r0, [r3]; b adds
//   0x30 counts:  ldr r3, =0x20001000; ldr r0, [r3]; adds r0, #1; bx lr
//   0x40 again:   push {r3, lr}; bl counts; ldr.w r3, =0x20001004;
//                 str r0, [r3]; pop {r3, pc}
TEST(FastARM, WhatAVectorTableNamesReturnsNothing) {
  const uint8_t Text[] = {
      0x08, 0xb5, 0x00, 0xf0, 0x1d, 0xf8, 0x08, 0xbd, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x01, 0x30, 0x70, 0x47, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x4b, 0x18, 0x68,
      0xf4, 0xe7, 0x00, 0xbf, 0x00, 0x10, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00,
      0x01, 0x4b, 0x18, 0x68, 0x01, 0x30, 0x70, 0x47, 0x00, 0x10, 0x00, 0x20,
      0x00, 0x00, 0x00, 0x00, 0x08, 0xb5, 0xff, 0xf7, 0xf5, 0xff, 0xdf, 0xf8,
      0x08, 0x30, 0x18, 0x60, 0x08, 0xbd, 0x00, 0xbf, 0x04, 0x10, 0x00, 0x20};
  constexpr va_t Base = 0x08008000, Handler = Base + 0x20, Counts = Base + 0x30;
  // The stack pointer, the exceptions of the architecture and two
  // interrupts, all but the first at `handler`.
  std::vector<uint32_t> Vectors(18);
  Vectors[0] = 0x20002000;
  Vectors[1] = Base + 1;
  Vectors[2] = Vectors[3] = Vectors[16] = Handler + 1;
  Vectors[17] = Counts + 1;
  const std::vector<std::pair<va_t, std::string>> Called = {
      {Base, "reset"},
      {Base + 0x10, "adds"},
      {Handler, "handler"},
      {Counts, "counts"},
      {Base + 0x40, "again"}};
  std::vector<std::pair<va_t, std::string>> Alone = Called;
  Alone.pop_back();
  // Its text, where every page read alone agrees.
  const auto Read = [&](llvm::ArrayRef<uint32_t> Words,
                        const std::vector<std::pair<va_t, std::string>> &Listed,
                        bool Microcontroller = true) {
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Bits = Bitness::Bits32;
    Image.Mode = InstructionMode::Thumb;
    Image.ARMMicrocontrollerProfile = Microcontroller;
    Image.Base = Base;
    Image.Entry = Base;
    std::vector<uint8_t> Bytes;
    for (const uint32_t Word : Words)
      for (unsigned K = 0; K < 4; ++K)
        Bytes.push_back(static_cast<uint8_t>(Word >> (8 * K)));
    fasttest::mapBytes(Image, ".text", Base,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Text), std::end(Text));
    fasttest::mapBytes(Image, ".isr_vector", 0x20000000, SegmentFlags::Readable,
                       Bytes.data(), Bytes.data() + Bytes.size());
    fasttest::setFormat(Image, BinaryFormat::ELF);
    const std::string Whole = fasttest::decompile(Image, Listed);
    const fast::FastViewReader Reader(Image, Listed);
    for (const auto &[Entry, Name] : Listed) {
      auto Page = Reader.read(Entry);
      if (!Page)
        ADD_FAILURE() << Name << ": " << llvm::toString(Page.takeError());
      else if (*Page)
        EXPECT_EQ(functionText((*Page)->Text, Name), functionText(Whole, Name));
    }
    return Whole;
  };
  const auto Heads = [](const std::string &Whole, const char *Heading) {
    EXPECT_NE(Whole.find(Heading), std::string::npos) << Whole;
  };
  const std::string Whole = Read(Vectors, Alone);
  Heads(Whole, "void handler()");
  Heads(Whole, "void counts()");
  Heads(Whole, "uint32_t adds(uint32_t r0)");
  // `again` stores what `counts` leaves.
  const std::string Stored = Read(Vectors, Called);
  Heads(Stored, "void handler()");
  Heads(Stored, "uint32_t counts()");
  // A word behind the table is one some other code may call.
  std::vector<uint32_t> Longer = Vectors;
  Longer.insert(Longer.end(), {5, Handler + 1});
  Heads(Read(Longer, Alone), "uint32_t handler()");
  // Another processor enters code through no such table.
  Heads(Read(Vectors, Alone, /*Microcontroller=*/false), "uint32_t handler()");
}

// An instruction between a call and the word is no filler: the call comes
// back to it.
//
//   both:  push {r3, lr}; cbnz r0, 1f; ldr r0, =0x1234b8b8; bl other;
//          2: pop {r3, pc}; 1: ldr r0, =0x1234b8b8; bl other; b 2b;
//          .word 0x1234b8b8
//   other: movs r3, #1; str r3, [r0]; bx lr
//   entry: bx lr
TEST(FastARM, ACallBeforeAnInstructionAndALiteralReturns) {
  const uint8_t Text[] = {0x08, 0xb5, 0x18, 0xb9, 0x03, 0x48, 0x00, 0xf0, 0x0b,
                          0xf8, 0x08, 0xbd, 0x01, 0x48, 0x00, 0xf0, 0x07, 0xf8,
                          0xfa, 0xe7, 0xb8, 0xb8, 0x34, 0x12, 0x00, 0xbf, 0x00,
                          0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x01, 0x23, 0x03, 0x60,
                          0x70, 0x47, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00,
                          0xbf, 0x00, 0xbf, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401030;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Whole = fasttest::decompile(
      Image, {{0x401000, "both"}, {0x401020, "other"}, {0x401030, "entry"}});
  EXPECT_NE(Whole.find("3 functions, 0 left out"), std::string::npos) << Whole;
  const std::string Both = functionText(Whole, "both");
  EXPECT_EQ(Both.find("does not return"), std::string::npos) << Whole;
  // Both calls are written, and each is followed by the return.
  const size_t First = Both.find("other(0x1234b8b8);");
  ASSERT_NE(First, std::string::npos) << Whole;
  EXPECT_NE(Both.find("other(0x1234b8b8);", First + 1), std::string::npos)
      << Whole;
}

// The sign bit is no positive divisor of its width, so the same choice
// over every bit below it stays the choice it is.
//
//   wide: rsbs r2, r0, #0; bic r0, r0, #0x80000000;
//         bic r2, r2, #0x80000000; it pl; rsbpl r0, r2, #0; bx lr
TEST(FastARM, KeepsAChoiceOverEveryBitBelowTheSignAsAChoice) {
  const uint8_t Text[] = {0x42, 0x42, 0x20, 0xf0, 0x00, 0x40, 0x22, 0xf0,
                          0x00, 0x42, 0x58, 0xbf, 0x50, 0x42, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string Wide =
      functionText(fasttest::decompile(Image, {{0x401000, "wide"}}), "wide");
  EXPECT_EQ(Wide.find('%'), std::string::npos) << Wide;
  EXPECT_NE(Wide.find(" ? "), std::string::npos) << Wide;
}

TEST(FastARM, ReadsARMAndThumbInEachLinkedImageFormat) {
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
    BinaryImage Image = fixtureImage();
    fasttest::setFormat(Image, Format);
    SCOPED_TRACE(Image.getFormatName());
    const std::string Text =
        fasttest::decompile(Image, {{AddOne, "add_one"}, {Last, "last"}});
    EXPECT_NE(functionText(Text, "add_one").find("return r0 + 1;"),
              std::string::npos)
        << Text;
    EXPECT_NE(functionText(Text, "last").find("return 9;"), std::string::npos)
        << Text;
  }
}

// What the C library's declarations say of each parameter is read from
// its headers for a target with registers of eight bytes, where every
// argument of a routine takes one register: on this one a stub of `free`
// takes a number as wide as the register.
TEST(FastARM, AStubOfALibraryRoutineTakesNumbersOnThisTarget) {
  //   stub: adr ip, #0; add ip, ip, #0x1000; ldr pc, [ip, #0xff8]!
  constexpr uint8_t Bytes[] = {0x00, 0xc0, 0x8f, 0xe2, 0x01, 0xca,
                               0x8c, 0xe2, 0xf8, 0xff, 0xbc, 0xe5};
  constexpr va_t Stub = 0x401000, Slot = 0x403000;
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::ARM;
  Image.Base = 0x400000;
  Image.Entry = Stub;
  fasttest::mapBytes(Image, ".text", Stub,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  static constexpr uint8_t Got[4] = {};
  fasttest::mapBytes(Image, ".got", Slot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Got), std::end(Got));
  fasttest::bindImport(Image, "free", Slot);
  const std::string Text = fasttest::decompile(Image, {{Stub, "free_stub"}});
  EXPECT_NE(Text.find("free_stub(uint32_t r0)\n"), std::string::npos) << Text;
}

// The catalog says __libc_start_main takes seven integer arguments, and
// the convention passes four in registers. A stub that jumps through the
// routine's slot takes what the routine takes: no more arguments than
// there are registers to name, and a call of the stub passes those four
// to the routine.
TEST(FastARM, AStubOfAnImportTakesNoMoreArgumentsThanTheRegisters) {
  //   stub:   adr ip, #0; add ip, ip, #0x1000; ldr pc, [ip, #0xff8]!
  //   caller: push {r4, lr}; mov r0, #1; mov r1, #2; mov r2, #3;
  //           mov r3, #4; bl stub; pop {r4, pc}
  constexpr uint8_t Bytes[] = {
      0x00, 0xc0, 0x8f, 0xe2, 0x01, 0xca, 0x8c, 0xe2, 0xf8, 0xff, 0xbc,
      0xe5, 0x00, 0xf0, 0x20, 0xe3, 0x10, 0x40, 0x2d, 0xe9, 0x01, 0x00,
      0xa0, 0xe3, 0x02, 0x10, 0xa0, 0xe3, 0x03, 0x20, 0xa0, 0xe3, 0x04,
      0x30, 0xa0, 0xe3, 0xf5, 0xff, 0xff, 0xeb, 0x10, 0x80, 0xbd, 0xe8};
  constexpr va_t Stub = 0x401000, Caller = 0x401010, Slot = 0x403000;
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::ARM;
  Image.Base = 0x400000;
  Image.Entry = Caller;
  fasttest::mapBytes(Image, ".text", Stub,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  static constexpr uint8_t Got[4] = {};
  fasttest::mapBytes(Image, ".got", Slot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Got), std::end(Got));
  fasttest::bindImport(Image, "__libc_start_main", Slot);
  const std::string Text = fasttest::decompile(
      Image, {{Stub, "start_main_stub"}, {Caller, "caller"}});
  const std::string Callee = functionText(Text, "start_main_stub");
  ASSERT_FALSE(Callee.empty()) << Text;
  const std::string Heading = Callee.substr(0, Callee.find('\n'));
  EXPECT_NE(Heading.find("r3"), std::string::npos) << Heading;
  EXPECT_EQ(Heading.find("r4"), std::string::npos) << Heading;
  const std::string Calls = functionText(Text, "caller");
  EXPECT_NE(Calls.find("__libc_start_main(1, 2, 3, 4)"), std::string::npos)
      << Calls;
}

// A jump through a register clears the bit an address of Thumb code keeps
// to say so: a table of such addresses names the code at each one less
// it, and so does a constant the code jumps to through a register.
//
//   sw:   cmp r0, #2; bhi 9f; adr r2, 1f; ldr.w pc, [r2, r0, lsl #2];
//         1: .word 10f, 11f, 12f (each with its Thumb bit)
//         10: movs r0, #10; bx lr   11: movs r0, #20; bx lr
//         12: movs r0, #30; bx lr   9: movs r0, #0; bx lr
//   tail: ldr r3, 2f; bx r3; 2: .word f1 (with its Thumb bit)
//   f1:   adds r0, r0, #1; bx lr
TEST(FastARM, AJumpThroughARegisterGoesToTheThumbCodeItsAddressMarks) {
  static constexpr uint8_t Text[] = {
      0x02, 0x28, 0x0f, 0xd8, 0x01, 0xa2, 0x52, 0xf8, 0x20, 0xf0, 0x00,
      0xbf, 0x19, 0x10, 0x40, 0x00, 0x1d, 0x10, 0x40, 0x00, 0x21, 0x10,
      0x40, 0x00, 0x0a, 0x20, 0x70, 0x47, 0x14, 0x20, 0x70, 0x47, 0x1e,
      0x20, 0x70, 0x47, 0x00, 0x20, 0x70, 0x47, 0x00, 0x4b, 0x18, 0x47,
      0x31, 0x10, 0x40, 0x00, 0x40, 0x1c, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string All = fasttest::decompile(
      Image, {{0x401000, "sw"}, {0x401028, "tail"}, {0x401030, "f1"}});
  const std::string Switch = functionText(All, "sw");
  for (const char *Line :
       {"switch (r0) {", "case 0:\n        return 0xa;",
        "case 1:\n        return 0x14;", "case 2:\n        return 0x1e;"})
    EXPECT_NE(Switch.find(Line), std::string::npos) << All;
  EXPECT_NE(functionText(All, "tail").find("return f1(r0); // jumps there"),
            std::string::npos)
      << All;
}

// A register the text gives a call's result, here the one the first
// argument comes in, is a variable of numbers, whatever was read through
// the parameter before.
//
//   ra: push {r4, lr}; ldrb r4, [r0]; cbz r4, 1f; bl g; 1: ldrb r0, [r0];
//       pop {r4, pc}
//   g:  adds r0, r0, #1; bx lr
TEST(FastARM, ARegisterACallsResultIsWrittenToStaysANumber) {
  static constexpr uint8_t Text[] = {0x10, 0xb5, 0x04, 0x78, 0x0c, 0xb1, 0x00,
                                     0xf0, 0x03, 0xf8, 0x00, 0x78, 0x10, 0xbd,
                                     0x00, 0xbf, 0x40, 0x1c, 0x70, 0x47};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string All =
      fasttest::decompile(Image, {{0x401000, "ra"}, {0x401010, "g"}});
  const std::string Function = functionText(All, "ra");
  EXPECT_NE(Function.find("ra(uint32_t r0)\n"), std::string::npos) << All;
  EXPECT_NE(Function.find("        r0 = v1;\n"), std::string::npos) << All;
}

// The operations of an interpreter that share one jump: each leaves in the
// register the jump reads where the next one starts, with the low bit that
// says Thumb. The cases are named without it.
//
//   runs: movs r1, #0; ldr r2, =Ops; ldrb r3, [r0]; and r3, r3, #1;
//         ldr.w r3, [r2, r3, lsl #2]; b 9f
//   op 0: adds r1, #1; adds r0, #1; ldrb r3, [r0]; and r3, r3, #1;
//         ldr.w r3, [r2, r3, lsl #2]; 9: bx r3
//   op 1: mov r0, r1; bx lr; .word Ops
//   Ops:  .word op 0 + 1, op 1 + 1
TEST(FastARM, AJumpEveryThumbOperationSharesGoesByTheAddress) {
  static constexpr uint8_t Text[] = {
      0x00, 0x21, 0x08, 0x4a, 0x03, 0x78, 0x03, 0xf0, 0x01, 0x03,
      0x52, 0xf8, 0x23, 0x30, 0x06, 0xe0, 0x01, 0x31, 0x01, 0x30,
      0x03, 0x78, 0x03, 0xf0, 0x01, 0x03, 0x52, 0xf8, 0x23, 0x30,
      0x18, 0x47, 0x08, 0x46, 0x70, 0x47, 0x00, 0x20, 0x40, 0x00};
  static constexpr uint8_t Ops[] = {0x11, 0x10, 0x40, 0x00,
                                    0x21, 0x10, 0x40, 0x00};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::Thumb;
  Image.LoadsAtLinkAddress = true;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     std::begin(Ops), std::end(Ops));
  const std::string All = fasttest::decompile(Image, {{0x401000, "runs"}});
  const std::string Runs = functionText(All, "runs");
  for (const char *Part : {"uint32_t runs(uint8_t *r0)\n", "& 0xfffffffe) {\n",
                           "case 0x401010:", "case 0x401020:", "return r1;"})
    EXPECT_NE(Runs.find(Part), std::string::npos) << Part << "\n" << All;
}

// Jumps whose cases the image says nothing of, neither by its mapping symbols
// nor by one mode for all of it: the jump says how each of them is read.
// Thumb code, at 0x401000:
//
//   bytes:    cmp r0, #3; bhi 9f; tbb [pc, r0]; four distances;
//             four cases: movs r0, #10/#20/#30/#40; bx lr;
//             9: movs r0, #0; bx lr
//   halves:   the same with tbh; movs r0, #11/#21/#31/#41; 9: movs r0, #1
//   words:    cmp r0, #3; bhi 9f; adr r2, table;
//             ldr.w r3, [r2, r0, lsl #2]; add r3, r2; bx r3;
//             table: four distances from it, each with the Thumb bit;
//             movs r0, #12/#22/#32/#42; 9: movs r0, #2
//   enters:   bx pc; nop; ARM code: add r0, r0, r1, lsl #2; bx lr
//
// and ARM code:
//
//   branches: cmp r0, #5; addls pc, pc, r0, lsl #2; b 9f;
//             b 2f; b 9f; b 3f; b 9f; b 2f; b leaf;
//             2: mov r0, #13; bx lr; 3: mov r0, #23; bx lr;
//             9: mov r0, #3; bx lr
//   leaf:     add r0, r0, r1; bx lr
//   unrolled: cmp r2, #3; addls pc, pc, r2, lsl #2; b 9f;
//             eor r0, r0, r1; add r0, r0, r1; eor r0, r0, r1; 9: bx lr
constexpr uint8_t JumpCode[] = {
    0x03, 0x28, 0x0b, 0xd8, 0xdf, 0xe8, 0x00, 0xf0, 0x02, 0x04, 0x06, 0x08,
    0x0a, 0x20, 0x70, 0x47, 0x14, 0x20, 0x70, 0x47, 0x1e, 0x20, 0x70, 0x47,
    0x28, 0x20, 0x70, 0x47, 0x00, 0x20, 0x70, 0x47, 0x03, 0x28, 0x0d, 0xd8,
    0xdf, 0xe8, 0x10, 0xf0, 0x04, 0x00, 0x06, 0x00, 0x08, 0x00, 0x0a, 0x00,
    0x0b, 0x20, 0x70, 0x47, 0x15, 0x20, 0x70, 0x47, 0x1f, 0x20, 0x70, 0x47,
    0x29, 0x20, 0x70, 0x47, 0x01, 0x20, 0x70, 0x47, 0x03, 0x28, 0x15, 0xd8,
    0x02, 0xa2, 0x52, 0xf8, 0x20, 0x30, 0x13, 0x44, 0x18, 0x47, 0x00, 0xbf,
    0x11, 0x00, 0x00, 0x00, 0x15, 0x00, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00,
    0x1d, 0x00, 0x00, 0x00, 0x0c, 0x20, 0x70, 0x47, 0x16, 0x20, 0x70, 0x47,
    0x20, 0x20, 0x70, 0x47, 0x2a, 0x20, 0x70, 0x47, 0x02, 0x20, 0x70, 0x47,
    0x78, 0x47, 0x00, 0xbf, 0x01, 0x01, 0x80, 0xe0, 0x1e, 0xff, 0x2f, 0xe1,
    0x05, 0x00, 0x50, 0xe3, 0x00, 0xf1, 0x8f, 0x90, 0x09, 0x00, 0x00, 0xea,
    0x04, 0x00, 0x00, 0xea, 0x07, 0x00, 0x00, 0xea, 0x04, 0x00, 0x00, 0xea,
    0x05, 0x00, 0x00, 0xea, 0x00, 0x00, 0x00, 0xea, 0x05, 0x00, 0x00, 0xea,
    0x0d, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x17, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x03, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1,
    0x01, 0x00, 0x80, 0xe0, 0x1e, 0xff, 0x2f, 0xe1, 0x03, 0x00, 0x52, 0xe3,
    0x02, 0xf1, 0x8f, 0x90, 0x02, 0x00, 0x00, 0xea, 0x01, 0x00, 0x20, 0xe0,
    0x01, 0x00, 0x80, 0xe0, 0x01, 0x00, 0x20, 0xe0, 0x1e, 0xff, 0x2f, 0xe1,
};

std::string decompileJumps() {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::MixedARMThumb;
  Image.ARMModeRequiresLocalEvidence = true;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(JumpCode), std::end(JumpCode));
  for (va_t Entry : {0x401000, 0x401020, 0x401044, 0x401078})
    Image.ARMCodeModeEntries[Entry] = InstructionMode::Thumb;
  for (va_t Entry : {0x401084, 0x4010c0, 0x4010c8})
    Image.ARMCodeModeEntries[Entry] = InstructionMode::ARM;
  return fasttest::decompile(Image, {{0x401000, "bytes"},
                                     {0x401020, "halves"},
                                     {0x401044, "words"},
                                     {0x401078, "enters"},
                                     {0x401084, "branches"},
                                     {0x4010c0, "leaf"},
                                     {0x4010c8, "unrolled"}});
}

TEST(FastARM, AnIndexAddedToALiteralTableIsAnInteger) {
  // ldr r2, pool / cmp r0, #2 / bhi other / ldrb r3, [r2, r0]
  // add pc, pc, r3, lsl #2. The bytes select a call, add or xor.
  // The address loaded into r2 before the branch belongs to the image.
  static constexpr uint8_t Text[] = {
      0x3c, 0x20, 0x9f, 0xe5, 0x02, 0x00, 0x50, 0xe3, 0x09, 0x00, 0x00, 0x8a,
      0x00, 0x30, 0xd2, 0xe7, 0x03, 0xf1, 0x8f, 0xe0, 0x00, 0x03, 0x05, 0x00,
      0x10, 0x40, 0x2d, 0xe9, 0x06, 0x00, 0x00, 0xeb, 0x10, 0x80, 0xbd, 0xe8,
      0xc1, 0x00, 0x80, 0xe2, 0x1e, 0xff, 0x2f, 0xe1, 0x83, 0x00, 0x20, 0xe2,
      0x1e, 0xff, 0x2f, 0xe1, 0x49, 0x00, 0x20, 0xe2, 0x1e, 0xff, 0x2f, 0xe1,
      0x7b, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x00, 0x14, 0x02, 0x00};
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::ARM;
  Image.LoadsAtLinkAddress = true;
  Image.Entry = 0x213ec;
  // A file-backed header covers address zero. Small image addresses can
  // also be record offsets, so the selector itself has to decide.
  static constexpr uint8_t Header[] = {0x7f, 0x45, 0x4c, 0x46};
  fasttest::mapBytes(Image, "header", 0, SegmentFlags::Readable,
                     std::begin(Header), std::end(Header));
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Text), std::end(Text));
  const std::string All =
      fasttest::decompile(Image, {{Image.Entry, "choose"}, {0x21428, "leaf"}});
  const std::string Choose = functionText(All, "choose");
  for (const char *Part : {"uint32_t choose(uint32_t r0)", "switch (r0) {",
                           "case 2:", "return leaf();"})
    EXPECT_NE(Choose.find(Part), std::string::npos) << Part << "\n" << All;
}

TEST(FastARM, ACaseIsReadInTheInstructionSetTheJumpGoesOnIn) {
  const std::string All = decompileJumps();
  for (const auto &[Name, Returned] :
       {std::pair<const char *, std::vector<const char *>>{
            "bytes", {"0xa", "0x14", "0x1e", "0x28", "0"}},
        {"halves", {"0xb", "0x15", "0x1f", "0x29", "1"}},
        {"words", {"0xc", "0x16", "0x20", "0x2a", "2"}}}) {
    const std::string Function = functionText(All, Name);
    EXPECT_NE(Function.find("switch (r0) {"), std::string::npos) << All;
    for (size_t Case = 0; Case != Returned.size(); ++Case) {
      std::string Wanted = std::string("return ") + Returned[Case] + ";\n";
      if (Case != 4)
        Wanted = "case " + std::to_string(Case) + ":\n        " + Wanted;
      EXPECT_NE(Function.find(Wanted), std::string::npos) << Wanted << All;
    }
  }
  EXPECT_NE(functionText(All, "enters").find("return r0 + (r1 << 2);"),
            std::string::npos)
      << All;
}

// The branches a jump goes into are the machine's way to each case and no
// part of it: values that lead to one place are one case, and one that leaves
// for another function does so from there.
TEST(FastARM, AJumpIntoARunOfBranchesHasTheCasesTheyLeadTo) {
  const std::string Function = functionText(decompileJumps(), "branches");
  for (const char *Part :
       {"    if (r0 <= 5) {\n        switch (r0) {\n",
        "        case 0:\n        case 4:\n            return 0xd;\n",
        "        case 1:\n        case 3:\n            break;\n",
        "        case 2:\n            return 0x17;\n",
        "        case 5:\n            return leaf(r0, r1); // jumps there\n",
        "\n    }\n    return 3;\n"})
    EXPECT_NE(Function.find(Part), std::string::npos) << Part << Function;
  EXPECT_EQ(Function.find("goto"), std::string::npos) << Function;
}

// Code that does a part of the work at each place a jump may go into goes on
// from one place to the next.
TEST(FastARM, AJumpIntoUnrolledCodeRunsTheRestOfIt) {
  const std::string Function = functionText(decompileJumps(), "unrolled");
  EXPECT_NE(Function.find("switch (r2) {"), std::string::npos) << Function;
  for (const char *Part : {"case 0:", "case 1:", "case 2:"})
    EXPECT_NE(Function.find(Part), std::string::npos) << Part << Function;
  EXPECT_EQ(Function.find("case 3:\n        r0"), std::string::npos)
      << Function;
}

// The tables of ARM code, at 0x401000, whose distances count words where they
// are narrower than one, as an instruction is a word long:
//
//   bytes:    ldr r3, =0x402000; cmp r0, #3; bhi 9f; ldrb r0, [r3, r0];
//             add pc, pc, r0, lsl #2; nop; four cases: mov r0, #14/#24/#34/#44;
//             bx lr; 9: mov r0, #4; bx lr
//   halves:   the same by add r0, r0, r0; ldrh r0, [r3, r0] and 0x402004;
//             mov r0, #15/#25/#35/#45; 9: mov r0, #5
//   chosen:   cmp r0, #3; mvnhi r0, #0; bxhi lr; add r2, pc, #4;
//             ldr r0, [r2, r0, lsl #2]; add pc, r2, r0; four distances from
//             the table; mov r0, #16/#26/#36/#46
constexpr uint8_t WordTableCode[] = {
    0x38, 0x30, 0x9f, 0xe5, 0x03, 0x00, 0x50, 0xe3, 0x0a, 0x00, 0x00, 0x8a,
    0x00, 0x00, 0xd3, 0xe7, 0x00, 0xf1, 0x8f, 0xe0, 0x00, 0xf0, 0x20, 0xe3,
    0x0e, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x18, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x22, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1,
    0x2c, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x04, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x00, 0x20, 0x40, 0x00, 0x3c, 0x30, 0x9f, 0xe5,
    0x03, 0x00, 0x50, 0xe3, 0x0b, 0x00, 0x00, 0x8a, 0x00, 0x00, 0x80, 0xe0,
    0xb0, 0x00, 0x93, 0xe1, 0x00, 0xf1, 0x8f, 0xe0, 0x00, 0xf0, 0x20, 0xe3,
    0x0f, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x19, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x23, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1,
    0x2d, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x05, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x04, 0x20, 0x40, 0x00, 0x03, 0x00, 0x50, 0xe3,
    0x00, 0x00, 0xe0, 0x83, 0x1e, 0xff, 0x2f, 0x81, 0x04, 0x20, 0x8f, 0xe2,
    0x00, 0x01, 0x92, 0xe7, 0x00, 0xf0, 0x82, 0xe0, 0x10, 0x00, 0x00, 0x00,
    0x18, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00,
    0x10, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0x1a, 0x00, 0xa0, 0xe3,
    0x1e, 0xff, 0x2f, 0xe1, 0x24, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1,
    0x2e, 0x00, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1,
};
constexpr uint8_t WordTables[] = {0, 2, 4, 6, 0, 0, 2, 0, 4, 0, 6, 0};

// In \p chosen the register of the index holds another value where the
// function returns before the jump: it is the index where the jump runs.
TEST(FastARM, TablesOfARMCodeCountWords) {
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Mode = InstructionMode::ARM;
  Image.LoadsAtLinkAddress = true;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(WordTableCode), std::end(WordTableCode));
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable,
                     std::begin(WordTables), std::end(WordTables));
  const std::string All = fasttest::decompile(
      Image, {{0x401000, "bytes"}, {0x401044, "halves"}, {0x40108c, "chosen"}});
  for (const auto &[Name, Returned] :
       {std::pair<const char *, std::vector<const char *>>{
            "bytes", {"0xe", "0x18", "0x22", "0x2c", "4"}},
        {"halves", {"0xf", "0x19", "0x23", "0x2d", "5"}},
        {"chosen", {"0x10", "0x1a", "0x24", "0x2e", "r0"}}}) {
    const std::string Function = functionText(All, Name);
    const size_t Switch = Function.find("switch (r0) {\n");
    ASSERT_NE(Switch, std::string::npos) << All;
    const std::string Indent(Switch - (Function.rfind('\n', Switch) + 1), ' ');
    for (size_t Case = 0; Case != Returned.size(); ++Case) {
      std::string Wanted = std::string("return ") + Returned[Case] + ";\n";
      if (Case != 4)
        Wanted = Indent + "case " + std::to_string(Case) + ":\n" + Indent +
                 "    " + Wanted;
      EXPECT_NE(Function.find(Wanted), std::string::npos) << Wanted << All;
    }
  }
}

} // namespace
