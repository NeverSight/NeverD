//===- FastXtensaTests.cpp - Fast decompile route on Xtensa ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled image of Xtensa code
/// under the windowed ABI, as ESP32 firmware is: what differs there from
/// the other machines. A call rotates the register window by eight, so the
/// caller passes its arguments in a10-a15 and finds the result in a10,
/// which the callee's `entry` and `retw` read as a2 and write back; an L32R
/// reads a word of the literal pool below it, as the address a CALLX8 goes
/// through; and the instructions are two or three bytes long.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <iterator>
#include <string>
#include <utility>

using namespace neverd;
using fasttest::functionText;

namespace {

// At 0x400000:
//
//   add:     entry a1, 32; add.n a2, a2, a3; retw.n
//   callit:  entry a1, 32; mov.n a10, a2; movi.n a11, 7; call8 add;
//            addi.n a2, a10, 1; retw.n
//   literal: the address of add
//   viaptr:  entry a1, 32; l32r a8, literal; mov.n a10, a2; callx8 a8;
//            mov.n a2, a10; retw.n
//   sum:     entry a1, 32; movi.n a4, 0; beqz a3, done;
//     loop:  l32i.n a5, a2, 0; add.n a4, a4, a5; addi.n a2, a2, 4;
//            addi.n a3, a3, -1; bnez a3, loop;
//     done:  mov.n a2, a4; retw.n
//   pick:    entry a1, 32; bltui a2, 4, low; movi.n a2, 0; retw.n;
//     low:   extui a2, a2, 0, 2; movi a3, -300; add a2, a2, a3; retw.n
constexpr uint8_t Code[] = {
    0x36, 0x41, 0x00, 0x3a, 0x22, 0x1d, 0xf0, 0xf0, 0x20, 0x00, 0xf0, 0x20,
    0x00, 0xf0, 0x20, 0x00, 0x36, 0x41, 0x00, 0xad, 0x02, 0x0c, 0x7b, 0xa5,
    0xfe, 0xff, 0x1b, 0x2a, 0x1d, 0xf0, 0x3d, 0xf0, 0x00, 0x00, 0x40, 0x00,
    0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00,
    0x36, 0x41, 0x00, 0x81, 0xfb, 0xff, 0xad, 0x02, 0xe0, 0x08, 0x00, 0x2d,
    0x0a, 0x1d, 0xf0, 0x00, 0x36, 0x41, 0x00, 0x0c, 0x04, 0x16, 0xa3, 0x00,
    0x58, 0x02, 0x5a, 0x44, 0x4b, 0x22, 0x0b, 0x33, 0x56, 0x43, 0xff, 0x2d,
    0x04, 0x1d, 0xf0, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00,
    0x36, 0x41, 0x00, 0xb6, 0x42, 0x03, 0x0c, 0x02, 0x1d, 0xf0, 0x20, 0x20,
    0x14, 0x32, 0xae, 0xd4, 0x30, 0x22, 0x80, 0x1d, 0xf0,
};

constexpr va_t Add = 0x400000, CallIt = 0x400010, ViaPointer = 0x400030,
               Sum = 0x400040, Pick = 0x400060;

std::string decompile() {
  BinaryImage Image;
  Image.Arch = Arch::XTENSA;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Add;
  fasttest::mapBytes(Image, ".text", 0x400000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  return fasttest::decompile(Image, {{Add, "add"},
                                     {CallIt, "callit"},
                                     {ViaPointer, "viaptr"},
                                     {Sum, "sum"},
                                     {Pick, "pick"}});
}

// `entry` gives the callee's a2 and a3 the caller's a10 and a11, and
// `retw` gives its a2 back as the caller's a10: the function takes and
// returns those.
TEST(FastXtensa, AWindowedFunctionTakesWhatItsCallerPassesInA10) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "add");
  EXPECT_NE(Text.find("uint32_t add(uint32_t a10, uint32_t a11)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Text.find("return a10 + a11;"), std::string::npos) << Out;
}

// A CALL8 passes the caller's a10 and a11 and brings the result back in
// a10; the caller's a2 survives it.
TEST(FastXtensa, ACall8PassesTheRegistersEightAbove) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "callit");
  EXPECT_NE(Text.find("return add(a10, 7) + 1;"), std::string::npos) << Out;
}

// L32R reads the literal pool below it: here the address a CALLX8 goes
// through, the address of add.
TEST(FastXtensa, ACallThroughALiteralCallsTheFunctionItNames) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "viaptr");
  EXPECT_NE(Text.find("add(a10"), std::string::npos) << Out;
}

// A loop over two- and three-byte instructions and a branch on an unsigned
// immediate.
TEST(FastXtensa, ReadsLoopsAndImmediateBranches) {
  const std::string Out = decompile();
  EXPECT_NE(functionText(Out, "sum").find("while"), std::string::npos) << Out;
  const std::string Pick = functionText(Out, "pick");
  EXPECT_NE(Pick.find("< 4"), std::string::npos) << Out;
  EXPECT_NE(Pick.find("- 0x12c"), std::string::npos) << Out;
}

// At 0x400000:
//
//   lsum:  entry a1, 32; movi.n a4, 0; loopnez a3, end;
//          l32i.n a5, a2, 0; addi.n a2, a2, 4; add.n a4, a4, a5;
//     end: mov.n a2, a4; retw.n
//   lfill: entry a1, 32; loop a3, end; s32i.n a4, a2, 0; addi.n a2, a2, 4;
//     end: retw.n
//   lgtz:  entry a1, 32; movi.n a4, 1; loopgtz a3, end; slli a4, a4, 1;
//     end: mov.n a2, a4; retw.n
constexpr uint8_t LoopCode[] = {
    0x36, 0x41, 0x00, 0x0c, 0x04, 0x76, 0x93, 0x05, 0x58, 0x02, 0x4b,
    0x22, 0x5a, 0x44, 0x2d, 0x04, 0x1d, 0xf0, 0xf0, 0x20, 0x00, 0xf0,
    0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0x3d, 0xf0, 0x36,
    0x41, 0x00, 0x76, 0x83, 0x03, 0x49, 0x02, 0x4b, 0x22, 0x1d, 0xf0,
    0xf0, 0x20, 0x00, 0x00, 0x36, 0x41, 0x00, 0x0c, 0x14, 0x76, 0xa3,
    0x02, 0xf0, 0x44, 0x11, 0x2d, 0x04, 0x1d, 0xf0,
};

std::string decompileLoops() {
  BinaryImage Image;
  Image.Arch = Arch::XTENSA;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x400000;
  fasttest::mapBytes(Image, ".text", 0x400000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(LoopCode), std::end(LoopCode));
  return fasttest::decompile(
      Image, {{0x400000, "lsum"}, {0x400020, "lfill"}, {0x400030, "lgtz"}});
}

// The last instruction of a zero-overhead loop goes back to its first
// while LCOUNT, which LOOP sets to one less than the trips, is not zero;
// LOOPNEZ and LOOPGTZ skip a loop of no trips.
TEST(FastXtensa, ZeroOverheadLoopsGoBackFromTheirLastInstruction) {
  const std::string Out = decompileLoops();
  const std::string Sum = functionText(Out, "lsum");
  EXPECT_NE(Sum.find("a11 - 1"), std::string::npos) << Out;
  EXPECT_NE(Sum.find("while"), std::string::npos) << Out;
  const std::string Fill = functionText(Out, "lfill");
  EXPECT_NE(Fill.find("while"), std::string::npos) << Out;
  const std::string Twice = functionText(Out, "lgtz");
  EXPECT_NE(Twice.find("(int32_t)a11 > 0"), std::string::npos) << Out;
}

// Words past the six argument registers lie at the stack pointer the caller
// calls with. A windowed function finds it eight registers away from the
// one its own frame starts at, and gives it back at the return; a CALL0
// one here moves its stack pointer through a8, which still holds the
// caller's at the return. Neither lets the address of a word out:
//
//   win: entry a1, 32; addi a8, a1, 32; l32i a10, a8, 0; l32i a9, a8, 4;
//        add a2, a2, a10; addx8 a2, a9, a2; retw.n
//   c0:  addi a8, a1, -16; or a1, a8, a8; l32i a10, a1, 16;
//        l32i a9, a1, 20; add a2, a2, a10; addx8 a2, a9, a2;
//        addi a8, a1, 16; or a1, a8, a8; ret.n
constexpr uint8_t WindowedStackWords[] = {
    0x36, 0x41, 0x00, 0x82, 0xc1, 0x20, 0xa2, 0x28, 0x00, 0x92,
    0x28, 0x01, 0xa0, 0x22, 0x80, 0x20, 0x29, 0xb0, 0x1d, 0xf0,
};
constexpr uint8_t Call0StackWords[] = {
    0x82, 0xc1, 0xf0, 0x80, 0x18, 0x20, 0xa2, 0x21, 0x04,
    0x92, 0x21, 0x05, 0xa0, 0x22, 0x80, 0x20, 0x29, 0xb0,
    0x82, 0xc1, 0x10, 0x80, 0x18, 0x20, 0x0d, 0xf0,
};

std::string decompileStackWords(Arch Target, llvm::ArrayRef<uint8_t> Bytes) {
  BinaryImage Image;
  Image.Arch = Target;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x400000;
  fasttest::mapBytes(Image, ".text", 0x400000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.begin(), Bytes.end());
  return fasttest::decompile(Image, {{0x400000, "many"}});
}

TEST(FastXtensa, WordsOnTheStackAreArgumentsUnderEitherABI) {
  for (const auto &[Target, Bytes] :
       {std::pair{Arch::XTENSA, llvm::ArrayRef<uint8_t>(WindowedStackWords)},
        std::pair{Arch::XTENSACALL0,
                  llvm::ArrayRef<uint8_t>(Call0StackWords)}}) {
    const std::string Out = decompileStackWords(Target, Bytes);
    const std::string Text = functionText(Out, "many");
    EXPECT_NE(Text.find("uint32_t stack_0, uint32_t stack_4)"),
              std::string::npos)
        << Out;
    EXPECT_NE(Text.find("stack_4 << 3"), std::string::npos) << Out;
  }
}

// MEMW orders memory, as GCC puts it before each volatile access: it is
// written, not dropped.
//
//   put: entry a1, 32; memw; s32i a3, a2, 0; retw.n
TEST(FastXtensa, ABarrierIsKept) {
  constexpr uint8_t Code[] = {0x36, 0x41, 0x00, 0xc0, 0x20, 0x00,
                              0x32, 0x62, 0x00, 0x1d, 0xf0};
  BinaryImage Image;
  Image.Arch = Arch::XTENSA;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x400000;
  fasttest::mapBytes(Image, ".text", 0x400000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Out = fasttest::decompile(Image, {{0x400000, "put"}});
  const std::string Text = functionText(Out, "put");
  const size_t Barrier = Text.find("neverd_xtensa_barrier(0)");
  ASSERT_NE(Barrier, std::string::npos) << Out;
  EXPECT_LT(Barrier, Text.find("*(uint32_t *)a10 = a11;")) << Out;
}

// At 0x400000:
//
//   cycles: entry a1, 32; rsr a2, ccount; retw.n
//   crit:   entry a1, 32; rsil a8, 3; s32i.n a3, a2, 0; wsr a8, ps; rsync;
//           retw.n
//   swap:   entry a1, 32; wsr a3, scompare1; s32c1i a4, a2, 0;
//           mov.n a2, a4; retw.n
//   tls:    entry a1, 32; rur a8, threadptr; l32i.n a2, a8, 4; retw.n
//   fadd:   entry a1, 32; wfr f0, a2; wfr f1, a3; add.s f0, f0, f1;
//           rfr a2, f0; retw.n
//   fless:  entry a1, 32; wfr f0, a2; wfr f1, a3; olt.s b0, f0, f1;
//           movi.n a2, 1; bt b0, done; movi.n a2, 0; done: retw.n
//   fmadd:  entry a1, 32; wfr f0, a2; wfr f1, a3; wfr f2, a4;
//           madd.s f2, f0, f1; rfr a2, f2; retw.n
//   ftoi:   entry a1, 32; wfr f0, a2; trunc.s a2, f0, 0; retw.n
constexpr uint8_t ProcessorCode[] = {
    0x36, 0x41, 0x00, 0x20, 0xea, 0x03, 0x1d, 0xf0, 0xf0, 0x20, 0x00, 0xf0,
    0x20, 0x00, 0x3d, 0xf0, 0x36, 0x41, 0x00, 0x80, 0x63, 0x00, 0x39, 0x02,
    0x80, 0xe6, 0x13, 0x10, 0x20, 0x00, 0x1d, 0xf0, 0x36, 0x41, 0x00, 0x30,
    0x0c, 0x13, 0x42, 0xe2, 0x00, 0x2d, 0x04, 0x1d, 0xf0, 0xf0, 0x20, 0x00,
    0x36, 0x41, 0x00, 0x70, 0x8e, 0xe3, 0x28, 0x18, 0x1d, 0xf0, 0xf0, 0x20,
    0x00, 0xf0, 0x20, 0x00, 0x36, 0x41, 0x00, 0x50, 0x02, 0xfa, 0x50, 0x13,
    0xfa, 0x10, 0x00, 0x0a, 0x40, 0x20, 0xfa, 0x1d, 0xf0, 0xf0, 0x20, 0x00,
    0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00,
    0x36, 0x41, 0x00, 0x50, 0x02, 0xfa, 0x50, 0x13, 0xfa, 0x10, 0x00, 0x4b,
    0x0c, 0x12, 0x76, 0x10, 0x01, 0x0c, 0x02, 0x1d, 0xf0, 0xf0, 0x20, 0x00,
    0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0x3d, 0xf0, 0x36, 0x41, 0x00, 0x50,
    0x02, 0xfa, 0x50, 0x13, 0xfa, 0x50, 0x24, 0xfa, 0x10, 0x20, 0x4a, 0x40,
    0x22, 0xfa, 0x1d, 0xf0, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0, 0x20,
    0x00, 0xf0, 0x20, 0x00, 0x36, 0x41, 0x00, 0x50, 0x02, 0xfa, 0x00, 0x20,
    0x9a, 0x1d, 0xf0,
};

std::string decompileProcessor() {
  BinaryImage Image;
  Image.Arch = Arch::XTENSA;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x400000;
  fasttest::mapBytes(Image, ".text", 0x400000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(ProcessorCode), std::end(ProcessorCode));
  return fasttest::decompile(Image, {{0x400000, "cycles"},
                                     {0x400010, "crit"},
                                     {0x400020, "swap"},
                                     {0x400030, "tls"},
                                     {0x400040, "fadd"},
                                     {0x400060, "fless"},
                                     {0x400080, "fmadd"},
                                     {0x4000a0, "ftoi"}});
}

// A special or user register the lifter keeps no register for is read and
// written as the instruction does, by its number; SCOMPARE1 is a register.
TEST(FastXtensa, SpecialRegistersAreReadAndWrittenByNumber) {
  const std::string Out = decompileProcessor();
  EXPECT_NE(functionText(Out, "cycles").find("neverd_xtensa_rsr(0xea)"),
            std::string::npos)
      << Out;
  const std::string Crit = functionText(Out, "crit");
  EXPECT_NE(Crit.find("neverd_xtensa_rsil(3)"), std::string::npos) << Out;
  EXPECT_NE(Crit.find("neverd_xtensa_wsr(0xe6, "), std::string::npos) << Out;
  EXPECT_NE(Crit.find("neverd_xtensa_barrier(3)"), std::string::npos) << Out;
  EXPECT_NE(functionText(Out, "tls").find("neverd_xtensa_rur(0xe7)"),
            std::string::npos)
      << Out;
}

// S32C1I stores where memory holds SCOMPARE1, which WSR wrote: a
// compare-and-swap of the caller's arguments.
TEST(FastXtensa, ACompareStoreSwapsWhereMemoryHoldsSCOMPARE1) {
  const std::string Out = decompileProcessor();
  const std::string Swap = functionText(Out, "swap");
  EXPECT_NE(Swap.find("a11"), std::string::npos) << Out;
  EXPECT_NE(Swap.find("a12"), std::string::npos) << Out;
  EXPECT_EQ(Swap.find("scompare1"), std::string::npos) << Out;
}

// The floating registers take floats from the address registers and give
// them back; a comparison sets a Boolean register a branch reads.
TEST(FastXtensa, ReadsFloatingArithmeticComparisonsAndConversions) {
  const std::string Out = decompileProcessor();
  EXPECT_NE(functionText(Out, "fadd").find("+"), std::string::npos) << Out;
  EXPECT_NE(functionText(Out, "fless").find("<"), std::string::npos) << Out;
  EXPECT_NE(functionText(Out, "fmadd").find("fmaf"), std::string::npos) << Out;
  EXPECT_NE(functionText(Out, "ftoi").find("0x7fffffff"), std::string::npos)
      << Out;
}

// Under CALL0, which passes floats in the address registers, a function
// that returns a float returns its bits in a2: a float read of what the
// call brings back reads those bits, not the number they make.
//
//   asf:  l32i.n a2, a2, 0; ret.n
//   user: addi a1, a1, -16; s32i a0, a1, 0; s32i a12, a1, 4; mov.n a12, a3;
//         call0 asf; wfr f0, a2; wfr f1, a12; add.s f0, f0, f1; rfr a2, f0;
//         l32i a12, a1, 4; l32i a0, a1, 0; addi a1, a1, 16; ret.n
TEST(FastXtensa, AFloatReadOfACallResultReadsItsBits) {
  constexpr uint8_t Code[] = {
      0x28, 0x02, 0x0d, 0xf0, 0xf0, 0x20, 0x00, 0xf0, 0x20, 0x00, 0xf0,
      0x20, 0x00, 0xf0, 0x20, 0x00, 0x12, 0xc1, 0xf0, 0x02, 0x61, 0x00,
      0xc2, 0x61, 0x01, 0xcd, 0x03, 0x45, 0xfe, 0xff, 0x50, 0x02, 0xfa,
      0x50, 0x1c, 0xfa, 0x10, 0x00, 0x0a, 0x40, 0x20, 0xfa, 0xc2, 0x21,
      0x01, 0x02, 0x21, 0x00, 0x12, 0xc1, 0x10, 0x0d, 0xf0};
  BinaryImage Image;
  Image.Arch = Arch::XTENSACALL0;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = 0x400010;
  fasttest::mapBytes(Image, ".text", 0x400000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::string Out =
      fasttest::decompile(Image, {{0x400000, "asf"}, {0x400010, "user"}});
  const std::string Text = functionText(Out, "user");
  EXPECT_NE(Text.find("__builtin_bit_cast(float, asf(a2))"), std::string::npos)
      << Out;
}

} // namespace
