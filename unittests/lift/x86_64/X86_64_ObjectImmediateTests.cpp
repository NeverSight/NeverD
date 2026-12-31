//===- X86_64_ObjectImmediateTests.cpp - Object immediates in HighC -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// An x86-64 object addresses its own sections only through relocations, so
// an immediate no relocation writes is a number even where an object of the
// image starts at that value, and an object whose bytes begin like a short
// string is still the whole object.  Each kernel is decompiled to HighC and
// run on the host against its own C.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

class X86_64_ObjectImmediate : public HighCHostExecutionTest {};

// The trip count 128 equals the address the image gives the first node: it
// stays the count.
TEST_F(X86_64_ObjectImmediate, ALoopCountIsNoAddress) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
struct node {
  int v;
  const struct node *next;
};
static const struct node n4 = {0x5eed1234, 0};
static const struct node n3 = {40, &n4};
static const struct node n2 = {30, &n3};
static const struct node n1 = {20, &n2};
static const struct node n0 = {10, &n1};
int gchain(int a) {
  unsigned s = (unsigned)a | 1u;
  long long acc = 0;
  for (int i = 0; i < 128; i++) {
    s = s * 1103515245u + 12345u;
    const struct node *q = &n0;
    int steps = (int)((s >> 4) & 7u);
    while (steps-- > 0 && q->next)
      q = q->next;
    acc += q->v;
    acc ^= acc >> 5;
  }
  return (int)acc;
}
)C",
                            "gchain",
                            {"gchain", "node", "n0", "n1", "n2", "n3", "n4"},
                            {-3, 0, 1, 77});
}

// The last node's bytes, 50 and a null pointer, also read as a
// one-character wide string, which is shorter than the node: the node stays
// a node whose null link ends the walk.
TEST_F(X86_64_ObjectImmediate, ANodeIsNoShorterString) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
struct node {
  int v;
  const struct node *next;
};
static const struct node n4 = {50, 0};
static const struct node n3 = {40, &n4};
static const struct node n2 = {30, &n3};
static const struct node n1 = {20, &n2};
static const struct node n0 = {10, &n1};
int gchain(int a) {
  unsigned s = (unsigned)a | 1u;
  long long acc = 0;
  for (int i = 0; i < 128; i++) {
    s = s * 1103515245u + 12345u;
    const struct node *q = &n0;
    int steps = (int)((s >> 4) & 7u);
    while (steps-- > 0 && q->next)
      q = q->next;
    acc += q->v;
    acc ^= acc >> 5;
  }
  return (int)acc;
}
)C",
                            "gchain",
                            {"gchain", "node", "n0", "n1", "n2", "n3", "n4"},
                            {-3, 0, 1, 77});
}

// A string that the code tells by its address is one object wherever it is
// named: a literal of the same text in one of the places is another one.
TEST_F(X86_64_ObjectImmediate, ATextToldByItsAddressIsOneObject) {
  const std::string Kernel = R"C(
static const char *const names[] = {"red", "green", "blue"};
__attribute__((noinline)) const char *name(int n) { return names[n % 3]; }
__attribute__((noinline)) int known(const char *text) {
  if (text == names[0])
    return 10;
  if (text == names[1])
    return 20;
  return text == names[2] ? 30 : 0;
}
__attribute__((noinline)) int letter(const char *text, int n) {
  return text == names[1] ? names[1][n & 3] : text[0];
}
int marks(int n) { return known(name(n & 7)) * 1000 + letter(name(n & 7), n); }
)C";
  for (const char *Model : {"-fPIC", "-fno-pic"})
    for (const bool Route : {false, true}) {
      LLVMC = Route;
      expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu", Model}, Kernel,
                                "marks",
                                {"marks", "name", "known", "letter", "names"},
                                {0, 1, 2, 3, 4, 5, 6, 7});
    }
}

// A chain of tests against the addresses of strings and objects is no switch:
// a case names a number, the place the image gave the object, while the C
// gives it its own.
TEST_F(X86_64_ObjectImmediate, AnAddressIsNoCaseOfASwitch) {
  const std::string Kernel = R"C(
static const char first[] = "first", second[] = "second", third[] = "third",
                  fourth[] = "fourth";
static const char *const names[5] = {first, second, third, fourth, "fifth"};
int slots[5];
__attribute__((noinline)) int which(const char *name) {
  if (name == first)
    return 17;
  if (name == second)
    return 4;
  if (name == third)
    return 99;
  if (name == fourth)
    return -5;
  return 0;
}
__attribute__((noinline)) int slot(int *place, int n) {
  if (place == &slots[1])
    return n * 3;
  if (place == &slots[3])
    return n - 9;
  if (place == &slots[0])
    return n ^ 77;
  if (place == &slots[2])
    return n + 1;
  return n;
}
int choose(int n) {
  unsigned i = (unsigned)n % 5;
  return which(names[i]) * 1000 + slot(&slots[i], n);
}
)C";
  for (const bool Route : {false, true}) {
    LLVMC = Route;
    expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, Kernel, "choose",
                              {"choose", "which", "slot", "slots", "names",
                               "first", "second", "third", "fourth"},
                              {0, 1, 2, 3, 4, 25, 26});
  }
}

// C switches on an integer: a pointer that numbers are told from, as the
// default and the ignored handler of a signal are, is switched on by its
// address.
TEST_F(X86_64_ObjectImmediate, APointerIsSwitchedOnByItsAddress) {
  for (const char *Debug : {"-g0", "-g"})
    expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu", Debug}, R"C(
typedef void (*handler)(int);
struct action {
  handler take;
  int left;
};
int seen;
__attribute__((noinline)) void sees(int n) { seen += n; }
__attribute__((noinline)) int act(struct action *a, int n) {
  handler h = a->take;
  if (h == (handler)0)
    return n + 5;
  if (h == (handler)1)
    return n * 7;
  if (h == (handler)-1)
    return n - 3;
  h(n);
  h(n + 1);
  return a->left;
}
int acts(int n) {
  struct action a = {sees, n + 40};
  switch (n & 3) {
  case 0:
    a.take = (handler)0;
    break;
  case 1:
    a.take = (handler)1;
    break;
  case 2:
    a.take = (handler)-1;
    break;
  }
  return act(&a, n) + seen;
}
)C",
                              "acts", {"acts", "act", "action", "sees", "seen"},
                              {0, 1, 2, 3, 6, 7, 9});
}
