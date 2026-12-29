//===- ARM32_PredicationTests.cpp - Predicated code in HighC --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// ARM code skips instructions one by one on a condition.  What a skipped
// instruction would read may hold nothing: the result of a load skipped
// before it, or a register a call has left.  No way through the code reads
// it, so the C asks for no such value.  Each kernel holds the machine code of
// its functions beside their C, which the reference and the host compile.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

class ARM32_Predication : public HighCHostExecutionTest {
protected:
  ARM32_Predication() { HostFlags = {"-m32"}; }

  /// \p Says is text that the C must hold.
  void runsLikeSource(const std::string &Kernel, const std::string &Entry,
                      std::initializer_list<const char *> Names,
                      std::initializer_list<int> Values,
                      const std::string &Says = "") {
    for (const char *State : {"-mthumb", "-marm"}) {
      SCOPED_TRACE(State);
      expectHighCRunsLikeSource({"-target", "armv7-linux-gnueabi", State},
                                Kernel, Entry, Names, Values);
      if (IsSkipped())
        return;
      std::ifstream Input(tmpFile("decompiled_high.c"));
      const std::string C((std::istreambuf_iterator<char>(Input)),
                          std::istreambuf_iterator<char>());
      EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
      EXPECT_NE(C.find(Says), std::string::npos) << Says << "\n" << C;
    }
  }
};

// The load, the update and the store of each group wait for its condition.
// Before them r3 holds what the call left there, which no way updates.
TEST_F(ARM32_Predication, WordsUpdatedOnOneWayAfterACall) {
  runsLikeSource(R"C(
int abs(int);
int word = 16;
#ifdef __arm__
__attribute__((naked)) int update(int a) {
  __asm__("push {r4, r5, r6, lr}\n\t"
          "ldr r6, 1f\n\t"
          "mov r4, r0\n\t"
          "bl abs\n\t"
          "cmp r0, #4\n\t"
          "ittt eq\n\t"
          "ldreq r3, [r6]\n\t"
          "orreq r3, r3, #1\n\t"
          "streq r3, [r6]\n\t"
          "beq 2f\n\t"
          "sub r0, r4, #5\n\t"
          "bl abs\n\t"
          "cmp r0, #2\n\t"
          "ittt eq\n\t"
          "ldreq r3, [r6]\n\t"
          "orreq r3, r3, #2\n\t"
          "streq r3, [r6]\n\t"
          "2: ldr r0, [r6]\n\t"
          "pop {r4, r5, r6, pc}\n\t"
          ".p2align 2\n"
          "1: .word word");
}
#else
int update(int a) {
  if (abs(a) == 4)
    word |= 1;
  else if (abs(a - 5) == 2)
    word |= 2;
  return word;
}
#endif
)C",
                 "update", {"word", "update"}, {1, -3, 4, 5, 7, 3, -4});
}

// Two instructions choose a value, each on a condition of its own: one on
// the negation of the other's. Neither leaves what the register held before.
TEST_F(ARM32_Predication, OppositeConditionsOfOneComparison) {
  runsLikeSource(R"C(
#ifdef __arm__
__attribute__((naked, noinline)) int low(int a) {
  __asm__("movs r3, #9\n\tmovs r2, #8\n\tand r0, r0, #63\n\tbx lr");
}
__attribute__((naked)) int classes(int a) {
  __asm__("push {r4, lr}\n\t"
          "bl low\n\t"
          "cmp r0, #9\n\t"
          "ite gt\n\t"
          "movgt r3, #7\n\t"
          "movle r3, #5\n\t"
          "cmp r0, #40\n\t"
          "ite hi\n\t"
          "subhi r2, r0, #40\n\t"
          "addls r2, r0, #3\n\t"
          "add r0, r3, r2, lsl #4\n\t"
          "pop {r4, pc}");
}
#else
int low(int a) { return a & 63; }
int classes(int a) {
  unsigned b = low(a);
  return (b > 9 ? 7 : 5) + ((b > 40 ? b - 40 : b + 3) << 4);
}
#endif
)C",
                 "classes", {"low", "classes"}, {0, 8, 9, 10, 39, 40, 41, 63});
}

// Each range computes its character and then leaves on the same condition,
// so the store below reads only what the way to it has computed.
TEST_F(ARM32_Predication, ACharacterChosenByARunOfRanges) {
  runsLikeSource(R"C(
char out[4];
#ifdef __arm__
__attribute__((naked, noinline)) int rest(int a) {
  __asm__("movs r3, #9\n\tand r0, r0, #63\n\tbx lr");
}
__attribute__((naked)) int digit(int a) {
  __asm__("push {r4, lr}\n\t"
          "ldr r4, 2f\n\t"
          "bl rest\n\t"
          "cmp r0, #9\n\t"
          "it ls\n\t"
          "addls r3, r0, #48\n\t"
          "bls 1f\n\t"
          "cmp r0, #35\n\t"
          "it ls\n\t"
          "addls r3, r0, #87\n\t"
          "bls 1f\n\t"
          "cmp r0, #61\n\t"
          "ite ls\n\t"
          "addls r3, r0, #29\n\t"
          "movhi r3, #95\n"
          "1: strb r3, [r4]\n\t"
          "ldrb r0, [r4]\n\t"
          "pop {r4, pc}\n\t"
          ".p2align 2\n"
          "2: .word out");
}
#else
int rest(int a) { return a & 63; }
int digit(int a) {
  int d = rest(a);
  out[0] = d <= 9 ? d + 48 : d <= 35 ? d + 87 : d <= 61 ? d + 29 : 95;
  return (unsigned char)out[0];
}
#endif
)C",
                 "digit", {"out", "rest", "digit"},
                 {0, 9, 10, 35, 36, 61, 62, 63});
}

// Where the step is zero, r0 still holds what tick left there, which only the
// skipped call would read. That is no result, and no zero to hand back.
TEST_F(ARM32_Predication, WhatAVoidCallLeftIsNoResult) {
  runsLikeSource(R"C(
int count, word, step;
#ifdef __arm__
__attribute__((naked, noinline)) void tick(void) {
  __asm__("ldr r3, 1f\n\t"
          "ldr r2, [r3]\n\t"
          "adds r2, r2, #1\n\t"
          "str r2, [r3]\n\t"
          "bx lr\n\t"
          ".p2align 2\n"
          "1: .word count");
}
__attribute__((naked, noinline)) void note(int a) {
  __asm__("ldr r3, 1f\n\t"
          "ldr r2, [r3]\n\t"
          "add r2, r2, r0\n\t"
          "str r2, [r3]\n\t"
          "bx lr\n\t"
          ".p2align 2\n"
          "1: .word word");
}
__attribute__((naked, noinline)) void check(void) {
  __asm__("push {r4, lr}\n\t"
          "ldr r4, 1f\n\t"
          "bl tick\n\t"
          "ldr r3, [r4]\n\t"
          "cmp r3, #0\n\t"
          "itt ne\n\t"
          "ldrne r0, [r4]\n\t"
          "blne note\n\t"
          "pop {r4, pc}\n\t"
          ".p2align 2\n"
          "1: .word step");
}
#else
void tick(void) { ++count; }
void note(int a) { word += a; }
void check(void) {
  tick();
  if (step)
    note(step);
}
#endif
int run(int a) {
  step = a;
  check();
  return word + count;
}
)C",
                 "run",
                 {"count", "word", "step", "tick", "note", "check", "run"},
                 {0, 3, 0, -5, 11}, "void check(void)");
}

// The first return waits for a condition, behind a write of r1.  What it hands
// back is the five in r0, which it does not name.
TEST_F(ARM32_Predication, AReturnOnAConditionHandsBackWhatWasSetBefore) {
  runsLikeSource(R"C(
#ifdef __arm__
__attribute__((naked, noinline)) int early(int a, int b, int c, int *d) {
  __asm__("movs r0, #5\n\t"
          "movs r1, #6\n\t"
          "cmp r2, #0\n\t"
          "it ne\n\t"
          "bxne lr\n\t"
          "str r1, [r3]\n\t"
          "movs r0, #7\n\t"
          "bx lr");
}
#else
int early(int a, int b, int c, int *d) {
  if (c)
    return 5;
  *d = 6;
  return 7;
}
#endif
int check(int a) {
  int left = a;
  int result = early(a + 1, a + 2, a, &left);
  return result * 16 + left;
}
)C",
                 "check", {"early", "check"}, {0, 1, -4, 9});
}

// Only the skipped store reads r1, which the move before it has set.
TEST_F(ARM32_Predication, AByteStoredUnderItsOwnConditionTakesNoArgument) {
  runsLikeSource(R"C(
char line[4];
char *prompt;
#ifdef __arm__
__attribute__((naked, noinline)) int begin(void) {
  __asm__("ldr r3, 1f\n\t"
          "ldr r2, [r3]\n\t"
          "cmp r2, #0\n\t"
          "itt ne\n\t"
          "movne r1, #0\n\t"
          "strbne r1, [r2]\n\t"
          "movs r1, #7\n\t"
          "mov r0, r1\n\t"
          "bx lr\n\t"
          ".p2align 2\n"
          "1: .word prompt");
}
#else
int begin(void) {
  if (prompt)
    *prompt = 0;
  return 7;
}
#endif
int start(int a) {
  line[0] = 'x';
  prompt = a ? line : 0;
  return begin() + line[0];
}
)C",
                 "start", {"line", "prompt", "begin", "start"}, {0, 1, -4},
                 "begin(void)");
}
