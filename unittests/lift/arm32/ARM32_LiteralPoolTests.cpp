//===- ARM32_LiteralPoolTests.cpp - Literal pool words in HighC -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// An A32 literal pool keeps constants and relocated addresses side by side
// in the code section.  A constant word no relocation writes is a constant,
// however close a relocated word sits.  Each kernel is decompiled to HighC
// and run on the host against its own C.
//
// Code of a linked shared object needs no relocation to reach its own data:
// it adds a distance from the pool to the PC.  Only the sum is an address,
// and the C names what stands there.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

#include "llvm/Support/Program.h"

class ARM32_LiteralPool : public HighCHostExecutionTest {
protected:
  ARM32_LiteralPool() {
    HostFlags = {"-m32"};
    KernelOptimization = "-O0";
  }

  static bool canLink() {
    return hasCrossTargetClang() && llvm::sys::findProgramByName("ld.lld");
  }

  /// The HighC of the shared object made of \p Assembly, whose code lies at
  /// 0x1000 and whose strings lie at 0x3000.
  void linkedHighC(const std::string &Assembly, std::string &C) {
    const auto Source = tmpFile("linked.s"), Object = tmpFile("linked.o");
    const auto Script = tmpFile("linked.ld"), Linked = tmpFile("linked.so");
    std::ofstream(Source) << Assembly;
    std::ofstream(Script) << "SECTIONS { .text 0x1000 : { *(.text) }"
                             " .rodata 0x3000 : { *(.rodata*) } }\n";
    const auto Assembled =
        exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                                 Source.string(), "-o", Object.string()});
    ASSERT_EQ(Assembled.exitCode, 0) << Assembled.err;
    const auto Link = exec("ld.lld", {"-shared", "-T", Script.string(),
                                      Object.string(), "-o", Linked.string()});
    ASSERT_EQ(Link.exitCode, 0) << Link.err;
    const auto Decompiled = decompileToHighC(Linked);
    ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
    std::ifstream Input(tmpFile("decompiled_high.c"));
    C.assign(std::istreambuf_iterator<char>(Input),
             std::istreambuf_iterator<char>());
  }
};

// -O0 code loads both the multiplier and g's address from the pool, the
// constant right after the word R_ARM_REL32 fills in.
TEST_F(ARM32_LiteralPool, AConstantBesideARelocatedWordIsAConstant) {
  expectHighCRunsLikeSource({"-target", "armv7-linux-gnueabi", "-marm"}, R"C(
unsigned g = 5;
int lit(int a) { return (int)((unsigned)a * 2654435761u + g); }
)C",
                            "lit", {"lit", "g"}, {-3, 0, 1, 77});
}

// GNU ld puts the strings behind the code, where the distance to one is
// itself an address of the image.  The proof of single sums gives up in a
// function with this many.  What the last ADD reads as the PC is where the
// next function begins, which it does not name.
TEST_F(ARM32_LiteralPool, AFunctionOfManyStringsNamesEach) {
  if (!canLink())
    GTEST_SKIP() << "needs a cross-target Clang and ld.lld";
  constexpr int Count = 12;
  for (const bool IsThumb : {true, false}) {
    SCOPED_TRACE(IsThumb ? "Thumb" : "ARM");
    std::string Words, Code, Strings, C;
    for (int I = 0; I < Count; ++I) {
      const std::string N = std::to_string(I);
      Words += ".Lword" + N + ": .word text" + N + " - (.Ladd" + N +
               (IsThumb ? " + 4)\n" : " + 8)\n");
      Code += "  ldr r0, .Lword" + N + "\n.Ladd" + N + ": add r0, pc, r0\n" +
              (I + 1 < Count ? "  bl say\n" : "  pop {r4, pc}\n");
      Strings += "text" + N + ": .asciz \"line " + N + ".\"\n";
    }
    linkedHighC(".syntax unified\n" +
                    std::string(IsThumb ? ".thumb\n" : ".arm\n") +
                    ".text\n.p2align 2\n" + Words +
                    ".globl all\n.type all, %function\nall:\n"
                    "  push {r4, lr}\n" +
                    Code +
                    ".size all, . - all\n"
                    ".globl next\n.type next, %function\nnext:\n"
                    "  movs r0, #7\n  bx lr\n.size next, . - next\n"
                    ".space 0x1800\n"
                    ".section .rodata.str1.1,\"aMS\",%progbits,1\n" +
                    Strings,
                C);
    for (int I = 0; I < Count; ++I)
      EXPECT_NE(C.find("\"line " + std::to_string(I) + ".\""),
                std::string::npos)
          << I << "\n"
          << C;
  }
}

// A shared object says where it holds addresses, and no move is one of these
// places.  What a move holds is a number, even if a string lies there.
TEST_F(ARM32_LiteralPool, AMovedNumberThatEqualsAnAddressStaysOne) {
  if (!canLink())
    GTEST_SKIP() << "needs a cross-target Clang and ld.lld";
  std::string C;
  linkedHighC(R"(
.syntax unified
.thumb
.text
.p2align 2
.globl number
.type number, %function
number:
  movw r0, #0x3000
  bx lr
.size number, . - number
.p2align 2
.Lword: .word text - (.Ladd + 4)
.globl address
.type address, %function
address:
  ldr r0, .Lword
.Ladd: add r0, pc
  bx lr
.size address, . - address
.section .rodata.str1.1,"aMS",%progbits,1
text: .asciz "a string"
)",
              C);
  const size_t Number = C.find(" number(void) {");
  const size_t Address = C.find(" address(void) {");
  ASSERT_NE(Number, std::string::npos) << C;
  ASSERT_NE(Address, std::string::npos) << C;
  EXPECT_NE(C.find("return 0x3000;", Number), std::string::npos) << C;
  EXPECT_NE(C.find("\"a string\"", Address), std::string::npos) << C;
  EXPECT_EQ(C.find("\"a string\"", Number), C.find("\"a string\"", Address))
      << C;
}

// The word, the sum and the store each wait for one condition, so the sum is
// made below a branch of its own, past the one that skips the load.
TEST_F(ARM32_LiteralPool, AStringNamedUnderAConditionIsNamed) {
  if (!canLink())
    GTEST_SKIP() << "needs a cross-target Clang and ld.lld";
  for (const bool IsThumb : {true, false}) {
    SCOPED_TRACE(IsThumb ? "Thumb" : "ARM");
    std::string C;
    linkedHighC(".syntax unified\n" +
                    std::string(IsThumb ? ".thumb\n" : ".arm\n") +
                    R"(.text
.globl pick
.type pick, %function
pick:
  cmp r0, #0
  ittt lt
  ldrlt r3, 1f
0:
  addlt r3, pc, r3
  strlt r3, [r1]
  bx lr
  .p2align 2
1:
  .word text - (0b + )" +
                    (IsThumb ? "4" : "8") +
                    R"()
.size pick, . - pick
.section .rodata
text:
  .asciz "below zero"
)",
                C);
    if (HasFatalFailure())
      return;
    EXPECT_NE(C.find("= (uintptr_t)\"below zero\";"), std::string::npos) << C;
    EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
    EXPECT_EQ(C.find("_known"), std::string::npos) << C;
  }
}
