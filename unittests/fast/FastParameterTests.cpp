//===- FastParameterTests.cpp - What a function says of its parameters ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast route follows an argument a function keeps in its frame: what
/// the function reads through the slot, copies from it and passes on from it
/// is said of the parameter, in its own heading and to its callers.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Base = 0x401000;

// System V x86-64 functions, each on a boundary of 16 bytes. What starts with
// "calls_" only jumps to the function its name says.
//
//   reads:      push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//               test %esi, %esi; je 1f; mov -8(%rbp), %rax;
//               movzbl (%rax), %eax; pop %rbp; ret;
//               1: xor %eax, %eax; pop %rbp; ret
//   nothing:    ret
//   hands:      push %rbp; mov %rsp, %rbp; sub $16, %rsp;
//               mov %rdi, -8(%rbp); mov %esi, -12(%rbp);
//               cmpl $7, -12(%rbp); jne 1f; call nothing;
//               1: mov -12(%rbp), %esi; mov -8(%rbp), %rdi; call reads;
//               leave; ret
//   again:      as hands, with $9 and a call of hands
//   walks:      push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp); jmp 2f;
//               1: addq $1, -8(%rbp); 2: mov -8(%rbp), %rax;
//               movzbl (%rax), %eax; test %al, %al; jne 1b;
//               mov -8(%rbp), %rax; pop %rbp; ret
//   copies:     push %rbp; mov %rsp, %rbp; mov %rdi, -24(%rbp);
//               test %esi, %esi; je 1f; mov -24(%rbp), %rax;
//               mov %rax, -8(%rbp); jmp 2f; 1: mov -24(%rbp), %rax;
//               mov %rax, -8(%rbp); 2: mov -8(%rbp), %rax;
//               movzbl (%rax), %eax; pop %rbp; ret
//   replaces:   push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//               mov %rdx, -16(%rbp); test %esi, %esi; je 1f;
//               mov -8(%rbp), %rax; mov %rax, -24(%rbp);
//               1: mov -16(%rbp), %rax; mov %rax, -8(%rbp); jmp 2f;
//               2: mov -8(%rbp), %rax; movzbl (%rax), %eax; pop %rbp; ret
//   sometimes:  push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//               mov %rdx, -16(%rbp); test %esi, %esi; je 1f;
//               mov -16(%rbp), %rax; mov 8(%rax), %rax; mov %rax, -8(%rbp);
//               1: mov -8(%rbp), %rax; movzbl (%rax), %eax; pop %rbp; ret
//   overwrites: push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//               movl $0, -4(%rbp); test %esi, %esi; je 1f;
//               mov -8(%rbp), %rax; movzbl (%rax), %eax; pop %rbp; ret;
//               1: xor %eax, %eax; pop %rbp; ret
//   either:     push %rbp; mov %rsp, %rbp; mov %rdi, -16(%rbp);
//               mov %rdx, -24(%rbp); test %esi, %esi; je 1f;
//               mov -16(%rbp), %rax; mov %rax, -8(%rbp); jmp 2f;
//               1: mov -24(%rbp), %rax; mov %rax, -8(%rbp);
//               2: mov -8(%rbp), %rax; movzbl (%rax), %eax; pop %rbp; ret
//   spills:     sub $24, %rsp; cmp $7, %esi; jne 1f; mov %rdi, 8(%rsp);
//               call nothing; mov 8(%rsp), %rdi; add $24, %rsp; jmp reads;
//               1: add $24, %rsp; xor %eax, %eax; ret
//   swaps:      push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//               mov %rsi, -8(%rbp); test %edx, %edx; je 1f;
//               mov -8(%rbp), %rax; movzbl (%rax), %eax; pop %rbp; ret;
//               1: xor %eax, %eax; pop %rbp; ret
//   around:     push %rbp; mov %rsp, %rbp; mov %rdi, -24(%rbp);
//               movq $0, -8(%rbp); jmp 3f; 1: cmpq $0, -8(%rbp); je 2f;
//               mov -8(%rbp), %rax; movzbl (%rax), %eax; test %al, %al;
//               je 4f; 2: mov -24(%rbp), %rax; mov %rax, -8(%rbp);
//               sub $1, %esi; 3: test %esi, %esi; jne 1b; 4: pop %rbp; ret
//   reuses:     mov 8(%rsp), %rax; movzbl (%rax), %eax; test %al, %al;
//               je 1f; mov %rdi, 8(%rsp); jmp nothing; 1: ret
//   apart:      push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//               test %edx, %edx; je 2f; test %ecx, %ecx; je 2f;
//               mov %rsi, -8(%rbp); test %r8d, %r8d; je 1f; call nothing;
//               1: mov -8(%rbp), %rax; movzbl (%rax), %eax; pop %rbp; ret;
//               2: mov -8(%rbp), %rax; mov 8(%rax), %eax; pop %rbp; ret
//   indexed:    push %rbp; mov %rsp, %rbp; mov %rdi, -8(%rbp);
//               mov %esi, -12(%rbp); test %edx, %edx; je 1f;
//               movslq -12(%rbp), %rcx; mov -8(%rbp), %rax;
//               movzbl (%rax,%rcx), %eax; pop %rbp; ret;
//               1: xor %eax, %eax; pop %rbp; ret
constexpr uint8_t Code[] = {
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8, 0x85, 0xf6, 0x74, 0x09,
    0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x31, 0xc0, 0x5d,
    0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc3, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0x7d, 0xf8,
    0x89, 0x75, 0xf4, 0x83, 0x7d, 0xf4, 0x07, 0x75, 0x05, 0xe8, 0xd6, 0xff,
    0xff, 0xff, 0x8b, 0x75, 0xf4, 0x48, 0x8b, 0x7d, 0xf8, 0xe8, 0xaa, 0xff,
    0xff, 0xff, 0xc9, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x48, 0x89, 0x7d, 0xf8,
    0x89, 0x75, 0xf4, 0x83, 0x7d, 0xf4, 0x09, 0x75, 0x05, 0xe8, 0xa6, 0xff,
    0xff, 0xff, 0x8b, 0x75, 0xf4, 0x48, 0x8b, 0x7d, 0xf8, 0xe8, 0xaa, 0xff,
    0xff, 0xff, 0xc9, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8, 0xeb, 0x05, 0x48, 0x83,
    0x45, 0xf8, 0x01, 0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x00, 0x84, 0xc0,
    0x75, 0xf0, 0x48, 0x8b, 0x45, 0xf8, 0x5d, 0xc3, 0xe9, 0xdb, 0xff, 0xff,
    0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xe8, 0x85, 0xf6, 0x74, 0x0a,
    0x48, 0x8b, 0x45, 0xe8, 0x48, 0x89, 0x45, 0xf8, 0xeb, 0x08, 0x48, 0x8b,
    0x45, 0xe8, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6,
    0x00, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xe9, 0xcb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8,
    0x48, 0x89, 0x55, 0xf0, 0x85, 0xf6, 0x74, 0x08, 0x48, 0x8b, 0x45, 0xf8,
    0x48, 0x89, 0x45, 0xe8, 0x48, 0x8b, 0x45, 0xf0, 0x48, 0x89, 0x45, 0xf8,
    0xeb, 0x00, 0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x90,
    0x90, 0x90, 0x90, 0x90, 0xe9, 0xcb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
    0x48, 0x89, 0x7d, 0xf8, 0x48, 0x89, 0x55, 0xf0, 0x85, 0xf6, 0x74, 0x0c,
    0x48, 0x8b, 0x45, 0xf0, 0x48, 0x8b, 0x40, 0x08, 0x48, 0x89, 0x45, 0xf8,
    0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xe9, 0xcb, 0xff, 0xff,
    0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8, 0xc7, 0x45, 0xfc, 0x00,
    0x00, 0x00, 0x00, 0x85, 0xf6, 0x74, 0x09, 0x48, 0x8b, 0x45, 0xf8, 0x0f,
    0xb6, 0x00, 0x5d, 0xc3, 0x31, 0xc0, 0x5d, 0xc3, 0xe9, 0xdb, 0xff, 0xff,
    0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf0, 0x48, 0x89, 0x55, 0xe8,
    0x85, 0xf6, 0x74, 0x0a, 0x48, 0x8b, 0x45, 0xf0, 0x48, 0x89, 0x45, 0xf8,
    0xeb, 0x08, 0x48, 0x8b, 0x45, 0xe8, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x8b,
    0x45, 0xf8, 0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xe9, 0xcb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x18, 0x83, 0xfe, 0x07, 0x75,
    0x18, 0x48, 0x89, 0x7c, 0x24, 0x08, 0xe8, 0x1d, 0xfe, 0xff, 0xff, 0x48,
    0x8b, 0x7c, 0x24, 0x08, 0x48, 0x83, 0xc4, 0x18, 0xe9, 0xef, 0xfd, 0xff,
    0xff, 0x48, 0x83, 0xc4, 0x18, 0x31, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0xe9, 0xcb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
    0x48, 0x89, 0x7d, 0xf8, 0x48, 0x89, 0x75, 0xf8, 0x85, 0xd2, 0x74, 0x09,
    0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x31, 0xc0, 0x5d,
    0xc3, 0x90, 0x90, 0x90, 0xe9, 0xdb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
    0x48, 0x89, 0x7d, 0xe8, 0x48, 0xc7, 0x45, 0xf8, 0x00, 0x00, 0x00, 0x00,
    0xeb, 0x1d, 0x48, 0x83, 0x7d, 0xf8, 0x00, 0x74, 0x0b, 0x48, 0x8b, 0x45,
    0xf8, 0x0f, 0xb6, 0x00, 0x84, 0xc0, 0x74, 0x0f, 0x48, 0x8b, 0x45, 0xe8,
    0x48, 0x89, 0x45, 0xf8, 0x83, 0xee, 0x01, 0x85, 0xf6, 0x75, 0xdf, 0x5d,
    0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xe9, 0xbb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x48, 0x8b, 0x44, 0x24, 0x08, 0x0f, 0xb6, 0x00,
    0x84, 0xc0, 0x74, 0x0a, 0x48, 0x89, 0x7c, 0x24, 0x08, 0xe9, 0x5a, 0xfd,
    0xff, 0xff, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0xe9, 0xdb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0x7d, 0xf8,
    0x85, 0xd2, 0x74, 0x1b, 0x85, 0xc9, 0x74, 0x17, 0x48, 0x89, 0x75, 0xf8,
    0x45, 0x85, 0xc0, 0x74, 0x05, 0xe8, 0x22, 0xfd, 0xff, 0xff, 0x48, 0x8b,
    0x45, 0xf8, 0x0f, 0xb6, 0x00, 0x5d, 0xc3, 0x48, 0x8b, 0x45, 0xf8, 0x8b,
    0x40, 0x08, 0x5d, 0xc3, 0xe9, 0xcb, 0xff, 0xff, 0xff, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
    0x48, 0x89, 0x7d, 0xf8, 0x89, 0x75, 0xf4, 0x85, 0xd2, 0x74, 0x0e, 0x48,
    0x63, 0x4d, 0xf4, 0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x04, 0x08, 0x5d,
    0xc3, 0x31, 0xc0, 0x5d, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xe9, 0xcb, 0xff, 0xff,
    0xff,
};

const std::vector<std::pair<va_t, std::string>> Listed = {
    {Base + 0x0, "reads"},        {Base + 0x20, "nothing"},
    {Base + 0x30, "hands"},       {Base + 0x60, "again"},
    {Base + 0x90, "walks"},       {Base + 0xb0, "calls_walks"},
    {Base + 0xc0, "copies"},      {Base + 0xf0, "calls_copies"},
    {Base + 0x100, "replaces"},   {Base + 0x130, "calls_replaces"},
    {Base + 0x140, "sometimes"},  {Base + 0x170, "calls_sometimes"},
    {Base + 0x180, "overwrites"}, {Base + 0x1a0, "calls_overwrites"},
    {Base + 0x1b0, "either"},     {Base + 0x1e0, "calls_either"},
    {Base + 0x1f0, "spills"},     {Base + 0x220, "calls_spills"},
    {Base + 0x230, "swaps"},      {Base + 0x250, "calls_swaps"},
    {Base + 0x260, "around"},     {Base + 0x2a0, "calls_around"},
    {Base + 0x2b0, "reuses"},     {Base + 0x2d0, "calls_reuses"},
    {Base + 0x2e0, "apart"},      {Base + 0x310, "calls_apart"},
    {Base + 0x320, "indexed"},    {Base + 0x350, "calls_indexed"},
};

void mapCode(BinaryImage &Image, llvm::ArrayRef<uint8_t> Bytes,
             Arch Machine = Arch::X64) {
  Image.Arch = Machine;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.begin(), Bytes.end());
  static constexpr uint8_t Slots[16] = {};
  fasttest::mapBytes(Image, ".got", Base + 0x2000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  fasttest::bindImport(Image, "free", Base + 0x2000);
  fasttest::bindImport(Image, "strlen", Base + 0x2008);
}

std::string
decompileCode(llvm::ArrayRef<uint8_t> Bytes,
              const std::vector<std::pair<va_t, std::string>> &Functions,
              Arch Machine = Arch::X64) {
  BinaryImage Image;
  mapCode(Image, Bytes, Machine);
  return fasttest::decompile(Image, Functions);
}

std::string
decompileListed(const std::vector<std::pair<va_t, std::string>> &Functions) {
  return decompileCode(Code, Functions);
}

/// The type the heading of \p Name gives its parameter at \p Position.
std::string parameterType(const std::string &Text, const std::string &Name,
                          unsigned Position = 0) {
  const std::string Function = functionText(Text, Name);
  const llvm::StringRef Heading = llvm::StringRef(Function).split('\n').first;
  llvm::SmallVector<llvm::StringRef, 8> Parameters;
  Heading.split('(').second.rsplit(')').first.split(Parameters, ", ");
  if (Position >= Parameters.size())
    return "no parameter of " + Name;
  const llvm::StringRef Parameter = Parameters[Position].split("/*").first;
  const size_t Star = Parameter.rfind('*');
  return (Star != llvm::StringRef::npos ? Parameter.take_front(Star + 1)
                                        : Parameter.split(' ').first)
      .str();
}

} // namespace

// What a later block reads through the slot, or passes on from it, the
// function does with its parameter, through any number of functions.
TEST(FastParameters, AnArgumentReadBackFromTheFrameIsTheParameter) {
  const std::string Text = decompileListed(Listed);
  for (const char *Name : {"reads", "hands", "again"})
    EXPECT_EQ(parameterType(Text, Name), "uint8_t *") << Name << '\n' << Text;
  // Moved in its slot it is the pointer still.
  EXPECT_EQ(parameterType(Text, "calls_walks"), "uint8_t *") << Text;
  // Kept there across a call and put back in the register.
  EXPECT_EQ(parameterType(Text, "calls_spills"), "uint8_t *") << Text;
  // A byte as many on as another slot says.
  EXPECT_EQ(parameterType(Text, "calls_indexed"), "uint8_t *") << Text;
}

// Code compiled without optimization gives its other variables the parameter
// from its slot: what is read through one of them is read through it.
TEST(FastParameters, ACopyInAnotherSlotIsTheParameterThere) {
  const std::string Text = decompileListed(Listed);
  EXPECT_EQ(parameterType(Text, "copies"), "uint8_t *") << Text;
  EXPECT_EQ(parameterType(Text, "calls_copies"), "uint8_t *") << Text;
  // Given it at the end of a loop, the variable holds it from the second time
  // around.
  EXPECT_EQ(parameterType(Text, "around"), "uint8_t *") << Text;
  EXPECT_EQ(parameterType(Text, "calls_around"), "uint8_t *") << Text;
  // A variable given one of two parameters says nothing of either.
  EXPECT_EQ(parameterType(Text, "calls_either"), "uint64_t") << Text;
}

// A slot given another value holds the argument on no path from there.
TEST(FastParameters, ASlotGivenAnotherValueHoldsNoArgument) {
  const std::string Text = decompileListed(Listed);
  EXPECT_EQ(parameterType(Text, "calls_replaces"), "uint64_t") << Text;
  // Nor does what the caller passed there before.
  EXPECT_EQ(parameterType(Text, "reuses"), "uint64_t") << Text;
  // Half of it replaced leaves no argument either.
  EXPECT_EQ(parameterType(Text, "overwrites"), "uint64_t") << Text;
  EXPECT_EQ(parameterType(Text, "calls_overwrites"), "uint64_t") << Text;
  // Replaced on one path it is still read on the other.
  EXPECT_EQ(parameterType(Text, "calls_sometimes"), "uint8_t *") << Text;
  // Replaced by another argument it holds that one, and where it may hold
  // either of two it says nothing of them.
  EXPECT_EQ(parameterType(Text, "calls_swaps"), "uint64_t") << Text;
  EXPECT_EQ(parameterType(Text, "calls_swaps", 1), "uint8_t *") << Text;
  // Each of two blocks reads the one the slot holds there.
  EXPECT_EQ(parameterType(Text, "calls_apart"), "void *") << Text;
  EXPECT_EQ(parameterType(Text, "calls_apart", 1), "uint8_t *") << Text;
  for (const char *Name : {"either", "calls_either"}) {
    EXPECT_EQ(parameterType(Text, Name), "uint64_t") << Text;
    EXPECT_EQ(parameterType(Text, Name, 2), "uint64_t") << Text;
  }
}

// So does the word a stack parameter of 64-bit Windows is passed in, which
// lies above the room the caller keeps for the registers it passes.
TEST(FastParameters, AStackParametersWordHoldsAnArgumentOnlyOnceItIsStored) {
  constexpr uint8_t Bytes[] = {
      0x48, 0x8b, 0x44, 0x24, 0x28, // reuses: mov rax, [rsp+0x28]
      0x0f, 0xb6, 0x00,             //   movzx eax, byte [rax]
      0x84, 0xc0,                   //   test al, al
      0x74, 0x07,                   //   je 1f
      0x48, 0x89, 0x4c, 0x24, 0x28, //   mov [rsp+0x28], rcx
      0xeb, 0x0d,                   //   jmp nothing
      0xc3,                         // 1: ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc, //
      0xcc, 0xcc,                   //
      0xc3,                         // nothing: ret
  };
  BinaryImage Image;
  mapCode(Image, Bytes);
  Image.Format = BinaryFormat::COFF;
  const std::string Text =
      fasttest::decompile(Image, {{Base, "reuses"}, {Base + 0x20, "nothing"}});
  EXPECT_EQ(parameterType(Text, "reuses"), "uint64_t") << Text;
}

// What a function tells its callers does not depend on which are written.
TEST(FastParameters, OneFunctionsPageReadsAsTheWholeListing) {
  const std::string Text = decompileListed(Listed);
  std::vector<std::pair<va_t, std::string>> Reversed(Listed.rbegin(),
                                                     Listed.rend());
  const std::string Again = decompileListed(Reversed);
  for (const auto &[Entry, Name] : Listed)
    EXPECT_EQ(functionText(Text, Name), functionText(Again, Name)) << Name;
  // A page read with no more than the functions it depends on is the same
  // text: those of its callees on AArch64, and elsewhere none.
  using Functions = std::vector<std::pair<va_t, std::string>>;
  const auto Pages = [](llvm::ArrayRef<uint8_t> Bytes, const Functions &All,
                        Arch Machine) {
    BinaryImage Image;
    mapCode(Image, Bytes, Machine);
    const std::string Whole = fasttest::decompile(Image, All);
    const fast::FastViewReader Reader(Image, All);
    std::string Read;
    for (const auto &[Entry, Name] : All) {
      auto Page = Reader.read(Entry);
      if (!Page) {
        ADD_FAILURE() << Name << ": " << llvm::toString(Page.takeError());
        continue;
      }
      if (!*Page)
        continue;
      Read += Name + " ";
      EXPECT_EQ(functionText((*Page)->Text, Name), functionText(Whole, Name))
          << Name;
    }
    return Read;
  };
  EXPECT_EQ(Pages(Code, Listed, Arch::X64),
            "reads walks copies replaces sometimes overwrites either swaps "
            "indexed ");
}
