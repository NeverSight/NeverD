//===- FastFrameRoomTests.cpp - Pushes that only make room ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast decompile route takes the pushes and pops of System V
/// x86-64 code for that only move the stack pointer. Where the frame needs
/// one more word, a compiler that saves bytes pushes whatever register is
/// free and takes the word off into another one: neither is an argument or
/// a result. A push whose word something reads is one of the function's.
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

//   0x00 calls_only:     pushq %rdx; call sets; popq %rax; ret
//   0x10 leaves_by_jump: pushq %rbp; movq %rsi, %rbp; pushq %rbx;
//                        movq %rdi, %rbx; pushq %rcx; call sets;
//                        movq (%rbx), %rax; movq %rbp, %rsi;
//                        movq %rbx, %rdi; popq %rdx; popq %rbx; popq %rbp;
//                        jmpq *24(%rax)
//   0x30 stores_unread:  pushq %rbp; movq %rsp, %rbp; movl %edi, -4(%rbp);
//                        movl $1, %eax; popq %rbp; ret
//   0x40 gives_first:    pushq %rdi; call sets; popq %rax; ret
//   0x50 moves_by_stack: pushq %rsi; popq %rdi; movq (%rdi), %rax;
//                        jmpq *16(%rax)
//   0x60 passes_eight:   subq $8, %rsp; pushq $0; pushq %r9;
//                        movq (%rdi), %rax; movl $1, %esi; movl $2, %edx;
//                        movl $3, %ecx; movl $4, %r8d; movl $5, %r9d;
//                        callq *16(%rax); addq $24, %rsp; ret
//   0x90 clears_first:   pushq %rbx; movq %rdi, %rbx; xorl %eax, %eax;
//                        movl $8, %ecx; rep stosl; movq (%rbx), %rax;
//                        movq %rbx, %rdi; callq *8(%rax); popq %rbx; ret
//   0xb0 lives_in_room:  pushq %rbx; movq %rdi, %rbx; pushq %r8; pushq %r9;
//                        movl (%rdi), %eax; movl %eax, 4(%rsp); call sets;
//                        movl 4(%rsp), %eax; popq %rdx; popq %rcx;
//                        popq %rbx; ret
//   0xd0 sets:           movl $1, (%rdi); ret
constexpr uint8_t Code[] = {
    0x52, 0xe8, 0xca, 0x00, 0x00, 0x00, 0x58, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x55, 0x48, 0x89, 0xf5, 0x53, 0x48, 0x89, 0xfb,
    0x51, 0xe8, 0xb2, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x03, 0x48, 0x89, 0xee,
    0x48, 0x89, 0xdf, 0x5a, 0x5b, 0x5d, 0xff, 0x60, 0x18, 0xcc, 0xcc, 0xcc,
    0x55, 0x48, 0x89, 0xe5, 0x89, 0x7d, 0xfc, 0xb8, 0x01, 0x00, 0x00, 0x00,
    0x5d, 0xc3, 0xcc, 0xcc, 0x57, 0xe8, 0x8a, 0x00, 0x00, 0x00, 0x58, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x56, 0x5f, 0x48, 0x8b,
    0x07, 0xff, 0x60, 0x10, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x08, 0x6a, 0x00, 0x41, 0x51, 0x48, 0x8b, 0x07, 0xbe,
    0x01, 0x00, 0x00, 0x00, 0xba, 0x02, 0x00, 0x00, 0x00, 0xb9, 0x03, 0x00,
    0x00, 0x00, 0x41, 0xb8, 0x04, 0x00, 0x00, 0x00, 0x41, 0xb9, 0x05, 0x00,
    0x00, 0x00, 0xff, 0x50, 0x10, 0x48, 0x83, 0xc4, 0x18, 0xc3, 0xcc, 0xcc,
    0x53, 0x48, 0x89, 0xfb, 0x31, 0xc0, 0xb9, 0x08, 0x00, 0x00, 0x00, 0xf3,
    0xab, 0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff, 0x50, 0x08, 0x5b, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xfb,
    0x41, 0x50, 0x41, 0x51, 0x8b, 0x07, 0x89, 0x44, 0x24, 0x04, 0xe8, 0x0d,
    0x00, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x04, 0x5a, 0x59, 0x5b, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xc7, 0x07, 0x01, 0x00, 0x00, 0x00, 0xc3,
};

//   0x00 puts_back:      pushq %rbx; movq %rdi, %rbx; pushq %rsi; call sets;
//                        popq %rsi; movq (%rbx), %rax; movq %rbx, %rdi;
//                        callq *8(%rax); popq %rbx; ret
//   0x20 gives_second:   pushq %rsi; call sets; popq %rax; ret
//   0x30 reads_it:       pushq %rbx; movq %rdi, %rbx; call gives_second;
//                        movq %rax, 8(%rbx); popq %rbx; ret
//   0x40 pushes_later:   movl 8(%rdi), %edx; testl %edx, %edx; je 1f;
//                        pushq %rdx; call sets; popq %rcx; 1: ret
//   0x50 moves_second:   subq $8, %rsp; pushq %rdx; popq %rsi;
//                        movq (%rdi), %rax; callq *16(%rax); addq $8, %rsp;
//                        ret
//   0x70 keeps_value:    pushq %rbx; movq %rdi, %rbx; pushq 8(%rdi);
//                        call sets; popq %rsi; movq (%rbx), %rax;
//                        movq %rbx, %rdi; callq *8(%rax); popq %rbx; ret
//   0x90 starts_with:    popq %rsi; movq %rsp, %rdx; pushq %rax;
//                        callq *(%rdi); hlt
//   0xa0 sets:           movl $1, (%rdi); ret
constexpr uint8_t KeptCode[] = {
    0x53, 0x48, 0x89, 0xfb, 0x56, 0xe8, 0x96, 0x00, 0x00, 0x00, 0x5e, 0x48,
    0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff, 0x50, 0x08, 0x5b, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x56, 0xe8, 0x7a, 0x00,
    0x00, 0x00, 0x58, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x53, 0x48, 0x89, 0xfb, 0xe8, 0xe7, 0xff, 0xff, 0xff, 0x48, 0x89, 0x43,
    0x08, 0x5b, 0xc3, 0xcc, 0x8b, 0x57, 0x08, 0x85, 0xd2, 0x74, 0x07, 0x52,
    0xe8, 0x53, 0x00, 0x00, 0x00, 0x59, 0xc3, 0xcc, 0x48, 0x83, 0xec, 0x08,
    0x52, 0x5e, 0x48, 0x8b, 0x07, 0xff, 0x50, 0x10, 0x48, 0x83, 0xc4, 0x08,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x89, 0xfb, 0xff, 0x77, 0x08, 0xe8,
    0x24, 0x00, 0x00, 0x00, 0x5e, 0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff,
    0x50, 0x08, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x5e, 0x48, 0x89, 0xe2, 0x50, 0xff, 0x17, 0xf4, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xc7, 0x07, 0x01, 0x00, 0x00, 0x00, 0xc3,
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
    return fasttest::decompile(Image, {{Text, "calls_only"},
                                       {Text + 0x10, "leaves_by_jump"},
                                       {Text + 0x30, "stores_unread"},
                                       {Text + 0x40, "gives_first"},
                                       {Text + 0x50, "moves_by_stack"},
                                       {Text + 0x60, "passes_eight"},
                                       {Text + 0x90, "clears_first"},
                                       {Text + 0xb0, "lives_in_room"},
                                       {Text + 0xd0, "sets"}});
  }();
  return Whole;
}

const std::string &keptText() {
  static const std::string Whole = [] {
    BinaryImage Image = image(KeptCode);
    return fasttest::decompile(Image, {{Text, "puts_back"},
                                       {Text + 0x20, "gives_second"},
                                       {Text + 0x30, "reads_it"},
                                       {Text + 0x40, "pushes_later"},
                                       {Text + 0x50, "moves_second"},
                                       {Text + 0x70, "keeps_value"},
                                       {Text + 0x90, "starts_with"},
                                       {Text + 0xa0, "sets"}});
  }();
  return Whole;
}

void expectHas(const char *Name, std::initializer_list<const char *> Parts,
               const std::string &Whole = text()) {
  const std::string Function = functionText(Whole, Name);
  ASSERT_FALSE(Function.empty()) << Name << "\n" << Whole;
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part << "\n"
        << Function;
}

// The word pushed is read by the pop that takes it off alone, into a
// register the caller expects nothing in: the function takes and returns
// nothing for it, and an argument register so popped is none of the jump's.
TEST(FastFrameRoom, APushForTheRoomIsNoArgumentAndItsPopNoResult) {
  expectHas("calls_only", {"void calls_only(uint32_t *rdi)\n", "sets(rdi);"});
  expectHas("leaves_by_jump", {"leaves_by_jump(void *rdi, uint64_t rsi)\n",
                               "+ 0x18))(rdi, rsi);"});
}

// Of a word of the room something is kept in, only what the push put there
// counts for nothing.
TEST(FastFrameRoom, AVariableMayLiveInTheRoom) {
  expectHas("lives_in_room",
            {"uint32_t lives_in_room(uint32_t *rdi)\n", "= *rdi;"});
}

// A store of an argument that is no push keeps it, though nothing reads the
// slot again, as in code compiled without optimization. A push whose word is
// taken into the register the result is in, or into an argument's before a
// call, moves a value; one before a call that may read it passes it.
TEST(FastFrameRoom, APushWhoseWordIsReadKeepsItsRegister) {
  expectHas("stores_unread", {"/* rdi */)\n"});
  expectHas("gives_first", {"(uint32_t *", "/* rdi */)\n", "return "});
  expectHas("moves_by_stack", {"void *rsi)\n", "+ 0x10))(rsi);"});
  expectHas("passes_eight", {"/* r9 */)\n", "(rdi, 1, 2, 3, 4, 5);"});
}

// A register pushed over a call to be taken back into itself is still what
// the function was passed, and so is one a caller reads the result of; one
// pushed and popped into another register with no call between is copied; and
// a value the function pushed is that value.
TEST(FastFrameRoom, AWordTakenBackIsWhatWasPushed) {
  expectHas(
      "puts_back",
      {"puts_back(void *rdi, ", "/* rsi */)\n", "sets(rdi);", "+ 8))(rdi, "},
      keptText());
  expectHas("gives_second",
            {"gives_second(uint32_t *rdi, ", "/* rsi */)\n", "return "},
            keptText());
  expectHas("reads_it",
            {"reads_it(void *rdi, uint64_t rsi)\n", "gives_second(rdi, rsi);"},
            keptText());
  expectHas("moves_second",
            {"moves_second(void *rdi, uint64_t rsi, "
             "uint64_t rdx)\n",
             "+ 0x10))(rdi, rdx);"},
            keptText());
  expectHas(
      "keeps_value",
      {"keeps_value(void *rdi)\n", " = *(uint64_t *)(rdi + 8);", "+ 8))(rdi, "},
      keptText());
}

// A register the function wrote before it pushes it for the room is nothing
// the text keeps either.
TEST(FastFrameRoom, ThePushMayFollowAWriteOfItsRegister) {
  const std::string Function = functionText(keptText(), "pushes_later");
  EXPECT_NE(Function.find("void pushes_later(void *rdi)\n"), std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("rdx"), std::string::npos) << Function;
}

// The word at the stack pointer a function starts with is none it pushed: a
// process finds the number of its arguments there.
TEST(FastFrameRoom, WhatStoodOnTheStackIsNoRoom) {
  expectHas("starts_with", {"*(uint64_t *)rdi)(rdi, v1, "}, keptText());
}

// What a repeated string instruction leaves in the registers it counts with
// is nothing set for the call after it.
TEST(FastFrameRoom, WhatRepLeavesIsNoArgument) {
  expectHas("clears_first",
            {"clears_first(void *rdi)\n", "*(uint64_t *)rdi + 8))(rdi);"});
}

} // namespace
