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
#include <vector>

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

// System V functions that set the low byte of a register nothing passes
// them, and read more of it than that byte or no more:
//
//   0x00 masks_low:  movb (%rdi), %dl; test %rsi, %rsi; je 1f; movb $3, %dl;
//                    1: movl %edx, %eax; shll $6, %eax; andl $0xfc0, %eax;
//                    ret
//   0x20 adds_low:   movb (%rdi), %dl; movb 1(%rdi), %cl; test %rsi, %rsi;
//                    je 1f; movb $3, %dl; 1: addl %edx, %ecx;
//                    shll $2, %ecx; movb %cl, 2(%rdi); ret
//   0x40 masks_here: movb (%rdi), %dl; leal (%rdx,%rdx,4), %eax;
//                    andl $0x7f, %eax; ret
//   0x50 masks_more: movb (%rdi), %dl; movl %edx, %eax; andl $0x17f, %eax;
//                    ret
//   0x60 tests_byte: pushq %rbx; movq %rdi, %rbx; cmpq $7, (%rdi);
//                    sete %cl; test %rsi, %rsi; je 1f; call marks;
//                    xorl %ecx, %ecx; 1: movzbl %cl, %eax;
//                    imull $3, %eax, %eax, and so by 5, 7, 9, 11 and 13;
//                    popq %rbx; ret
//   0x90 marks:      movl $1, (%rdi); ret
constexpr uint8_t LowCode[] = {
    0x8a, 0x17, 0x48, 0x85, 0xf6, 0x74, 0x02, 0xb2, 0x03, 0x89, 0xd0, 0xc1,
    0xe0, 0x06, 0x25, 0xc0, 0x0f, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x8a, 0x17, 0x8a, 0x4f,
    0x01, 0x48, 0x85, 0xf6, 0x74, 0x02, 0xb2, 0x03, 0x01, 0xd1, 0xc1, 0xe1,
    0x02, 0x88, 0x4f, 0x02, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x8a, 0x17, 0x8d, 0x04, 0x92, 0x83, 0xe0, 0x7f,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x8a, 0x17, 0x89, 0xd0,
    0x25, 0x7f, 0x01, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x53, 0x48, 0x89, 0xfb, 0x48, 0x83, 0x3f, 0x07, 0x0f, 0x94, 0xc1, 0x48,
    0x85, 0xf6, 0x74, 0x07, 0xe8, 0x1b, 0x00, 0x00, 0x00, 0x31, 0xc9, 0x0f,
    0xb6, 0xc1, 0x6b, 0xc0, 0x03, 0x6b, 0xc0, 0x05, 0x6b, 0xc0, 0x07, 0x6b,
    0xc0, 0x09, 0x6b, 0xc0, 0x0b, 0x6b, 0xc0, 0x0d, 0x5b, 0xc3, 0xcc, 0xcc,
    0xc7, 0x07, 0x01, 0x00, 0x00, 0x00, 0xc3,
};

//   masks_twice:     movb (%rdi), %al; andb $15, %al; movzbl %al, %eax;
//                    andl $0x3f, %eax; ret
//   masks_by_byte:   movb (%rdi), %dl; testq %rsi, %rsi; je 1f; movb $3, %dl;
//                    1: movzbl 1(%rdi), %eax; andl %edx, %eax; ret
//   keeps_test:      pushq %rbx; movq %rdi, %rbx; cmpq $7, (%rdi); sete %sil;
//                    testq %rdx, %rdx; je 1f; movq (%rdi), %rax;
//                    callq *8(%rax); xorl %esi, %esi;
//                    1: movzbl %sil, %eax; popq %rbx; ret
//   shifts_here:     movb (%rdi), %dl; movl %edx, %ecx; shll $2, %ecx;
//                    movb %cl, 1(%rdi); ret
//   keeps_for_later: movb (%rdi), %dl; testq %rsi, %rsi; je 1f; movb $3, %dl;
//                    1: movl %edx, %eax; andl $15, %eax; movl %eax, 4(%rdi);
//                    orl $64, %edx; pushq %rbx; call steps; popq %rbx; ret
//   steps:           incl (%rdi); ret
constexpr uint8_t ByteCode[] = {
    0x8a, 0x07, 0x24, 0x0f, 0x0f, 0xb6, 0xc0, 0x83, 0xe0, 0x3f, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x8a, 0x17, 0x48, 0x85, 0xf6, 0x74, 0x02, 0xb2,
    0x03, 0x0f, 0xb6, 0x47, 0x01, 0x21, 0xd0, 0xc3, 0x53, 0x48, 0x89, 0xfb,
    0x48, 0x83, 0x3f, 0x07, 0x40, 0x0f, 0x94, 0xc6, 0x48, 0x85, 0xd2, 0x74,
    0x08, 0x48, 0x8b, 0x07, 0xff, 0x50, 0x08, 0x31, 0xf6, 0x40, 0x0f, 0xb6,
    0xc6, 0x5b, 0xc3, 0xcc, 0x8a, 0x17, 0x89, 0xd1, 0xc1, 0xe1, 0x02, 0x88,
    0x4f, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x8a, 0x17, 0x48, 0x85,
    0xf6, 0x74, 0x02, 0xb2, 0x03, 0x89, 0xd0, 0x83, 0xe0, 0x0f, 0x89, 0x47,
    0x04, 0x83, 0xca, 0x40, 0x53, 0xe8, 0x06, 0x00, 0x00, 0x00, 0x5b, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xff, 0x07, 0xc3,
};

std::string byteText() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Base;
  fasttest::mapBytes(Image, ".text", Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(ByteCode), std::end(ByteCode));
  return fasttest::decompile(Image, {{Base + 0x1000, "masks_twice"},
                                     {Base + 0x1010, "masks_by_byte"},
                                     {Base + 0x1020, "keeps_test"},
                                     {Base + 0x1040, "shifts_here"},
                                     {Base + 0x1050, "keeps_for_later"},
                                     {Base + 0x1070, "steps"}});
}

std::string lowText() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Base;
  Image.Entry = Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(LowCode), std::end(LowCode));
  return fasttest::decompile(Image, {{Base + 0x1000, "masks_low"},
                                     {Base + 0x1020, "adds_low"},
                                     {Base + 0x1040, "masks_here"},
                                     {Base + 0x1050, "masks_more"},
                                     {Base + 0x1060, "tests_byte"},
                                     {Base + 0x1090, "marks"}});
}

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

TEST(FastPartialWrite, ABitScanOnTheNegativeEdgeNeedsNoOldDestination) {
  // TEST RDI, RDI. Only change JS to JNS. Both functions scan RDI into
  // RSI and return it on the taken edge. JNS admits a zero source.
  const uint8_t Code[] = {0x48, 0x85, 0xff, 0x78, 0x03, 0x31, 0xc0, 0xc3,
                          0x48, 0x0f, 0xbd, 0xf7, 0x48, 0x89, 0xf0, 0xc3,
                          0x48, 0x85, 0xff, 0x79, 0x03, 0x31, 0xc0, 0xc3,
                          0x48, 0x0f, 0xbd, 0xf7, 0x48, 0x89, 0xf0, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Base;
  Image.Entry = Base + 0x1000;
  fasttest::mapBytes(Image, ".text", Image.Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const auto Text = fasttest::decompile(
      Image, {{Image.Entry, "negative"}, {Image.Entry + 16, "nonnegative"}});
  const auto Signature = [&](const char *Name) {
    const auto Function = functionText(Text, Name);
    return Function.substr(0, Function.find(')'));
  };
  const auto Negative = Signature("negative");
  const auto Nonnegative = Signature("nonnegative");
  EXPECT_NE(Negative.find("rdi"), std::string::npos) << Text;
  EXPECT_NE(Nonnegative.find("rdi"), std::string::npos) << Text;
  EXPECT_EQ(Negative.find("rsi"), std::string::npos) << Text;
  EXPECT_NE(Nonnegative.find("rsi"), std::string::npos) << Text;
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
            {"takes(rcx, 0, r8);", "takes(rcx, 1, r8);"});
  // An address the register held was read before the truth value replaced it.
  expectHas(Text, "passes_test",
            {"takes(rcx, *(uint64_t *)(rcx + 8) != 0, r8);"});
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

TEST(FastPartialWrite, OnlyTheBytesReadAfterALongLoopReachItsEntry) {
  for (bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    std::vector<uint8_t> Bytes{0x8a, 0x17}; // mov dl, [rdi]
    const auto Head = Bytes.size();
    // Both sides of each branch lead to a sum in a new block. Its low
    // byte only needs the previous sum's low byte, even on the back edge.
    for (unsigned I = 0; I != 257; ++I)
      Bytes.insert(Bytes.end(), {0x85, 0xf6,            // test esi, esi
                                 0x74, 0x01, 0x90,      // je sum; nop
                                 0x48, 0x8d, 0x52, 3}); // sum: lea rdx, [rdx+3]
    Bytes.insert(Bytes.end(), {0x83, 0xee, 1, 0x0f, 0x85}); // sub esi,1; jne
    const uint32_t Back = 0u - static_cast<uint32_t>(Bytes.size() + 4 - Head);
    for (unsigned Shift = 0; Shift != 32; Shift += 8)
      Bytes.push_back(static_cast<uint8_t>(Back >> Shift));
    if (Wide)
      Bytes.insert(Bytes.end(), {0x48, 0x89, 0xd0, 0xc3}); // mov rax,rdx; ret
    else
      Bytes.insert(Bytes.end(), {0x0f, 0xb6, 0xc2, 0xc3}); // movzx eax,dl; ret
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Base = Base;
    Image.Entry = Base + 0x1000;
    fasttest::mapBytes(Image, ".text", Image.Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Bytes.data(), Bytes.data() + Bytes.size());
    const auto Text = fasttest::decompile(Image, {{Image.Entry, "tally"}});
    if (Wide)
      expectHas(
          Text, "tally",
          {"tally(uint8_t *rdi, uint32_t rsi, uint64_t rdx)", "return rdx;"});
    else
      expectHas(Text, "tally",
                {"tally(uint8_t *rdi, uint32_t rsi)", "return (uint8_t)rdx;"});
  }
}

// The low bytes of a sum are made of the low bytes of what it adds: what a
// register whose low byte alone was set held above it is no part of them.
TEST(FastPartialWrite, WhatStandsAboveTheByteIsNoPartOfASumsLowBytes) {
  const std::string Text = lowText();
  expectHas(Text, "masks_here",
            {"uint32_t masks_here(uint8_t *rdi)\n", "& 0x7f;"});
  expectHasNo(Text, "masks_here", {"rdx", "0xffffffffffffff00"});
  // The ninth bit is of the byte above.
  expectHas(
      Text, "masks_more",
      {"masks_more(uint8_t *rdi, uint64_t rsi, uint64_t rdx)\n", "& 0x17f;"});
}

// Nor is the register a parameter for that where two ways set the byte, and
// a mask, a shift or a sum hands on only bytes made of it.
TEST(FastPartialWrite, WhatTheRegisterHeldAboveTheByteIsNoParameter) {
  const std::string Text = lowText();
  expectHas(Text, "masks_low",
            {"uint32_t masks_low(uint8_t *rdi, uint64_t rsi)\n",
             "return (uint32_t)rdx << 6 & 0xfc0;"});
  expectHas(Text, "adds_low",
            {"void adds_low(uint8_t *rdi, uint64_t rsi)\n",
             "rdi[2] = (uint8_t)(((uint32_t)rcx + (uint32_t)rdx) << 2);"});
}

// Nor is it one a function takes that is called while the byte is set.
TEST(FastPartialWrite, AByteKeptOverACallIsNoArgumentOfIt) {
  const std::string Text = lowText();
  expectHas(Text, "tests_byte",
            {"uint32_t tests_byte(void *rdi, uint64_t rsi)\n", "marks(rdi);"});
  expectHas(Text, "marks", {"void marks(uint32_t *rdi)\n"});
}

// The byte moved up is made of the byte; a mask of a masked byte adds
// nothing where it keeps all of it; and what a byte is masked by reaches no
// byte above.
TEST(FastPartialWrite, AByteIsAllAMaskOrAShiftOfItReads) {
  const std::string Text = byteText();
  expectHas(Text, "shifts_here",
            {"void shifts_here(uint8_t *rdi)\n", "rdi[1] = *rdi << 2;"});
  expectHas(Text, "masks_twice", {"return *rdi & 0xf;"});
  expectHas(Text, "masks_by_byte",
            {"uint32_t masks_by_byte(uint8_t *rdi, uint64_t rsi)\n",
             "return rdi[1] & (uint32_t)rdx;"});
}

// Where the convention widens what is passed, a condition a function keeps
// in the low byte of a register it was passed something in is no part of
// that and no argument of the call made meanwhile.
TEST(FastPartialWrite, AConditionKeptInAnArgumentsRegisterIsItsOwn) {
  const std::string Text = byteText();
  expectHas(Text, "keeps_test",
            {"\n    rsi = *(uint64_t *)rdi == 7;", "+ 8))(rdi);",
             "return (uint8_t)rsi;"});
}

// What the register held above the byte, passed on only to a function not
// read yet, is a parameter where that function takes it, and this one does
// not.
TEST(FastPartialWrite, WhatOnlyALaterFunctionCouldReadWaitsForIt) {
  expectHas(byteText(), "keeps_for_later",
            {"void keeps_for_later(void *rdi, uint64_t rsi)\n", "steps(rdi);"});
}

} // namespace
