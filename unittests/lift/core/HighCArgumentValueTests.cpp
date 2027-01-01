//===- HighCArgumentValueTests.cpp - The value a call passes --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A call passes what its argument registers hold: a word read from memory as
// it was when it was read, extended to the register as the machine extends it.
// Each kernel is compiled for x86-64, decompiled to HighC and run on the host
// against its own C.  The callees are the unit's own, whose summaries give the
// calls their register arguments.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

class HighCArgumentValues : public HighCHostExecutionTest {
protected:
  const std::vector<std::string> Flags = {"-target", "x86_64-linux-gnu"};
};

// The caller stores over the word it read before the call.  The call passes
// the old one.
TEST_F(HighCArgumentValues, AStoreBehindTheReadLeavesTheArgument) {
  expectHighCRunsLikeSource(Flags, R"C(
static __attribute__((noinline)) unsigned long long
mix(unsigned long long A, unsigned long long B, unsigned long long C) {
  return A * 3 + (B ^ (C >> 3)) * 5;
}
__attribute__((noinline)) unsigned long long replaced(unsigned *P) {
  unsigned Old = *P;
  *P = 5;
  return mix(1, 2, Old) + 1;
}
__attribute__((noinline)) unsigned long long counted(unsigned *P) {
  unsigned Old = *P;
  *P += 9;
  return mix(3, Old, 4) + 1;
}
__attribute__((noinline)) unsigned long long
shared(const unsigned char *P, unsigned char *Q) {
  unsigned Old = *P;
  *Q = 7;
  return mix(Old, 2, 6) + 1;
}
int stores(int N) {
  unsigned V[2] = {N, N * 7u};
  unsigned char B = (unsigned char)N;
  unsigned long long Sum = replaced(&V[0]) + counted(&V[1]) * 3;
  Sum += shared(&B, &B) * 7 + V[0] + V[1] * 11ull + B;
  return (int)(Sum ^ Sum >> 32);
}
)C",
                            "stores",
                            {"stores", "replaced", "counted", "shared", "mix"},
                            {0, 1, -3, 200, 0x8765, -12345});
}

// A narrower word reaches a parameter as wide as the register with the bits
// the load put above it.
TEST_F(HighCArgumentValues, AReadKeepsItsExtension) {
  expectHighCRunsLikeSource(
      Flags, R"C(
static __attribute__((noinline)) unsigned long long
mix(unsigned long long A, unsigned long long B, unsigned long long C) {
  return A * 3 + (B ^ (C >> 3)) * 5;
}
__attribute__((noinline)) unsigned long long wordOf(const unsigned *P) {
  return mix(1, 2, *P) + 1;
}
__attribute__((noinline)) unsigned long long halfOf(const unsigned short *P) {
  return mix(1, 2, *P) + 1;
}
__attribute__((noinline)) unsigned long long byteOf(const unsigned char *P) {
  return mix(1, 2, *P) + 1;
}
__attribute__((noinline)) unsigned long long signedOf(const int *P) {
  return mix(1, 2, (long long)*P) + 1;
}
int extends(int N) {
  unsigned W = N;
  unsigned short H = (unsigned short)N;
  unsigned char B = (unsigned char)N;
  unsigned long long Sum = wordOf(&W) + halfOf(&H) * 3;
  Sum += byteOf(&B) * 7 + signedOf(&N) * 11;
  return (int)(Sum ^ Sum >> 32);
}
)C",
      "extends", {"extends", "wordOf", "halfOf", "byteOf", "signedOf", "mix"},
      {0, 1, -3, 200, 0x8765, -12345});
}
