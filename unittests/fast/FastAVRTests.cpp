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
/// operation, as the default route does; and r1 is zero where a function
/// starts.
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
constexpr uint8_t Code[] = {
    0x86, 0x0f, 0x97, 0x1f, 0x08, 0x95, 0x83, 0x30, 0x91, 0x05, 0x1c, 0xf0,
    0x80, 0xe0, 0x90, 0xe0, 0x08, 0x95, 0x81, 0xe0, 0x90, 0xe0, 0x08, 0x95,
    0x80, 0x91, 0x00, 0x01, 0x90, 0x91, 0x01, 0x01, 0x08, 0x95,
};

constexpr va_t Add16 = 0x0, Cmp3 = 0x6, Get = 0x18;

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
  return fasttest::decompile(Image,
                             {{Add16, "add16"}, {Cmp3, "cmp3"}, {Get, "get"}});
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

} // namespace
