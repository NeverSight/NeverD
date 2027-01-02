//===- FastM68KTests.cpp - Fast decompile on the 68000 --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check big-endian stack arguments and the integer result on the fast route.
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/FastPrototype.h"
#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

BinaryImage image(llvm::ArrayRef<uint8_t> Code) {
  BinaryImage Image;
  Image.Arch = Arch::M68K;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Image.Entry = 0x400000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  return Image;
}

TEST(FastM68K, ReturnsAnIntegerAndReadsStackWordsAboveTheReturnAddress) {
  // moveq #-19,d0; rts
  // move.l 4(sp),d0; addq.l #7,d0; rts
  // move.l 4(sp),d0; move.l 8(sp),d1; add.l d1,d0; rts
  const uint8_t Code[] = {0x70, 0xed, 0x4e, 0x75, 0x20, 0x2f, 0,    4,
                          0x5e, 0x80, 0x4e, 0x75, 0x20, 0x2f, 0,    4,
                          0x22, 0x2f, 0,    8,    0xd0, 0x81, 0x4e, 0x75};
  const BinaryImage Image = image(Code);
  const auto Refusal = fast::fastDecompileRefusal(Image);
  ASSERT_FALSE(Refusal) << *Refusal;
  fast::FastDecompileStats Stats;
  const std::string Out = fasttest::decompile(Image,
                                              {{Image.Entry, "constant"},
                                               {Image.Entry + 4, "increment"},
                                               {Image.Entry + 12, "sum"}},
                                              &Stats);
  EXPECT_EQ(Stats.LeftOut, 0u) << Out;
  EXPECT_EQ(Stats.Instructions, 9u) << Out;
  EXPECT_NE(Out.find("uint32_t constant()"), std::string::npos) << Out;
  EXPECT_NE(Out.find("uint32_t increment(uint32_t stack_4)"), std::string::npos)
      << Out;
  EXPECT_NE(Out.find("uint32_t sum(uint32_t stack_4, uint32_t stack_8)"),
            std::string::npos)
      << Out;
  EXPECT_FALSE(fasttest::namesFrameSlot(Out)) << Out;
  EXPECT_NE(Out.find("return stack_4 + stack_8;"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__neverd_require_aligned"), std::string::npos) << Out;
}

TEST(FastM68K, ALoadedAddressStillNeedsTheWordAlignmentCheck) {
  // movea.l 4(sp),a0; move.l (a0),d0; rts
  const auto Image = image({0x20, 0x6f, 0, 4, 0x20, 0x10, 0x4e, 0x75});
  const auto Out = fasttest::decompile(Image, {{Image.Entry, "through"}});
  const std::string Check = "__neverd_require_aligned";
  const auto First = Out.find(Check);
  ASSERT_NE(First, std::string::npos) << Out;
  EXPECT_EQ(Out.find(Check, First + 1), std::string::npos) << Out;
  EXPECT_EQ(Out.find("&stack_4"), std::string::npos) << Out;
}

TEST(FastM68K, ByteAndWordReadsNameTheirBigEndianArgument) {
  // move.b 7(sp),d0; ext.w d0; ext.l d0; rts
  // move.w 6(sp),d0; ext.l d0; rts
  // movea.l sp,a0; movep.l 4(a0),d0; rts
  const auto Image =
      image({0x10, 0x2f, 0,    7,    0x48, 0x80, 0x48, 0xc0, 0x4e,
             0x75, 0x30, 0x2f, 0,    6,    0x48, 0xc0, 0x4e, 0x75,
             0x20, 0x4f, 1,    0x48, 0,    4,    0x4e, 0x75});
  const auto Out =
      fasttest::decompile(Image, {{Image.Entry, "byte_in"},
                                  {Image.Entry + 10, "word_in"},
                                  {Image.Entry + 18, "alternate"}});
  EXPECT_EQ(Out.find("stack_7"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("stack_6"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("stack_a"), std::string::npos) << Out;
  EXPECT_NE(Out.find("alternate(uint32_t stack_4, uint32_t stack_8)"),
            std::string::npos)
      << Out;
}

TEST(FastM68K, APartialReplacementKeepsTheRestOfTheResult) {
  // move.l 4(sp),d0; move.b 11(sp),d0; rts
  // move.l 4(sp),d0; move.w 10(sp),d0; rts
  const auto Image = image({0x20, 0x2f, 0, 4, 0x10, 0x2f, 0, 11, 0x4e, 0x75,
                            0x20, 0x2f, 0, 4, 0x30, 0x2f, 0, 10, 0x4e, 0x75});
  const auto Out = fasttest::decompile(
      Image, {{Image.Entry, "low_byte"}, {Image.Entry + 10, "low_word"}});
  EXPECT_NE(Out.find("uint32_t low_byte("), std::string::npos) << Out;
  EXPECT_NE(Out.find("uint32_t low_word("), std::string::npos) << Out;
}

TEST(FastM68K, ArithmeticFlagsKeepTheWidthOfALiteralFirstOperand) {
  const auto Check = [](uint8_t Op, uint8_t Size, uint8_t Condition,
                        const char *Flag) {
    // moveq #1,d0; move.l 4(sp),d1; add or sub d1,d0;
    // scs or svs d0; andi.l #1,d0; rts
    const auto Image = image({0x70, 1, 0x22, 0x2f, 0, 4, Op, Size, Condition,
                              0xc0, 0x02, 0x80, 0, 0, 0, 1, 0x4e, 0x75});
    const auto Text = fasttest::decompile(Image, {{Image.Entry, "flag"}});
    EXPECT_NE(Text.find(Flag), std::string::npos) << Text;
  };
  // Carry from adding one becomes an unsigned threshold comparison. Check
  // both the input width and the boundary, not just the literal's spelling.
  Check(0xd0, 0x01, 0x55, "if ((uint8_t)stack_4 >= 0xff)");
  Check(0xd0, 0x41, 0x55, "if ((uint16_t)stack_4 >= 0xffff)");
  Check(0xd0, 0x41, 0x59, "__int_sovf8((uint16_t)1,");
  Check(0x90, 0x01, 0x59, "__int_sbor8((uint8_t)1,");
}

TEST(FastM68K, CarryReadsTheWidthAfterAByteIsZeroExtended) {
  // moveq #0,d0; move.b 7(sp),d0; add.l 8(sp),d0;
  // bcc.s no; moveq #1,d0; rts; no: moveq #0,d0; rts
  const auto Image =
      image({0x70, 0, 0x10, 0x2f, 0,    7,    0xd0, 0xaf, 0,    8,
             0x64, 4, 0x70, 1,    0x4e, 0x75, 0x70, 0,    0x4e, 0x75});
  const auto Text = fasttest::decompile(Image, {{Image.Entry, "flag"}});
  EXPECT_NE(Text.find("__int_carry8((uint32_t)"), std::string::npos) << Text;
}

TEST(FastM68K, ABoundsCheckReadsTheResultWithoutReplacingIt) {
  // move.l 4(sp),d0; andi.l #255,d0; chk.w #255,d0; rts
  const auto Image =
      image({0x70, 1, 0x4e, 0x75, 0x20, 0x2f, 0, 4,    0x02, 0x80,
             0,    0, 0,    0xff, 0x41, 0xbc, 0, 0xff, 0x4e, 0x75});
  const auto Text = fasttest::decompile(
      Image, {{Image.Entry, "one"}, {Image.Entry + 4, "checked"}});
  const auto Out = fasttest::functionText(Text, "checked");
  EXPECT_NE(Out.find("uint32_t checked("), std::string::npos) << Out;
  EXPECT_NE(Out.find("return "), std::string::npos) << Out;
}

TEST(FastM68K, AByteWithoutAnEarlierDefinitionDoesNotReadTheEntryD0) {
  // move.b 7(sp),d0; rts
  const auto Image = image({0x10, 0x2f, 0, 7, 0x4e, 0x75});
  const auto Out = fasttest::decompile(Image, {{Image.Entry, "low"}});
  EXPECT_NE(Out.find("uint8_t low("), std::string::npos) << Out;
  EXPECT_EQ(Out.find("d0"), std::string::npos) << Out;
}

TEST(FastM68K, CallsUseTheStackBeforeTheSavedPC) {
  // plus_one: move.l 4(sp),d0; addq.l #1,d0; rts
  // frame: link.w a6,#-8; move.l 8(a6),-(sp); bsr.w plus_one
  //        addq.l #4,sp; add.l 12(a6),d0; unlk a6; rts
  // caller: move.l 4(sp),-(sp); bsr.w plus_one; addq.l #4,sp
  //         addq.l #1,d0; rts
  // again: bra.w plus_one
  auto Image = image(
      {0x20, 0x2f, 0,    4,    0x52, 0x80, 0x4e, 0x75, 0x4e, 0x56, 0xff, 0xf8,
       0x2f, 0x2e, 0,    8,    0x61, 0,    0xff, 0xee, 0x58, 0x8f, 0xd0, 0xae,
       0,    12,   0x4e, 0x5e, 0x4e, 0x75, 0x2f, 0x2f, 0,    4,    0x61, 0,
       0xff, 0xdc, 0x58, 0x8f, 0x52, 0x80, 0x4e, 0x75, 0x60, 0,    0xff, 0xd2});
  const auto Run = [&]() {
    return fasttest::decompile(Image, {{Image.Entry, "plus_one"},
                                       {Image.Entry + 8, "frame"},
                                       {Image.Entry + 30, "caller"},
                                       {Image.Entry + 44, "again"}});
  };
  const auto Out = Run();
  const auto Frame = fasttest::functionText(Out, "frame");
  EXPECT_NE(Frame.find("frame(uint32_t stack_4, uint32_t stack_8)"),
            std::string::npos)
      << Frame;
  EXPECT_NE(Frame.find("plus_one(stack_4)"), std::string::npos) << Frame;
  EXPECT_NE(Frame.find("+ stack_8;"), std::string::npos) << Frame;
  EXPECT_NE(Out.find("return plus_one(stack_4) + 1;"), std::string::npos)
      << Out;
  EXPECT_NE(
      fasttest::functionText(Out, "again").find("return plus_one(stack_4);"),
      std::string::npos)
      << Out;
  Image.Format = BinaryFormat::Raw;
  Image.ConventionFormat = BinaryFormat::ELF;
  EXPECT_EQ(Run(), Out);
}

TEST(FastM68K, AHighByteAtTheSlotBaseIsNotALowByteParameter) {
  // move.b 4(sp),d0; ext.w d0; ext.l d0; rts
  const auto Image =
      image({0x10, 0x2f, 0, 4, 0x48, 0x80, 0x48, 0xc0, 0x4e, 0x75});
  const auto Out = fasttest::decompile(Image, {{Image.Entry, "high"}});
  EXPECT_NE(Out.find("high(uint32_t stack_4)"), std::string::npos) << Out;
  EXPECT_NE(Out.find("*(uint8_t *)&stack_4"), std::string::npos) << Out;
}

TEST(FastM68K, OddStackAccessKeepsTheCheckOnTheOriginalCore) {
  // move.w 5(sp),d0; ext.l d0; rts
  auto Image = image({0x30, 0x2f, 0, 5, 0x48, 0xc0, 0x4e, 0x75});
  const auto Run = [&]() {
    return fasttest::decompile(Image, {{Image.Entry, "unaligned"}});
  };
  const std::string Check = "__neverd_require_aligned";
  const auto Early = Run();
  EXPECT_NE(Early.find(Check), std::string::npos) << Early;
  Image.Mode = InstructionMode::M68020;
  const auto Later = Run();
  EXPECT_EQ(Later.find(Check), std::string::npos) << Later;
  EXPECT_NE(Later.find("(uint8_t *)&stack_4 + 1"), std::string::npos) << Later;
}

TEST(FastM68K, RawCodeHasNoImplicitSystemVArgumentLayout) {
  // move.l 4(sp),d0; rts
  auto Image = image({0x20, 0x2f, 0, 4, 0x4e, 0x75});
  Image.Format = BinaryFormat::Raw;
  Image.ConventionFormat = BinaryFormat::Unknown;
  const auto Why = fast::fastDecompileRefusal(Image);
  ASSERT_TRUE(Why);
  EXPECT_NE(Why->find("--platform=sysv"), std::string::npos) << *Why;
  Image.ConventionFormat = BinaryFormat::ELF;
  EXPECT_FALSE(fast::fastDecompileRefusal(Image));
}

TEST(FastM68K, TruncatedExtensionIsNotLiftedAsACompleteInstruction) {
  // move.l #imm,d0 with only the high word.
  auto Image = image({0x20, 0x3c, 0x12, 0x34});
  fast::FastDecompileStats Stats;
  const auto Out =
      fasttest::decompile(Image, {{Image.Entry, "short_move"}}, &Stats);
  EXPECT_EQ(Stats.LeftOut, 1u) << Out;
  EXPECT_EQ(Out.find("return "), std::string::npos) << Out;
}

TEST(FastM68K, UnsignedProductsAndHighBitMasksUseUnsignedArithmetic) {
  // Read the two stack words into d0 and d1, then mulu.w, muls.w,
  // bset, bclr or bchg d1,d0 before returning.
  const auto Image =
      image({0x20, 0x2f, 0, 4, 0x22, 0x2f, 0, 8, 0xc0, 0xc1, 0x4e, 0x75,
             0x20, 0x2f, 0, 4, 0x22, 0x2f, 0, 8, 0xc1, 0xc1, 0x4e, 0x75,
             0x20, 0x2f, 0, 4, 0x22, 0x2f, 0, 8, 0x03, 0xc0, 0x4e, 0x75,
             0x20, 0x2f, 0, 4, 0x22, 0x2f, 0, 8, 0x03, 0x80, 0x4e, 0x75,
             0x20, 0x2f, 0, 4, 0x22, 0x2f, 0, 8, 0x03, 0x40, 0x4e, 0x75});
  const auto Out = fasttest::decompile(Image, {{Image.Entry, "multiply_u"},
                                               {Image.Entry + 12, "multiply_s"},
                                               {Image.Entry + 24, "set_bit"},
                                               {Image.Entry + 36, "clear_bit"},
                                               {Image.Entry + 48, "flip_bit"}});
  const auto Product = fasttest::functionText(Out, "multiply_u");
  EXPECT_NE(Product.find("(uint32_t)(uint16_t)"), std::string::npos) << Product;
  EXPECT_NE(Product.find(" * (uint16_t)"), std::string::npos) << Product;
  const auto Signed = fasttest::functionText(Out, "multiply_s");
  EXPECT_NE(Signed.find("return (int16_t)"), std::string::npos) << Signed;
  EXPECT_NE(Signed.find(" * (int16_t)"), std::string::npos) << Signed;
  for (const char *Name : {"set_bit", "clear_bit", "flip_bit"}) {
    const auto Bit = fasttest::functionText(Out, Name);
    EXPECT_NE(Bit.find("(uint32_t)1 << (stack_8 & 0x1f)"), std::string::npos)
        << Bit;
  }
}

TEST(FastM68K, AWordMovedToTheHighHalfSurvivesReplacingTheLowHalf) {
  // move.l 4(sp),d0; swap d0; clr.w d0; or.w 10(sp),d0; rts
  const auto Image = image({0x20, 0x2f, 0, 4, 0x48, 0x40, 0x42, 0x40, 0x80,
                            0x6f, 0, 10, 0x4e, 0x75});
  const auto Out = fasttest::decompile(Image, {{Image.Entry, "join_words"}});
  EXPECT_NE(Out.find("uint32_t join_words(uint32_t stack_4, uint32_t stack_8)"),
            std::string::npos)
      << Out;
  EXPECT_NE(Out.find("stack_4 << 0x10"), std::string::npos) << Out;
  EXPECT_NE(Out.find("((uint16_t *)&stack_8)[1]"), std::string::npos) << Out;
}

TEST(FastM68K, ReturningEitherComparedValueKeepsTheResult) {
  const auto Check = [](uint8_t Branch, uint8_t Move, bool Returned) {
    // idle: moveq #0,d0; rts
    // pick: move.l 8(sp),d1; moveq #0,d0; move.b 7(sp),d0
    // cmp.l d0,d1; bcc.s done; move.l d1,d0; done: rts
    // pass: bra.s pick
    const auto Image = image({0x70,   0, 0x4e, 0x75, 0x22, 0x2f, 0,    8,
                              0x70,   0, 0x10, 0x2f, 0,    7,    0xb2, 0x80,
                              Branch, 2, 0x20, Move, 0x4e, 0x75, 0x60, 0xec});
    const auto Out = fasttest::decompile(Image, {{Image.Entry, "idle"},
                                                 {Image.Entry + 4, "pick"},
                                                 {Image.Entry + 22, "pass"}});
    const auto Pick = fasttest::functionText(Out, "pick");
    EXPECT_NE(Pick.find(Returned ? "uint32_t pick(" : "void pick("),
              std::string::npos)
        << Out;
    if (Returned)
      EXPECT_NE(Pick.find("return "), std::string::npos) << Out;
  };
  Check(0x64, 1, true);
  Check(0x65, 1, true);
  // A conditional store to (a0) leaves only the value used to compare.
  Check(0x64, 0x81, false);
}

TEST(FastM68K, ComparedInputCanBeReturnedBesideATailCall) {
  // difference: move.l 4(sp),d0; sub.l 8(sp),d0; rts
  // pick: move.l 4(sp),d0; move.l 8(sp),d1; cmp.l d0,d1; bne.s swap; rts
  // swap: move.l d0,8(sp); move.l d1,4(sp); bra.w difference
  const auto Image = image({0x20, 0x2f, 0,    4, 0x90, 0xaf, 0,    8,    0x4e,
                            0x75, 0x20, 0x2f, 0, 4,    0x22, 0x2f, 0,    8,
                            0xb2, 0x80, 0x66, 2, 0x4e, 0x75, 0x2f, 0x40, 0,
                            8,    0x2f, 0x41, 0, 4,    0x60, 0,    0xff, 0xde});
  const auto Out = fasttest::decompile(
      Image, {{Image.Entry, "difference"}, {Image.Entry + 10, "pick"}});
  const auto Pick = fasttest::functionText(Out, "pick");
  EXPECT_NE(Pick.find("uint32_t pick(uint32_t stack_4, uint32_t stack_8)"),
            std::string::npos)
      << Pick;
  EXPECT_NE(Pick.find("return d0;"), std::string::npos) << Pick;
  EXPECT_NE(Pick.find("return difference(d1, d0);"), std::string::npos) << Pick;
}

TEST(FastM68K, AComparedWordAloneDoesNotForceATailResult) {
  // keep: moveq #1,d0; rts
  // nothing: rts
  // guard: move.l 4(sp),d0; move.l 8(sp),d1; cmp.l d0,d1; bne.s nothing; rts
  const auto Image =
      image({0x70, 1,    0x4e, 0x75, 0x4e, 0x75, 0x20, 0x2f, 0,    4,
             0x22, 0x2f, 0,    8,    0xb2, 0x80, 0x66, 0xf2, 0x4e, 0x75});
  const auto Out = fasttest::decompile(Image, {{Image.Entry, "keep"},
                                               {Image.Entry + 4, "nothing"},
                                               {Image.Entry + 6, "guard"}});
  EXPECT_NE(Out.find("void nothing("), std::string::npos) << Out;
  const auto Guard = fasttest::functionText(Out, "guard");
  EXPECT_NE(Guard.find("void guard("), std::string::npos) << Guard;
  EXPECT_NE(Guard.find("nothing();"), std::string::npos) << Guard;
}

TEST(FastM68K, PushedAbsoluteWordsCanBeNumbersOrMappedAddresses) {
  // pea $1234.w; bsr.s take; addq.l #4,sp; rts
  // take: move.l 4(sp),d0; rts
  auto Image = image({0x48, 0x78, 0x12, 0x34, 0x61, 4, 0x58, 0x8f, 0x4e, 0x75,
                      0x20, 0x2f, 0, 4, 0x4e, 0x75});
  const auto Run = [&]() {
    return fasttest::decompile(
        Image, {{Image.Entry, "send"}, {Image.Entry + 10, "take"}});
  };
  const auto Number = Run();
  EXPECT_NE(Number.find("take(0x1234)"), std::string::npos) << Number;
  const uint8_t Data[] = {0, 0, 0, 7};
  Image.Base = 0x1000;
  fasttest::mapBytes(Image, ".data", 0x1234,
                     SegmentFlags::Readable | SegmentFlags::Writable, Data,
                     Data + sizeof(Data));
  const auto Pointer = Run();
  EXPECT_NE(Pointer.find("take(&g_1234)"), std::string::npos) << Pointer;
}

TEST(FastM68K, LocalTailCallUsesTheIncomingWordsTheCallerReplaced) {
  const auto Test = [](uint8_t First) {
    // moveq #3,d0; move.l d0,First(sp); moveq #5,d0; move.l d0,8(sp)
    // jmp take; take: move.l 4(sp),d0; rts
    const auto Image = image({0x70, 3,    0x2f, 0x40, 0,    First, 0x70, 5,
                              0x2f, 0x40, 0,    8,    0x4e, 0xf9,  0,    0x40,
                              0,    0x12, 0x20, 0x2f, 0,    4,     0x4e, 0x75});
    const auto Read = [&]() {
      fast::FastDecompileOutput Output;
      if (auto E = fast::fastDecompileFunction(
              Image, {{Image.Entry, "pass"}, {Image.Entry + 18, "take"}},
              Image.Entry, Output)) {
        ADD_FAILURE() << llvm::toString(std::move(E));
        return std::string();
      }
      EXPECT_EQ(Output.Functions.size(), 1u);
      return Output.Functions.empty() ? std::string()
                                      : Output.Functions.front().Text;
    };
    const auto Local = Read();
    if (First == 4) {
      EXPECT_NE(Local.find("take(3, 5)"), std::string::npos) << Local;
      // A whole read sees that the actual callee takes just one word.
      const auto Whole = fasttest::decompile(
          Image, {{Image.Entry, "pass"}, {Image.Entry + 18, "take"}});
      EXPECT_NE(Whole.find("take(3)"), std::string::npos) << Whole;
    } else {
      // No write of the first stack word, so no complete prefix.
      EXPECT_NE(Local.find("take()"), std::string::npos) << Local;
    }
  };
  Test(4);
  Test(12);
}

TEST(FastM68K, LocalCallsKeepOnlyTheWordsReleasedByTheCaller) {
  // The first push is a local, read back after a call that takes two words.
  // move.l 4(sp),-(sp); move.l 12(sp),-(sp); move.l 12(sp),-(sp)
  // bsr.s combine; addq.l #8,sp; add.l (sp)+,d0; rts
  // combine: move.l 4(sp),d0; sub.l 8(sp),d0; rts
  auto Image = image({0x2f, 0x2f, 0,    4, 0x2f, 0x2f, 0,    12,   0x2f, 0x2f,
                      0,    12,   0x61, 6, 0x50, 0x8f, 0xd0, 0x9f, 0x4e, 0x75,
                      0x20, 0x2f, 0,    4, 0x90, 0xaf, 0,    8,    0x4e, 0x75});
  const auto Run = [&]() {
    fast::FastDecompileOutput Output;
    if (auto E = fast::fastDecompileFunction(
            Image, {{Image.Entry, "outer"}, {Image.Entry + 20, "combine"}},
            Image.Entry, Output)) {
      ADD_FAILURE() << llvm::toString(std::move(E));
      return std::string();
    }
    EXPECT_EQ(Output.Functions.size(), 1u);
    return Output.Functions.empty() ? std::string()
                                    : Output.Functions.front().Text;
  };
  const auto Out = Run();
  EXPECT_NE(Out.find("combine(stack_4, stack_8)"), std::string::npos) << Out;
  Image.Format = BinaryFormat::Raw;
  Image.ConventionFormat = BinaryFormat::ELF;
  EXPECT_EQ(Run(), Out);
}

TEST(FastM68K, ACallerMayReleaseWordsAfterIndependentWork) {
  const auto Check = [](llvm::ArrayRef<uint8_t> Bytes, bool Argument) {
    const auto Image = image(Bytes);
    const auto Target = Image.Entry + Bytes.size() - 4;
    fast::FastDecompileOutput Output;
    if (auto E = fast::fastDecompileFunction(
            Image, {{Image.Entry, "caller"}, {Target, "work"}}, Image.Entry,
            Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find(Argument ? "work(stack_4)" : "work()"),
              std::string::npos)
        << Text;
  };
  // Each caller starts with move.l 4(sp),-(sp) and bsr.s work.
  // addq.l #1,d0; addq.l #4,sp; rts
  Check({0x2f, 0x2f, 0, 4, 0x61, 6, 0x52, 0x80, 0x58, 0x8f, 0x4e, 0x75, 0x70, 3,
         0x4e, 0x75},
        true);
  // add.l 8(sp),d0; addq.l #4,sp; rts (reads above the released word)
  Check({0x2f, 0x2f, 0, 4, 0x61, 8, 0xd0, 0xaf, 0, 8, 0x58, 0x8f, 0x4e, 0x75,
         0x70, 3, 0x4e, 0x75},
        true);
  // lea 4(sp),sp; rts
  Check({0x2f, 0x2f, 0, 4, 0x61, 6, 0x4f, 0xef, 0, 4, 0x4e, 0x75, 0x70, 3, 0x4e,
         0x75},
        true);
  // add.l (sp),d0; addq.l #4,sp; rts (reads the saved local)
  Check({0x2f, 0x2f, 0, 4, 0x61, 6, 0xd0, 0x97, 0x58, 0x8f, 0x4e, 0x75, 0x70, 3,
         0x4e, 0x75},
        false);
  // add.l 2(sp),d0; addq.l #4,sp; rts (overlaps the saved local)
  Check({0x2f, 0x2f, 0, 4, 0x61, 8, 0xd0, 0xaf, 0, 2, 0x58, 0x8f, 0x4e, 0x75,
         0x70, 3, 0x4e, 0x75},
        false);
  // move.l d0,(sp); addq.l #4,sp; rts (writes over the saved local)
  Check({0x2f, 0x2f, 0, 4, 0x61, 6, 0x2e, 0x80, 0x58, 0x8f, 0x4e, 0x75, 0x70, 3,
         0x4e, 0x75},
        false);
  // lea 8(sp),a1; addq.l #4,sp; rts (address escapes)
  Check({0x2f, 0x2f, 0, 4, 0x61, 8, 0x43, 0xef, 0, 8, 0x58, 0x8f, 0x4e, 0x75,
         0x70, 3, 0x4e, 0x75},
        false);
}

TEST(FastM68K, SharedCleanupSeparatesEachCallsPushes) {
  const auto Check = [](llvm::ArrayRef<uint8_t> Middle,
                        llvm::ArrayRef<uint8_t> Release,
                        const std::string &First, const std::string &Second) {
    // move.l 4(sp),-(sp); bsr.s first; ...; bsr.s second; ...; rts
    std::vector<uint8_t> Bytes = {0x2f, 0x2f, 0, 4, 0x61, 0};
    Bytes.insert(Bytes.end(), Middle.begin(), Middle.end());
    const auto Call = Bytes.size();
    Bytes.insert(Bytes.end(), {0x61, 0});
    Bytes.insert(Bytes.end(), Release.begin(), Release.end());
    Bytes.insert(Bytes.end(), {0x4e, 0x75});
    const auto Target = Bytes.size();
    Bytes[5] = static_cast<uint8_t>(Target - 6);
    Bytes[Call + 1] = static_cast<uint8_t>(Target + 4 - (Call + 2));
    Bytes.insert(Bytes.end(), {0x70, 3, 0x4e, 0x75, 0x70, 5, 0x4e, 0x75});
    const auto Image = image(Bytes);
    fast::FastDecompileOutput Output;
    if (auto E =
            fast::fastDecompileFunction(Image,
                                        {{Image.Entry, "caller"},
                                         {Image.Entry + Target, "first"},
                                         {Image.Entry + Target + 4, "second"}},
                                        Image.Entry, Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find(First), std::string::npos) << Text;
    EXPECT_NE(Text.find(Second), std::string::npos) << Text;
  };
  // move.l d0,-(sp); ...; addq.l #8,sp
  Check({0x2f, 0}, {0x50, 0x8f}, "first(stack_4)", "second(v1)");
  // move.l 12(sp),-(sp); move.l d0,-(sp); ...; lea 12(sp),sp
  Check({0x2f, 0x2f, 0, 12, 0x2f, 0}, {0x4f, 0xef, 0, 12}, "first(stack_4)",
        "second(v1, stack_8)");
  // Only the second push is released.
  Check({0x2f, 0}, {0x58, 0x8f}, "first()", "second(v1)");
  // No intervening pushes, an empty allocation or a read of the
  // first call's word cannot prove a shared release.
  Check({}, {0x58, 0x8f}, "first()", "second()");
  Check({0x59, 0x8f}, {0x50, 0x8f}, "first()", "second()");
  Check({0x20, 0x17, 0x2f, 0}, {0x50, 0x8f}, "first()", "second()");
}

TEST(FastM68K, AReadOfASeparatelyAllocatedLocalIsNotAnArgument) {
  const auto Check = [](llvm::ArrayRef<uint8_t> Bytes, const char *Call) {
    const auto Image = image(Bytes);
    fast::FastDecompileOutput Output;
    const auto Target = Image.Entry + Bytes.size() - 4;
    if (auto E = fast::fastDecompileFunction(
            Image, {{Image.Entry, "caller"}, {Target, "work"}}, Image.Entry,
            Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find(Call), std::string::npos) << Text;
  };
  // subq.l #4,sp; move.l 12(sp),(sp); move.l 8(sp),-(sp);
  // bsr.s work; add.l 4(sp),d0; addq.l #8,sp; rts
  Check({0x59, 0x8f, 0x2e, 0xaf, 0,    12,   0x2f, 0x2f, 0,    8, 0x61, 8,
         0xd0, 0xaf, 0,    4,    0x50, 0x8f, 0x4e, 0x75, 0x70, 5, 0x4e, 0x75},
        "work(stack_4)");
  // Both words pushed. The read doesn't distinguish a local from a
  // second argument, even though the same bytes are released.
  Check({0x2f, 0x2f, 0, 8,    0x2f, 0x2f, 0,    8,    0x61, 8,    0xd0,
         0xaf, 0,    4, 0x50, 0x8f, 0x4e, 0x75, 0x70, 5,    0x4e, 0x75},
        "work()");
  // A partial overlap is not a read confined to the local.
  Check({0x59, 0x8f, 0x2e, 0xaf, 0,    12,   0x2f, 0x2f, 0,    8, 0x61, 8,
         0xd0, 0xaf, 0,    2,    0x50, 0x8f, 0x4e, 0x75, 0x70, 5, 0x4e, 0x75},
        "work()");
  // Overwriting the saved word after the call breaks the evidence
  // for a live local. move.l d0,4(sp); add.l 4(sp),d0
  Check({0x59, 0x8f, 0x2e, 0xaf, 0,    12, 0x2f, 0x2f, 0, 8,
         0x61, 12,   0x2f, 0x40, 0,    4,  0xd0, 0xaf, 0, 4,
         0x50, 0x8f, 0x4e, 0x75, 0x70, 5,  0x4e, 0x75},
        "work()");
  // With no read of the allocation, the two stored words can be
  // two arguments.
  Check({0x59, 0x8f, 0x2e, 0xaf, 0,    12,   0x2f, 0x2f, 0,    8,
         0x61, 4,    0x50, 0x8f, 0x4e, 0x75, 0x70, 5,    0x4e, 0x75},
        "work(stack_4, stack_8)");
}

TEST(FastM68K, CallsCanShareAReleaseInTheirOnlySuccessor) {
  const auto Check = [](uint8_t Op, uint8_t Mode, bool Release) {
    // tst.l 4(sp); beq.s right; move.l 4(sp),-(sp); bsr.s work;
    // addq.l #1,d0; bra.s join
    // right: move.l 8(sp),-(sp); bsr.s work; subq.l #1,d0
    // join: addq.l #4,sp (or add.l (sp)+,d0); rts
    const auto Image =
        image({0x4a, 0xaf, 0,    4,    0x67, 10,   0x2f, 0x2f, 0,    4,    0x61,
               16,   0x52, 0x80, 0x60, 8,    0x2f, 0x2f, 0,    8,    0x61, 6,
               0x53, 0x80, Op,   Mode, 0x4e, 0x75, 0x70, 3,    0x4e, 0x75});
    fast::FastDecompileOutput Output;
    if (auto E = fast::fastDecompileFunction(
            Image, {{Image.Entry, "caller"}, {Image.Entry + 28, "work"}},
            Image.Entry, Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    if (Release) {
      EXPECT_NE(Text.find("work(stack_4)"), std::string::npos) << Text;
      EXPECT_NE(Text.find("work(stack_8)"), std::string::npos) << Text;
    } else {
      EXPECT_EQ(Text.find("work(stack_"), std::string::npos) << Text;
      EXPECT_NE(Text.find("work()"), std::string::npos) << Text;
    }
  };
  Check(0x58, 0x8f, true);
  Check(0xd0, 0x9f, false);

  // After a conditional branch one exit releases a word but the
  // other reads it. Neither exit proves the call passed it.
  const auto Image =
      image({0x2f, 0x2f, 0,    4,    0x61, 12,   0x4a, 0x80, 0x67, 4,    0x58,
             0x8f, 0x4e, 0x75, 0xd0, 0x9f, 0x4e, 0x75, 0x70, 3,    0x4e, 0x75});
  fast::FastDecompileOutput Output;
  if (auto E = fast::fastDecompileFunction(
          Image, {{Image.Entry, "caller"}, {Image.Entry + 18, "work"}},
          Image.Entry, Output))
    FAIL() << llvm::toString(std::move(E));
  ASSERT_EQ(Output.Functions.size(), 1u);
  const auto &Text = Output.Functions.front().Text;
  EXPECT_NE(Text.find("work()"), std::string::npos) << Text;
}

TEST(FastM68K, ADeclaredCalleeCanReceiveUnmodifiedTailWords) {
  // bra.s work; nop; moveq #3,d0; rts
  const auto Image = image({0x60, 2, 0x4e, 0x71, 0x70, 3, 0x4e, 0x75});
  const auto Target = Image.Entry + 4;
  const auto Int = NdType::makeInt(4);
  for (const auto Bytes : {4, 2, 1}) {
    SCOPED_TRACE(Bytes);
    auto Proto = fast::statedFunction(Image.Arch, Image.Format, Int,
                                      {NdType::makeInt(Bytes), Int});
    ASSERT_TRUE(Proto);
    ASSERT_EQ(Proto->Arguments.size(), 2u);
    EXPECT_EQ(Proto->Arguments[0].At, unsigned(8 - Bytes));
    EXPECT_EQ(Proto->Arguments[1].At, 8u);
    fast::StatedFunctions Stated;
    Stated.add(Target, std::move(*Proto));
    fast::FastViewReader Reader(
        Image, {{Image.Entry, "caller"}, {Target, "work"}}, &Stated);
    for (auto Entry : {Image.Entry, Target}) {
      fast::FastDecompileOutput Output;
      if (auto E = Reader.readLocal(Entry, Output))
        FAIL() << llvm::toString(std::move(E));
      ASSERT_EQ(Output.Functions.size(), 1u);
      const auto &Text = Output.Functions.front().Text;
      EXPECT_NE(Text.find("stack_8"), std::string::npos) << Text;
      if (Entry == Target) {
        const auto Decl = "work(uint" + std::to_string(Bytes * 8) +
                          "_t stack_" + std::to_string(8 - Bytes) +
                          ", uint32_t stack_8)";
        EXPECT_NE(Text.find(Decl), std::string::npos) << Text;
      }
    }
  }
}

TEST(FastM68K, StatedBytesRespectTheActualStackAccess) {
  const auto Check = [](llvm::ArrayRef<uint8_t> Bytes, unsigned Width,
                        unsigned Offset, const char *Heading) {
    const auto Image = image(Bytes);
    const auto Int = NdType::makeInt(4);
    auto Proto = fast::statedFunction(Image.Arch, Image.Format, Int,
                                      {NdType::makeInt(Width), Int});
    ASSERT_TRUE(Proto);
    Proto->Arguments[0].At = Offset;
    fast::StatedFunctions Stated;
    Stated.add(Image.Entry, std::move(*Proto));
    fast::FastViewReader Reader(Image, {{Image.Entry, "work"}}, &Stated);
    fast::FastDecompileOutput Output;
    if (auto E = Reader.readLocal(Image.Entry, Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find(Heading), std::string::npos) << Text;
    if (!llvm::StringRef(Heading).contains("stack_4"))
      EXPECT_EQ(Text.find("stack_4"), std::string::npos) << Text;
  };
  // moveq #0,d0; move.b 7(sp),d0; rts
  Check({0x70, 0, 0x10, 0x2f, 0, 7, 0x4e, 0x75}, 1, 7,
        "work(uint8_t stack_7, uint32_t stack_8)");
  // moveq #0,d0; move.w 6(sp),d0; rts
  Check({0x70, 0, 0x30, 0x2f, 0, 6, 0x4e, 0x75}, 2, 6,
        "work(uint16_t stack_6, uint32_t stack_8)");
  // move.l 4(sp),d0; rts. The body needs the whole word.
  Check({0x20, 0x2f, 0, 4, 0x4e, 0x75}, 1, 7,
        "work(uint32_t stack_4, uint32_t stack_8)");
  // move.l 4(sp),d0; andi.l #255,d0; rts. Only the low byte escapes.
  Check({0x20, 0x2f, 0, 4, 0x02, 0x80, 0, 0, 0, 0xff, 0x4e, 0x75}, 1, 7,
        "work(uint8_t stack_7, uint32_t stack_8)");
  // One more bit also needs the next byte of the incoming word.
  Check({0x20, 0x2f, 0, 4, 0x02, 0x80, 0, 0, 1, 0xff, 0x4e, 0x75}, 1, 7,
        "work(uint32_t stack_4, uint32_t stack_8)");
  Check({0x20, 0x2f, 0, 4, 0x02, 0x80, 0, 0, 1, 0xff, 0x4e, 0x75}, 2, 6,
        "work(uint16_t stack_6, uint32_t stack_8)");
  // A store to the whole argument needs all four bytes of storage.
  Check({0x20, 0x2f, 0, 4, 0x02, 0x80, 0, 0, 0, 0xff, 0x2f, 0x40, 0, 4, 0x4e,
         0x75},
        1, 7, "work(uint32_t stack_4, uint32_t stack_8)");
  // move.l 4(sp),d0; tst.l 8(sp); beq.s out; andi.l #255,d0; out: rts
  // One path still returns the entire word.
  Check({0x20, 0x2f, 0, 4, 0x4a, 0xaf, 0, 8, 0x67, 6, 0x02, 0x80, 0, 0, 0, 0xff,
         0x4e, 0x75},
        1, 7, "work(uint32_t stack_4, uint32_t stack_8)");
  // With the mask at the join, both paths discard the high bytes.
  // move.l 4(sp),d0; tst.l 8(sp); beq.s mask; addq.l #1,d0
  Check({0x20, 0x2f, 0,    4,    0x4a, 0xaf, 0, 8,    0x67, 2,
         0x52, 0x80, 0x02, 0x80, 0,    0,    0, 0xff, 0x4e, 0x75},
        1, 7, "work(uint8_t stack_7, uint32_t stack_8)");
  // lea 4(sp),a0; move.l a0,8(sp). The parameter address escapes.
  Check({0x41, 0xef, 0,    4,    0x2f, 0x48, 0, 8,    0x20, 0x2f,
         0,    4,    0x02, 0x80, 0,    0,    0, 0xff, 0x4e, 0x75},
        1, 7, "work(uint32_t stack_4, uint32_t stack_8)");
  // A field at the beginning of a slot still starts there. Neither
  // an interior nor a straddling halfword is a valid scalar placement.
  Check({0x70, 3, 0x4e, 0x75}, 1, 4, "work(uint8_t stack_4, uint32_t stack_8)");
  Check({0x70, 3, 0x4e, 0x75}, 2, 5, "work()");
  Check({0x70, 3, 0x4e, 0x75}, 2, 7, "work()");
}

BinaryImage savedWord(uint8_t Width, uint8_t Offset, bool Expose = false) {
  // subq.l #4,sp; move.l 12(sp),(sp); move.l 8(sp),-(sp)
  // bsr.s work; moveq #0,d1; move.b 7(sp),d1 (or move.w)
  // add.l d1,d0; addq.l #8,sp; rts
  std::vector<uint8_t> Code = {0x59, 0x8f, 0x2e, 0xaf, 0, 12};
  if (Expose)
    // move.l sp,-(sp); nop. Pass the address of the saved word instead.
    Code.insert(Code.end(), {0x2f, 0x0f, 0x4e, 0x71});
  else
    Code.insert(Code.end(), {0x2f, 0x2f, 0, 8});
  Code.insert(Code.end(), {0x61, 12, 0x72, 0, Width, 0x2f, 0, Offset, 0xd0,
                           0x81, 0x50, 0x8f, 0x4e, 0x75, 0x70, 5, 0x4e, 0x75});
  return image(Code);
}

TEST(FastM68K, ReloadingTheLowPartOfALocalKeepsItOutOfTheCall) {
  const auto Check = [](uint8_t Width, uint8_t Offset, bool Saved) {
    const auto Image = savedWord(Width, Offset);
    fast::FastDecompileOutput Output;
    if (auto E = fast::fastDecompileFunction(
            Image, {{Image.Entry, "caller"}, {Image.Entry + 24, "work"}},
            Image.Entry, Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find(Saved ? "work(stack_4)" : "work()"), std::string::npos)
        << Text;
  };
  Check(0x12, 7, true);
  Check(0x32, 6, true);
  // Byte three belongs to the pushed word.
  Check(0x12, 3, false);
}

TEST(FastM68K, APrivateWordMayOnlyCarryTheLowBytesOfAnArgument) {
  const auto Check = [](uint8_t Width, uint8_t Offset, unsigned Bytes,
                        unsigned Taken, const char *Argument,
                        bool Expose = false) {
    SCOPED_TRACE(Offset);
    SCOPED_TRACE(Taken);
    SCOPED_TRACE(Expose);
    const auto Image = savedWord(Width, Offset, Expose);
    const va_t Target = Image.Entry + 24;
    const auto Int = NdType::makeInt(4);
    auto Caller = fast::statedFunction(Image.Arch, Image.Format, Int,
                                       {Int, NdType::makeInt(Bytes)});
    ASSERT_TRUE(Caller);
    fast::StatedFunctions Stated;
    Stated.add(Image.Entry, std::move(*Caller));
    if (Taken) {
      auto Work =
          Taken == 1
              ? fast::statedFunction(Image.Arch, Image.Format, Int, {Int})
              : fast::statedFunction(Image.Arch, Image.Format, Int, {Int, Int});
      ASSERT_TRUE(Work);
      Stated.add(Target, std::move(*Work));
    }
    fast::FastViewReader Reader(
        Image, {{Image.Entry, "caller"}, {Target, "work"}}, &Stated);
    fast::FastDecompileOutput Output;
    if (auto E = Reader.readLocal(Image.Entry, Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(
        Text.find(std::string("caller(uint32_t stack_4, ") + Argument + ")"),
        std::string::npos)
        << Text;
    EXPECT_NE(Text.find("work("), std::string::npos) << Text;
  };
  Check(0x12, 7, 1, 1, "uint8_t stack_b");
  Check(0x32, 6, 2, 1, "uint16_t stack_a");
  // Reading a padding byte or passing the saved word to work needs it whole.
  Check(0x12, 6, 1, 1, "uint32_t stack_8");
  Check(0x32, 6, 1, 1, "uint32_t stack_8");
  Check(0x12, 7, 1, 2, "uint32_t stack_8");
  Check(0x12, 7, 1, 0, "uint32_t stack_8");
  Check(0x12, 7, 1, 1, "uint32_t stack_8", /*Expose=*/true);
}

TEST(FastM68K, TailStorePassesTheWordAfterReadingItsIncomingByte) {
  for (bool Exposed : {false, true}) {
    SCOPED_TRACE(Exposed);
    // moveq #0,d0; move.b 7(sp),d0; move.l d0,4(sp)
    std::vector<uint8_t> Code = {0x70, 0, 0x10, 0x2f, 0, 7, 0x2f, 0x40, 0, 4};
    if (Exposed)
      // lea 4(sp),a0; move.l a0,8(sp). The second argument points at
      // the word written for the first. The target can still inspect it.
      Code.insert(Code.end(), {0x41, 0xef, 0, 4, 0x2f, 0x48, 0, 8});
    // bra.s work; nop; work: move.l 4(sp),d0; rts
    Code.insert(Code.end(),
                {0x60, 2, 0x4e, 0x71, 0x20, 0x2f, 0, 4, 0x4e, 0x75});
    const auto Image = image(Code);
    const va_t Target = Image.Entry + Code.size() - 6;
    const auto Int = NdType::makeInt(4);
    auto Caller = fast::statedFunction(Image.Arch, Image.Format, Int,
                                       {NdType::makeInt(1)});
    auto Work =
        Exposed
            ? fast::statedFunction(Image.Arch, Image.Format, Int, {Int, Int})
            : fast::statedFunction(Image.Arch, Image.Format, Int, {Int});
    ASSERT_TRUE(Caller && Work);
    fast::StatedFunctions Stated;
    Stated.add(Image.Entry, std::move(*Caller));
    Stated.add(Target, std::move(*Work));
    fast::FastViewReader Reader(
        Image, {{Image.Entry, "caller"}, {Target, "work"}}, &Stated);
    fast::FastDecompileOutput Output;
    if (auto E = Reader.readLocal(Image.Entry, Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find("work("), std::string::npos) << Text;
    if (Exposed)
      EXPECT_NE(Text.find("stack_4 ="), std::string::npos) << Text;
    else {
      EXPECT_NE(Text.find("caller(uint8_t stack_7)"), std::string::npos)
          << Text;
      EXPECT_EQ(Text.find("stack_4"), std::string::npos) << Text;
    }
  }
}

TEST(FastM68K, ATailPromotionKeepsUntouchedEarlierArguments) {
  const auto Check = [](uint8_t Offset, bool Promotion) {
    // moveq #0,d0; move.b 11(sp),d0; move.l d0,8(sp); bra.s work
    const auto Image = image({0x70, 0, 0x10, 0x2f, 0, Offset, 0x2f, 0x40, 0, 8,
                              0x60, 2, 0x4e, 0x71, 0x70, 5, 0x4e, 0x75});
    fast::FastDecompileOutput Output;
    if (auto E = fast::fastDecompileFunction(
            Image, {{Image.Entry, "caller"}, {Image.Entry + 14, "work"}},
            Image.Entry, Output))
      FAIL() << llvm::toString(std::move(E));
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find(Promotion ? "work(stack_4, " : "work()"),
              std::string::npos)
        << Text;
  };
  Check(11, true);
  // A different slot or the high byte is no scalar promotion.
  Check(7, false);
  Check(8, false);
}

TEST(FastM68K, LocalCallsNeedCompleteStoresAndAnExplicitRelease) {
  const auto Check = [](llvm::ArrayRef<uint8_t> Bytes) {
    const auto Image = image(Bytes);
    const auto Other = Image.Entry + Bytes.size() - 4;
    fast::FastDecompileOutput Output;
    if (auto E = fast::fastDecompileFunction(
            Image, {{Image.Entry, "outer"}, {Other, "target"}}, Image.Entry,
            Output)) {
      FAIL() << llvm::toString(std::move(E));
    }
    ASSERT_EQ(Output.Functions.size(), 1u);
    const auto &Text = Output.Functions.front().Text;
    EXPECT_NE(Text.find("target()"), std::string::npos) << Text;
  };
  // move.l 4(sp),-(sp); bsr.s target; add.l (sp)+,d0; rts
  // Reading a saved local increments SP by a word too.
  Check(
      {0x2f, 0x2f, 0, 4, 0x61, 4, 0xd0, 0x9f, 0x4e, 0x75, 0x70, 7, 0x4e, 0x75});
  // move.l d2,-(sp); bsr.s target; addq.l #4,sp; rts
  // A saved, unmodified nonvolatile register is not an argument.
  Check({0x2f, 2, 0x61, 4, 0x58, 0x8f, 0x4e, 0x75, 0x70, 7, 0x4e, 0x75});
  // subq.l #4,sp; move.l 8(sp),-(sp); bsr.s target; addq.l #8,sp; rts
  // The upper word has no reaching store.
  Check({0x59, 0x8f, 0x2f, 0x2f, 0, 8, 0x61, 4, 0x50, 0x8f, 0x4e, 0x75, 0x70, 7,
         0x4e, 0x75});
}

} // namespace
