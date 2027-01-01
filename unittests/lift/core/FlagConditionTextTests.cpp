//===- FlagConditionTextTests.cpp - C text of conditions on flags ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Checks that the C text of a condition on flags from another block, or from
/// a comparison made on a condition, compares the numbers.
///
//===----------------------------------------------------------------------===//

#include "CSourceText.h"
#include "NeverDLiftFixture.h"

#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <utility>

namespace {

class FlagConditionText : public NeverDLiftTest {
protected:
  /// The C text of the one function \p Assembly defines.
  std::string textOf(const char *Triple, const std::string &Assembly) {
    const auto Source = tmpFile("flags.s"), Object = tmpFile("flags.o");
    std::ofstream(Source) << Assembly;
    const auto Compiled =
        exec(NEVERD_TEST_CLANG,
             {"-target", Triple, "-c", Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Compiled.ok()) << Compiled.err;
    const auto Decompiled = decompileToHighC(Object);
    EXPECT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream File(tmpFile("decompiled_high.c"));
    const std::string C(std::istreambuf_iterator<char>(File), {});
    const size_t Begin = neverd::test::cDefinitionAt(C, "order");
    EXPECT_NE(Begin, std::string::npos) << C;
    return Begin == std::string::npos ? C : C.substr(Begin);
  }
};

TEST_F(FlagConditionText, ThreeWaysOfOneComparison) {
  // The second jump asks for flags that the block before it set.
  const std::string C = textOf("x86_64-linux-gnu", R"(
        .globl  order
        .type   order, @function
order:
        cmpq    %rsi, %rdi
        je      1f
        jle     2f
        movl    $1, %eax
        ret
1:      xorl    %eax, %eax
        ret
2:      movl    $-1, %eax
        ret
        .size   order, .-order
)");
  EXPECT_NE(C.find("if (arg0 != arg1)"), std::string::npos) << C;
  EXPECT_NE(C.find("if (arg1 < arg0)"), std::string::npos) << C;
  EXPECT_EQ(C.find("overflow"), std::string::npos) << C;
}

TEST_F(FlagConditionText, ASecondComparisonOnACondition) {
  // Both ask x == 3 && y == 5 with one jump.
  const std::pair<const char *, const char *> Machines[] = {
      {"aarch64-linux-gnu", R"(
        .globl  order
        .type   order, %function
order:
        cmp     x0, #3
        ccmp    x1, #5, #0, eq
        b.ne    1f
        str     x2, [x3]
1:      ret
        .size   order, .-order
)"},
      {"thumbv7-linux-gnueabihf", R"(
        .syntax unified
        .thumb
        .globl  order
        .type   order, %function
order:
        cmp     r0, #3
        it      eq
        cmpeq   r1, #5
        bne     1f
        str     r2, [r3]
1:      bx      lr
        .size   order, .-order
)"}};
  for (const auto &[Triple, Assembly] : Machines) {
    SCOPED_TRACE(Triple);
    const std::string C = textOf(Triple, Assembly);
    EXPECT_NE(C.find("arg0 == 3 && arg1 == 5"), std::string::npos) << C;
    EXPECT_EQ(C.find(" ? "), std::string::npos) << C;
  }
}

} // namespace
