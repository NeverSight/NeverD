//===- FastResultTests.cpp - Whether a function returns a value ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast decompile route tells a function that returns nothing from
/// one that returns a value, where nothing states it: by what each way out
/// leaves in the result register, and by what the functions it calls leave
/// there.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/loader/COFF/COFFException.h"

#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t WindowsBase = 0x140001000;
constexpr va_t Cookie = 0x140003000;

// Win64 functions, each on a boundary of 16 bytes. The first is the check
// MSVC's runtime library has of a stack protector's cookie, the second a
// routine of the kind it jumps to where the check fails, whose own code has a
// return:
//
//   check:   cmpq cookie(%rip), %rcx; jne 2f; rolq $16, %rcx;
//            testw $0xffff, %cx; jne 1f; ret; 1: rorq $16, %rcx;
//            2: jmp failure
//   failure: movq %rcx, 8(%rsp); movl $1, %eax; ret
//   guarded: subq $0x28, %rsp; movq cookie(%rip), %rax; xorq %rsp, %rax;
//            movq %rax, 0x20(%rsp); movl (%rcx), %eax;
//            movq 0x20(%rsp), %rcx; xorq %rsp, %rcx; call check;
//            addq $0x28, %rsp; ret
//   fails:   incl (%rdx); jmp failure
//   copies:  movq (%rcx), %rax; movq %rax, 8(%rcx); xorl %edx, %edx; ret
//   takes:   movq (%rcx), %rax; addq (%rdx), %rax; ret
//   relays:  subq $0x28, %rsp; call copies; call takes; addq $0x28, %rsp;
//            ret
constexpr uint8_t WindowsCode[] = {
    0x48, 0x3b, 0x0d, 0xf9, 0x1f, 0x00, 0x00, 0x75, 0x10, 0x48, 0xc1, 0xc1,
    0x10, 0x66, 0xf7, 0xc1, 0xff, 0xff, 0x75, 0x01, 0xc3, 0x48, 0xc1, 0xc9,
    0x10, 0xeb, 0x05, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x89, 0x4c, 0x24,
    0x08, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0x05, 0xc5, 0x1f, 0x00, 0x00, 0x48,
    0x31, 0xe0, 0x48, 0x89, 0x44, 0x24, 0x20, 0x8b, 0x01, 0x48, 0x8b, 0x4c,
    0x24, 0x20, 0x48, 0x31, 0xe1, 0xe8, 0xae, 0xff, 0xff, 0xff, 0x48, 0x83,
    0xc4, 0x28, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xff, 0x02, 0xeb, 0xbc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x01, 0x48, 0x89, 0x41, 0x08, 0x31,
    0xd2, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x01, 0x48,
    0x03, 0x02, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x28, 0xe8, 0xd7, 0xff, 0xff, 0xff, 0xe8, 0xe2, 0xff,
    0xff, 0xff, 0x48, 0x83, 0xc4, 0x28, 0xc3,
};

std::string windowsText(bool Checked) {
  static constexpr uint8_t CookieBytes[] = {0x32, 0xa2, 0xdf, 0x2d,
                                            0x99, 0x2b, 0x00, 0x00};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = WindowsBase - 0x1000;
  Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", WindowsBase,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(WindowsCode), std::end(WindowsCode));
  fasttest::mapBytes(Image, ".data", Cookie,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(CookieBytes), std::end(CookieBytes));
  fasttest::setFormat(Image, BinaryFormat::COFF);
  if (Checked) {
    // What the loader finds of the check from the load configuration's
    // cookie and the check's own bytes.
    Image.DynInfo.SecurityCookieRVA =
        static_cast<uint32_t>(Cookie - Image.Base);
    auto Found = coff_loader::getX64SecurityCookieChecks(Image);
    Image.DynInfo.SecurityCookieCheckVAs = std::move(Found.Checks);
    Image.DynInfo.SecurityFailureVAs = std::move(Found.Failures);
    EXPECT_EQ(Image.DynInfo.SecurityCookieCheckVAs.size(), 1u);
  }
  return fasttest::decompile(Image, {{WindowsBase + 0x0, "check"},
                                     {WindowsBase + 0x20, "failure"},
                                     {WindowsBase + 0x30, "guarded"},
                                     {WindowsBase + 0x60, "fails"},
                                     {WindowsBase + 0x70, "copies"},
                                     {WindowsBase + 0x80, "takes"},
                                     {WindowsBase + 0x90, "relays"}});
}

// The check returns only where the cookie is intact, and then with every
// register but its argument as the caller had it: the value a function put in
// the result register before the check is what it returns.
TEST(FastResult, AValueStandsAcrossTheCookieCheck) {
  const std::string Guarded = functionText(windowsText(true), "guarded");
  EXPECT_NE(Guarded.find("uint32_t guarded("), std::string::npos) << Guarded;
  EXPECT_NE(Guarded.find("uint32_t v1 = *(uint32_t *)rcx;"), std::string::npos)
      << Guarded;
  EXPECT_NE(Guarded.find("return v1;"), std::string::npos) << Guarded;
  EXPECT_EQ(Guarded.find("return check("), std::string::npos) << Guarded;
}

// The check itself returns nothing, and neither does a function that only
// jumps to the routine that ends the process: that one hands nothing back,
// though its own code has a return.
TEST(FastResult, WhatNeverReturnsHandsNothingBack) {
  const std::string Text = windowsText(true);
  EXPECT_NE(functionText(Text, "check").find("void check(uint64_t rcx)"),
            std::string::npos)
      << Text;
  const std::string Fails = functionText(Text, "fails");
  EXPECT_EQ(Fails.find("return"), std::string::npos) << Fails;
  // Nothing said of the routine, its return counts, and so does what the
  // jump to it brings back.
  const std::string Unknown = functionText(windowsText(false), "fails");
  EXPECT_NE(Unknown.find("return failure("), std::string::npos) << Unknown;
}

// Two calls in a row with no register set for the second: that rdx still has
// what the first one left there reads no result of it.
TEST(FastResult, RegistersNoCodeSetForACallReadNoResult) {
  const std::string Text = windowsText(true);
  EXPECT_NE(functionText(Text, "copies").find("void copies("),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "relays").find("takes("), std::string::npos)
      << Text;
}

constexpr va_t Base = 0x401000;

// x86-64 System V functions, each on a boundary of 16 bytes, that nothing in
// the image but the calls among them leads to:
//
//   valued:  movl $7, %eax; ret
//   nothing: testl %edi, %edi; je 1f; movl (%rsi), %eax; movl %eax, (%rdx);
//            1: ret
//   hands:   pushq %rbx; testl %edi, %edi; je 1f; call valued; popq %rbx;
//            ret; 1: call nothing; popq %rbx; ret
//   tests:   pushq %rbx; movq %rdi, %rbx; call valued; testl %eax, %eax;
//            je 1f; movl $1, (%rbx); 1: popq %rbx; ret
//   later:   movl (%rdi), %eax; testl %esi, %esi; jne 1f; addl $3, (%rdi);
//            1: movl %eax, (%rdx); ret
//   unknown: testq %rdi, %rdi; je 1f; subq $8, %rsp; call *(%rdi);
//            addq $8, %rsp; 1: ret
//   stored:  testl %esi, %esi; je 1f; movl (%rdi), %eax; subl $1, %eax;
//            movl %eax, (%rdi); 1: ret
constexpr uint8_t Code[] = {
    0xb8, 0x07, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x85, 0xff, 0x74, 0x04, 0x8b, 0x06, 0x89, 0x02,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x85, 0xff, 0x74,
    0x07, 0xe8, 0xd6, 0xff, 0xff, 0xff, 0x5b, 0xc3, 0xe8, 0xdf, 0xff, 0xff,
    0xff, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xfb, 0xe8, 0xb7, 0xff, 0xff,
    0xff, 0x85, 0xc0, 0x74, 0x06, 0xc7, 0x03, 0x01, 0x00, 0x00, 0x00, 0x5b,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x8b, 0x07, 0x85, 0xf6, 0x75, 0x03, 0x83, 0x07, 0x03, 0x89, 0x02, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x85, 0xff, 0x74, 0x0a, 0x48, 0x83, 0xec,
    0x08, 0xff, 0x17, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0x85, 0xf6, 0x74, 0x07,
    0x8b, 0x07, 0x83, 0xe8, 0x01, 0x89, 0x07, 0xc3,
};

std::string text() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  return fasttest::decompile(Image, {{Base + 0x00, "valued"},
                                     {Base + 0x10, "nothing"},
                                     {Base + 0x20, "hands"},
                                     {Base + 0x40, "tests"},
                                     {Base + 0x60, "later"},
                                     {Base + 0x70, "unknown"},
                                     {Base + 0x80, "stored"}});
}

void expectVoid(const std::string &Text, const char *Name) {
  const std::string Function = functionText(Text, Name);
  EXPECT_NE(Function.find("void " + std::string(Name) + "("), std::string::npos)
      << Function;
}

void expectValue(const std::string &Text, const char *Name) {
  const std::string Function = functionText(Text, Name);
  ASSERT_FALSE(Function.empty()) << Name;
  EXPECT_EQ(Function.find("void " + std::string(Name) + "("), std::string::npos)
      << Function;
}

// No function that returns a value leaves the result register as its caller
// had it: what other ways out leave there is left over, be it what an unknown
// function returned or a value written for a store.
TEST(FastResult, AWayOutThatLeavesTheRegisterAsFoundReturnsNothing) {
  const std::string Text = text();
  for (const char *Name : {"nothing", "unknown", "stored"})
    expectVoid(Text, Name);
}

// One way out hands back what a function that returns nothing left in the
// register, so the value of the other way out is no result either.
TEST(FastResult, HandingBackWhatAFunctionLeftOverReturnsNothing) {
  const std::string Text = text();
  expectVoid(Text, "hands");
  EXPECT_EQ(functionText(Text, "hands").find("return valued("),
            std::string::npos)
      << Text;
  expectValue(Text, "valued");
}

// A value a later block reads was written for that read.
TEST(FastResult, AValueALaterBlockReadsIsNoResult) {
  expectVoid(text(), "later");
}

// A function that tests what it got before it returns it comes to the same
// code as one that only tests it. Where a caller the image does not show may
// read the register, the value stays in the text.
TEST(FastResult, ATestedCallResultMayBeReturned) {
  const std::string Text = text();
  expectValue(Text, "tests");
  EXPECT_NE(functionText(Text, "tests").find("return"), std::string::npos)
      << Text;
}

// The second register of a result holds the rest of what starts in the
// first. A function one way out of which puts nothing in the first has no
// result, though a caller reads what it left in the second.
//
//   some:   testl %esi, %esi; je 1f; movq 8(%rdi), %rax;
//           leaq 1(%rax), %rdx; movq %rdx, (%rdi); 1: ret
//   caller: pushq %rbx; movq %rdi, %rbx; testl %esi, %esi; je 1f;
//           call some; 1: movq %rdx, 16(%rbx); popq %rbx; ret
TEST(FastResult, TheSecondRegisterAloneIsNoResult) {
  constexpr uint8_t Pair[] = {
      0x85, 0xf6, 0x74, 0x0b, 0x48, 0x8b, 0x47, 0x08, 0x48, 0x8d, 0x50, 0x01,
      0x48, 0x89, 0x17, 0xc3, 0x53, 0x48, 0x89, 0xfb, 0x85, 0xf6, 0x74, 0x05,
      0xe8, 0xe3, 0xff, 0xff, 0xff, 0x48, 0x89, 0x53, 0x10, 0x5b, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Pair), std::end(Pair));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  const std::string Text = fasttest::decompile(
      Image, {{Base + 0x00, "some"}, {Base + 0x10, "caller"}});
  expectVoid(Text, "some");
  EXPECT_EQ(functionText(Text, "some").find("return"), std::string::npos)
      << Text;
}

// A result used more than once has a name in the text, declared as wide as the
// register. The heading says how many of its bytes the function computed.
//
//   keeps: movl %edi, %ecx; imull %esi, %ecx; movq %rcx, (%rdx);
//          movq %rcx, %rax; ret
//   whole: movq %rdi, %rcx; imulq %rsi, %rcx; movq %rcx, (%rdx);
//          movq %rcx, %rax; ret
TEST(FastResult, AResultWithANameIsAsWideAsWhatItHolds) {
  constexpr uint8_t Named[] = {0x89, 0xf9, 0x0f, 0xaf, 0xce, 0x48, 0x89, 0x0a,
                               0x48, 0x89, 0xc8, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
                               0x48, 0x89, 0xf9, 0x48, 0x0f, 0xaf, 0xce, 0x48,
                               0x89, 0x0a, 0x48, 0x89, 0xc8, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Named), std::end(Named));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  const std::string Text = fasttest::decompile(
      Image, {{Base + 0x00, "keeps"}, {Base + 0x10, "whole"}});
  for (const char *Heading :
       {"uint32_t keeps(uint32_t rdi, uint32_t rsi, void *rdx)\n",
        "uint64_t whole(uint64_t rdi, uint64_t rsi, void *rdx)\n"})
    EXPECT_NE(Text.find(Heading), std::string::npos) << Heading << Text;
}

} // namespace
