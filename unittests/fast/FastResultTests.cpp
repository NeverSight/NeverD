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

#include "llvm/Support/Endian.h"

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
  EXPECT_NE(Guarded.find("uint32_t v1 = *rcx;"), std::string::npos) << Guarded;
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

/// The text of the functions \p Listed whose code \p Bytes is, mapped at Base.
template <size_t Size>
std::string
functionsOf(const uint8_t (&Bytes)[Size],
            const std::vector<std::pair<va_t, std::string>> &Listed) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  return fasttest::decompile(Image, Listed);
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

// What an unknown function returned is a result where a function that may
// have callers the image does not show hands it back, also from a function
// all of whose callers it does show, though that one tests what another way
// out hands back. Where every caller is known, and none reads it or hands it
// on, it is left over.
//
//   0x00 valued: movl $7, %eax; ret
//   0x10 asks:   pushq %rbx; movq %rsi, %rbx; callq valued;
//                testl %eax, %eax; jne 1f; movq %rbx, %rcx; popq %rbx;
//                jmpq *%rcx; 1: popq %rbx; ret
//   0x30 shared: movq 8(%rdi), %rsi; jmp asks
//   0x40 leaves: as asks
//   0x60 calls:  subq $8, %rsp; callq leaves; xorl %eax, %eax;
//                addq $8, %rsp; ret
TEST(FastResult, AnUnknownResultHandedToOtherCallersIsOne) {
  constexpr uint8_t Handed[] = {
      0xb8, 0x07, 0x00, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xf3, 0xe8, 0xe7, 0xff, 0xff,
      0xff, 0x85, 0xc0, 0x75, 0x06, 0x48, 0x89, 0xd9, 0x5b, 0xff, 0xe1, 0x5b,
      0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0x48, 0x8b, 0x77, 0x08, 0xeb, 0xda, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xf3, 0xe8, 0xb7, 0xff, 0xff,
      0xff, 0x85, 0xc0, 0x75, 0x06, 0x48, 0x89, 0xd9, 0x5b, 0xff, 0xe1, 0x5b,
      0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0x48, 0x83, 0xec, 0x08, 0xe8, 0xd7, 0xff, 0xff, 0xff, 0x31, 0xc0, 0x48,
      0x83, 0xc4, 0x08, 0xc3,
  };
  const std::string Text = functionsOf(Handed, {{Base + 0x00, "valued"},
                                                {Base + 0x10, "asks"},
                                                {Base + 0x30, "shared"},
                                                {Base + 0x40, "leaves"},
                                                {Base + 0x60, "calls"}});
  expectValue(Text, "asks");
  expectValue(Text, "shared");
  expectVoid(Text, "leaves");
}

// A caller reads what a call left in the second result register where it
// passes that on beside the first result to a function that takes both, read
// before that one or after it, and where a write of one byte of the register
// keeps the rest: the function called takes what it put there from. Beside
// anything else, what the call left there is an argument the caller does not
// pass.
//
//   0x00 both:   movq %rdi, %rax; movq %rsi, %rdx; ret
//   0x10 puts2:  movq %rsi, (%rdi); movq %rdx, 8(%rdi); ret
//   0x20 passes: pushq %rbx; movq %rdi, %rbx; callq both; movq %rbx, %rdi;
//                movq %rax, %rsi; popq %rbx; jmp puts2
//   0x40 both2:  as both
//   0x50 marks:  pushq %rbx; movq %rdi, %rbx; callq both2; movb $1, %dh;
//                movq %rdx, (%rbx); popq %rbx; ret
//   0x60 both3:  as both
//   0x70 drops:  pushq %rbx; movq %rdi, %rbx; callq both2;
//                movq %rdx, (%rbx); callq both3; movq %rbx, %rdi;
//                movl $1, %esi; popq %rbx; jmp puts2
TEST(FastResult, ASecondResultIsReadWhereItIsPassedOnOrPartlyKept) {
  constexpr uint8_t Pairs[] = {
      0x48, 0x89, 0xf8, 0x48, 0x89, 0xf2, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x89, 0x37, 0x48, 0x89, 0x57, 0x08, 0xc3,
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xfb,
      0xe8, 0xd7, 0xff, 0xff, 0xff, 0x48, 0x89, 0xdf, 0x48, 0x89, 0xc6, 0x5b,
      0xeb, 0xde, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x89, 0xf8, 0x48, 0x89, 0xf2, 0xc3, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xfb,
      0xe8, 0xe7, 0xff, 0xff, 0xff, 0xb6, 0x01, 0x48, 0x89, 0x13, 0x5b, 0xc3,
      0x48, 0x89, 0xf8, 0x48, 0x89, 0xf2, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
      0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xfb, 0xe8, 0xc7, 0xff, 0xff,
      0xff, 0x48, 0x89, 0x13, 0xe8, 0xdf, 0xff, 0xff, 0xff, 0x48, 0x89, 0xdf,
      0xbe, 0x01, 0x00, 0x00, 0x00, 0x5b, 0xeb, 0x84,
  };
  const std::string Text = functionsOf(Pairs, {{Base + 0x00, "both"},
                                               {Base + 0x10, "puts2"},
                                               {Base + 0x20, "passes"},
                                               {Base + 0x40, "both2"},
                                               {Base + 0x50, "marks"},
                                               {Base + 0x60, "both3"},
                                               {Base + 0x70, "drops"}});
  EXPECT_NE(
      functionText(Text, "both").find(" both(uint64_t rdi, uint64_t rsi)"),
      std::string::npos)
      << Text;
  EXPECT_NE(
      functionText(Text, "both2").find(" both2(uint64_t rdi, uint64_t rsi)"),
      std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "both3").find(" both3(uint64_t rdi)"),
            std::string::npos)
      << Text;
}

// A System V x86-64 result can have an integer field in each of RAX and
// RDX. Observe the high field alone at one call and add the two at another.
// The same instructions on Win64 do not establish such a return convention.
TEST(FastResult, ASystemVCallKeepsBothIntegerResultRegisters) {
  constexpr uint8_t Bytes[] =
      {
          0x48, 0x8d, 0x14, 0x7f,       // split: lea (%rdi,%rdi,2), %rdx
          0x48, 0x8d, 0x47, 0x05, 0xc3, // lea 5(%rdi), %rax; ret
          0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
          0x50, 0xe8, 0xea, 0xff, 0xff, 0xff, // high: push %rax; call split
          0x48, 0x89, 0xd0, 0x59, 0xc3,       // mov %rdx, %rax; pop %rcx; ret
          0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x50, 0xe8,
          0xda, 0xff, 0xff, 0xff,       // both: push %rax; call split
          0x48, 0x01, 0xd0, 0x59, 0xc3, // add %rdx, %rax; pop %rcx; ret
      };
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
    SCOPED_TRACE(static_cast<int>(Format));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Base = Base - 0x1000;
    fasttest::mapBytes(Image, ".text", Base,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Bytes), std::end(Bytes));
    fasttest::setFormat(Image, Format);
    const auto Text = fasttest::decompile(
        Image, {{Base, "split"}, {Base + 0x10, "high"}, {Base + 0x20, "both"}});
    if (Format == BinaryFormat::COFF) {
      EXPECT_EQ(Text.find("uint128_t"), std::string::npos) << Text;
      continue;
    }
    const auto Split = functionText(Text, "split");
    EXPECT_NE(Split.find("uint128_t split(uint64_t rdi)"), std::string::npos)
        << Text;
    EXPECT_NE(Split.find("<< 64 | rdi + 5"), std::string::npos) << Text;
    EXPECT_NE(functionText(Text, "high").find("return (uint64_t)(v1 >> 64)"),
              std::string::npos)
        << Text;
    EXPECT_NE(
        functionText(Text, "both").find("(uint64_t)v1 + (uint64_t)(v1 >> 64)"),
        std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("__second_result"), std::string::npos) << Text;
    const auto Alone = fasttest::decompile(Image, {{Base, "split"}});
    EXPECT_EQ(Alone.find("uint128_t"), std::string::npos) << Alone;
  }
}

// Observe the second register through the stub or directly through its
// slot, each in isolation. A slot with no known definition supplies no
// proof of a pair.
TEST(FastResult, ASecondIntegerResultPassesThroughAnOwnedSlot) {
  constexpr uint8_t Bytes[] = {
      0x48, 0x8d, 0x14, 0x7f,       // split: lea (%rdi,%rdi,2), %rdx
      0x48, 0x8d, 0x47, 0x05, 0xc3, // lea 5(%rdi), %rax; ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x50, 0xe8, 0x1a, 0,
      0,    0,                      // via_stub: push %rax; call stub
      0x48, 0x89, 0xd0, 0x59, 0xc3, // mov %rdx, %rax; pop %rcx; ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x50, 0xff, 0x15, 0xd9, 0x0f, 0,
      0,                            // via_slot: push %rax; call *slot
      0x48, 0x89, 0xd0, 0x59, 0xc3, // mov %rdx, %rax; pop %rcx; ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xff, 0x25, 0xca, 0x0f, 0,    0, // stub: jmp
                                                               // *slot
  };
  for (const bool Defined : {false, true}) {
    SCOPED_TRACE(Defined);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Base = Base - 0x1000;
    fasttest::mapBytes(Image, ".text", Base,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Bytes), std::end(Bytes));
    fasttest::setFormat(Image, BinaryFormat::ELF);
    fasttest::bindImport(Image, Defined ? "split" : "another", Base + 0x1000);
    for (const auto Caller : {Base + 0x10, Base + 0x20}) {
      SCOPED_TRACE(Caller);
      const auto Text = fasttest::decompile(
          Image, {{Base, "split"}, {Caller, "caller"}, {Base + 0x30, "stub"}});
      const auto Body = functionText(Text, "caller");
      EXPECT_EQ(Body.find(">> 64") != std::string::npos, Defined) << Text;
      EXPECT_EQ(Text.find("uint128_t split(") != std::string::npos, Defined)
          << Text;
      EXPECT_EQ(Text.find("uint128_t stub(") != std::string::npos, Defined)
          << Text;
      if (!Defined)
        EXPECT_EQ(Body.find("uint128_t"), std::string::npos) << Text;
    }
  }
}

// Every return writes RDX, but the first register is still the caller's
// on one path. The instruction that reads RDX cannot prove a pair.
TEST(FastResult, ASecondIntegerResultNeedsTheFirstOnEveryPath) {
  constexpr uint8_t Bytes[] = {
      0x85, 0xff, 0x74, 0x04,       // maybe: test %edi, %edi; je 1f
      0x48, 0x8d, 0x47, 0x05,       // lea 5(%rdi), %rax
      0x48, 0x8d, 0x14, 0x7f, 0xc3, // 1: lea (%rdi,%rdi,2), %rdx; ret
      0xcc, 0xcc, 0xcc, 0x50, 0xe8,
      0xea, 0xff, 0xff, 0xff,       // high: push %rax; call maybe
      0x48, 0x89, 0xd0, 0x59, 0xc3, // mov %rdx, %rax; pop %rcx; ret
  };
  const auto Text =
      functionsOf(Bytes, {{Base, "maybe"}, {Base + 0x10, "high"}});
  EXPECT_EQ(Text.find("uint128_t"), std::string::npos) << Text;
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
  const std::string Text =
      functionsOf(Pair, {{Base + 0x00, "some"}, {Base + 0x10, "caller"}});
  expectVoid(Text, "some");
  EXPECT_EQ(functionText(Text, "some").find("return"), std::string::npos)
      << Text;
}

// Functions a runtime library goes through at the start or the end of a
// program, whose table is what `start` passes to the one that calls them.
// Win64, each on a boundary of 16 bytes:
//
//   0x00 walk:  pushq %rbx; pushq %rdi; subq $0x28, %rsp; movq %rcx, %rbx;
//               movq %rdx, %rdi; 1: cmpq %rdi, %rbx; jae 2f;
//               movq (%rbx), %rax; testq %rax, %rax; je 3f; callq *%rax;
//               3: addq $8, %rbx; jmp 1b; 2: addq $0x28, %rsp; popq %rdi;
//               popq %rbx; ret
//   0x30 asks:  the same with xorl %eax, %eax before the loop, the function
//               in %rcx, and testl %eax, %eax; jne 2b after the call
//   0x60 start: subq $0x28, %rsp; leaq table(%rip), %rcx;
//               leaq table+24(%rip), %rdx; callq walk; addq $0x28, %rsp; ret
//   0x80 adds:  leal 1(%rcx), %eax; ret
//   0x90 sets:  movl $7, %ecx; jmp adds
//   0xa0 counts: movq %rdx, %rax; subq %rcx, %rax; sarq $3, %rax; ret
//   0xb0 takes: as start, with testl %eax, %eax; setne %al after the call of
//               walk
constexpr va_t Table = WindowsBase + 0x2000;
constexpr size_t CalledByStart = 0x73;
constexpr uint8_t WalkCode[] = {
    0x53, 0x57, 0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xcb, 0x48, 0x89, 0xd7,
    0x48, 0x39, 0xfb, 0x73, 0x10, 0x48, 0x8b, 0x03, 0x48, 0x85, 0xc0, 0x74,
    0x02, 0xff, 0xd0, 0x48, 0x83, 0xc3, 0x08, 0xeb, 0xeb, 0x48, 0x83, 0xc4,
    0x28, 0x5f, 0x5b, 0xc3, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x53, 0x57, 0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xcb, 0x48, 0x89, 0xd7,
    0x31, 0xc0, 0x48, 0x39, 0xfb, 0x73, 0x14, 0x48, 0x8b, 0x0b, 0x48, 0x85,
    0xc9, 0x74, 0x06, 0xff, 0xd1, 0x85, 0xc0, 0x75, 0x06, 0x48, 0x83, 0xc3,
    0x08, 0xeb, 0xe7, 0x48, 0x83, 0xc4, 0x28, 0x5f, 0x5b, 0xc3, 0x66, 0x90,
    0x48, 0x83, 0xec, 0x28, 0x48, 0x8d, 0x0d, 0x95, 0x1f, 0x00, 0x00, 0x48,
    0x8d, 0x15, 0xa6, 0x1f, 0x00, 0x00, 0xe8, 0x89, 0xff, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x28, 0xc3, 0x0f, 0x1f, 0x40, 0x00, 0x8d, 0x41, 0x01, 0xc3,
    0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x90,
    0xb9, 0x07, 0x00, 0x00, 0x00, 0xeb, 0xe9, 0x0f, 0x1f, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x66, 0x90, 0x48, 0x89, 0xd0, 0x48, 0x29, 0xc8, 0x48, 0xc1,
    0xf8, 0x03, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x48, 0x83, 0xec, 0x28,
    0x48, 0x8d, 0x0d, 0x45, 0x1f, 0x00, 0x00, 0x48, 0x8d, 0x15, 0x56, 0x1f,
    0x00, 0x00, 0xe8, 0x39, 0xff, 0xff, 0xff, 0x85, 0xc0, 0x0f, 0x95, 0xc0,
    0x48, 0x83, 0xc4, 0x28, 0xc3,
};

/// The text of these functions where `start` calls the one at \p Caller,
/// \p Words being what the image has from the table on: its three words, and
/// what follows them; and that of `takes` too, if \p Taken.
std::string walkedText(uint8_t Caller, const std::vector<uint64_t> &Words,
                       bool Taken = false) {
  std::vector<uint8_t> Bytes(std::begin(WalkCode), std::end(WalkCode));
  // The displacement counts from the end of the call.
  llvm::support::endian::write32le(&Bytes[CalledByStart],
                                   Caller - uint32_t(CalledByStart + 4));
  std::vector<uint8_t> Data;
  for (const uint64_t Word : Words)
    for (unsigned I = 0; I < sizeof(Word); ++I)
      Data.push_back(static_cast<uint8_t>(Word >> (8 * I)));
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = WindowsBase - 0x1000;
  fasttest::mapBytes(Image, ".text", WindowsBase,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  fasttest::mapBytes(Image, ".rdata", Table, SegmentFlags::Readable,
                     Data.data(), Data.data() + Data.size());
  fasttest::setFormat(Image, BinaryFormat::COFF);
  std::vector<std::pair<va_t, std::string>> Listed = {
      {WindowsBase + 0x00, "walk"},  {WindowsBase + 0x30, "asks"},
      {WindowsBase + 0x60, "start"}, {WindowsBase + 0x80, "adds"},
      {WindowsBase + 0x90, "sets"},  {WindowsBase + 0xa0, "counts"}};
  if (Taken)
    Listed.emplace_back(WindowsBase + 0xb0, "takes");
  return fasttest::decompile(Image, Listed);
}

// A function that is only in a table another goes through, reading no result
// of any it calls, returns nothing: what it leaves is what the last function
// it called returned.
TEST(FastResult, WhatIsOnlyGoneThroughInATableReturnsNothing) {
  constexpr uint64_t Sets = WindowsBase + 0x90;
  expectVoid(walkedText(0x00, {0, Sets, 0}), "sets");
  // The other tests what it called for zero.
  const std::string Asked = walkedText(0x30, {0, Sets, 0});
  EXPECT_NE(Asked.find("uint32_t sets("), std::string::npos) << Asked;
  // A word after the table holds the function too, and whoever reads it may
  // call it for its result.
  const std::string Elsewhere = walkedText(0x00, {0, Sets, 0, 1, Sets});
  EXPECT_NE(Elsewhere.find("uint32_t sets("), std::string::npos) << Elsewhere;
  // So may one that is told where the table is and calls none of them, one
  // that takes what the last of them left, and whoever reads a table that has
  // something else beside them.
  for (const std::string &Text :
       {walkedText(0xa0, {0, Sets, 0}), walkedText(0x00, {0, Sets, 5}),
        walkedText(0x00, {0, Sets, 0}, /*Taken=*/true)})
    EXPECT_NE(Text.find("uint32_t sets("), std::string::npos) << Text;
}

// The arrays of an ELF image its loader goes through are such tables.
//
//   0x00 adds:    leal 1(%rdi), %eax; ret
//   0x10 sets:    leaq 0x405000(%rip), %rdi; jmp adds
//   0x20 handler: the same
TEST(FastResult, AnInitializerReturnsNothing) {
  constexpr uint8_t Bytes[] = {
      0x8d, 0x47, 0x01, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x66, 0x90, 0x48, 0x8d, 0x3d, 0xe9, 0x3f, 0x00,
      0x00, 0xeb, 0xe7, 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00, 0x48,
      0x8d, 0x3d, 0xd9, 0x3f, 0x00, 0x00, 0xeb, 0xd7};
  constexpr uint8_t First[] = {0x10, 0x10, 0x40, 0, 0, 0, 0, 0};
  constexpr uint8_t Second[] = {0x20, 0x10, 0x40, 0, 0, 0, 0, 0};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  fasttest::mapBytes(Image, ".init_array", Base + 0x2000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(First), std::end(First));
  fasttest::mapBytes(Image, ".data", Base + 0x3000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Second), std::end(Second));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  Image.DynInfo.InitArray = {Base + 0x10};
  // What the loader puts there is no other mention of the function.
  RelocationEntry Relative;
  Relative.Address = Base + 0x2000;
  Relative.Addend = Base + 0x10;
  Image.Relocations.push_back(Relative);
  const std::string Text = fasttest::decompile(
      Image,
      {{Base + 0x00, "adds"}, {Base + 0x10, "sets"}, {Base + 0x20, "handler"}});
  expectVoid(Text, "sets");
  EXPECT_NE(Text.find("uint32_t handler("), std::string::npos) << Text;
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

namespace {

constexpr va_t FormatBase = 0x401000;

// System V functions, each on a boundary of 16 bytes:
//
//   load_or_zero:   testl %esi, %esi; je 1f; movsd (%rdi), %xmm0; ret; 1:
//                   xorps %xmm0, %xmm0; ret
//   load_or_keep:   cmpl $4, %esi; jl 1f; movsd 32(%rdi), %xmm0; 1: ret
//   twice_or_jump:  testl %esi, %esi; jne 1f; addsd %xmm0, %xmm0; ret; 1: jmp
//                   load_or_zero
//   count_or_twice: testl %esi, %esi; je 1f; leal 1(%rsi), %eax; ret; 1: addsd
//                   %xmm0, %xmm0; ret
constexpr uint8_t FormatCode[] = {
    0x85, 0xf6, 0x74, 0x05, 0xf2, 0x0f, 0x10, 0x07, 0xc3, 0x0f, 0x57,
    0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0x83, 0xfe, 0x04, 0x7c, 0x05, 0xf2,
    0x0f, 0x10, 0x47, 0x20, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x85,
    0xf6, 0x75, 0x05, 0xf2, 0x0f, 0x58, 0xc0, 0xc3, 0xeb, 0xd5, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x85, 0xf6, 0x74, 0x04, 0x8d, 0x46, 0x01,
    0xc3, 0xf2, 0x0f, 0x58, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc};

std::string formatText() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = FormatBase - 0x1000;
  Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", FormatBase,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(FormatCode), std::end(FormatCode));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  return fasttest::decompile(Image, {{FormatBase + 0x0, "load_or_zero"},
                                     {FormatBase + 0x10, "load_or_keep"},
                                     {FormatBase + 0x20, "twice_or_jump"},
                                     {FormatBase + 0x30, "count_or_twice"}});
}

} // namespace

// C converts what a `return` gives to the type the heading has. Where the
// function returns a number of eight bytes on one path, what the others give is
// one too: zero, the bits it was entered with, or what the function it jumps to
// returns. Where one of them returns an integer, the number is written as bits.
TEST(FastResult, EveryReturnGivesTheTypeOfTheHeading) {
  const std::string Text = formatText();
  EXPECT_EQ(functionText(Text, "load_or_zero"),
            "double load_or_zero(void *rdi, uint32_t rsi)\n"
            "{\n"
            "    if (rsi == 0) {\n"
            "        return 0.0;\n"
            "    }\n"
            "    return *(double *)rdi;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "load_or_keep"),
            "double load_or_keep(void *rdi, uint32_t rsi, uint64_t xmm0_0)\n"
            "{\n"
            "    if ((int32_t)rsi >= 4) {\n"
            "        return *(double *)(rdi + 0x20);\n"
            "    }\n"
            "    return __builtin_bit_cast(double, xmm0_0);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "twice_or_jump"),
            "double twice_or_jump(void *rdi, uint32_t rsi, double xmm0_0)\n"
            "{\n"
            "    if (rsi != 0) {\n"
            "        return load_or_zero(rdi, rsi); // jumps there\n"
            "    }\n"
            "    return xmm0_0 + xmm0_0;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "count_or_twice"),
            "uint64_t count_or_twice(uint64_t rdi, uint32_t rsi, double "
            "xmm0_0)\n"
            "{\n"
            "    if (rsi == 0) {\n"
            "        return __builtin_bit_cast(uint64_t, xmm0_0 + xmm0_0);\n"
            "    }\n"
            "    return rsi + 1;\n"
            "}\n");
}

namespace {

constexpr va_t OneCellBase = 0x401000;

// System V functions, each on a boundary of 16 bytes:
//
//   scaled:  ucomisd %xmm1, %xmm0; jbe 1f; addsd %xmm0, %xmm0; ret; 1: pushq
//            %rbx; movq %rsi, %rbx; call scale; ucomisd %xmm0, %xmm0; jnp 2f;
//            movq (%rbx), %rax; movl $34, (%rax); 2: popq %rbx; ret
//   checked: ucomisd %xmm1, %xmm0; ja 1f; movl (%rdi), %eax; addl $1, %eax;
//            movl %eax, (%rdi); ret; 1: mulsd %xmm0, %xmm0; ret
//   both:    ucomisd %xmm1, %xmm0; jbe 1f; addsd %xmm0, %xmm0; ret; 1: jne 2f;
//            movl $1, %eax; ret; 2: movl (%rdi), %eax; testl %eax, %eax; jne
//            3f; movsd %xmm0, 8(%rdi); 3: ret
//   looks_up: movq %xmm0, %rax; shrq $32, %rax; andl $0x7fffffff, %eax; cmpl
//            $0x3e400000, %eax; jb 1f; shrl $20, %eax; shll $4, %eax; leaq
//            16(%rdi, %rax), %rax; mulsd -8(%rax), %xmm0; addsd 8(%rax),
//            %xmm0; ret; 1: ret
//   picks:   ucomisd %xmm1, %xmm0; ja 1f; movq %xmm1, %rax; testq %rsi, %rsi;
//            cmoveq %rdi, %rax; movq %rax, %xmm0; ret; 1: ret
//   follows: movq %xmm1, %rax; movq %rax, %rcx; shrq $63, %rcx; ucomisd
//            %xmm0, %xmm0; jp 1f; testl %ecx, %ecx; je 1f; addsd %xmm0,
//            %xmm0; ret; 1: ret
//   scale:   cvtsi2sd %edi, %xmm1; mulsd %xmm1, %xmm0; ret
constexpr uint8_t OneCellCode[] = {
    0x66, 0x0f, 0x2e, 0xc1, 0x76, 0x05, 0xf2, 0x0f, 0x58, 0xc0, 0xc3, 0x53,
    0x48, 0x89, 0xf3, 0xe8, 0xcc, 0x00, 0x00, 0x00, 0x66, 0x0f, 0x2e, 0xc0,
    0x7b, 0x09, 0x48, 0x8b, 0x03, 0xc7, 0x00, 0x22, 0x00, 0x00, 0x00, 0x5b,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x66, 0x0f, 0x2e, 0xc1, 0x77, 0x08, 0x8b, 0x07, 0x83, 0xc0, 0x01, 0x89,
    0x07, 0xc3, 0xf2, 0x0f, 0x59, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x66, 0x0f, 0x2e, 0xc1,
    0x76, 0x05, 0xf2, 0x0f, 0x58, 0xc0, 0xc3, 0x75, 0x06, 0xb8, 0x01, 0x00,
    0x00, 0x00, 0xc3, 0x8b, 0x07, 0x85, 0xc0, 0x75, 0x05, 0xf2, 0x0f, 0x11,
    0x47, 0x08, 0xc3, 0xcc, 0x66, 0x48, 0x0f, 0x7e, 0xc0, 0x48, 0xc1, 0xe8,
    0x20, 0x25, 0xff, 0xff, 0xff, 0x7f, 0x3d, 0x00, 0x00, 0x40, 0x3e, 0x72,
    0x16, 0xc1, 0xe8, 0x14, 0xc1, 0xe0, 0x04, 0x48, 0x8d, 0x44, 0x07, 0x10,
    0xf2, 0x0f, 0x59, 0x40, 0xf8, 0xf2, 0x0f, 0x58, 0x40, 0x08, 0xc3, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0x66, 0x0f, 0x2e, 0xc1, 0x77, 0x12, 0x66, 0x48,
    0x0f, 0x7e, 0xc8, 0x48, 0x85, 0xf6, 0x48, 0x0f, 0x44, 0xc7, 0x66, 0x48,
    0x0f, 0x6e, 0xc0, 0xc3, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x66, 0x48, 0x0f, 0x7e, 0xc8, 0x48, 0x89, 0xc1, 0x48, 0xc1, 0xe9, 0x3f,
    0x66, 0x0f, 0x2e, 0xc0, 0x7a, 0x09, 0x85, 0xc9, 0x74, 0x05, 0xf2, 0x0f,
    0x58, 0xc0, 0xc3, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xf2, 0x0f, 0x2a, 0xcf,
    0xf2, 0x0f, 0x59, 0xc1, 0xc3,
};

std::string oneCellText() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = OneCellBase - 0x1000;
  Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", OneCellBase,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(OneCellCode), std::end(OneCellCode));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  return fasttest::decompile(Image, {{OneCellBase + 0x0, "scaled"},
                                     {OneCellBase + 0x30, "checked"},
                                     {OneCellBase + 0x50, "both"},
                                     {OneCellBase + 0x70, "looks_up"},
                                     {OneCellBase + 0xa0, "picks"},
                                     {OneCellBase + 0xc0, "follows"},
                                     {OneCellBase + 0xe0, "scale"}});
}

// picks on AArch64: fcmp d0, d1; b.gt 1f; fmov x8, d1; cmp x1, #0; csel x0,
// x0, x8, eq; fmov d0, x0; ret; 1: ret
constexpr uint8_t PicksOnAArch64[] = {
    0x00, 0x20, 0x61, 0x1e, 0xcc, 0x00, 0x00, 0x54, 0x28, 0x00, 0x66,
    0x9e, 0x3f, 0x00, 0x00, 0xf1, 0x00, 0x00, 0x88, 0x9a, 0x00, 0x00,
    0x67, 0x9e, 0xc0, 0x03, 0x5f, 0xd6, 0xc0, 0x03, 0x5f, 0xd6,
};

} // namespace

// A function returns in one register. Where one return is left with a number
// in the floating register and nothing in the integer one, what a call or an
// address left in the integer register is no result at the others, and the
// argument an exit leaves alone is. A return with a result in the integer
// register says that both may hold one.
TEST(FastResult, EveryReturnGivesBackTheSameRegister) {
  const std::string Text = oneCellText();
  const std::string Scaled = functionText(Text, "scaled");
  EXPECT_EQ(Scaled.find("double scaled("), 0u) << Scaled;
  EXPECT_EQ(Scaled.find("rax"), std::string::npos) << Scaled;
  const std::string Checked = functionText(Text, "checked");
  EXPECT_EQ(Checked.find("double checked("), 0u) << Checked;
  EXPECT_NE(Checked.find("return xmm0_0;"), std::string::npos) << Checked;
  EXPECT_NE(Checked.find("return xmm0_0 * xmm0_0;"), std::string::npos)
      << Checked;
  const std::string Both = functionText(Text, "both");
  EXPECT_EQ(Both.find("uint64_t both("), 0u) << Both;
  EXPECT_NE(Both.find("return 1;"), std::string::npos) << Both;
}

// Nor does the function before it have a say: the stores of its own that
// nothing reads, as the pushes that only make room, stand where others do in
// the next one, whose number is stored from a copy.
TEST(FastResult, AFunctionReturnsTheSameBehindAnother) {
  // aligns: pushq %rsi; pushq %rdx; pushq %rcx; movl (%rdi), %eax; addq $24,
  //         %rsp; ret
  // notes:  ucomisd %xmm1, %xmm0; ja 1f; movl 4(%rsi), %eax; movl %eax, %ecx;
  //         movl %ecx, (%rdi); ret; 1: mulsd %xmm0, %xmm0; ret
  constexpr uint8_t Bytes[] = {
      0x56, 0x52, 0x51, 0x8b, 0x07, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0x66, 0x0f,
      0x1f, 0x44, 0x00, 0x00, 0x66, 0x0f, 0x2e, 0xc1, 0x77, 0x08, 0x8b, 0x46,
      0x04, 0x89, 0xc1, 0x89, 0x0f, 0xc3, 0xf2, 0x0f, 0x59, 0xc0, 0xc3,
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = OneCellBase - 0x1000;
  Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", OneCellBase,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  const std::string Behind =
      functionText(fasttest::decompile(Image, {{OneCellBase, "aligns"},
                                               {OneCellBase + 0x10, "notes"}}),
                   "notes");
  EXPECT_EQ(Behind.find("double notes("), 0u) << Behind;
  EXPECT_EQ(Behind, functionText(fasttest::decompile(
                                     Image, {{OneCellBase + 0x10, "notes"}}),
                                 "notes"));
}

// What code takes from the integer register is no result: a number's high word
// it only tests or finds a row of a table with, the bits of one it puts into
// the floating register, and those the next block reads from a copy.
TEST(FastResult, ANumberTakenThroughTheIntegerRegisterIsNoResult) {
  const std::string Text = oneCellText();
  const std::pair<std::string, const char *> Functions[] = {
      {"looks_up", "return __builtin_bit_cast(double, xmm0_0);"},
      {"picks", "return xmm0_0;"},
      {"follows", "return xmm0_0;"},
  };
  for (const auto &[Name, Unchanged] : Functions) {
    const std::string Body = functionText(Text, Name);
    EXPECT_EQ(Body.find("double " + Name + "("), 0u) << Body;
    EXPECT_NE(Body.find(Unchanged), std::string::npos) << Body;
    EXPECT_EQ(Body.find("return rax"), std::string::npos) << Body;
  }

  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Base = OneCellBase - 0x1000;
  Image.Entry = 0;
  fasttest::mapBytes(Image, ".text", OneCellBase,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(PicksOnAArch64), std::end(PicksOnAArch64));
  fasttest::setFormat(Image, BinaryFormat::ELF);
  const std::string Picks = functionText(
      fasttest::decompile(Image, {{OneCellBase, "picks"}}), "picks");
  EXPECT_EQ(Picks.find("double picks("), 0u) << Picks;
  EXPECT_NE(Picks.find("return q0_0;"), std::string::npos) << Picks;
}
