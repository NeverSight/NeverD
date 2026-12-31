//===- FastPowerPCTests.cpp - Fast decompile route on PowerPC
//--------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on small hand-assembled images of PowerPC code:
/// what differs there from the other machines. With 64-bit registers a
/// function has two ways in and keeps the address of its module's table in
/// r2, which linkage code stores in the caller's frame and the caller loads
/// back; a return may run under a condition; a word of zeros is no
/// instruction; the stack guard is found by the thread's register. With
/// 32-bit registers position-independent code makes the address of its
/// table from its own address and a word among the code, and calls an
/// import through linkage code that reads a slot by the caller's r30.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/loader/ELF/PowerPCABI.h"

#include "llvm/Support/Endian.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The 64-bit image's code, at 0x10000; its module's table is at 0x28000,
// 0x8000 past the data at 0x20000: the slots of puts and of
// __stack_chk_fail, then two words of data.
//
//   add_one:       addi r3, r3, 1; blr
//   reads_toc:     addis r2, r12, 1; addi r2, r2, 0x7ff0;
//                  ld r3, -0x7ff0(r2); blr
//   calls_stub:    addis r2, r12, 1; addi r2, r2, 0x7fe0; mflr r0;
//                  std r0, 16(r1); stdu r1, -32(r1); bl stub_puts;
//                  ld r2, 24(r1); ld r3, -0x7ff0(r2); addi r1, r1, 32;
//                  ld r0, 16(r1); mtlr r0; blr
//   local_call:    addis r2, r12, 1; addi r2, r2, 0x7fb0; mflr r0;
//                  std r0, 16(r1); stdu r1, -32(r1); bl reads_toc + 8; nop;
//                  ld r4, -0x7fe8(r2); add r3, r3, r4; addi r1, r1, 32;
//                  ld r0, 16(r1); mtlr r0; blr
//   returns_early: cmpdi r3, 0; beqlr; addi r3, r3, 5; blr
//   stops:         cmpdi r3, 0; bne 1f; .long 0; 1: blr
//   guarded:       addis r2, r12, 1; addi r2, r2, 0x7f50; mflr r0;
//                  std r0, 16(r1); stdu r1, -48(r1); ld r4, -0x7010(r13);
//                  std r4, 40(r1); bl add_one; nop; ld r4, 40(r1);
//                  ld r5, -0x7010(r13); cmpld r5, r4; bne 2f;
//                  addi r1, r1, 48; ld r0, 16(r1); mtlr r0; blr;
//                  2: bl stub_fail; .long 0
//   stub_puts:     std r2, 24(r1); addis r12, r2, 0; ld r12, -0x8000(r12);
//                  mtctr r12; bctr
//   stub_fail:     std r2, 24(r1); addis r12, r2, 0; ld r12, -0x7ff8(r12);
//                  mtctr r12; bctr
//   shifts:        sradi r3, r3, 4; blr
//   loops:         addis r2, r12, 1; addi r2, r2, 0x7eb0; again: cmpdi r3, 0;
//                  beq 5f; addi r3, r3, -1; b again; 5: ld r3, -0x7ff0(r2);
//                  blr
//   jumps_on:      cmpdi r3, 0; beq reads_toc + 8; addi r3, r3, 1; blr
constexpr uint8_t Code64[] = {
    0x01, 0x00, 0x63, 0x38, 0x20, 0x00, 0x80, 0x4e, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x4c, 0x3c, 0xf0, 0x7f, 0x42, 0x38,
    0x10, 0x80, 0x62, 0xe8, 0x20, 0x00, 0x80, 0x4e, 0x01, 0x00, 0x4c, 0x3c,
    0xe0, 0x7f, 0x42, 0x38, 0xa6, 0x02, 0x08, 0x7c, 0x10, 0x00, 0x01, 0xf8,
    0xe1, 0xff, 0x21, 0xf8, 0xc9, 0x00, 0x00, 0x48, 0x18, 0x00, 0x41, 0xe8,
    0x10, 0x80, 0x62, 0xe8, 0x20, 0x00, 0x21, 0x38, 0x10, 0x00, 0x01, 0xe8,
    0xa6, 0x03, 0x08, 0x7c, 0x20, 0x00, 0x80, 0x4e, 0x01, 0x00, 0x4c, 0x3c,
    0xb0, 0x7f, 0x42, 0x38, 0xa6, 0x02, 0x08, 0x7c, 0x10, 0x00, 0x01, 0xf8,
    0xe1, 0xff, 0x21, 0xf8, 0xb5, 0xff, 0xff, 0x4b, 0x00, 0x00, 0x00, 0x60,
    0x18, 0x80, 0x82, 0xe8, 0x14, 0x22, 0x63, 0x7c, 0x20, 0x00, 0x21, 0x38,
    0x10, 0x00, 0x01, 0xe8, 0xa6, 0x03, 0x08, 0x7c, 0x20, 0x00, 0x80, 0x4e,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x23, 0x2c, 0x20, 0x00, 0x82, 0x4d, 0x05, 0x00, 0x63, 0x38,
    0x20, 0x00, 0x80, 0x4e, 0x00, 0x00, 0x23, 0x2c, 0x08, 0x00, 0x82, 0x40,
    0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x80, 0x4e, 0x01, 0x00, 0x4c, 0x3c,
    0x50, 0x7f, 0x42, 0x38, 0xa6, 0x02, 0x08, 0x7c, 0x10, 0x00, 0x01, 0xf8,
    0xd1, 0xff, 0x21, 0xf8, 0xf0, 0x8f, 0x8d, 0xe8, 0x28, 0x00, 0x81, 0xf8,
    0x35, 0xff, 0xff, 0x4b, 0x00, 0x00, 0x00, 0x60, 0x28, 0x00, 0x81, 0xe8,
    0xf0, 0x8f, 0xad, 0xe8, 0x40, 0x20, 0x25, 0x7c, 0x14, 0x00, 0x82, 0x40,
    0x30, 0x00, 0x21, 0x38, 0x10, 0x00, 0x01, 0xe8, 0xa6, 0x03, 0x08, 0x7c,
    0x20, 0x00, 0x80, 0x4e, 0x29, 0x00, 0x00, 0x48, 0x00, 0x00, 0x00, 0x00,
    0x18, 0x00, 0x41, 0xf8, 0x00, 0x00, 0x82, 0x3d, 0x00, 0x80, 0x8c, 0xe9,
    0xa6, 0x03, 0x89, 0x7d, 0x20, 0x04, 0x80, 0x4e, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x00, 0x41, 0xf8,
    0x00, 0x00, 0x82, 0x3d, 0x08, 0x80, 0x8c, 0xe9, 0xa6, 0x03, 0x89, 0x7d,
    0x20, 0x04, 0x80, 0x4e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x74, 0x26, 0x63, 0x7c, 0x20, 0x00, 0x80, 0x4e,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x4c, 0x3c, 0xb0, 0x7e, 0x42, 0x38, 0x00, 0x00, 0x23, 0x2c,
    0x0c, 0x00, 0x82, 0x41, 0xff, 0xff, 0x63, 0x38, 0xf4, 0xff, 0xff, 0x4b,
    0x10, 0x80, 0x62, 0xe8, 0x20, 0x00, 0x80, 0x4e, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x23, 0x2c, 0x94, 0xfe, 0x82, 0x41, 0x01, 0x00, 0x63, 0x38,
    0x20, 0x00, 0x80, 0x4e,
};
constexpr uint8_t Table64[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33,
    0x22, 0x11, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

constexpr va_t Text = 0x10000, Data = 0x20000, Module = 0x28000;
constexpr va_t AddOne = 0x10000, ReadsModule = 0x10010, CallsStub = 0x10020,
               LocalCall = 0x10050, ReturnsEarly = 0x10090, Stops = 0x100a0,
               Guarded = 0x100b0, StubPuts = 0x100fc, StubFail = 0x1011c,
               Shifts = 0x1013c, Loops = 0x10150, JumpsOn = 0x10180;

BinaryImage image64() {
  BinaryImage Image;
  Image.Arch = Arch::PPC64LE;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Text;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code64), std::end(Code64));
  fasttest::mapBytes(Image, ".got", Data,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Table64), std::end(Table64));
  // What the loader reads from the symbols and the linkage code: the two
  // ways into a function and the table it uses, and where a stub goes.
  for (va_t Entry : {ReadsModule, CallsStub, LocalCall, Guarded, Loops}) {
    BinaryImage::PPC64EntryContext Context;
    Context.TOC = Module;
    Context.LocalEntryOffset = 8;
    Image.PPC64EntryContexts.emplace(Entry, Context);
  }
  for (va_t Entry : {AddOne, ReturnsEarly, Stops, Shifts, JumpsOn}) {
    BinaryImage::PPC64EntryContext Context;
    Context.PreservesTOC = true;
    Image.PPC64EntryContexts.emplace(Entry, Context);
  }
  fasttest::bindImport(Image, "puts", Data);
  fasttest::bindImport(Image, "__stack_chk_fail", Data + 8);
  for (va_t Stub : {StubPuts, StubFail}) {
    BinaryImage::PPC64LinkageStub Linkage;
    Linkage.IncomingTOC = Module;
    Linkage.Target = Stub;
    Linkage.SavesTOC = true;
    Image.PPC64LinkageStubs.emplace(Stub, Linkage);
  }
  return Image;
}

std::string decompile64() {
  return fasttest::decompile(image64(), {{AddOne, "add_one"},
                                         {ReadsModule, "reads_toc"},
                                         {CallsStub, "calls_stub"},
                                         {LocalCall, "local_call"},
                                         {ReturnsEarly, "returns_early"},
                                         {Stops, "stops"},
                                         {Guarded, "guarded"},
                                         {Shifts, "shifts"},
                                         {Loops, "loops"},
                                         {JumpsOn, "jumps_on"},
                                         {StubPuts, "__plt_puts"},
                                         {StubFail, "__plt___stack_chk_fail"}});
}

// A function makes the address of its module's table from its own
// address, which it is called with in r12: what it reads by r2 is read at
// an address of the image.
// ELFv2 passes the arguments past its eight positions in words from 96
// bytes above the stack pointer, past the header and the words that mirror
// the registers: a function takes the words it reads, and a call passes
// them.
TEST(FastPowerPC, AnELFv2FunctionTakesTheStackWordsItReads) {
  constexpr uint32_t Words[] = {
      0xe8610060, // 0x401000 takes: ld r3, 96(r1)
      0x7c632214, //   add r3, r3, r4
      0x4e800020, //   blr
      0x60000000, //   nop
      0x7c0802a6, // 0x401010 calls: mflr r0
      0xf8010010, //   std r0, 16(r1)
      0xf821ff91, //   stdu r1, -112(r1)
      0x39200007, //   li r9, 7
      0xf9210060, //   std r9, 96(r1)
      0x38600001, //   li r3, 1
      0x38800002, //   li r4, 2
      0x4bffffd5, //   bl takes
      0x60000000, //   nop
      0x38210070, //   addi r1, r1, 112
      0xe8010010, //   ld r0, 16(r1)
      0x7c0803a6, //   mtlr r0
      0x4e800020, //   blr
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 0; K < 4; ++K)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::PPC64LE;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "takes"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find(", uint64_t stack_60)"), std::string::npos) << Out;
  const std::string Calls = functionText(Out, "calls");
  EXPECT_NE(Calls.find("takes(1, 2, 7)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
}

// The 32-bit convention passes the arguments past r10 in words from 8
// bytes above the stack pointer, an argument of two words from an even
// one: a function takes the words it reads, and a call passes them.
TEST(FastPowerPC, A32BitFunctionTakesOnlyTheStackWordsItReads) {
  constexpr uint32_t Words[] = {
      0x80610008, // 0x401000 takes: lwz r3, 8(r1)
      0x80810010, //   lwz r4, 16(r1)
      0x7c632214, //   add r3, r3, r4
      0x4e800020, //   blr
      0x9421ffe0, // 0x401010 calls: stwu r1, -32(r1)
      0x7c0802a6, //   mflr r0
      0x90010024, //   stw r0, 36(r1)
      0x39200005, //   li r9, 5
      0x91210008, //   stw r9, 8(r1)
      0x39200007, //   li r9, 7
      0x91210010, //   stw r9, 16(r1)
      0x4bffffd5, //   bl takes
      0x80010024, //   lwz r0, 36(r1)
      0x7c0803a6, //   mtlr r0
      0x38210020, //   addi r1, r1, 32
      0x4e800020, //   blr
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned K = 4; K-- > 0;)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image;
  Image.Arch = Arch::PPC32;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "takes"}, {0x401010, "calls"}});
  EXPECT_NE(Out.find("takes(uint32_t stack_8, uint32_t stack_10)"),
            std::string::npos)
      << Out;
  const std::string Calls = functionText(Out, "calls");
  EXPECT_NE(Calls.find("takes(5, /* stack_10 */ 7)"), std::string::npos) << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Calls)) << Out;
}

TEST(FastPowerPC, ReadsDataByTheModuleRegister) {
  const std::string Function = functionText(decompile64(), "reads_toc");
  EXPECT_NE(Function.find("reads_toc()"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return qword_20010;"), std::string::npos)
      << Function;
  for (const char *Absent : {"r2", "r12"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// Linkage code stores r2 in the caller's frame before it goes to an
// import, and the caller loads it back: r2 holds the module's address
// again, and neither the store nor the load is written.
TEST(FastPowerPC, KeepsTheModuleRegisterAcrossACallThroughLinkageCode) {
  const std::string Text = decompile64();
  const std::string Function = functionText(Text, "calls_stub");
  EXPECT_NE(Function.find("puts(r3);"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return qword_20010;"), std::string::npos)
      << Function;
  for (const char *Absent : {"r2", "local_", "var_", "stack_", "__plt_puts"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
  // The linkage code is that import, with the store left to its callers.
  const std::string Stub = functionText(Text, "__plt_puts");
  EXPECT_NE(Stub.find("return puts(r3); // jumps there"), std::string::npos)
      << Stub;
  EXPECT_EQ(Stub.find("stack_"), std::string::npos) << Stub;
}

// A call past the instructions that make r2 is a call of the function,
// which returns with r2 as it found it.
TEST(FastPowerPC, CallsAFunctionByItsSecondWayIn) {
  const std::string Function = functionText(decompile64(), "local_call");
  EXPECT_NE(Function.find("uint64_t u1 = reads_toc();"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return u1 + qword_20018;"), std::string::npos)
      << Function;
  for (const char *Absent : {"r2", "sub_10018"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// A return under a condition is a return under a test, and gives back what
// the register it leaves alone still holds.
TEST(FastPowerPC, ReadsAReturnUnderACondition) {
  const std::string Function = functionText(decompile64(), "returns_early");
  EXPECT_NE(Function.find("returns_early(uint64_t r3)"), std::string::npos)
      << Function;
  const size_t Test = Function.find("if (r3 != 0) {");
  const size_t Later = Function.find("return r3 + 5;");
  const size_t Early = Function.find("return r3;");
  ASSERT_NE(Test, std::string::npos) << Function;
  ASSERT_NE(Later, std::string::npos) << Function;
  ASSERT_NE(Early, std::string::npos) << Function;
  EXPECT_LT(Test, Later) << Function;
  EXPECT_LT(Later, Early) << Function;
  EXPECT_EQ(Function.find("lr"), std::string::npos) << Function;
}

// A word of zeros is no instruction and never will be: a path stops there
// and the function is read.
TEST(FastPowerPC, StopsAPathAtAWordOfZeros) {
  const std::string Text = decompile64();
  EXPECT_EQ(Text.find("stops at 0x100A0 is left out"), std::string::npos)
      << Text;
  const std::string Function = functionText(Text, "stops");
  EXPECT_NE(Function.find("stops(uint64_t r3)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return;"), std::string::npos) << Function;
  EXPECT_NE(Function.find("// execution stops here"), std::string::npos)
      << Function;
}

// The guard lies at a fixed place below what r13 points to; the call that
// reports it overwritten goes through linkage code.
TEST(FastPowerPC, LeavesOutTheStackProtector) {
  const std::string Function = functionText(decompile64(), "guarded");
  EXPECT_NE(Function.find("Its stack protector is left out"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("add_one(r3)"), std::string::npos) << Function;
  for (const char *Absent : {"r13", "__stack_chk_fail", "local_", "var_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// A jump back to the function's own second way in stays in the function,
// past the instructions that make r2: the loop does not make r2 again from
// an r12 that no longer holds the entry.
TEST(FastPowerPC, KeepsAJumpToItsOwnSecondWayInInside) {
  const std::string Function = functionText(decompile64(), "loops");
  EXPECT_NE(Function.find("loops(uint64_t r3)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return qword_20010;"), std::string::npos)
      << Function;
  for (const char *Absent : {"r2", "r12", "loops("})
    EXPECT_EQ(Function.find(Absent, Function.find('{')), std::string::npos)
        << Function;
}

// A jump under a condition to another function's second way in leaves for
// that function.
TEST(FastPowerPC, LeavesForAnotherFunctionByAJumpUnderACondition) {
  const std::string Function = functionText(decompile64(), "jumps_on");
  EXPECT_NE(Function.find("if (r3 != 0)"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return reads_toc(); // jumps there"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("return r3 + 1;"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("g_20010"), std::string::npos) << Function;
}

// The lifter writes an arithmetic shift by a count of the instruction as a
// choice between that count and the width less one: a choice by a constant
// is the value it picks.
TEST(FastPowerPC, ReadsAShiftByACountOfTheInstruction) {
  const std::string Function = functionText(decompile64(), "shifts");
  EXPECT_NE(Function.find("return (int64_t)r3 >> 4;"), std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("?"), std::string::npos) << Function;
}

// The 32-bit image's code, at 0x10000, with the table's address 0x28000
// and at 0x20000 the slot of puts, a word of data and the slot of abort:
//
//   add_one:       addi r3, r3, 1; blr; .long 0
//   literal:       .long 0x28000 - taken
//   calls_through: mflr r0; stwu r1, -16(r1); stw r30, 8(r1);
//                  stw r0, 20(r1); bcl 20, 31, taken;
//                  taken: mflr r30; lwz r4, -24(r30); add r30, r4, r30;
//                  bl stub_puts; lwz r3, -0x7ffc(r30); lwz r0, 20(r1);
//                  lwz r30, 8(r1); addi r1, r1, 16; mtlr r0; blr; .long 0
//   stub_puts:     lwz r11, -0x8000(r30); mtctr r11; bctr
//   literal2:      .long 0x28000 - taken2
//   ends_in_bytes: mflr r0; stwu r1, -16(r1); stw r30, 8(r1);
//                  stw r0, 20(r1); bcl 20, 31, taken2;
//                  taken2: mflr r30; lwz r4, -24(r30); add r30, r4, r30;
//                  cmpwi r3, 0; bne 3f; bl stub_abort; .long 0x12345;
//                  3: lwz r0, 20(r1); lwz r30, 8(r1); addi r1, r1, 16;
//                  mtlr r0; blr
//   literal3:      .long 0x28000 - taken3
//   comes_back:    the same with stub_puts for stub_abort
//   stub_abort:    lwz r11, -0x7ff8(r30); mtctr r11; bctr
//   stores_double: stfd f1, 0(r3); blr
constexpr uint8_t BigCode32[] = {
    0x38, 0x63, 0x00, 0x01, 0x4e, 0x80, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x7f, 0xdc, 0x7c, 0x08, 0x02, 0xa6, 0x94, 0x21, 0xff, 0xf0,
    0x93, 0xc1, 0x00, 0x08, 0x90, 0x01, 0x00, 0x14, 0x42, 0x9f, 0x00, 0x05,
    0x7f, 0xc8, 0x02, 0xa6, 0x80, 0x9e, 0xff, 0xe8, 0x7f, 0xc4, 0xf2, 0x14,
    0x48, 0x00, 0x00, 0x21, 0x80, 0x7e, 0x80, 0x04, 0x80, 0x01, 0x00, 0x14,
    0x83, 0xc1, 0x00, 0x08, 0x38, 0x21, 0x00, 0x10, 0x7c, 0x08, 0x03, 0xa6,
    0x4e, 0x80, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x81, 0x7e, 0x80, 0x00,
    0x7d, 0x69, 0x03, 0xa6, 0x4e, 0x80, 0x04, 0x20, 0x00, 0x01, 0x7f, 0x8c,
    0x7c, 0x08, 0x02, 0xa6, 0x94, 0x21, 0xff, 0xf0, 0x93, 0xc1, 0x00, 0x08,
    0x90, 0x01, 0x00, 0x14, 0x42, 0x9f, 0x00, 0x05, 0x7f, 0xc8, 0x02, 0xa6,
    0x80, 0x9e, 0xff, 0xe8, 0x7f, 0xc4, 0xf2, 0x14, 0x2c, 0x03, 0x00, 0x00,
    0x40, 0x82, 0x00, 0x0c, 0x48, 0x00, 0x00, 0x69, 0x00, 0x01, 0x23, 0x45,
    0x80, 0x01, 0x00, 0x14, 0x83, 0xc1, 0x00, 0x08, 0x38, 0x21, 0x00, 0x10,
    0x7c, 0x08, 0x03, 0xa6, 0x4e, 0x80, 0x00, 0x20, 0x00, 0x01, 0x7f, 0x44,
    0x7c, 0x08, 0x02, 0xa6, 0x94, 0x21, 0xff, 0xf0, 0x93, 0xc1, 0x00, 0x08,
    0x90, 0x01, 0x00, 0x14, 0x42, 0x9f, 0x00, 0x05, 0x7f, 0xc8, 0x02, 0xa6,
    0x80, 0x9e, 0xff, 0xe8, 0x7f, 0xc4, 0xf2, 0x14, 0x2c, 0x03, 0x00, 0x00,
    0x40, 0x82, 0x00, 0x0c, 0x4b, 0xff, 0xff, 0x81, 0x00, 0x01, 0x23, 0x45,
    0x80, 0x01, 0x00, 0x14, 0x83, 0xc1, 0x00, 0x08, 0x38, 0x21, 0x00, 0x10,
    0x7c, 0x08, 0x03, 0xa6, 0x4e, 0x80, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00,
    0x81, 0x7e, 0x80, 0x08, 0x7d, 0x69, 0x03, 0xa6, 0x4e, 0x80, 0x04, 0x20,
    0xd8, 0x23, 0x00, 0x00, 0x4e, 0x80, 0x00, 0x20,
};
constexpr uint8_t BigTable32[] = {
    0x00, 0x00, 0x00, 0x00, 0x11, 0x22, 0x33, 0x44, 0x00, 0x00, 0x00, 0x00,
};

// The same code and data with the bytes of each word the other way round.
constexpr uint8_t Code32[] = {
    0x01, 0x00, 0x63, 0x38, 0x20, 0x00, 0x80, 0x4e, 0x00, 0x00, 0x00, 0x00,
    0xdc, 0x7f, 0x01, 0x00, 0xa6, 0x02, 0x08, 0x7c, 0xf0, 0xff, 0x21, 0x94,
    0x08, 0x00, 0xc1, 0x93, 0x14, 0x00, 0x01, 0x90, 0x05, 0x00, 0x9f, 0x42,
    0xa6, 0x02, 0xc8, 0x7f, 0xe8, 0xff, 0x9e, 0x80, 0x14, 0xf2, 0xc4, 0x7f,
    0x21, 0x00, 0x00, 0x48, 0x04, 0x80, 0x7e, 0x80, 0x14, 0x00, 0x01, 0x80,
    0x08, 0x00, 0xc1, 0x83, 0x10, 0x00, 0x21, 0x38, 0xa6, 0x03, 0x08, 0x7c,
    0x20, 0x00, 0x80, 0x4e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x7e, 0x81,
    0xa6, 0x03, 0x69, 0x7d, 0x20, 0x04, 0x80, 0x4e, 0x8c, 0x7f, 0x01, 0x00,
    0xa6, 0x02, 0x08, 0x7c, 0xf0, 0xff, 0x21, 0x94, 0x08, 0x00, 0xc1, 0x93,
    0x14, 0x00, 0x01, 0x90, 0x05, 0x00, 0x9f, 0x42, 0xa6, 0x02, 0xc8, 0x7f,
    0xe8, 0xff, 0x9e, 0x80, 0x14, 0xf2, 0xc4, 0x7f, 0x00, 0x00, 0x03, 0x2c,
    0x0c, 0x00, 0x82, 0x40, 0x69, 0x00, 0x00, 0x48, 0x45, 0x23, 0x01, 0x00,
    0x14, 0x00, 0x01, 0x80, 0x08, 0x00, 0xc1, 0x83, 0x10, 0x00, 0x21, 0x38,
    0xa6, 0x03, 0x08, 0x7c, 0x20, 0x00, 0x80, 0x4e, 0x44, 0x7f, 0x01, 0x00,
    0xa6, 0x02, 0x08, 0x7c, 0xf0, 0xff, 0x21, 0x94, 0x08, 0x00, 0xc1, 0x93,
    0x14, 0x00, 0x01, 0x90, 0x05, 0x00, 0x9f, 0x42, 0xa6, 0x02, 0xc8, 0x7f,
    0xe8, 0xff, 0x9e, 0x80, 0x14, 0xf2, 0xc4, 0x7f, 0x00, 0x00, 0x03, 0x2c,
    0x0c, 0x00, 0x82, 0x40, 0x81, 0xff, 0xff, 0x4b, 0x45, 0x23, 0x01, 0x00,
    0x14, 0x00, 0x01, 0x80, 0x08, 0x00, 0xc1, 0x83, 0x10, 0x00, 0x21, 0x38,
    0xa6, 0x03, 0x08, 0x7c, 0x20, 0x00, 0x80, 0x4e, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x80, 0x7e, 0x81, 0xa6, 0x03, 0x69, 0x7d, 0x20, 0x04, 0x80, 0x4e,
    0x00, 0x00, 0x23, 0xd8, 0x20, 0x00, 0x80, 0x4e,
};
constexpr uint8_t Table32[] = {
    0x00, 0x00, 0x00, 0x00, 0x44, 0x33, 0x22, 0x11, 0x00, 0x00, 0x00, 0x00,
};

constexpr va_t CallsThrough = 0x10010, Stub32 = 0x10050, EndsInBytes = 0x10060,
               ComesBack = 0x100a8, StubAbort = 0x100f0, StoresDouble = 0x100fc;

BinaryImage image32(bool Little = false) {
  BinaryImage Image;
  Image.Arch = Little ? Arch::PPC32LE : Arch::PPC32;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Text;
  Image.Entry = AddOne;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Little ? std::begin(Code32) : std::begin(BigCode32),
                     Little ? std::end(Code32) : std::end(BigCode32));
  fasttest::mapBytes(Image, ".plt", Data,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     Little ? std::begin(Table32) : std::begin(BigTable32),
                     Little ? std::end(Table32) : std::end(BigTable32));
  fasttest::bindImport(Image, "puts", Data);
  fasttest::bindImport(Image, "abort", Data + 8);
  // What the loader reads from the linkage code: the slot it goes through
  // lies this far from what the caller's r30 holds.
  Image.PPC32PLTGOTDisplacements.emplace(Stub32, uint32_t(Data - Module));
  Image.PPC32PLTGOTDisplacements.emplace(StubAbort,
                                         uint32_t(Data + 8 - Module));
  return Image;
}

std::string decompile32(bool Little = false) {
  return fasttest::decompile(image32(Little),
                             {{AddOne, "add_one"},
                              {CallsThrough, "calls_through"},
                              {Stub32, "stub_puts"},
                              {EndsInBytes, "ends_in_bytes"},
                              {ComesBack, "comes_back"},
                              {StubAbort, "stub_abort"},
                              {StoresDouble, "stores_double"}});
}

// Position-independent code takes its own address with a branch that
// always goes to the next instruction and adds a word kept among the
// code: r30 holds the table's address, and a call of linkage code that
// reads a slot by it is a call of the import the slot is bound to.
TEST(FastPowerPC, CallsAnImportThroughTheCallersTableRegister) {
  const std::string Function = functionText(decompile32(), "calls_through");
  EXPECT_NE(Function.find("calls_through(uint8_t *r3)"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("puts(r3);"), std::string::npos) << Function;
  EXPECT_NE(Function.find("return dword_20004;"), std::string::npos)
      << Function;
  for (const char *Absent : {"stub_puts", "r30", "local_", "var_"})
    EXPECT_EQ(Function.find(Absent), std::string::npos) << Function;
}

// What a call would come back to is no instruction. The walk cannot tell
// where a call of linkage code goes; the function's values can: the call
// that goes to abort ends its path, and the function is read. The same
// function with a call that comes back is left out for the bytes.
TEST(FastPowerPC, EndsAPathAtACallTheValuesShowNotToComeBack) {
  const std::string Text = decompile32();
  const std::string Function = functionText(Text, "ends_in_bytes");
  EXPECT_NE(Function.find("ends_in_bytes(uint32_t r3)"), std::string::npos)
      << Text;
  EXPECT_NE(Function.find("abort(); // does not return"), std::string::npos)
      << Function;
  EXPECT_NE(Text.find("// comes_back at 0x100A8 is left out: no instruction "
                      "decodes at 0x100D4"),
            std::string::npos)
      << Text;
}

// Little-endian code reads the same.
TEST(FastPowerPC, ReadsBothByteOrders) {
  const std::string Callee = functionText(decompile32(), "add_one");
  EXPECT_NE(Callee.find("return r3 + 1;"), std::string::npos) << Callee;
  EXPECT_EQ(decompile32(/*Little=*/true), decompile32());
}

#include "PowerPCDescriptorEntry.inc"

BinaryImage descriptorImage(llvm::ArrayRef<uint32_t> Code, bool Little) {
  BinaryImage Image;
  Image.Arch = Little ? Arch::PPC64LEELFv1 : Arch::PPC64ELFv1;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = Text;
  std::vector<uint8_t> Bytes(Code.size() * sizeof(uint32_t));
  const auto Order = Little ? llvm::endianness::little : llvm::endianness::big;
  for (size_t I = 0; I < Code.size(); ++I)
    llvm::support::endian::write32(Bytes.data() + I * sizeof(uint32_t), Code[I],
                                   Order);
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  uint8_t Contents[80]{};
  fasttest::mapBytes(Image, ".data", Data,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Contents), std::end(Contents));
  return Image;
}

TEST(FastPowerPC, CellPPUCallsTheDescriptorSuppliedByTheCaller) {
  auto Body = [](std::vector<uint32_t> Loads, bool Cell = true,
                 uint32_t SetFirst = 0x7c832378) {
    std::vector<uint32_t> Code = {0x7c0802a6, 0xf821ff91, 0xf8010080,
                                  0xf8410028};
    Code.insert(Code.end(), Loads.begin(), Loads.end());
    // mtctr r12; set r3 (usually mr r3,r4); bctrl; restore r2 and LR.
    Code.insert(Code.end(),
                {0x7d8903a6, SetFirst, 0x4e800421, 0xe8410028, 0x38630001,
                 0x38210070, 0xe8010010, 0x7c0803a6, 0x4e800020});
    auto Image = descriptorImage(Code, false);
    if (Cell)
      Image.ELFMetadata.emplace().OSABI = ppc_elf::CellOSABI;
    Image.PPC64EntryContexts[Text].TOC = Data;
    return functionText(fasttest::decompile(Image, {{Text, "probe"}}), "probe");
  };
  constexpr uint32_t Entry = 0x81830000; // lwz r12,0(r3)
  constexpr uint32_t TOC = 0x80430004;   // lwz r2,4(r3)
  for (const std::string &S : {Body({Entry, TOC}), Body({TOC, Entry})}) {
    EXPECT_NE(S.find("(*r3)(r4, r4)"), std::string::npos) << S;
    EXPECT_EQ(S.find("(uint32_t *)r3"), std::string::npos) << S;
  }
  for (const std::string &S :
       {Body({Entry}), Body({Entry, 0x80440004}), Body({Entry, 0x80430008}),
        Body({0xe9830002, TOC}), Body({Entry, TOC, 0x90830000}),
        Body({Entry, 0xe8430006}), Body({Entry, TOC, 0x38420001}),
        Body({Entry, TOC}, false)}) {
    ASSERT_FALSE(S.empty());
    EXPECT_EQ(S.find("(*r3)("), std::string::npos) << S;
  }
  // li r3,5 does not forward the incoming r4. Moving the incoming r3
  // straight to CTR does not establish a descriptor call.
  const std::string Constant = Body({Entry, TOC}, true, 0x38600005);
  EXPECT_NE(Constant.find("(*r3)("), std::string::npos) << Constant;
  EXPECT_EQ(Constant.find(", r4)"), std::string::npos) << Constant;
  const std::string Raw = Body({0x7c6c1b78});
  ASSERT_FALSE(Raw.empty());
  EXPECT_EQ(Raw.find("(r4, r4)"), std::string::npos) << Raw;
}

TEST(FastPowerPC, SeedsEachELFv1EntryFromItsOwnDescriptor) {
  for (bool Little : {false, true}) {
    auto Image = descriptorImage(DescriptorEntryCode, Little);
    const va_t Other = Text + sizeof(DescriptorEntryCode) - sizeof(uint32_t);
    Image.PPC64EntryContexts[Other].TOC = Data;
    auto &Context = Image.PPC64EntryContexts[Text];
    Context.TOC = Data;
    Context.Environment = Data + sizeof(uint64_t);
    auto Body = [&] {
      return functionText(
          fasttest::decompile(Image, {{Text, "probe"}, {Other, "other"}}),
          "probe");
    };
    std::string Known = Body();
    EXPECT_NE(Known.find("_20000"), std::string::npos) << Known;
    EXPECT_NE(Known.find("_20008"), std::string::npos) << Known;
    EXPECT_NE(Known.find("r12"), std::string::npos) << Known;
    // Descriptor aliases disagree on the TOC. The other code entry has one,
    // and the static chain is still known at this entry.
    Context.TOC.reset();
    std::string Partial = Body();
    EXPECT_EQ(Partial.find("_20000"), std::string::npos) << Partial;
    EXPECT_NE(Partial.find("_20008"), std::string::npos) << Partial;
    EXPECT_NE(Partial.find("r2"), std::string::npos) << Partial;
    Context.Environment.reset();
    std::string Ambiguous = Body();
    EXPECT_EQ(Ambiguous.find("_20008"), std::string::npos) << Ambiguous;
    EXPECT_NE(Ambiguous.find("r11"), std::string::npos) << Ambiguous;
  }
}

TEST(FastPowerPC, KeepsTheWholeVMXArgumentAndResultOnPPC64) {
  for (bool Little : {false, true})
    for (bool Descriptors : {false, true}) {
      auto Image = descriptorImage(VectorResultCode, Little);
      if (!Descriptors)
        Image.Arch = Little ? Arch::PPC64LE : Arch::PPC64;
      const auto Body =
          functionText(fasttest::decompile(Image, {{Text, "probe"}}), "probe");
      EXPECT_NE(Body.find("probe(uint128_t v2, uint128_t v3)"),
                std::string::npos)
          << Body;
      EXPECT_NE(Body.find("uint128_t u1 = __neverd_ppc_vsububs(v2, v3);"),
                std::string::npos)
          << Body;
      EXPECT_NE(Body.find("return u1;"), std::string::npos) << Body;
    }
}

TEST(FastPowerPC, BindsELFv1PLTCallsAtTheirLiveTOC) {
  const va_t Stub = Text + DescriptorPLTStubOffset;
  for (bool Little : {false, true}) {
    for (bool Shifted : {false, true}) {
      std::vector<uint32_t> Code(std::begin(DescriptorPLTCode),
                                 std::end(DescriptorPLTCode));
      if (Shifted)
        Code[2] = ShiftPLTTOC;
      auto Image = descriptorImage(Code, Little);
      Image.PPC64EntryContexts[Text].TOC = Data;
      Image.PPC64LinkageStubs[Stub] = {Data, Stub, true};
      // ELFv1 stores an entire descriptor in the slot. Only the veneer
      // has a callable address in the loader's import index.
      fasttest::bindImport(Image, "remote_apply", 0);
      ASSERT_TRUE(Image.recordImportStub(Stub, 0));
      const auto Output =
          fasttest::decompile(Image, {{Text, "cross"}, {Stub, "veneer"}});
      const auto Caller = functionText(Output, "cross");
      ASSERT_FALSE(Caller.empty()) << Output;
      EXPECT_EQ(Caller.find("remote_apply(") != std::string::npos, !Shifted)
          << Caller;
      EXPECT_NE(Caller.find(Shifted ? "_20048" : "_20030"), std::string::npos)
          << Caller;
      // A standalone veneer can be entered with either r2.
      const auto Veneer = functionText(Output, "veneer");
      ASSERT_FALSE(Veneer.empty()) << Output;
      EXPECT_EQ(Veneer.find("remote_apply("), std::string::npos) << Veneer;
      Image.Imports.front().Name = "abort";
      const auto Ending = functionText(
          fasttest::decompile(Image, {{Text, "cross"}, {Stub, "veneer"}}),
          "cross");
      ASSERT_FALSE(Ending.empty());
      EXPECT_EQ(Ending.find("does not return") != std::string::npos, !Shifted)
          << Ending;
      EXPECT_EQ(Ending.find("_20048") != std::string::npos, Shifted) << Ending;
    }
  }
}

TEST(FastPowerPC, AcceptsTheRegisterModelOfTheLoadedImage) {
  EXPECT_EQ(fast::fastDecompileRefusal(image64()), std::nullopt);
  EXPECT_EQ(fast::fastDecompileRefusal(image32()), std::nullopt);
  EXPECT_EQ(fast::fastDecompileRefusal(image32(/*Little=*/true)), std::nullopt);
  BinaryImage Other = image64();
  Other.Format = BinaryFormat::COFF;
  EXPECT_EQ(fast::fastDecompileRefusal(Other), std::nullopt);
  for (Arch A : {Arch::PPC64ELFv1, Arch::PPC64LEELFv1}) {
    BinaryImage Descriptors = image64();
    Descriptors.Arch = A;
    EXPECT_EQ(fast::fastDecompileRefusal(Descriptors), std::nullopt);
    Descriptors.IsRelocatable = true;
    EXPECT_EQ(fast::fastDecompileRefusal(Descriptors), std::nullopt);
  }
}

} // namespace

// The convention passes a floating value in a floating register, which a
// function of 32-bit code reads and stores as any register.
// Big-endian 32-bit code that saves the condition register at 0x20000:
//
//   savecr: stwu 1, -16(1); mfcr 12; stw 12, 8(1); cmpwi 2, 3, 0; li 3, 1;
//           bgt 2, 1f; li 3, 2; 1: lwz 12, 8(1); mtcrf 32, 12;
//           addi 1, 1, 16; blr
//   keepcr: mflr 0; stwu 1, -16(1); stw 0, 20(1); mfcr 12; stw 12, 8(1);
//           addi 3, 1, 8; bl ext; lwz 0, 20(1); addi 1, 1, 16; mtlr 0; blr
//   ext:    stw 3, 0(3); blr
constexpr va_t SaveText = 0x20000;
constexpr uint8_t SaveConditionCode[] = {
    0x94, 0x21, 0xff, 0xf0, 0x7d, 0x80, 0x00, 0x26, 0x91, 0x81, 0x00, 0x08,
    0x2d, 0x03, 0x00, 0x00, 0x38, 0x60, 0x00, 0x01, 0x41, 0x89, 0x00, 0x08,
    0x38, 0x60, 0x00, 0x02, 0x81, 0x81, 0x00, 0x08, 0x7d, 0x82, 0x01, 0x20,
    0x38, 0x21, 0x00, 0x10, 0x4e, 0x80, 0x00, 0x20, 0x7c, 0x08, 0x02, 0xa6,
    0x94, 0x21, 0xff, 0xf0, 0x90, 0x01, 0x00, 0x14, 0x7d, 0x80, 0x00, 0x26,
    0x91, 0x81, 0x00, 0x08, 0x38, 0x61, 0x00, 0x08, 0x48, 0x00, 0x00, 0x15,
    0x80, 0x01, 0x00, 0x14, 0x38, 0x21, 0x00, 0x10, 0x7c, 0x08, 0x03, 0xa6,
    0x4e, 0x80, 0x00, 0x20, 0x90, 0x63, 0x00, 0x00, 0x4e, 0x80, 0x00, 0x20,
};

TEST(FastPowerPC, LeavesOutASaveOfTheConditionRegister) {
  BinaryImage Image;
  Image.Arch = Arch::PPC32;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = SaveText;
  Image.Entry = SaveText;
  fasttest::mapBytes(Image, ".text", SaveText,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(SaveConditionCode),
                     std::end(SaveConditionCode));
  const std::string Text =
      fasttest::decompile(Image, {{SaveText, "savecr"},
                                  {SaveText + 0x2c, "keepcr"},
                                  {SaveText + 0x58, "ext"}});
  EXPECT_NE(Text.find("3 functions, 0 left out"), std::string::npos) << Text;
  // The bits mfcr gathers, stored where only their restore reads them, are
  // a save as a register's incoming value stored so is.
  const std::string Saved = functionText(Text, "savecr");
  EXPECT_EQ(Saved.find("cr0_lt"), std::string::npos) << Text;
  EXPECT_FALSE(fasttest::namesFrameSlot(Saved)) << Text;
  EXPECT_NE(Saved.find("uint8_t u1 = (int32_t)r3 > 0;"), std::string::npos)
      << Text;
  // A slot whose own address is a value may be read where the text does
  // not show: its store stays.
  const std::string Kept = functionText(Text, "keepcr");
  EXPECT_NE(Kept.find("local_8 = u7 | (cr7_gt & 1) << 2 | (cr7_eq & 1) << 1 | "
                      "cr7_so & 1;"),
            std::string::npos)
      << Text;
  // What the callee leaves in the register it was passed the address in
  // is its caller's argument still, no result of it.
  EXPECT_NE(Kept.find("    ext(&local_8);\n"), std::string::npos) << Text;
  EXPECT_EQ(Kept.find("return"), std::string::npos) << Text;
}

// Little-endian 64-bit code at 0x20000 that saves one field of the
// condition register in the word the convention keeps for it:
//
//   mfocrf 12, 32; stw 12, 8(1); cmpwi 2, 3, 0; li 3, 1; bgt 2, 1f; li 3, 2;
//   1: lwz 12, 8(1); mtocrf 32, 12; blr
constexpr uint8_t SaveFieldCode[] = {
    0x26, 0x00, 0x92, 0x7d, 0x08, 0x00, 0x81, 0x91, 0x00, 0x00, 0x03, 0x2d,
    0x01, 0x00, 0x60, 0x38, 0x08, 0x00, 0x89, 0x41, 0x02, 0x00, 0x60, 0x38,
    0x08, 0x00, 0x81, 0x81, 0x20, 0x01, 0x92, 0x7d, 0x20, 0x00, 0x80, 0x4e,
};

TEST(FastPowerPC, LeavesOutASaveOfOneFieldOfTheConditionRegister) {
  BinaryImage Image;
  Image.Arch = Arch::PPC64LE;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = SaveText;
  Image.Entry = SaveText;
  fasttest::mapBytes(Image, ".text", SaveText,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(SaveFieldCode), std::end(SaveFieldCode));
  const std::string Text = fasttest::decompile(Image, {{SaveText, "savecr2"}});
  EXPECT_NE(Text.find("1 functions, 0 left out"), std::string::npos) << Text;
  // The field, stored as the low word of a 64-bit register where only its
  // restore reads it, is saved as a register's incoming value is.
  EXPECT_EQ(Text.find("cr2_lt"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("stack_8"), std::string::npos) << Text;
  EXPECT_NE(Text.find("uint8_t u1 = (int32_t)r3 > 0;"), std::string::npos)
      << Text;
}

TEST(FastPowerPC, ReadsAFloatingArgumentOf32BitCode) {
  const std::string Function = functionText(decompile32(), "stores_double");
  EXPECT_NE(Function.find("stores_double(uint64_t *r3, uint64_t f1)"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("    *r3 = f1;\n"), std::string::npos) << Function;
}

// The 32-bit convention keeps the floating argument registers eight bytes
// each for `va_arg`, where its caller set the bit that says it passed any;
// eight numbers taken by name may have homes laid out alike. A return under
// a condition leaves f1 as the function was passed it:
//
//   larger: fcmpu 0, 1, 2; bgtlr; fmr 1, 2; blr
//   eight:  fadd 1, 1, 2; ... fadd 1, 1, 8; blr
//   homes:  stwu 1, -80(1); stfd 1, 8(1); ... stfd 8, 64(1); lfd 0, 8(1);
//           lfd 1, 16(1); fadd 1, 0, 1; addi 1, 1, 80; blr
//   sums:   mflr 0; stwu 1, -128(1); stw 0, 132(1); bne 1, 1f;
//           stfd 1, 48(1); ... stfd 8, 104(1); 1: addi 9, 1, 136;
//           stw 9, 12(1); addi 9, 1, 16; stw 9, 16(1); addi 4, 1, 8;
//           addi 3, 3, 1; bl sink; lwz 0, 132(1); addi 1, 1, 128; mtlr 0;
//           blr
//   sink:   lwz 4, 4(4); add 3, 3, 4; blr
TEST(FastPowerPC, TakesFloatingArgumentsByNameOrAsAList) {
  constexpr uint8_t Bytes[] = {
      0xfc, 0x01, 0x10, 0x00, 0x4d, 0x81, 0x00, 0x20, 0xfc, 0x20, 0x10, 0x90,
      0x4e, 0x80, 0x00, 0x20, 0xfc, 0x21, 0x10, 0x2a, 0xfc, 0x21, 0x18, 0x2a,
      0xfc, 0x21, 0x20, 0x2a, 0xfc, 0x21, 0x28, 0x2a, 0xfc, 0x21, 0x30, 0x2a,
      0xfc, 0x21, 0x38, 0x2a, 0xfc, 0x21, 0x40, 0x2a, 0x4e, 0x80, 0x00, 0x20,
      0x94, 0x21, 0xff, 0xb0, 0xd8, 0x21, 0x00, 0x08, 0xd8, 0x41, 0x00, 0x10,
      0xd8, 0x61, 0x00, 0x18, 0xd8, 0x81, 0x00, 0x20, 0xd8, 0xa1, 0x00, 0x28,
      0xd8, 0xc1, 0x00, 0x30, 0xd8, 0xe1, 0x00, 0x38, 0xd9, 0x01, 0x00, 0x40,
      0xc8, 0x01, 0x00, 0x08, 0xc8, 0x21, 0x00, 0x10, 0xfc, 0x20, 0x08, 0x2a,
      0x38, 0x21, 0x00, 0x50, 0x4e, 0x80, 0x00, 0x20, 0x7c, 0x08, 0x02, 0xa6,
      0x94, 0x21, 0xff, 0x80, 0x90, 0x01, 0x00, 0x84, 0x40, 0x86, 0x00, 0x24,
      0xd8, 0x21, 0x00, 0x30, 0xd8, 0x41, 0x00, 0x38, 0xd8, 0x61, 0x00, 0x40,
      0xd8, 0x81, 0x00, 0x48, 0xd8, 0xa1, 0x00, 0x50, 0xd8, 0xc1, 0x00, 0x58,
      0xd8, 0xe1, 0x00, 0x60, 0xd9, 0x01, 0x00, 0x68, 0x39, 0x21, 0x00, 0x88,
      0x91, 0x21, 0x00, 0x0c, 0x39, 0x21, 0x00, 0x10, 0x91, 0x21, 0x00, 0x10,
      0x38, 0x81, 0x00, 0x08, 0x38, 0x63, 0x00, 0x01, 0x48, 0x00, 0x00, 0x15,
      0x80, 0x01, 0x00, 0x84, 0x38, 0x21, 0x00, 0x80, 0x7c, 0x08, 0x03, 0xa6,
      0x4e, 0x80, 0x00, 0x20, 0x80, 0x84, 0x00, 0x04, 0x7c, 0x63, 0x22, 0x14,
      0x4e, 0x80, 0x00, 0x20,
  };
  BinaryImage Image;
  Image.Arch = Arch::PPC32;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Text;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const std::string All = fasttest::decompile(Image, {{Text, "larger"},
                                                      {Text + 0x10, "eight"},
                                                      {Text + 0x30, "homes"},
                                                      {Text + 0x68, "sums"},
                                                      {Text + 0xc4, "sink"}});
  const std::string Larger = functionText(All, "larger");
  EXPECT_NE(Larger.find("double larger(double f1, double f2)"),
            std::string::npos)
      << All;
  EXPECT_NE(Larger.find("return f1;"), std::string::npos) << All;
  EXPECT_NE(Larger.find("return f2;"), std::string::npos) << All;
  const std::string Eight = functionText(All, "eight");
  EXPECT_NE(Eight.find("double eight(double f1, "), std::string::npos) << All;
  EXPECT_NE(Eight.find(", double f8)"), std::string::npos) << All;
  EXPECT_EQ(functionText(All, "homes").find("..."), std::string::npos) << All;
  EXPECT_NE(functionText(All, "sums").find("sums(uint32_t r3, ...)"),
            std::string::npos)
      << All;
}
