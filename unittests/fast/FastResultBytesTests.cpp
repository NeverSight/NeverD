//===- FastResultBytesTests.cpp - How many bytes functions return ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast decompile route tells how many bytes of the result register
/// a function returns there, where nothing states it: by what its own code
/// leaves there, by the functions it hands back the result of, and by what
/// its callers read. And that a function read alone is given the heading the
/// whole image gives it, or none.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastResultBytes.h"
#include "FastTestImage.h"

#include "neverd/fast/FastPrototype.h"
#include "neverd/fast/FastViewPages.h"

#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// Enumerate every graph of three functions and a missing result. A set of
// pairs is possible when it includes every result its members hand back
// and each member is reached from a reader through that set. Their union
// gives exactly the observed pairs, including cycles and branching tails.
TEST(FastResultBytes, ObservedPairsAreClosedUnderEveryReturn) {
  constexpr unsigned Count = 3, Width = Count + 1;
  for (unsigned Graph = 0; Graph < (1u << (Width * Count)); ++Graph) {
    const auto Sources = [&](unsigned I) {
      return (Graph >> (Width * I)) & ((1u << Width) - 1);
    };
    fast::IndexLists From;
    for (unsigned I = 0; I < Count; ++I) {
      for (unsigned J = 0; J < Width; ++J)
        if ((Sources(I) >> J) & 1)
          From.add(J == Count ? fast::IndexLists::None : J);
      From.close();
    }
    for (unsigned Readers = 0; Readers <= Count; ++Readers) {
      unsigned Expected = 0;
      for (unsigned Set = 1; Set < (1u << Count); ++Set) {
        unsigned Reached = Set & ((1u << Readers) - 1);
        for (unsigned Step = 0; Step < Count; ++Step)
          for (unsigned I = 0; I < Count; ++I)
            if ((Reached >> I) & 1)
              Reached |= Sources(I);
        if (Reached == Set)
          Expected |= Set;
      }
      const auto Pairs = fast::observedPairResults(From, Readers);
      ASSERT_EQ(Pairs.size(), Count);
      for (unsigned I = 0; I < Count; ++I)
        ASSERT_EQ(Pairs[I], (Expected >> I) & 1) << Graph << ' ' << Readers;
    }
  }
}

// One bad exit of the last wrapper invalidates the chain. A sibling
// reached from its head only is then no longer read.
TEST(FastResultBytes, ALongForwardingChainCanLoseItsOnlyReader) {
  constexpr size_t Count = 16384;
  fast::IndexLists From;
  From.add(Count);
  for (size_t I = 0; I < Count; ++I) {
    From.add(I + 1 == Count ? fast::IndexLists::None : I + 1);
    From.close();
  }
  From.close();
  EXPECT_EQ(fast::observedPairResults(From, 1),
            std::vector<uint8_t>(Count + 1));
}

constexpr va_t Base = 0x401000;

// System V functions, each on a boundary of 16 bytes:
//
//   0x00 reads_int:  movl (%rdi), %eax; ret
//   0x10 reads_wide: movq (%rdi), %rax; ret
//   0x20 truth:      xorl %eax, %eax; cmpq $5, %rdi; setl %al; ret
//   0x30 byte:       movzbl (%rdi), %eax; ret
//   0x40 flag:       movzbl 1(%rdi), %eax; ret
//   0x50 code:       movl $1, %eax; testq %rdi, %rdi; je 1f;
//                    xorl %eax, %eax; 1: ret
//   0x60 null:       xorl %eax, %eax; ret
//   0x70 hands:      incl 8(%rdi); jmp reads_int
//   0x80 asks:       xorl %eax, %eax; testq %rdi, %rdi; je 1f;
//                    jmp *8(%rdi); 1: ret
//   0x90 fails:      movl $3, %eax; testq %rdi, %rdi; je 1f;
//                    jmp *8(%rdi); 1: ret
//   0xa0 masks:      movq %rdi, %rax; movl %esi, %ecx; shrq %cl, %rax;
//                    andb $1, %al; ret
//   0xb0 even:       testl %edi, %edi; je 1f; decl %edi; jmp odd;
//                    1: movl $1, %eax; ret
//   0xc0 odd:        testl %edi, %edi; je 1f; decl %edi; jmp even;
//                    1: xorl %eax, %eax; ret
//   0xd0 uses:       pushq %rbx; pushq %rbp; pushq %rcx; movq %rdi, %rbx;
//                    call reads_int; movq %rax, %rbp; movq %rbx, %rdi;
//                    call flag; testb %al, %al; je 1f; movq %rbx, %rdi;
//                    call null; testq %rax, %rax; je 1f; addq (%rax), %rbp;
//                    1: movq %rbp, %rax; popq %rcx; popq %rbp; popq %rbx;
//                    ret
constexpr uint8_t Code[] = {
    0x8b, 0x07, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x0f, 0x1f, 0x00, 0x48, 0x8b, 0x07, 0xc3, 0x66, 0x2e, 0x0f, 0x1f,
    0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x90, 0x31, 0xc0, 0x48, 0x83,
    0xff, 0x05, 0x0f, 0x9c, 0xc0, 0xc3, 0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00,
    0x0f, 0xb6, 0x07, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x66, 0x90, 0x0f, 0xb6, 0x47, 0x01, 0xc3, 0x66, 0x2e, 0x0f,
    0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0xb8, 0x01, 0x00, 0x00,
    0x00, 0x48, 0x85, 0xff, 0x74, 0x02, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x00,
    0x31, 0xc0, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x0f, 0x1f, 0x00, 0xff, 0x47, 0x08, 0xeb, 0x8b, 0x66, 0x2e, 0x0f,
    0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0x31, 0xc0, 0x48, 0x85,
    0xff, 0x74, 0x03, 0xff, 0x67, 0x08, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00,
    0xb8, 0x03, 0x00, 0x00, 0x00, 0x48, 0x85, 0xff, 0x74, 0x03, 0xff, 0x67,
    0x08, 0xc3, 0x66, 0x90, 0x48, 0x89, 0xf8, 0x89, 0xf1, 0x48, 0xd3, 0xe8,
    0x24, 0x01, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x85, 0xff, 0x74, 0x04,
    0xff, 0xcf, 0xeb, 0x08, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x66, 0x90,
    0x85, 0xff, 0x74, 0x04, 0xff, 0xcf, 0xeb, 0xe8, 0x31, 0xc0, 0xc3, 0x0f,
    0x1f, 0x44, 0x00, 0x00, 0x53, 0x55, 0x51, 0x48, 0x89, 0xfb, 0xe8, 0x25,
    0xff, 0xff, 0xff, 0x48, 0x89, 0xc5, 0x48, 0x89, 0xdf, 0xe8, 0x5a, 0xff,
    0xff, 0xff, 0x84, 0xc0, 0x74, 0x10, 0x48, 0x89, 0xdf, 0xe8, 0x6e, 0xff,
    0xff, 0xff, 0x48, 0x85, 0xc0, 0x74, 0x03, 0x48, 0x03, 0x28, 0x48, 0x89,
    0xe8, 0x59, 0x5d, 0x5b, 0xc3,
};

std::vector<std::pair<va_t, std::string>> functions() {
  return {{Base + 0x00, "reads_int"}, {Base + 0x10, "reads_wide"},
          {Base + 0x20, "truth"},     {Base + 0x30, "byte"},
          {Base + 0x40, "flag"},      {Base + 0x50, "code"},
          {Base + 0x60, "null"},      {Base + 0x70, "hands"},
          {Base + 0x80, "asks"},      {Base + 0x90, "fails"},
          {Base + 0xa0, "masks"},     {Base + 0xb0, "even"},
          {Base + 0xc0, "odd"},       {Base + 0xd0, "uses"}};
}

// More of them, most of which leave one of two constants, and what a caller
// reads of each:
//
//   0x000 reads_int: movl (%rdi), %eax; ret
//   0x010 summed:    movl $1, %eax; testq %rdi, %rdi; je 1f;
//                    xorl %eax, %eax; 1: ret
//   0x020 tested:    the same
//   0x030 stored:    the same
//   0x040 number:    movabsq $0x123456789a, %rax; ret
//   0x050 checks:    pushq %rbx; movq %rdi, %rbx; call reads_int;
//                    testl %eax, %eax; je 1f; incl 8(%rbx); 1: popq %rbx; ret
//   0x070 passes:    incl 8(%rdi); jmp passed
//   0x080 passed:    as summed
//   0x090 either:    testq %rdi, %rdi; je 1f; jmp reads_int; 1: jmp truth
//   0x0a0 truth:     as summed, by %rsi
//   0x0b0 first:     incl 8(%rdi); jmp second
//   0x0c0 second:    testq %rsi, %rsi; je 1f; movl (%rdi), %eax; ret;
//                    1: jmp third
//   0x0d0 third:     as summed
//   0x0e0 itself:    testl %esi, %esi; je 1f; decl %esi; pushq %rax;
//                    call itself; popq %rcx; ret; 1: jmp reads_int
//   0x100 sometimes: testq %rdi, %rdi; je 1f; movl (%rdi), %eax; 1: ret
//   0x110 copies:    movl (%rdi), %eax; movl %eax, 4(%rdi); ret
//   0x120 uses:      pushq %rbx; movq %rdi, %rbx; call summed;
//                    leal 5(%rax), %ecx; movl %ecx, (%rbx); call tested;
//                    testl %eax, %eax; je 1f; call stored;
//                    movb %al, 4(%rbx); cmpl $1, 8(%rbx); sete %al;
//                    movb %al, 5(%rbx); call passes; movq %rax, 16(%rbx);
//                    call first; movq %rax, 24(%rbx); call either;
//                    testb %al, %al; je 1f; call itself; testb %al, %al;
//                    je 1f; incl 12(%rbx); 1: popq %rbx; ret
//                    with movq %rbx, %rdi before each call but the first
constexpr uint8_t ReadCode[] = {
    0x8b, 0x07, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x0f, 0x1f, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x85, 0xff,
    0x74, 0x02, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x00, 0xb8, 0x01, 0x00, 0x00,
    0x00, 0x48, 0x85, 0xff, 0x74, 0x02, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x00,
    0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x85, 0xff, 0x74, 0x02, 0x31, 0xc0,
    0xc3, 0x0f, 0x1f, 0x00, 0x48, 0xb8, 0x9a, 0x78, 0x56, 0x34, 0x12, 0x00,
    0x00, 0x00, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00, 0x53, 0x48, 0x89, 0xfb,
    0xe8, 0xa7, 0xff, 0xff, 0xff, 0x85, 0xc0, 0x74, 0x03, 0xff, 0x43, 0x08,
    0x5b, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0f, 0x1f, 0x40, 0x00, 0xff, 0x47, 0x08, 0xeb, 0x0b, 0x66, 0x2e, 0x0f,
    0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0xb8, 0x01, 0x00, 0x00,
    0x00, 0x48, 0x85, 0xff, 0x74, 0x02, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x00,
    0x48, 0x85, 0xff, 0x74, 0x05, 0xe9, 0x66, 0xff, 0xff, 0xff, 0xeb, 0x04,
    0x0f, 0x1f, 0x40, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x85, 0xf6,
    0x74, 0x02, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x00, 0xff, 0x47, 0x08, 0xeb,
    0x0b, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90,
    0x48, 0x85, 0xf6, 0x74, 0x03, 0x8b, 0x07, 0xc3, 0xeb, 0x06, 0x66, 0x0f,
    0x1f, 0x44, 0x00, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x85, 0xff,
    0x74, 0x02, 0x31, 0xc0, 0xc3, 0x0f, 0x1f, 0x00, 0x85, 0xf6, 0x74, 0x0a,
    0xff, 0xce, 0x50, 0xe8, 0xf4, 0xff, 0xff, 0xff, 0x59, 0xc3, 0xe9, 0x0d,
    0xff, 0xff, 0xff, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x0f, 0x1f, 0x00, 0x48, 0x85, 0xff, 0x74, 0x02, 0x8b, 0x07, 0xc3,
    0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x07, 0x89, 0x47,
    0x04, 0xc3, 0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x53, 0x48, 0x89, 0xfb, 0xe8, 0xe7, 0xfe, 0xff, 0xff, 0x8d, 0x48, 0x05,
    0x89, 0x0b, 0x48, 0x89, 0xdf, 0xe8, 0xea, 0xfe, 0xff, 0xff, 0x85, 0xc0,
    0x74, 0x48, 0x48, 0x89, 0xdf, 0xe8, 0xee, 0xfe, 0xff, 0xff, 0x88, 0x43,
    0x04, 0x83, 0x7b, 0x08, 0x01, 0x0f, 0x94, 0xc0, 0x88, 0x43, 0x05, 0x48,
    0x89, 0xdf, 0xe8, 0x19, 0xff, 0xff, 0xff, 0x48, 0x89, 0x43, 0x10, 0x48,
    0x89, 0xdf, 0xe8, 0x4d, 0xff, 0xff, 0xff, 0x48, 0x89, 0x43, 0x18, 0x48,
    0x89, 0xdf, 0xe8, 0x21, 0xff, 0xff, 0xff, 0x84, 0xc0, 0x74, 0x0f, 0x48,
    0x89, 0xdf, 0xe8, 0x65, 0xff, 0xff, 0xff, 0x84, 0xc0, 0x74, 0x03, 0xff,
    0x43, 0x0c, 0x5b, 0xc3,
};

std::vector<std::pair<va_t, std::string>> readFunctions() {
  return {{Base + 0x000, "reads_int"}, {Base + 0x010, "summed"},
          {Base + 0x020, "tested"},    {Base + 0x030, "stored"},
          {Base + 0x040, "number"},    {Base + 0x050, "checks"},
          {Base + 0x070, "passes"},    {Base + 0x080, "passed"},
          {Base + 0x090, "either"},    {Base + 0x0a0, "truth"},
          {Base + 0x0b0, "first"},     {Base + 0x0c0, "second"},
          {Base + 0x0d0, "third"},     {Base + 0x0e0, "itself"},
          {Base + 0x100, "sometimes"}, {Base + 0x110, "copies"},
          {Base + 0x120, "uses"}};
}

BinaryImage image(SourceLanguageRuntime Runtime,
                  llvm::ArrayRef<uint8_t> Bytes = Code) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.ExceptionMetadata.Runtime.Runtime = Runtime;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.begin(), Bytes.end());
  return Image;
}

std::string text(SourceLanguageRuntime Runtime = SourceLanguageRuntime::C) {
  return fasttest::decompile(image(Runtime), functions());
}

std::string readText() {
  return fasttest::decompile(image(SourceLanguageRuntime::C, ReadCode),
                             readFunctions());
}

/// Expects the heading of \p Name to start with \p Type.
void expectReturns(const std::string &Text, const std::string &Name,
                   const std::string &Type) {
  const std::string Function = functionText(Text, Name);
  EXPECT_TRUE(Function.starts_with(Type + " " + Name + "(")) << Function;
}

// What a function computes or reads says how much it returns, though a
// caller copies the whole register the result is in.
TEST(FastResultBytes, AValueOfTheFunctionsOwnSaysIt) {
  const std::string Text = text();
  EXPECT_NE(functionText(Text, "uses").find("reads_int("), std::string::npos);
  expectReturns(Text, "reads_int", "uint32_t");
  expectReturns(Text, "reads_wide", "uint64_t");
  // The rest of the register holds what the shift left there.
  expectReturns(Text, "masks", "uint8_t");
}

// A constant is of any type: callers say of which, and an int is the most
// common one where none does.
TEST(FastResultBytes, CallersSayItOfAConstant) {
  const std::string Text = text();
  expectReturns(Text, "code", "uint32_t");
  expectReturns(Text, "null", "uint64_t");
  // An address computed of the whole register for its low half says the half,
  // and what a test of it finds of the parity of its low byte says nothing.
  const std::string Read = readText();
  expectReturns(Read, "summed", "uint32_t");
  expectReturns(Read, "tested", "uint32_t");
  // Nor does one read it that writes the low byte over the rest.
  expectReturns(Read, "stored", "uint8_t");
  // No int holds this one, whoever reads it.
  expectReturns(Read, "number", "uint64_t");
}

// C widens a truth value to an int, and a byte. A language with narrower
// types of its own returns the byte it read as one. A caller that tests the
// low byte alone says so in either.
TEST(FastResultBytes, AWidenedByteIsWhatTheLanguageReturns) {
  const std::string C = text();
  expectReturns(C, "truth", "uint32_t");
  expectReturns(C, "byte", "uint32_t");
  expectReturns(C, "flag", "uint8_t");
  const std::string Cxx = text(SourceLanguageRuntime::CxxItanium);
  expectReturns(Cxx, "truth", "uint32_t");
  expectReturns(Cxx, "byte", "uint8_t");
  expectReturns(Cxx, "flag", "uint8_t");
}

// A function that hands back what another returned returns as much. Two that
// hand back each other's return what their own constants say.
TEST(FastResultBytes, WhatIsHandedBackIsAsWideAsItWas) {
  const std::string Text = text();
  expectReturns(Text, "hands", "uint32_t");
  expectReturns(Text, "even", "uint32_t");
  expectReturns(Text, "odd", "uint32_t");
  const std::string Read = readText();
  // So does one that looked at the result before.
  expectReturns(Read, "checks", "uint32_t");
  // What it hands back of a call of itself is no other result.
  expectReturns(Read, "itself", "uint32_t");
}

// What callers read of a function's result is read of the one it hands back,
// but for a function that returns what it does whoever calls it. And one that
// hands back either of two results returns no more than is read of it.
TEST(FastResultBytes, CallersSayItOfWhatIsHandedBack) {
  const std::string Read = readText();
  expectReturns(Read, "passes", "uint64_t");
  expectReturns(Read, "passed", "uint64_t");
  expectReturns(Read, "second", "uint32_t");
  expectReturns(Read, "third", "uint32_t");
  expectReturns(Read, "either", "uint8_t");
}

// Nothing is known of what a call through a pointer returned. A zero beside
// it may be a null pointer; any other number is none.
TEST(FastResultBytes, AZeroBesideAnUnknownResultMayBeAPointer) {
  const std::string Text = text();
  expectReturns(Text, "asks", "uint64_t");
  expectReturns(Text, "fails", "uint32_t");
}

// A function read alone has the text of the whole image where its own code
// says all of its heading, and none where its callers do.
TEST(FastResultBytes, AFunctionReadAloneIsNotGivenWhatItsCallersDecide) {
  const auto Alone = [](llvm::ArrayRef<uint8_t> Bytes, const auto &Listed) {
    const BinaryImage Image = image(SourceLanguageRuntime::C, Bytes);
    fast::FastDecompileOutput Whole;
    if (llvm::Error Failure =
            fast::fastDecompileFunctions(Image, Listed, Whole))
      return llvm::toString(std::move(Failure));
    std::string Names;
    for (size_t I = 0; I < Listed.size(); ++I) {
      auto Single = fast::fastDecompileIndependentFunction(Image, Listed,
                                                           Listed[I].first);
      if (!Single)
        return llvm::toString(Single.takeError());
      if (!*Single)
        continue;
      Names += Listed[I].second + " ";
      EXPECT_EQ((**Single).Text, Whole.Functions[I].Text) << Listed[I].second;
    }
    return Names;
  };
  EXPECT_EQ(Alone(Code, functions()), "reads_int reads_wide ");
  // Nor one whether it returns anything at all.
  EXPECT_EQ(Alone(ReadCode, readFunctions()), "reads_int number ");
}

// A page of an AArch64 function is read with those it calls. It has the text
// of the whole image, or there is none where its callers decide whether it
// returns anything: `forwards` leaves what a callee returned, and `middle`
// hands back what one stated to return nothing left. Others may ask for what
// `shared`, `offered` and `asks` return, and so what these hand back is a
// result of the one it comes from too.
TEST(FastResultBytes, APageReadWithItsCalleesLeavesItsCallersTheirSay) {
  constexpr uint32_t Words[] = {
      0xa9bf7bfd, // 0x00 forwards: stp x29, x30, [sp, #-16]!
      0x94000003, //   bl reads
      0xa8c17bfd, //   ldp x29, x30, [sp], #16
      0xd65f03c0, //   ret
      0xb9400000, // 0x10 reads: ldr w0, [x0]
      0xd65f03c0, //   ret
      0xb4000040, // 0x18 shared: cbz x0, 1f
      0x14000003, //   b middle
      0xd2c00020, //   1: mov x0, #0x100000000
      0xd65f03c0, //   ret
      0xb4000041, // 0x28 middle: cbz x1, 1f
      0x14000003, //   b nothing
      0x11000460, //   1: add w0, w3, #1
      0xd65f03c0, //   ret
      0x528000a0, // 0x38 nothing: mov w0, #5
      0xb9000040, //   str w0, [x2]
      0xd65f03c0, //   ret
      0xa9bf7bfd, // 0x44 drives: stp x29, x30, [sp, #-16]!
      0x97ffffee, //   bl forwards
      0x52800000, //   mov w0, #0
      0xa8c17bfd, //   ldp x29, x30, [sp], #16
      0xd65f03c0, //   ret
      0xa9bf7bfd, // 0x58 offered: stp x29, x30, [sp, #-16]!
      0x94000003, //   bl relays
      0xa8c17bfd, //   ldp x29, x30, [sp], #16
      0xd65f03c0, //   ret
      0xa9bf7bfd, // 0x68 relays: stp x29, x30, [sp, #-16]!
      0x97ffffe9, //   bl reads
      0xa8c17bfd, //   ldp x29, x30, [sp], #16
      0xd65f03c0, //   ret
      0xa9bf4ffe, // 0x78 asks: stp x30, x19, [sp, #-16]!
      0xaa0003f3, //   mov x19, x0
      0x97ffffe4, //   bl reads
      0x34000040, //   cbz w0, 1f
      0xb900027f, //   str wzr, [x19]
      0xa8c14ffe, //   1: ldp x30, x19, [sp], #16
      0xd65f03c0, //   ret
  };
  std::vector<uint8_t> Bytes;
  for (const uint32_t Word : Words)
    for (unsigned K = 0; K < sizeof(Word); ++K)
      Bytes.push_back(static_cast<uint8_t>(Word >> (8 * K)));
  BinaryImage Image = image(SourceLanguageRuntime::C, Bytes);
  Image.Arch = Arch::AArch64;
  Image.Exports.push_back({"shared", 0, Base + 0x18, false});
  Image.Exports.push_back({"offered", 0, Base + 0x58, false});
  Image.Exports.push_back({"asks", 0, Base + 0x78, false});
  const std::vector<std::pair<va_t, std::string>> Listed = {
      {Base + 0x00, "forwards"}, {Base + 0x10, "reads"},
      {Base + 0x18, "shared"},   {Base + 0x28, "middle"},
      {Base + 0x38, "nothing"},  {Base + 0x44, "drives"},
      {Base + 0x58, "offered"},  {Base + 0x68, "relays"},
      {Base + 0x78, "asks"}};
  fast::StatedFunctions Stated;
  Stated.add(Base + 0x38,
             {.Returns = fast::StatedFunction::Result::Nothing,
              .ResultBytes = 0,
              .Variadic = false,
              .Arguments = {{.In = fast::StatedArgument::Place::IntegerRegister,
                             .Bytes = 8,
                             .At = 16,
                             .Name = {}}}});
  fast::FastViewPages Whole;
  if (llvm::Error Failure = Whole.read(Image, Listed, nullptr, &Stated))
    FAIL() << llvm::toString(std::move(Failure));
  const auto &Texts = Whole.Output.Functions;
  EXPECT_NE(Texts[0].Text.find("void forwards("), std::string::npos)
      << Texts[0].Text;
  const fast::FastViewReader Reader(Image, Listed, &Stated);
  std::string Read;
  for (size_t I = 0; I < Listed.size(); ++I) {
    auto Page = Reader.read(Listed[I].first);
    ASSERT_TRUE(static_cast<bool>(Page)) << llvm::toString(Page.takeError());
    if (!*Page)
      continue;
    Read += Listed[I].second + " ";
    EXPECT_EQ((**Page).Text, Texts[I].Text) << Listed[I].second;
  }
  EXPECT_EQ(Read, "reads shared offered asks ");
}

} // namespace
