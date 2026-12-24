//===- InstructionPatternTests.cpp - Instruction sequence patterns --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Instruction patterns: what parses and what does not, globs, and
/// sequences of x86-64 and AArch64 instructions decoded from their bytes
/// matched by mnemonic, operand class, immediate value, operand text, a
/// transfer's or a slot's name, and across gaps.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/InstructionPattern.h"
#include "neverd/decode/Limits.h"

#include <string>
#include <vector>

using namespace neverd;

namespace {

/// The instructions of \p Bytes at \p Base, as a pattern reads them.
std::vector<PatternInstruction>
decodeRun(Arch A, const std::vector<uint8_t> &Bytes, va_t Base) {
  Decoder D;
  EXPECT_TRUE(D.init(A));
  std::vector<PatternInstruction> Run;
  for (size_t At = 0; At < Bytes.size();) {
    DecodedInsn I{};
    const int Size =
        D.decodeOne(Bytes.data() + At, Bytes.size() - At, Base + At, I);
    EXPECT_GT(Size, 0) << "at " << At;
    if (Size <= 0)
      break;
    Run.push_back(describeInstruction(D, I, A, /*WithOperands=*/true));
    At += size_t(Size);
  }
  return Run;
}

/// Where \p Text matches in \p Run: the instructions its steps take at each
/// start. The address 0x2000 is named "allocate".
std::vector<std::vector<size_t>>
matches(const std::vector<PatternInstruction> &Run, llvm::StringRef Text) {
  auto Pattern = InstructionPattern::parse(Text);
  EXPECT_TRUE(bool(Pattern)) << llvm::toString(Pattern.takeError());
  std::vector<std::vector<size_t>> Out;
  if (!Pattern)
    return Out;
  for (size_t Start = 0; Start < Run.size(); ++Start)
    if (auto Taken = Pattern->matchAt(
            Run, Start, [](va_t Address, llvm::StringRef Glob) {
              return Address == 0x2000 && matchesGlob(Glob, "allocate");
            }))
      Out.push_back(*Taken);
  return Out;
}

using Hits = std::vector<std::vector<size_t>>;

TEST(InstructionPattern, WhatIsNoPatternSaysWhy) {
  for (const char *Text :
       {"", ";", "mov;", "...; mov", "mov; ...", "mov; ...; ...; ret",
        "mov; ...0; ret", "mov; ...65; ret", "mov; ...x; ret", "call ->",
        "mov rax,, 1"}) {
    auto Pattern = InstructionPattern::parse(Text);
    EXPECT_FALSE(bool(Pattern)) << Text;
    if (!Pattern)
      EXPECT_FALSE(llvm::toString(Pattern.takeError()).empty());
  }
  std::string Long = "nop";
  for (size_t N = 0; N < limits::decode::kMaxPatternSteps; ++N)
    Long += "; nop";
  auto TooLong = InstructionPattern::parse(Long);
  ASSERT_FALSE(bool(TooLong));
  EXPECT_NE(llvm::toString(TooLong.takeError()).find("steps"),
            std::string::npos);

  auto Pattern = InstructionPattern::parse("MOV reg64, imm; ...4; Call ->x");
  ASSERT_TRUE(bool(Pattern)) << llvm::toString(Pattern.takeError());
  EXPECT_TRUE(Pattern->mentions("mov"));
  EXPECT_TRUE(Pattern->mentions("call"));
  EXPECT_FALSE(Pattern->mentions("nop"));
  EXPECT_TRUE(Pattern->readsTypedOperands());
  EXPECT_EQ(Pattern->reach(), 6u);
  auto Texts = InstructionPattern::parse("j*; mov eax, [rbp*]");
  ASSERT_TRUE(bool(Texts));
  EXPECT_FALSE(Texts->readsTypedOperands());
  EXPECT_TRUE(Texts->mentions("jne"));
}

TEST(InstructionPattern, GlobsTakeAsLittleAsLetsTheRestMatch) {
  EXPECT_TRUE(matchesGlob("mov", "mov"));
  EXPECT_FALSE(matchesGlob("mov", "movs"));
  EXPECT_TRUE(matchesGlob("j*", "jne"));
  EXPECT_TRUE(matchesGlob("*", ""));
  EXPECT_TRUE(matchesGlob("[rbp-*]", "[rbp-0x10]"));
  EXPECT_FALSE(matchesGlob("[rbp-*]", "[rsp-0x10]"));
  EXPECT_TRUE(matchesGlob("a*b*c", "aXbYbZc"));
  EXPECT_FALSE(matchesGlob("a*b*c", "aXbYbZ"));
  EXPECT_TRUE(matchesGlob("r?x", "rax"));
  EXPECT_FALSE(matchesGlob("r?x", "rx"));
}

TEST(InstructionPattern, X64SequencesMatchByClassValueTextAndName) {
  // 0x1000 mov rdi, 0x10          0x1007 mov ebx, eax
  // 0x1009 call 0x2000            0x100e mov rax, qword ptr [rbp - 0x10]
  // 0x1012 call qword ptr [rip + 0xfe8]   (the slot at 0x2000)
  // 0x1018 cmp eax, -1            0x101b je 0x101f
  // 0x101d xor eax, eax           0x101f ret
  const std::vector<PatternInstruction> Run =
      decodeRun(Arch::X64, {0x48, 0xc7, 0xc7, 0x10, 0x00, 0x00, 0x00, 0x89,
                            0xc3, 0xe8, 0xf2, 0x0f, 0x00, 0x00, 0x48, 0x8b,
                            0x45, 0xf0, 0xff, 0x15, 0xe8, 0x0f, 0x00, 0x00,
                            0x83, 0xf8, 0xff, 0x74, 0x02, 0x31, 0xc0, 0xc3},
                0x1000);
  ASSERT_EQ(Run.size(), 9u);
  EXPECT_EQ(Run[2].Operands[0].Target, 0x2000u);
  EXPECT_EQ(Run[4].Operands[0].Target, 0x2000u);
  EXPECT_EQ(Run[3].Operands[1].Text, "qwordptr[rbp-0x10]");

  EXPECT_EQ(matches(Run, "mov reg64, imm"), (Hits{{0}}));
  EXPECT_EQ(matches(Run, "mov reg64, 0x10"), (Hits{{0}}));
  EXPECT_EQ(matches(Run, "mov reg64, 16"), (Hits{{0}}));
  EXPECT_EQ(matches(Run, "mov reg64, 17"), Hits{});
  EXPECT_EQ(matches(Run, "mov reg32, reg32"), (Hits{{1}}));
  EXPECT_EQ(matches(Run, "mov reg, reg"), (Hits{{1}}));
  EXPECT_EQ(matches(Run, "mov reg64, mem"), (Hits{{3}}));
  // A step without operands takes an instruction whatever its operands.
  EXPECT_EQ(matches(Run, "mov"), (Hits{{0}, {1}, {3}}));
  EXPECT_EQ(matches(Run, "mov *, *"), (Hits{{0}, {1}, {3}}));
  EXPECT_EQ(matches(Run, "mov *"), Hits{});
  // Text, with or without the size x86 prints before a memory operand.
  EXPECT_EQ(matches(Run, "mov rax, [rbp - 0x10]"), (Hits{{3}}));
  EXPECT_EQ(matches(Run, "mov rax, qword ptr [rbp - 0x10]"), (Hits{{3}}));
  EXPECT_EQ(matches(Run, "mov rax, [rbp*]"), (Hits{{3}}));
  EXPECT_EQ(matches(Run, "mov rax, [rsp*]"), Hits{});
  EXPECT_EQ(matches(Run, "mov EBX, eax"), (Hits{{1}}));
  // -1 within the operand's bits; a larger number does not fit them.
  EXPECT_EQ(matches(Run, "cmp reg32, -1"), (Hits{{5}}));
  EXPECT_EQ(matches(Run, "cmp reg32, 0xffffffff"), (Hits{{5}}));
  EXPECT_EQ(matches(Run, "cmp reg32, 0xffffffffffffffff"), Hits{});
  // A name: the call's destination, and the slot an indirect call reads.
  EXPECT_EQ(matches(Run, "call ->allocate"), (Hits{{2}, {4}}));
  EXPECT_EQ(matches(Run, "call ->alloc*"), (Hits{{2}, {4}}));
  EXPECT_EQ(matches(Run, "call ->free"), Hits{});
  EXPECT_EQ(matches(Run, "call mem"), (Hits{{4}}));
  EXPECT_EQ(matches(Run, "call imm"), (Hits{{2}}));
  // Sequences: adjacent, and across a gap of as few instructions as do.
  EXPECT_EQ(matches(Run, "mov reg64, imm; call ->allocate"), Hits{});
  EXPECT_EQ(matches(Run, "mov reg64, imm; ...; call ->allocate"),
            (Hits{{0, 2}}));
  EXPECT_EQ(matches(Run, "mov reg64, imm; ...1; call ->allocate"),
            (Hits{{0, 2}}));
  EXPECT_EQ(matches(Run, "mov; ...1; call mem"), (Hits{{3, 4}}));
  EXPECT_EQ(matches(Run, "mov; ...2; call mem"), (Hits{{1, 4}, {3, 4}}));
  EXPECT_EQ(matches(Run, "cmp; j*; xor reg32, reg32; ret"),
            (Hits{{5, 6, 7, 8}}));
  EXPECT_EQ(matches(Run, "call; ...; call; ...; ret"), (Hits{{2, 4, 8}}));
  EXPECT_EQ(matches(Run, "ret; ret"), Hits{});
}

TEST(InstructionPattern, AArch64OperandsAreKnownByHowTheyAreSpelled) {
  // 0x1000 mov x0, #5     0x1004 bl #0x2000     0x1008 mov x0, x1
  // 0x100c ldr x0, [x1]   0x1010 ret
  const std::vector<PatternInstruction> Run =
      decodeRun(Arch::AArch64,
                {0xa0, 0x00, 0x80, 0xd2, 0xff, 0x03, 0x00, 0x94, 0xe0, 0x03,
                 0x01, 0xaa, 0x20, 0x00, 0x40, 0xf9, 0xc0, 0x03, 0x5f, 0xd6},
                0x1000);
  ASSERT_EQ(Run.size(), 5u);
  EXPECT_EQ(Run[1].Mnemonic, "bl");
  EXPECT_EQ(Run[1].Operands[0].Target, 0x2000u);
  EXPECT_EQ(matches(Run, "mov reg64, 5; bl ->allocate"), (Hits{{0, 1}}));
  EXPECT_EQ(matches(Run, "mov reg64, imm"), (Hits{{0}}));
  EXPECT_EQ(matches(Run, "mov reg64, reg64"), (Hits{{2}}));
  EXPECT_EQ(matches(Run, "mov reg32, *"), Hits{});
  EXPECT_EQ(matches(Run, "ldr reg64, mem"), (Hits{{3}}));
  EXPECT_EQ(matches(Run, "ldr x0, [x1]"), (Hits{{3}}));
  EXPECT_EQ(matches(Run, "bl ->allocate; ...; ret"), (Hits{{1, 4}}));
}

TEST(InstructionPattern, TypedOperandsComeFromX86AndARMAlone) {
  EXPECT_TRUE(givesTypedOperands(Arch::X64));
  EXPECT_TRUE(givesTypedOperands(Arch::X86));
  EXPECT_TRUE(givesTypedOperands(Arch::AArch64));
  EXPECT_TRUE(givesTypedOperands(Arch::ARM));
  EXPECT_FALSE(givesTypedOperands(Arch::EVM));
  EXPECT_FALSE(givesTypedOperands(Arch::Unknown));
}

} // namespace
