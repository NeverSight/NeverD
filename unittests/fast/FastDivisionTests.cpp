//===- FastDivisionTests.cpp - Divisions the way C writes them -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast decompile route shows x86's divisions. The machine divides a
/// number of twice the width, whose high half is only the low one's sign or
/// zero where C divides, and stops the program where the divisor is zero or
/// the quotient does not fit: C's division says both.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <string>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Text = 0x401000;

// x86-64 System V functions, each on a boundary of 16 bytes:
//
//   divides:     movl %edi, %eax; cltd; idivl %esi; ret
//   remains:     movl %edi, %eax; cltd; idivl %esi; movl %edx, %eax; ret
//   only_checks: movl %edi, %eax; cltd; idivl %esi; movl $1, %eax; ret
//   never_fails: movl %edi, %eax; movl $10, %ecx; cltd; idivl %ecx;
//                movl $1, %eax; ret
//   wide:        movq %rdi, %rax; xorl %edx, %edx; divq %rsi; ret
//   wide_signed: movq %rdi, %rax; cqto; idivq %rsi; ret
//   wide_whole:  movq %rdi, %rax; movq %rsi, %rdx; divq %rcx; ret
//   narrow:      movzbl %dil, %eax; divb %sil; ret
//   both:        movl %edi, %eax; xorl %edx, %edx; divl %esi;
//                addl %edx, %eax; ret
constexpr uint8_t Code[] = {
    0x89, 0xf8, 0x99, 0xf7, 0xfe, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x99, 0xf7, 0xfe, 0x89, 0xd0, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x99, 0xf7,
    0xfe, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x89, 0xf8, 0xb9, 0x0a, 0x00, 0x00, 0x00, 0x99, 0xf7, 0xf9, 0xb8, 0x01,
    0x00, 0x00, 0x00, 0xc3, 0x48, 0x89, 0xf8, 0x31, 0xd2, 0x48, 0xf7, 0xf6,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x89, 0xf8, 0x48,
    0x99, 0x48, 0xf7, 0xfe, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x89, 0xf8, 0x48, 0x89, 0xf2, 0x48, 0xf7, 0xf1, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x40, 0x0f, 0xb6, 0xc7, 0x40, 0xf6, 0xf6, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x31, 0xd2,
    0xf7, 0xf6, 0x01, 0xd0, 0xc3,
};

// Divisions by a constant that give nothing, each followed by
// movl $1, %eax; ret:
//
//   0x00 sign_by_one:   movl %edi, %eax; cltd; movl $1, %ecx; idivl %ecx
//   0x10 zero_by_one:   movl %edi, %eax; xorl %edx, %edx; movl $1, %ecx;
//                       idivl %ecx
//   0x30 zero_by_two:   movl %edi, %eax; xorl %edx, %edx; movl $2, %ecx;
//                       idivl %ecx
//   0x50 half_by_one:   movzwl %di, %eax; xorl %edx, %edx; movl $1, %ecx;
//                       idivl %ecx
//   0x70 sign_unsigned: movl %edi, %eax; cltd; movl $7, %ecx; divl %ecx
//   0x80 by_minus_one:  movl %edi, %eax; cltd; movl $-1, %ecx; idivl %ecx
constexpr uint8_t ByConstants[] = {
    0x89, 0xf8, 0x99, 0xb9, 0x01, 0x00, 0x00, 0x00, 0xf7, 0xf9, 0xb8, 0x01,
    0x00, 0x00, 0x00, 0xc3, 0x89, 0xf8, 0x31, 0xd2, 0xb9, 0x01, 0x00, 0x00,
    0x00, 0xf7, 0xf9, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x89, 0xf8, 0x31, 0xd2, 0xb9, 0x02, 0x00, 0x00, 0x00, 0xf7, 0xf9, 0xb8,
    0x01, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0xb7, 0xc7, 0x31,
    0xd2, 0xb9, 0x01, 0x00, 0x00, 0x00, 0xf7, 0xf9, 0xb8, 0x01, 0x00, 0x00,
    0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xf8, 0x99, 0xb9, 0x07, 0x00, 0x00, 0x00,
    0xf7, 0xf1, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x89, 0xf8, 0x99, 0xb9,
    0xff, 0xff, 0xff, 0xff, 0xf7, 0xf9, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3,
};

BinaryImage image(llvm::ArrayRef<uint8_t> Bytes) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.begin(), Bytes.end());
  return Image;
}

const std::string &text() {
  static const std::string Whole = [] {
    BinaryImage Image = image(Code);
    return fasttest::decompile(Image, {{Text + 0x00, "divides"},
                                       {Text + 0x10, "remains"},
                                       {Text + 0x20, "only_checks"},
                                       {Text + 0x30, "never_fails"},
                                       {Text + 0x40, "wide"},
                                       {Text + 0x50, "wide_signed"},
                                       {Text + 0x60, "wide_whole"},
                                       {Text + 0x70, "narrow"},
                                       {Text + 0x80, "both"}});
  }();
  return Whole;
}

/// Expects the body of \p Name to be the lines of \p Body and no others.
void expectBody(const char *Name, const std::string &Body) {
  const std::string Function = functionText(text(), Name);
  const size_t From = Function.find("\n{\n");
  ASSERT_NE(From, std::string::npos) << Name << "\n" << text();
  EXPECT_EQ(Function.substr(From), "\n{\n" + Body + "}\n");
}

// The high half made of the low one by its sign, or cleared, is no part of
// the number C divides.
TEST(FastDivision, TheHighHalfOfTheDividendIsTheLowOnesSignOrZero) {
  expectBody("divides",
             "    return (uint32_t)((int32_t)rdi / (int32_t)rsi);\n");
  expectBody("remains",
             "    return (uint32_t)((int32_t)rdi % (int32_t)rsi);\n");
  expectBody("wide", "    return rdi / rsi;\n");
  expectBody("wide_signed", "    return (int64_t)rdi / (int64_t)rsi;\n");
  expectBody("both", "    return rdi / rsi + rdi % rsi;\n");
}

// Where it is a number of its own, the text divides all of it.
TEST(FastDivision, ADividendOfTwoRegistersStaysWhole) {
  expectBody("wide_whole", "    return (uint64_t)(((uint128_t)rsi << 0x40 | "
                           "rdi) / rcx);\n");
}

// What the instruction checks is said once, by the division: as a statement
// of its own where nothing reads what it gives, and not at all where the
// divisor lets every number pass.
TEST(FastDivision, TheCheckIsTheDivisionItself) {
  for (const char *Never : {"unknown", "1337", "X86Require"})
    EXPECT_EQ(text().find(Never), std::string::npos) << text();
  const std::string Narrow = functionText(text(), "narrow");
  EXPECT_NE(Narrow.find("rdi % rsi"), std::string::npos) << Narrow;
  EXPECT_NE(Narrow.find("rdi / rsi"), std::string::npos) << Narrow;
  EXPECT_EQ(Narrow.find("(void)"), std::string::npos) << Narrow;
  expectBody("only_checks", "    (void)((int32_t)rdi / (int32_t)rsi);\n"
                            "    return 1;\n");
  expectBody("never_fails", "    return 1;\n");
}

// A quotient that need not fit stops the program: of a negative number read
// without its sign, of the least number by minus one, and of a number above
// the sign bit by one.
TEST(FastDivision, AConstantDivisorPassesOnlyWhereTheQuotientFits) {
  BinaryImage Image = image(ByConstants);
  const std::string Whole =
      fasttest::decompile(Image, {{Text, "sign_by_one"},
                                  {Text + 0x10, "zero_by_one"},
                                  {Text + 0x30, "zero_by_two"},
                                  {Text + 0x50, "half_by_one"},
                                  {Text + 0x70, "sign_unsigned"},
                                  {Text + 0x80, "by_minus_one"}});
  for (const char *Never : {"sign_by_one", "zero_by_two", "half_by_one"})
    EXPECT_EQ(functionText(Whole, Never).find(" / "), std::string::npos)
        << Never << "\n"
        << Whole;
  for (const char *May : {"zero_by_one", "sign_unsigned", "by_minus_one"})
    EXPECT_NE(functionText(Whole, May).find("(void)"), std::string::npos)
        << May << "\n"
        << Whole;
}

} // namespace
