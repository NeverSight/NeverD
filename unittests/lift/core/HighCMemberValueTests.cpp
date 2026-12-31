//===- HighCMemberValueTests.cpp - The value a member's text has ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A load prints as the member of a described record only where C reads the
// same value there: every byte the load has, extended as the machine extends
// it.  Each kernel is compiled with debug information, decompiled to HighC and
// run on the host against its own C.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

class HighCMemberValues : public HighCHostExecutionTest {
protected:
  const std::vector<std::string> Flags = {"-target", "x86_64-linux-gnu", "-g"};
};

// A compiler copies a record of two halves as one word.  No member is as wide,
// and the first one is only half of it.
TEST_F(HighCMemberValues, AWordOfTwoMembersIsNotTheFirst) {
  expectHighCRunsLikeSource(Flags, R"C(
struct Floats { float X, Y; };
struct Ints { int A, B; };
struct Both { int Tag; struct Ints Middle; struct Floats Last; };
__attribute__((noinline)) void copyFloats(struct Floats *To,
                                          const struct Floats *From) {
  *To = *From;
}
__attribute__((noinline)) void copyInts(struct Ints *To,
                                        const struct Ints *From) {
  *To = *From;
}
__attribute__((noinline)) void copyParts(struct Both *To,
                                         const struct Both *From) {
  To->Last = From->Last;
  To->Middle = From->Middle;
}
int copies(int N) {
  struct Floats F = {N, N * 3}, G;
  struct Ints I = {N * 5, N ^ 0x5A5A5A5A}, J;
  struct Both B = {1, {N + 7, N - 7}, {N * 2, N * 4}}, C;
  copyFloats(&G, &F);
  copyInts(&J, &I);
  copyParts(&C, &B);
  return (int)G.X + (int)G.Y * 3 + J.A * 5 + J.B * 7 + C.Middle.A * 11 +
         C.Middle.B * 13 + (int)C.Last.X * 17 + (int)C.Last.Y * 19;
}
)C",
                            "copies",
                            {"copies", "copyFloats", "copyInts", "copyParts"},
                            {0, 1, -3, 77, 1000, -12345});
}

// Part of a wider member is the member converted, never the whole of it.
TEST_F(HighCMemberValues, ANarrowerReadConvertsTheMember) {
  expectHighCRunsLikeSource(Flags, R"C(
struct Wide { long long Size; unsigned long long Mask; int Count; };
__attribute__((noinline)) int low(const struct Wide *W) {
  int S = (int)W->Size;
  return S > 100 ? S * 3 : W->Count;
}
__attribute__((noinline)) void parts(const struct Wide *W, long long *To) {
  To[0] = (unsigned)W->Size;
  To[1] = (int)W->Mask;
  To[2] = (unsigned char)W->Count;
  To[3] = (short)W->Size;
}
int narrower(int N) {
  struct Wide W = {(long long)N * 0x100000001LL, ~(unsigned long long)N, N};
  long long To[4];
  parts(&W, To);
  long long Sum = To[0] + To[1] * 3 + To[2] * 5 + To[3] * 7;
  return low(&W) + (int)Sum + (int)(Sum >> 32) * 11;
}
)C",
                            "narrower", {"narrower", "low", "parts"},
                            {0, 1, -3, 101, 0x8080, -12345});
}

// C extends a member as its type says.  Where the machine extends it the other
// way, the text converts it first.
TEST_F(HighCMemberValues, AMemberKeepsTheExtensionItsLoadHas) {
  expectHighCRunsLikeSource(Flags, R"C(
struct Fields {
  unsigned Bits; int Kind; short S; unsigned short U; signed char C;
  unsigned char B; float F;
};
__attribute__((noinline)) unsigned long long scaled(const struct Fields *F,
                                                    unsigned long long N) {
  unsigned long long V = (unsigned)F->Kind;
  return V * N + (V >> 3);
}
__attribute__((noinline)) long long signedBits(const struct Fields *F,
                                               long long N) {
  long long V = (int)F->Bits;
  return V < N ? V * 3 : N;
}
__attribute__((noinline)) void extended(const struct Fields *F, long long *To) {
  To[0] = (unsigned)F->Kind;
  To[1] = (int)F->Bits;
  To[2] = (unsigned short)F->S;
  To[3] = (short)F->U;
  To[4] = (unsigned char)F->C;
  To[5] = (signed char)F->B;
  To[6] = F->Kind;
  To[7] = F->Bits;
}
int extensions(int N) {
  struct Fields F = {N, N, N, N, N, N, N};
  long long To[8], Sum = scaled(&F, 5) + signedBits(&F, N * 7LL);
  extended(&F, To);
  for (int I = 0; I != 8; ++I)
    Sum = Sum * 31 + To[I];
  return (int)Sum ^ (int)(Sum >> 32);
}
)C",
                            "extensions",
                            {"extensions", "scaled", "signedBits", "extended"},
                            {0, 1, -3, 200, 0x8765, -12345, -2147483647});
}

// A record that begins with one of the C library's passes that member where the
// library takes it, and an array member passes as itself: the headers' own
// declarations accept nothing else.
TEST_F(HighCMemberValues, AHeadersParameterTakesTheMemberItIs) {
  for (const bool Route : {false, true}) {
    LLVMC = Route;
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    expectHighCRunsLikeSource(Flags, R"C(
#include <pthread.h>
struct counter { pthread_mutex_t mutex; int count; };
__attribute__((noinline)) int add(struct counter *C, int N) {
  if (pthread_mutex_lock(&C->mutex))
    return -1;
  int Now = C->count += N;
  if (pthread_mutex_unlock(&C->mutex))
    return -2;
  return Now;
}
int counted(int N) {
  struct counter C;
  if (pthread_mutex_init(&C.mutex, 0))
    return -3;
  C.count = 5;
  int First = add(&C, N);
  int Second = add(&C, First);
  return pthread_mutex_destroy(&C.mutex) ? -4 : Second;
}
)C",
                              "counted", {"add", "counted"},
                              {0, 1, 7, -9, 1000});
    expectHighCRunsLikeSource(Flags, R"C(
#include <setjmp.h>
struct handler { struct handler *previous; jmp_buf b; volatile int status; };
__attribute__((noinline)) void leave(struct handler *H, int Status) {
  if (Status > 2) {
    H->status = Status;
    _longjmp(H->b, 1);
  }
  H->status = -Status;
}
int guarded(int N) {
  struct handler H;
  H.previous = 0;
  H.status = 0;
  if (_setjmp(H.b) == 0) {
    leave(&H, N);
    return H.status * 2;
  }
  return H.status + 100;
}
)C",
                              "guarded", {"leave", "guarded"},
                              {0, 1, 2, 3, 70});
  }
}

// A member declared a pointer keeps its type where the text takes it along: as
// the argument of a call that every way before it reaches with that member, and
// as the place of a function's address, whose parameters the member's type also
// qualifies.
TEST_F(HighCMemberValues, APointerMemberKeepsItsDeclaredType) {
  for (const bool Route : {false, true}) {
    LLVMC = Route;
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    expectHighCRunsLikeSource(Flags, R"C(
struct lock { int held; int times; };
struct box { long number; struct lock *lock; long total; };
static void enter(struct lock *L) { L->held++; }
static void leave(struct lock *L) { L->held--; L->times++; }
static void (*volatile Enter)(struct lock *) = enter;
static void (*volatile Leave)(struct lock *) = leave;
__attribute__((noinline)) int settle(struct box *B, long By) {
  if (B->lock)
    Enter(B->lock);
  if (By < 0) {
    if (B->lock)
      Leave(B->lock);
    return 1;
  }
  B->total += By;
  if (B->lock)
    Leave(B->lock);
  return 0;
}
int settled(int N) {
  struct lock L = {0, 0};
  struct box B = {N, &L, 5}, C = {N, 0, 7};
  int R = settle(&B, N) + settle(&C, N - 2) * 10 + settle(&B, 3) * 100;
  return R * 7 + (int)(B.number + C.total * 3 + B.total * 5) + L.times * 1000 +
         L.held;
}
)C",
                              "settled",
                              {"lock", "box", "enter", "leave", "Enter",
                               "Leave", "settle", "settled"},
                              {0, 1, 2, -3, 1000});
    expectHighCRunsLikeSource(
        Flags, R"C(
struct token {
  int (*visit)(void *, int, const char *, int);
  void *state;
  int kind;
};
static int count(void *State, int Kind, const char *Text, int Length) {
  *(int *)State += Kind * Length + Text[0];
  return Length;
}
static int skip(void *State, int Kind, const char *Text, int Length) {
  *(int *)State -= Kind + Text[Length - 1];
  return 1;
}
static int (*volatile Visitors[2])(void *, int, const char *, int) = {count,
                                                                      skip};
__attribute__((noinline)) int walk(struct token *T, const char *Text) {
  return T->visit(T->state, T->kind, Text, 3) + 1;
}
int visited(int N) {
  int State = 0;
  struct token T;
  T.kind = N;
  T.state = &State;
  T.visit = Visitors[N & 1];
  return walk(&T, "one") * 1000 + State;
}
)C",
        "visited", {"token", "count", "skip", "Visitors", "walk", "visited"},
        {0, 1, 2, -3, 1000});
  }
}

// glibc names what a bare standard does not list by names reserved to it, and
// a program compiled so describes its struct tm with them.  The unit includes
// <time.h> for the call and must not define the record a second time.
TEST_F(HighCMemberValues, ARecordOfTheCLibraryIsItsHeaders) {
  std::vector<std::string> Strict = Flags;
  Strict.push_back("-std=c11");
  for (const bool Route : {false, true}) {
    LLVMC = Route;
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    expectHighCRunsLikeSource(Strict, R"C(
#include <time.h>
__attribute__((noinline)) int dayOf(struct tm *When, int Days) {
  When->tm_mday += Days;
  if (mktime(When) == (time_t)-1)
    return -1;
  return When->tm_yday * 100 + When->tm_wday * 10 + When->tm_mon;
}
int dayAfter(int N) {
  struct tm When = {0};
  When.tm_year = 101;
  When.tm_mon = 1;
  When.tm_mday = 3;
  When.tm_hour = 12;
  return dayOf(&When, N & 0xFFF);
}
)C",
                              "dayAfter", {"dayAfter", "dayOf"},
                              {0, 1, 30, 400, 4095});
  }
}
