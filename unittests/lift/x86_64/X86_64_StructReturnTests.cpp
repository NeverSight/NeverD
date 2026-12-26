//===- X86_64_StructReturnTests.cpp - Multi-register returns in HighC -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// System V x86-64 returns a small struct in up to two registers per class.
// The callee returns the record of every field, and the caller reads each
// one.  Each kernel is decompiled to HighC and run on the host against its
// own C.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

class X86_64_StructReturn : public HighCHostExecutionTest {
protected:
  /// Expects \p Entry of \p Kernel to run like its source at each
  /// optimization level, as HighC and as the C of the LLVM route.
  void expectBothRoutesRunLikeSource(const std::string &Kernel,
                                     const std::string &Entry,
                                     std::initializer_list<const char *> Names,
                                     std::initializer_list<int> Values) {
    for (const char *Level : {"-O0", "-O1", "-O2", "-Os"})
      for (const bool ThroughLLVM : {false, true}) {
        SCOPED_TRACE(std::string(Level) + (ThroughLLVM ? " llvm" : " high"));
        KernelOptimization = Level;
        LLVMC = ThroughLLVM;
        expectHighCRunsLikeSource(
            {"-target", "x86_64-linux-gnu", "-fno-inline"}, Kernel, Entry,
            Names, Values);
        if (HasFatalFailure() || IsSkipped())
          return;
      }
  }
};

// Two doubles return in xmm0 and xmm1; the second is no zero.
TEST_F(X86_64_StructReturn, TwoDoublesReturnBoth) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
typedef struct { double a, b; } dd;
dd mkdd(int x) __attribute__((noinline));
int retdd(int x) {
  dd r = mkdd(x);
  return (int)r.a ^ ((int)r.b * 9);
}
dd mkdd(int x) {
  dd r;
  r.a = (double)(x >> 2) + 0.25;
  r.b = (double)(x >> 4) - 1.75;
  return r;
}
)C",
                            "retdd", {"retdd", "mkdd", "dd"}, {-3, 0, 1, 77});
}

// A double and a long return in xmm0 and rax.  The record of the registers
// mixes the classes and lists rax first, the reverse of the source members.
TEST_F(X86_64_StructReturn, ADoubleAndALongReturnBoth) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
typedef struct { double d; long l; } dl;
dl mkdl(int x) __attribute__((noinline));
int retdl(int x) {
  dl r = mkdl(x);
  return (int)r.d ^ (int)(r.l * 7);
}
dl mkdl(int x) {
  dl r;
  r.d = (double)(x >> 3) - 0.5;
  r.l = (long)x * 3 + 1;
  return r;
}
)C",
                            "retdl", {"retdl", "mkdl", "dl"}, {-3, 0, 1, 77});
}

// An int and a double return in rax and xmm0, in the source members' order.
TEST_F(X86_64_StructReturn, AnIntAndADoubleReturnBoth) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
typedef struct { int i; double d; } id;
id mkid(int x) __attribute__((noinline));
int retid(int x) {
  id r = mkid(x);
  return r.i * 5 ^ (int)r.d;
}
id mkid(int x) {
  id r;
  r.i = x * 9 - 4;
  r.d = (double)(x >> 1) + 2.5;
  return r;
}
)C",
                            "retid", {"retid", "mkid", "id"}, {-3, 0, 1, 77});
}

// Two floats share xmm0's low eightbyte.  The callee returns the register's
// whole vector, and the caller reads both lanes of it.
TEST_F(X86_64_StructReturn, TwoFloatsReturnPackedInOneRegister) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
typedef struct { float a, b; } ff;
ff mkff(int x) __attribute__((noinline));
int retff(int x) {
  ff r = mkff(x);
  return (int)r.a ^ ((int)r.b * 5);
}
ff mkff(int x) {
  ff r;
  r.a = (float)(x >> 3);
  r.b = (float)(x >> 1) + 1.0f;
  return r;
}
)C",
                            "retff", {"retff", "mkff", "ff"},
                            {-3, 0, 1, 77, 0x34567});
}

// A vector returns whole in xmm0.
TEST_F(X86_64_StructReturn, AVectorReturnsAllItsLanes) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
typedef unsigned v4su __attribute__((vector_size(16)));
v4su mk4(unsigned x) __attribute__((noinline));
int use4(int x) {
  v4su v = mk4((unsigned)x);
  return (int)(v[0] ^ v[3] * 3u ^ v[1] << 2);
}
v4su mk4(unsigned x) {
  v4su v = {x, x + 1u, x, x * 7u};
  return v + v;
}
)C",
                            "use4", {"use4", "mk4", "v4su"},
                            {-3, 0, 1, 77, 0x12345678});
}

// A float takes the low half of xmm0's eightbyte; the rest is the record's
// padding, which the register held on entry, and returns as zero.
TEST_F(X86_64_StructReturn, AFloatAndADoubleReturnWithoutTheirPadding) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
typedef struct { float f; double d; } fd;
fd mkfd(int x) __attribute__((noinline));
int retfd(int x) {
  fd r = mkfd(x);
  return (int)r.f ^ ((int)r.d * 5);
}
fd mkfd(int x) {
  fd r;
  r.f = (float)(x >> 3);
  r.d = (double)(x >> 1) + 1.5;
  return r;
}
)C",
                            "retfd", {"retfd", "mkfd", "fd"},
                            {-3, 0, 1, 77, 0x34567});
}

// Three floats fill xmm0's eightbyte and half of xmm1's, where `cvtsi2ss`
// writes the low float over the rest of what xmm1 held on entry.
TEST_F(X86_64_StructReturn, ThreeFloatsReturnWithoutTheirPadding) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
typedef struct { float a, b, c; } f3;
f3 mkf3(int x) __attribute__((noinline));
int retf3(int x) {
  unsigned h = (unsigned)x, acc = 0;
  for (int i = 0; i < 96; i++) {
    h = h * 1103515245u + 12345u;
    f3 r = mkf3((int)h);
    acc = acc * 131u + (unsigned)((int)r.a ^ ((int)r.b * 3) ^ ((int)r.c * 5)) +
          (unsigned)i;
  }
  return (int)acc;
}
f3 mkf3(int x) {
  f3 r;
  r.a = (float)(x >> 2);
  r.b = (float)(x >> 5);
  r.c = (float)(x >> 1);
  return r;
}
)C",
                            "retf3", {"retf3", "mkf3", "f3"},
                            {-3, 0, 1, 77, 0x56789});
}

// A caller that changes the double hands the integer back as its callee left
// it, and so does one that returns a double alone: the two are the same
// instructions, and only what their own callers read tells them apart.
TEST_F(X86_64_StructReturn, ARecordHandedBackKeepsBothRegisters) {
  expectBothRoutesRunLikeSource(
      R"C(
typedef struct { long n; double d; } nd;
nd mknd(int x) __attribute__((noinline));
nd addnd(int x, double y) __attribute__((noinline));
nd twicend(int x) __attribute__((noinline));
double sumnd(int x, double y) __attribute__((noinline));
int retnd(int x) {
  nd r = twicend(x);
  return (int)r.d ^ (int)(r.n * 7) ^ (int)sumnd(x, 3.5);
}
nd twicend(int x) {
  nd r = addnd(x, 1.25);
  r.n += 5;
  return r;
}
nd addnd(int x, double y) {
  nd r = mknd(x);
  r.d += y;
  return r;
}
double sumnd(int x, double y) { return mknd(x).d + y; }
nd mknd(int x) {
  nd r;
  r.n = (long)x * 3 + 1;
  r.d = (double)(x >> 1) - 0.5;
  return r;
}
)C",
      "retnd", {"retnd", "mknd", "addnd", "twicend", "sumnd", "nd"},
      {-3, 0, 1, 77});
}

// Each caller reads the register of the member it wants, on one path or on
// both, and the callee returns the record to all of them.
TEST_F(X86_64_StructReturn, CallersThatReadOneRegisterShareTheRecord) {
  expectBothRoutesRunLikeSource(
      R"C(
typedef struct { long n; double d; } nd;
nd mknd(int x) __attribute__((noinline));
nd othernd(int x) __attribute__((noinline));
double onlyd(int x) __attribute__((noinline));
long onlyn(int x) __attribute__((noinline));
double joined(int x) __attribute__((noinline));
int wholed(int x) __attribute__((noinline));
int wholej(int x) __attribute__((noinline));
int retone(int x) {
  return wholed(x) ^ (int)(onlyn(x) * 5) ^ wholej(x);
}
int wholed(int x) { return (int)(onlyd(x) * 8.0); }
int wholej(int x) { return (int)(joined(x) * 9.0); }
static const double weights[4] = {0.75, -2.5, 6.5, 11.25};
double onlyd(int x) { return mknd(x).d; }
long onlyn(int x) { return mknd(x).n + 2; }
double joined(int x) {
  nd r = x > 1 ? mknd(x) : othernd(x);
  return r.n > 9 ? r.d * 3.0 : r.d;
}
nd mknd(int x) {
  nd r;
  r.n = (long)x * 11 - 4;
  r.d = weights[x & 3];
  return r;
}
nd othernd(int x) {
  nd r;
  r.n = (long)x + 9;
  r.d = weights[(x + 1) & 3];
  return r;
}
)C",
      "retone",
      {"retone", "mknd", "othernd", "onlyd", "onlyn", "joined", "wholed",
       "wholej", "nd"},
      {-3, 0, 1, 77});
}

// A float takes the low half of xmm0, and an addition to it keeps the upper
// half its callee left there: padding, which no caller reads.
TEST_F(X86_64_StructReturn, AFloatAfterALongReturnsWithoutItsPadding) {
  expectBothRoutesRunLikeSource(
      R"C(
typedef struct { long n; float f; } nf;
nf mknf(int x) __attribute__((noinline));
float sumnf(int x) __attribute__((noinline));
double widenf(int x) __attribute__((noinline));
int retnf(int x) { return (int)widenf(x) ^ (int)(sumnf(x) * 3.0f); }
double widenf(int x) { return sumnf(x) * 2.0; }
float sumnf(int x) {
  nf r = mknf(x);
  return r.f + (float)r.n;
}
nf mknf(int x) {
  nf r;
  r.n = (long)x * 6;
  r.f = (float)x * 1.5f;
  return r;
}
)C",
      "retnf", {"retnf", "mknf", "sumnf", "widenf", "nf"}, {-3, 0, 1, 77});
}

// Two floats share xmm0 beside a long in rax.  A caller that changes the low
// one hands the upper one back as its callee left it.
TEST_F(X86_64_StructReturn, TwoFloatsBesideALongKeepTheUpperOne) {
  expectBothRoutesRunLikeSource(
      R"C(
typedef struct { long n; float a, b; } nff;
nff mknff(int x) __attribute__((noinline));
nff lownff(int x, float y) __attribute__((noinline));
float firstnff(int x) __attribute__((noinline));
int foldnff(int x) __attribute__((noinline));
int wholenff(int x) __attribute__((noinline));
int retnff(int x) { return foldnff(x) ^ wholenff(x); }
int foldnff(int x) {
  nff r = lownff(x, 0.5f);
  return (int)(r.a * 4.0f) ^ (int)(r.b * 9.0f) ^ (int)r.n;
}
int wholenff(int x) { return (int)(firstnff(x) * 2.0f); }
static const float weights[4] = {0.5f, -2.25f, 6.0f, 11.5f};
nff lownff(int x, float y) {
  nff r = mknff(x);
  r.a += y;
  return r;
}
float firstnff(int x) {
  nff r = mknff(x);
  return r.a + (float)r.n;
}
nff mknff(int x) {
  nff r;
  r.n = (long)x * 3;
  r.a = weights[x & 3];
  r.b = weights[(x + 1) & 3];
  return r;
}
)C",
      "retnff",
      {"retnff", "mknff", "lownff", "firstnff", "foldnff", "wholenff", "nff"},
      {-3, 0, 1, 77});
}

// A char leaves seven bytes of rax to the record's padding, and the test of
// it reads the member, not the record.
TEST_F(X86_64_StructReturn, ATestedCharIsTheRecordsMember) {
  expectBothRoutesRunLikeSource(R"C(
typedef struct { signed char c; double d; } cd;
cd mkcd(int x) __attribute__((noinline));
double signcd(int x) __attribute__((noinline));
int retcd(int x) { return (int)(signcd(x) * 4.0); }
double signcd(int x) {
  cd r = mkcd(x);
  if (r.c < 0)
    return r.d;
  return (double)r.c + 0.25;
}
cd mkcd(int x) {
  cd r;
  r.c = (signed char)(x * 5);
  r.d = (double)x - 1.5;
  return r;
}
)C",
                                "retcd", {"retcd", "mkcd", "signcd", "cd"},
                                {-3, 0, 1, 77});
}

// `cvtsi2sd` writes a register's low lane over what the call left above it,
// so an integer turned into a double after a call reads no float of it.
TEST_F(X86_64_StructReturn, AnIntegerResultConvertedInPlaceIsNoFloat) {
  expectBothRoutesRunLikeSource(R"C(
int countof(int x) __attribute__((noinline));
double scaled(int x) __attribute__((noinline));
int retcount(int x) { return (int)scaled(x); }
double scaled(int x) {
  double d = (double)countof(x);
  return d * 1.5;
}
int countof(int x) { return (x >> 1) * 7 + 3; }
)C",
                                "retcount", {"retcount", "countof", "scaled"},
                                {-3, 0, 1, 77});
}
