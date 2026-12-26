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

const std::string &text() {
  static const std::string Whole = [] {
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Base = 0x400000;
    fasttest::mapBytes(Image, ".text", Text,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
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

void expectHas(const char *Name, std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(text(), Name);
  ASSERT_FALSE(Function.empty()) << Name << "\n" << text();
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part << "\n"
        << Function;
}

// The word pushed is read by the pop that takes it off alone, into a
// register the caller expects nothing in: the function takes and returns
// nothing for it, and an argument register so popped is none of the jump's.
TEST(FastFrameRoom, APushForTheRoomIsNoArgumentAndItsPopNoResult) {
  expectHas("calls_only", {"void calls_only(void *rdi)\n", "sets(rdi);"});
  expectHas("leaves_by_jump", {"leaves_by_jump(void *rdi, uint64_t rsi)\n",
                               "+ 0x18))(rdi, rsi);"});
}

// Of a word of the room something is kept in, only what the push put there
// counts for nothing.
TEST(FastFrameRoom, AVariableMayLiveInTheRoom) {
  expectHas("lives_in_room",
            {"uint32_t lives_in_room(void *rdi)\n", "= *(uint32_t *)rdi;"});
}

// A store of an argument that is no push keeps it, though nothing reads the
// slot again, as in code compiled without optimization. A push whose word is
// taken into the register the result is in, or into an argument's before a
// call, moves a value; one before a call that may read it passes it.
TEST(FastFrameRoom, APushWhoseWordIsReadKeepsItsRegister) {
  expectHas("stores_unread", {"/* rdi */)\n"});
  expectHas("gives_first", {"(void *", "/* rdi */)\n", "return "});
  expectHas("moves_by_stack", {"void *rsi)\n", "+ 0x10))(rsi);"});
  expectHas("passes_eight", {"/* r9 */)\n", "(rdi, 1, 2, 3, 4, 5);"});
}

// What a repeated string instruction leaves in the registers it counts with
// is nothing set for the call after it.
TEST(FastFrameRoom, WhatRepLeavesIsNoArgument) {
  expectHas("clears_first",
            {"clears_first(void *rdi)\n", "*(uint64_t *)rdi + 8))(rdi);"});
}

} // namespace
