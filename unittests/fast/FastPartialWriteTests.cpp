//===- FastPartialWriteTests.cpp - Writes of a register's low bytes ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast decompile route takes a write of a register's low bytes for:
/// the whole value, where the register merely still held the other bytes and
/// the convention leaves them unspecified, as in an argument or a result of
/// one byte; or a change of the value the register holds.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <string>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Base = 0x140000000;

// Win64 functions, each on a boundary of 16 bytes:
//
//   0x00 passes_byte:   movb $1, %r8b; movl $2, %edx; jmp takes
//   0x10 passes_either: test %rcx, %rcx; je 1f; movb $1, %dl; jmp takes;
//                       1: xorb %dl, %dl; jmp takes
//   0x30 passes_joined: subq $0x28, %rsp; test %rcx, %rcx; je 1f;
//                       movb $1, %dl; jmp 2f; 1: movb $3, %dl;
//                       2: call takes; addq $0x28, %rsp; ret
//   0x50 passes_test:   leaq 8(%rcx), %rdx; cmpq $0, (%rdx); setne %dl;
//                       jmp takes
//   0x60 passes_tagged: orb $1, %cl; jmp takes
//   0x70 passes_built:  movl %edx, %ecx; movb $1, %cl; jmp takes
//   0x80 says_yes:      movb $1, %al; ret
//   0x90 says_either:   subq $0x28, %rsp; test %rcx, %rcx; je 1f; call takes;
//                       test %eax, %eax; setne %al; addq $0x28, %rsp; ret;
//                       1: xorb %al, %al; addq $0x28, %rsp; ret
//   0xb0 says_built:    xorl %eax, %eax; cmpq $5, %rcx; setl %al; ret
//   0xc0 says_word:     movq %rcx, %rax; test %rdx, %rdx; je 1f;
//                       orb $1, %al; 1: ret
//   0xd0 reads_later:   movq (%rcx), %rax; test %rax, %rax; setne %al;
//                       test %rdx, %rdx; je 1f; movq $0, (%rcx);
//                       1: movb %al, 8(%rcx); ret
//   0xf0 gathers:       xorl %eax, %eax; 1: shll $8, %eax; movb (%rcx), %al;
//                       incq %rcx; decl %edx; jne 1b; ret
//   0x100 takes:        movq %rdx, (%rcx); movq %r8, 8(%rcx); ret
constexpr uint8_t Code[] = {
    0x41, 0xb0, 0x01, 0xba, 0x02, 0x00, 0x00, 0x00, 0xe9, 0xf3, 0x00, 0x00,
    0x00, 0xcc, 0xcc, 0xcc, 0x48, 0x85, 0xc9, 0x74, 0x07, 0xb2, 0x01, 0xe9,
    0xe4, 0x00, 0x00, 0x00, 0x30, 0xd2, 0xe9, 0xdd, 0x00, 0x00, 0x00, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x28, 0x48, 0x85, 0xc9, 0x74, 0x04, 0xb2, 0x01, 0xeb,
    0x02, 0xb2, 0x03, 0xe8, 0xbc, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x28,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8d, 0x51, 0x08,
    0x48, 0x83, 0x3a, 0x00, 0x0f, 0x95, 0xc2, 0xe9, 0xa0, 0x00, 0x00, 0x00,
    0x80, 0xc9, 0x01, 0xe9, 0x98, 0x00, 0x00, 0x00, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x89, 0xd1, 0xb1, 0x01, 0xe9, 0x87, 0x00, 0x00,
    0x00, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xb0, 0x01, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x28, 0x48, 0x85, 0xc9, 0x74, 0x0f, 0xe8, 0x62, 0x00,
    0x00, 0x00, 0x85, 0xc0, 0x0f, 0x95, 0xc0, 0x48, 0x83, 0xc4, 0x28, 0xc3,
    0x30, 0xc0, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0xcc, 0x31, 0xc0, 0x48, 0x83,
    0xf9, 0x05, 0x0f, 0x9c, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x89, 0xc8, 0x48, 0x85, 0xd2, 0x74, 0x02, 0x0c, 0x01, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x01, 0x48, 0x85, 0xc0, 0x0f, 0x95,
    0xc0, 0x48, 0x85, 0xd2, 0x74, 0x07, 0x48, 0xc7, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x88, 0x41, 0x08, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x31, 0xc0, 0xc1, 0xe0, 0x08, 0x8a, 0x01, 0x48, 0xff, 0xc1, 0xff, 0xca,
    0x75, 0xf4, 0xc3, 0xcc, 0x48, 0x89, 0x11, 0x4c, 0x89, 0x41, 0x08, 0xc3,
};

std::string text(BinaryFormat Format) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base;
  Image.Entry = Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::setFormat(Image, Format);
  return fasttest::decompile(Image, {{Base + 0x1000, "passes_byte"},
                                     {Base + 0x1010, "passes_either"},
                                     {Base + 0x1030, "passes_joined"},
                                     {Base + 0x1050, "passes_test"},
                                     {Base + 0x1060, "passes_tagged"},
                                     {Base + 0x1070, "passes_built"},
                                     {Base + 0x1080, "says_yes"},
                                     {Base + 0x1090, "says_either"},
                                     {Base + 0x10b0, "says_built"},
                                     {Base + 0x10c0, "says_word"},
                                     {Base + 0x10d0, "reads_later"},
                                     {Base + 0x10f0, "gathers"},
                                     {Base + 0x1100, "takes"}});
}

void expectHas(const std::string &Text, const char *Name,
               std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(Text, Name);
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part << "\n"
        << Function;
}

void expectHasNo(const std::string &Text, const char *Name,
                 std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(Text, Name);
  ASSERT_FALSE(Function.empty()) << Name;
  for (const char *Part : Parts)
    EXPECT_EQ(Function.find(Part), std::string::npos)
        << "unwanted: " << Part << "\n"
        << Function;
}

// Win64 leaves the rest of a narrow argument's register unspecified, and a
// compiler sets only the byte. The byte is the argument, though the function
// called reads the whole register: what the register held before is no
// argument of the caller either.
TEST(FastPartialWrite, AByteWrittenIsTheWholeArgument) {
  const std::string Text = text(BinaryFormat::COFF);
  expectHas(Text, "passes_byte",
            {"passes_byte(void *rcx)", "return takes(rcx, 2, 1);"});
  expectHas(Text, "passes_either",
            {"return takes(rcx, 0, r8);", "return takes(rcx, 1, r8);"});
  // An address the register held was read before the truth value replaced it.
  expectHas(Text, "passes_test",
            {"return takes(rcx, *(uint64_t *)(rcx + 8) != 0, r8);"});
  for (const char *Name : {"passes_byte", "passes_either", "passes_test"})
    expectHasNo(Text, Name, {"0xffffffffffffff00"});
}

// So is a byte that each of the ways to one call set.
TEST(FastPartialWrite, AByteSetOnEachWayToACallIsTheWholeArgument) {
  const std::string Text = text(BinaryFormat::COFF);
  expectHas(Text, "passes_joined",
            {"rdx = rcx == 0 ? 3 : 1;", "takes(rcx, rdx, r8);"});
  expectHasNo(Text, "passes_joined", {"0xffffffffffffff00"});
}

// Some bits of a value changed in place leave the rest of it as it is, and a
// byte written over a value nothing has read yet completes it: both pass all
// of the register.
TEST(FastPartialWrite, AByteThatCompletesAValueKeepsTheRest) {
  const std::string Text = text(BinaryFormat::COFF);
  expectHas(Text, "passes_tagged",
            {"(rcx & 0xffffffffffffff00) | ((uint8_t)rcx | 1)"});
  expectHas(Text, "passes_built", {"((uint32_t)rdx & 0xffffffffffffff00) | 1"});
  expectHas(Text, "says_word",
            {"uint64_t says_word(uint64_t rcx, uint64_t rdx)",
             "return (rax & 0xffffffffffffff00) | ((uint8_t)rax | 1);",
             "return rax;"});
}

// The System V convention has a caller extend a narrow argument to four
// bytes, so what the register held is shown as part of it.
TEST(FastPartialWrite, AnExtendedArgumentKeepsWhatTheRegisterHeld) {
  const std::string Text = text(BinaryFormat::ELF);
  expectHas(Text, "passes_byte", {"(r8 & 0xffffffffffffff00) | 1"});
  expectHas(
      Text, "passes_joined",
      {"(rdx & 0xffffffffffffff00) | 3", "(rdx & 0xffffffffffffff00) | 1"});
}

// A function that writes only the low byte of the result register on some way
// to a return returns that byte. One that writes the register whole, then its
// low byte, returns more.
TEST(FastPartialWrite, AResultIsAsWideAsTheBytesWritten) {
  for (const BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF}) {
    const std::string Text = text(Format);
    expectHas(Text, "says_yes", {"uint8_t says_yes()", "return 1;"});
    expectHas(Text, "says_either", {"uint8_t says_either(", "return 0;"});
    expectHas(Text, "says_built",
              {"uint32_t says_built(", "return (int64_t)rcx < 5;"});
  }
}

// Where only the byte is read later, what a block leaves of it for later ones
// is the byte. A value put together a byte at a time keeps the others, which
// the next byte moves up.
TEST(FastPartialWrite, ABlockLeavesTheBytesLaterOnesRead) {
  const std::string Text = text(BinaryFormat::COFF);
  expectHas(Text, "reads_later",
            {"rax = *(uint64_t *)rcx != 0;",
             "*(uint8_t *)(rcx + 8) = (uint8_t)rax;"});
  expectHas(Text, "gathers",
            {"rax = ((uint32_t)rax << 8 & 0xffffffffffffff00) | *rcx;"});
}

} // namespace
