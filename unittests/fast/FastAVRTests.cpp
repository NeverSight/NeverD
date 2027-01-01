//===- FastAVRTests.cpp - Fast decompile route on the AVR -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled image of AVR code:
/// what differs there from the other machines. Code does a register pair's
/// 16-bit work a byte at a time, which the route reads as the one 16-bit
/// operation, as the default route does; r1 is zero where a function
/// starts; a 32-bit result is two pairs, the high one first; and the route
/// leaves interrupt handlers out.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <iterator>
#include <string>

using namespace neverd;
using fasttest::functionText;

namespace {

// At 0:
//
//   add16: add r24, r22; adc r25, r23; ret
//   cmp3:  cpi r24, 3; cpc r25, r1; brlt low; ldi r24, 0; ldi r25, 0; ret
//     low: ldi r24, 1; ldi r25, 0; ret
//   get:   lds r24, 0x100; lds r25, 0x101; ret
//   get32: ldi r22, 0x45; ldi r23, 0x23; ldi r24, 1; ldi r25, 0; ret
//   low16: rcall get32; movw r24, r22; ret
//   isr:   push r24; lds r24, 0x100; subi r24, 0xff; sts 0x100, r24;
//          pop r24; reti
//   min16: cp r24, r22; cpc r25, r23; brlt done; movw r24, r22
//     done: ret
//   bump:  push r16; push r17; push r28; mov r17, r24; subi r17, 0xfd;
//          mov r24, r17; pop r28; pop r17; pop r16; ret
//   fromstack: push r28; push r29; in r28, SPL; in r29, SPH;
//          ldd r24, Y+5; ldd r25, Y+6; pop r29; pop r28; ret
constexpr uint8_t Code[] = {
    0x86, 0x0f, 0x97, 0x1f, 0x08, 0x95, 0x83, 0x30, 0x91, 0x05, 0x1c, 0xf0,
    0x80, 0xe0, 0x90, 0xe0, 0x08, 0x95, 0x81, 0xe0, 0x90, 0xe0, 0x08, 0x95,
    0x80, 0x91, 0x00, 0x01, 0x90, 0x91, 0x01, 0x01, 0x08, 0x95, 0x65, 0xe4,
    0x73, 0xe2, 0x81, 0xe0, 0x90, 0xe0, 0x08, 0x95, 0xfa, 0xdf, 0xcb, 0x01,
    0x08, 0x95, 0x8f, 0x93, 0x80, 0x91, 0x00, 0x01, 0x8f, 0x5f, 0x80, 0x93,
    0x00, 0x01, 0x8f, 0x91, 0x18, 0x95, 0x86, 0x17, 0x97, 0x07, 0x0c, 0xf0,
    0xcb, 0x01, 0x08, 0x95, 0x0f, 0x93, 0x1f, 0x93, 0xcf, 0x93, 0x18, 0x2f,
    0x1d, 0x5f, 0x81, 0x2f, 0xcf, 0x91, 0x1f, 0x91, 0x0f, 0x91, 0x08, 0x95,
    0xcf, 0x93, 0xdf, 0x93, 0xcd, 0xb7, 0xde, 0xb7, 0x8d, 0x81, 0x9e, 0x81,
    0xdf, 0x91, 0xcf, 0x91, 0x08, 0x95,
};

constexpr va_t Add16 = 0x0, Cmp3 = 0x6, Get = 0x18, Get32 = 0x22, Low16 = 0x2c,
               Isr = 0x32, Min16 = 0x42, Bump = 0x4c, FromStack = 0x60;

std::string decompile() {
  BinaryImage Image;
  Image.Arch = Arch::AVR;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0;
  Image.Entry = Add16;
  fasttest::mapBytes(Image, ".text", 0,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  return fasttest::decompile(Image, {{Add16, "add16"},
                                     {Cmp3, "cmp3"},
                                     {Get, "get"},
                                     {Get32, "get32"},
                                     {Low16, "low16"},
                                     {Isr, "isr"},
                                     {Min16, "min16"},
                                     {Bump, "bump"},
                                     {FromStack, "fromstack"}});
}

// ADD and ADC of a pair's bytes in turn are one 16-bit addition.
TEST(FastAVR, APairsBytesInTurnAreOneAddition) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "add16");
  EXPECT_NE(Text.find("uint16_t add16(uint16_t r24_25, uint16_t r22_23)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Text.find("return r24_25 + r22_23;"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("__with_bytes"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("carry"), std::string::npos) << Out;
}

// CPI and CPC against r1, zero where the function starts: a 16-bit signed
// comparison with 3.
TEST(FastAVR, TheZeroRegisterIsZeroWhereAFunctionStarts) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "cmp3");
  EXPECT_NE(Text.find("3"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("r0_1"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("__with_bytes"), std::string::npos) << Out;
}

// Two LDS of a pair's bytes, the low one first, are one 16-bit load.
TEST(FastAVR, APairsLoadsAreOneLoad) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "get");
  EXPECT_NE(Text.find("uint16_t get()"), std::string::npos) << Out;
  EXPECT_NE(Text.find("return word_800100;"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("__with_bytes"), std::string::npos) << Out;
}

// A 32-bit result is r25:r24 above r23:r22. A caller that reads r23:r22
// after the call shows that the callee returns both pairs: it gives back
// the one 32-bit value, and the caller reads its low half.
TEST(FastAVR, AThirtyTwoBitResultIsBothPairs) {
  const std::string Out = decompile();
  const std::string Wide = functionText(Out, "get32");
  EXPECT_NE(Wide.find("uint32_t get32()"), std::string::npos) << Out;
  EXPECT_NE(Wide.find("return 0x12345;"), std::string::npos) << Out;
  const std::string Low = functionText(Out, "low16");
  EXPECT_NE(Low.find("get32()"), std::string::npos) << Out;
  EXPECT_NE(Low.find("(uint16_t)"), std::string::npos) << Out;
  EXPECT_EQ(Low.find("__second_result"), std::string::npos) << Out;
}

// A function that returns with RETI handles an interrupt: it keeps every
// register of the code it interrupts, which the route does not read; it
// says so rather than write the register it puts back as a result.
TEST(FastAVR, AnInterruptHandlerIsLeftOutWithItsReason) {
  const std::string Out = decompile();
  EXPECT_NE(Out.find("isr at 0x32 is left out: it is an interrupt handler"),
            std::string::npos)
      << Out;
}

// CP and CPC of two pairs, a branch and MOVW: the comparison is one
// 16-bit signed comparison, fused in place among the instructions the
// walk lifted one at a time, and the function is written whole.
TEST(FastAVR, APairsComparisonBeforeABranchIsOneComparison) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "min16");
  EXPECT_NE(Text.find("uint16_t min16(uint16_t r24_25, uint16_t r22_23)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Text.find("(int16_t)r24_25 >= (int16_t)r22_23"), std::string::npos)
      << Out;
  EXPECT_EQ(Text.find("carry"), std::string::npos) << Out;
}

// cp r24,r22; cpc r25,r23; brlt done; movw r24,r22; ret; done: ret
// Unlike min16 above, the two results do not join before the return.
TEST(FastAVR, ASeparateExitReturnsThePairTheCallerPassed) {
  const uint8_t Bytes[] = {0x86, 0x17, 0x97, 0x07, 0x14, 0xf0,
                           0xcb, 0x01, 0x08, 0x95, 0x08, 0x95};
  BinaryImage Image;
  Image.Arch = Arch::AVR;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", 0,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const std::string Out = fasttest::decompile(Image, {{0, "smaller"}});
  EXPECT_NE(Out.find("return r24_25;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("return r22_23;"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("return;"), std::string::npos) << Out;
}

// avr-gcc saves r16 and r17, which also carry arguments, and r28 by
// pushing their bytes, and keeps an 8-bit variable in r17: the pushes put
// back what they kept and read no argument, and the write of r17 keeps
// r16, which nothing reads. The function takes its one argument, of which it
// reads a byte, and returns a byte: it leaves r25 as it was passed it.
TEST(FastAVR, ARegisterSavedAByteAtATimeIsNoArgument) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "bump");
  EXPECT_NE(Text.find("uint8_t bump(uint8_t r24_25)"), std::string::npos)
      << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Text)) << Out;
  EXPECT_EQ(Text.find("r28_29"), std::string::npos) << Out;
}

// Y, the stack pointer's bytes read through SPL and SPH, plus 5 is the
// first word above the address the call returns to: an argument on the
// stack, read as the frame address it is in the data space.
TEST(FastAVR, AFramePointersReadIsAStackArgument) {
  const std::string Out = decompile();
  const std::string Text = functionText(Out, "fromstack");
  EXPECT_NE(Text.find("fromstack(uint16_t stack_2)"), std::string::npos) << Out;
  EXPECT_NE(Text.find("return stack_2;"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("g_800"), std::string::npos) << Out;
}

} // namespace
