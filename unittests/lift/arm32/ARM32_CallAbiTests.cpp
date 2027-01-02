#include "../../../lib/pipeline/PipelineReturnModelingDetail.h"
#include "../../HostCompiler.h"
#include "../core/SourceCallExecution.h"
#include "HighCHostExecution.h"
#include "NeverDLiftFixture.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/ir/low/SEHArm32Cookie.h"
#include "neverd/ir/low/ThumbCxxFrame.h"
#include "neverd/ir/med/MedCallClobber.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedCatchReturns.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/Loader.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <vector>

class ARM32_CallAbi : public HighCHostExecutionTest {};

// The base AAPCS (softfp) passes an external routine's float arguments in
// r0-r3, not in the VFP registers the image's own code computes in.  Here
// the VFP registers hold x + 1 and x * 0.5 while r0 and r1 carry them with a
// mantissa bit flipped, so binding the call from the VFP registers changes
// what powf receives.
TEST_F(ARM32_CallAbi, SoftFloatExternalTakesItsFloatsInCoreRegisters) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const std::string Kernel = R"C(
float powf(float, float);
int pw(int a) {
  float x = (float)a;
  union { float f; unsigned u; } b = {x + 1.0f}, e = {x * 0.5f}, r;
  b.u ^= 0x00400000u;
  e.u ^= 0x00200000u;
  r.f = powf(b.f, e.f);
  return (int)r.u;
}
)C";
  const auto Source = tmpFile("softfp-powf.c");
  const auto Object = tmpFile("softfp-powf.o");
  std::ofstream(Source) << Kernel;
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "arm-linux-gnueabi",
                               "-mcpu=cortex-a15", "-mfloat-abi=softfp", "-O2",
                               "-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;

  const auto Decompiled = decompileToHighC(Object);
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  std::ifstream Input(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(Input.good());
  const std::string C((std::istreambuf_iterator<char>(Input)),
                      std::istreambuf_iterator<char>());
  ASSERT_EQ(C.find("unknown value"), std::string::npos) << C;

  const std::string Reference = std::regex_replace(
      Kernel, std::regex("\\bpw\\("), std::string("ref_pw("));
  // Softfp returns either spelling in R0. The tail call cannot distinguish
  // the source's integer bit view from a float return, so compare its bits
  // instead of numerically converting a recovered float on the host ABI.
  const auto Program = tmpFile("softfp-powf-host.exe");
  std::ofstream(tmpFile("softfp-powf-host.c")) << C << "\n"
                                               << Reference << R"C(
int main(void) {
  static const int Values[] = {-2, 0, 1, 2, 3, 4, 6};
  for (unsigned I = 0; I != sizeof(Values) / sizeof(Values[0]); ++I)
    if (__builtin_bit_cast(unsigned, pw(Values[I])) != (unsigned)ref_pw(Values[I]))
      return 1;
  return 0;
}
)C";
  std::vector<std::string> LinkArgs{"-std=gnu11", "-O2",
                                    tmpFile("softfp-powf-host.c").string(),
                                    "-o", Program.string()};
  neverd::test::appendHostCLinkFlags(LinkArgs, /*LinkMath=*/true);
  const auto Built = exec(NEVERD_TEST_CLANG, LinkArgs);
  ASSERT_EQ(Built.exitCode, 0) << Built.err << "\n" << C;
  const auto Run = exec(Program.string(), {});
  EXPECT_EQ(Run.exitCode, 0) << C;
}

// AAPCS returns a narrow value extended to 32 bits.  This function's -O0
// code loads its unsigned byte with LDRB, so it returns the byte
// zero-extended: its C must return an unsigned type, which the host extends
// alike, rather than sign-extend 0xA5 to 0xFFFFFFA5.
TEST_F(ARM32_CallAbi, AZeroExtendedByteReturnIsUnsigned) {
  expectHighCRunsLikeSource({"-target", "arm-linux-gnueabi", "-mcpu=cortex-a15",
                             "-mfloat-abi=softfp"},
                            R"C(
__attribute__((optnone)) int rev8(int x) {
  unsigned char b = (unsigned char)x;
  b = (unsigned char)(((b >> 4) & 0x0F) | ((b << 4) & 0xF0));
  b = (unsigned char)(((b >> 2) & 0x33) | ((b << 2) & 0xCC));
  b = (unsigned char)(((b >> 1) & 0x55) | ((b << 1) & 0xAA));
  return b;
}
)C",
                            "rev8", {"rev8"},
                            {0, 1, -1, 0xA5, 0x80, 0x55AA, 0x12345678});
}

// In a softfp image, Clang gives a static function the VFP convention, so
// `acc` passes `ha` its doubles in d0 and d1 and takes the result from d0.
// The call reads the registers ha reads, not r0-r3.
TEST_F(ARM32_CallAbi, ALocalVfpCalleeTakesItsDoublesInVfpRegisters) {
  expectHighCRunsLikeSource({"-target", "arm-linux-gnueabi", "-mcpu=cortex-a15",
                             "-mfloat-abi=softfp", "-ffp-contract=off"},
                            R"C(
static double ha(double, double) __attribute__((noinline));
int acc(int a) {
  double v = (double)a;
  for (int i = 0; i < 8; i++)
    v = ha(v, (double)i + 1.0);
  return (int)v;
}
static double ha(double a, double b) { return a * 0.5 + b * b - a / b; }
)C",
                            "acc", {"acc", "ha"},
                            {0, 1, -1, 7, 0x55, -1000, 0x12345});
}

// Eight integer arguments through a function pointer: r0-r3 and four stack
// slots.  The -O0 code stores the slots last first, [sp+12] four stores
// before the call, which still passes the eighth argument.  The pointer
// travels in a 32-bit local.
TEST_F(ARM32_CallAbi, AnIndirectCallPassesEveryStackArgument) {
  KernelOptimization = "-O0";
  HostFlags = {"-m32"};
  expectHighCRunsLikeSource({"-target", "arm-linux-gnueabi", "-mcpu=cortex-a15",
                             "-mfloat-abi=softfp"},
                            R"C(
static int t8(int a, int b, int c, int d, int e, int f, int g, int h)
    __attribute__((noinline));
int ind8(int a) {
  unsigned w = (unsigned)a ^ 0x5A5Au;
  int acc = 0;
  int (*fp)(int, int, int, int, int, int, int, int) = t8;
  __asm__("" : "+r"(fp));
  for (int i = 0; i < 4; i++) {
    w = w * 1664525u + 1013904223u;
    acc = acc * 131 + fp((int)w, (int)(w >> 2), (int)(w >> 5), (int)(w >> 9),
                         (int)(w >> 13), (int)(w >> 19), (int)(w >> 24),
                         (int)(w >> 28));
  }
  return acc;
}
static int t8(int a, int b, int c, int d, int e, int f, int g, int h) {
  return a - b * 2 + c * 3 - d * 4 + e * 5 - f * 6 + g * 7 - h * 8;
}
)C",
                            "ind8", {"ind8", "t8"},
                            {0, 1, -1, 0x7F00, 0x55AA, 0x12345678});
}

// Twelve variadic ints: r1-r3 and nine on the stack, which the callee's
// va_arg walk reads in place above its frame.  The callee takes them as
// trailing parameters, seeded where the walk reads them.
TEST_F(ARM32_CallAbi, AVariadicCalleeReadsItsStackArgumentsInPlace) {
  HostFlags = {"-m32"};
  expectHighCRunsLikeSource({"-target", "arm-linux-gnueabi", "-mcpu=cortex-a15",
                             "-mfloat-abi=softfp"},
                            R"C(
int vmany(int n, ...) __attribute__((noinline));
int vmany_e(int x) {
  unsigned u = (unsigned)x;
  return vmany(12, (int)u, (int)(u + 1u), (int)(u * 2u), (int)(u ^ 3u),
               (int)(u - 4u), (int)(u * 5u), (int)(u + 6u), (int)(u ^ 7u),
               (int)(u - 8u), (int)(u * 9u), (int)(u + 10u), (int)(u ^ 11u));
}
int vmany(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  int s = 0;
  for (int i = 0; i < n; i++)
    s = s * 131 + __builtin_va_arg(ap, int);
  __builtin_va_end(ap);
  return s;
}
)C",
                            "vmany_e", {"vmany_e", "vmany"},
                            {0, 1, -1, 0x23456, 77});
}

namespace {
const std::vector<std::string> SoftFp = {
    "-target", "arm-linux-gnueabi", "-mcpu=cortex-a15", "-mfloat-abi=softfp"};

/// The text of \p Name's definition in \p C, or empty.
std::string definitionOf(const std::string &C, const std::string &Name) {
  const size_t Begin = C.find(" " + Name + "(");
  for (size_t At = Begin; At != std::string::npos;
       At = C.find(" " + Name + "(", At + 1)) {
    const size_t Open = C.find_first_of(";{", At);
    if (Open == std::string::npos || C[Open] != '{')
      continue;
    const size_t End = C.find("\n}\n", Open);
    return C.substr(At, End == std::string::npos ? End : End - At);
  }
  return {};
}
} // namespace

// Two incoming edges set both outgoing AAPCS32 stack words to different
// values. A halfword store on each edge leaves the upper bytes unknown.
TEST_F(ARM32_CallAbi, DifferentIncomingStackWordsReachTheJoinedCall) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Assembly = tmpFile("joined-stack-words.s");
  const auto Object = tmpFile("joined-stack-words.o");
  std::ofstream(Assembly) << R"S(
.syntax unified
.thumb
.globl consume_six
.type consume_six,%function
.thumb_func
consume_six:
  adds r0,r1
  adds r0,r2
  adds r0,r3
  ldr r1,[sp]
  adds r0,r1
  ldr r1,[sp,#4]
  add.w r0,r0,r1,lsl #1
  bx lr
.size consume_six,.-consume_six
.macro caller name, partial, offset=0
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4,r5,r6,lr}
  sub sp,#8
  cmp r0,#0
  beq 1f
  movs r4,#17
  movs r5,#18
  .if \partial
  str r4,[sp,#\offset]
  strh r5,[sp,#\offset+4]
  .else
  strd r4,r5,[sp,#\offset]
  .endif
  b 2f
1:movs r5,#51
  movs r6,#52
  str r5,[sp,#\offset]
  .if \partial
  strh r6,[sp,#\offset+4]
  .else
  str r6,[sp,#\offset+4]
  .endif
2:.if \offset
  add sp,#8
  pop.w {r4,r5,r6,lr}
  b.w consume_six
  .else
  bl consume_six
  add sp,#8
  pop {r4,r5,r6,pc}
  .endif
.size \name,.-\name
.endm
caller stack_pair_join,0
caller stack_pair_partial,1
// Tail calls put their arguments above the restored 24-byte frame.
caller stack_pair_tail,0,24
caller stack_pair_tail_partial,1,24
)S";
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "thumbv7-linux-gnueabihf", "-c",
                               Assembly.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  const auto Decompiled = decompileToHighC(Object);
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  std::ifstream Input(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(Input.good());
  const std::string C((std::istreambuf_iterator<char>(Input)),
                      std::istreambuf_iterator<char>());
  for (const char *Name : {"stack_pair_partial", "stack_pair_tail_partial"}) {
    const std::string Partial = definitionOf(C, Name);
    const size_t Missing = Partial.find("__builtin_trap()");
    ASSERT_NE(Missing, std::string::npos) << Partial;
    EXPECT_EQ(Partial.find("__builtin_trap()", Missing + 1), std::string::npos)
        << Partial;
  }
  source_call_execution_test::compileAndRun(C + R"C(
int main(void) {
  return stack_pair_join(1, 2, 3, 4) != 63 ||
         stack_pair_join(0, 2, 3, 4) != 164 ||
         stack_pair_tail(1, 2, 3, 4) != 63 ||
         stack_pair_tail(0, 2, 3, 4) != 164;
}
)C");
}

// A 64-bit argument takes an even-odd register pair: r3 (after three narrow
// arguments) or r1 (after one) carries nothing, and the caller never sets it.
// Neither callee reads the register, so each call passes zero there.  In
// `mixarg` r1 is a loop join whose entry arm is the register's incoming
// value; the callee returns r0:r1 and writes r1 before it returns.
TEST_F(ARM32_CallAbi, APaddingRegisterTheCalleeNeverReadsPassesZero) {
  HostFlags = {"-m32"};
  expectHighCRunsLikeSource(SoftFp, R"C(
static long long hm(signed char a, short b, int c, long long d)
    __attribute__((noinline));
int pmix(int a) {
  unsigned w = (unsigned)a | 1u;
  long long acc = 0;
  for (int i = 0; i < 48; i++) {
    w = w * 1103515245u + 12345u;
    long long d = ((long long)(unsigned)w << 19) ^ ((long long)i * 2654435761LL);
    acc += hm((signed char)(w >> 2), (short)(w >> 7), (int)w, d);
  }
  return (int)(acc ^ (acc >> 32));
}
static long long hm(signed char a, short b, int c, long long d) {
  return (long long)a * 1000003LL + (long long)b * 131 + (long long)c +
         (d ^ (d >> 17));
}
)C",
                            "pmix", {"pmix", "hm"}, {0, 1, -1, 0x55AA, 77});
  expectHighCRunsLikeSource(SoftFp, R"C(
static long long ma(int x, long long y, int z) __attribute__((noinline));
int mixarg(int a) {
  unsigned w = (unsigned)a ^ 0xa5u;
  long long acc = 0;
  for (int i = 0; i < 40; i++) {
    w = w * 22695477u + 1u;
    long long y = (long long)(int)w * (long long)(int)(w >> 9);
    long long r = ma((int)(w >> 3), y, (int)(w >> 17));
    acc += r ^ (r >> 32);
  }
  return (int)(acc ^ (acc >> 32));
}
static long long ma(int x, long long y, int z) {
  return y + (long long)x * (long long)z + ((y >> 32) ^ (long long)(x + z));
}
)C",
                            "mixarg", {"mixarg", "ma"}, {0, 1, -1, 0x55AA, 77});
}

// An 8-byte stack argument is 8-byte aligned: the 4-byte lane before it is
// never stored.  Inside a loop the previous call ends the stored-slot proof
// (recoverCallAbi keeps the position unknown), and the callee's body, which
// reads no byte of the lane, lets the call pass zero.
TEST_F(ARM32_CallAbi, AStackPaddingLaneTheCalleeNeverReadsPassesZero) {
  HostFlags = {"-m32"};
  for (const char *Level : {"-O0", "-O2"}) {
    KernelOptimization = Level;
    expectHighCRunsLikeSource(SoftFp, R"C(
static long long hmw(int a, long long b, int c, long long d, int e, long long f)
    __attribute__((noinline));
int amixw(int a) {
  unsigned w = (unsigned)a | 1u;
  long long acc = 0;
  for (int i = 0; i < 32; i++) {
    w = w * 1103515245u + 12345u;
    long long b = ((long long)(unsigned)w << 19) ^ ((long long)i * 2654435761LL);
    acc = acc * 131 +
          hmw((int)w, b, (int)(w >> 3), b ^ 0x55557777LL, (int)(w >> 7), b * 3);
  }
  return (int)(acc ^ (acc >> 31));
}
static long long hmw(int a, long long b, int c, long long d, int e, long long f) {
  return (long long)a + b - (long long)c * 5 + d * 3 - (long long)e + f;
}
)C",
                              "amixw", {"amixw", "hmw"},
                              {0, 1, -1, 0x55AA, 77});
  }
}

// The callers declare pair-aligned prototypes; the definitions, bound to the
// same symbols, take every lane as an int.  Where a definition reads the lane
// its caller left unset (directly, through a tail call, through an escaped
// address, or by returning r1 as it was passed), the call keeps its unknown
// value.  `ok` reads neither padding lane and passes zero.
TEST_F(ARM32_CallAbi, APaddingPositionTheCalleeReadsKeepsItsUnknownValue) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const std::string Kernel = R"C(
#define NI __attribute__((noinline))
#define STACK_CALLER(N) int N(int a) { unsigned h = a, acc = 0; \
  for (int i = 0; i < 9; i++) { h = h * 1103515245u + 12345u; \
    acc = acc * 131u + (unsigned)N##_callee((int)h, ((long long)h << 20) ^ i, \
                                            (int)(h >> 5), ((long long)h << 16) + i); } \
  return (int)acc; }
#define R1_CALLER(N) int N(int a) { unsigned w = (unsigned)a ^ 0xa5u; long long acc = 0; \
  for (int i = 0; i < 40; i++) { w = w * 22695477u + 1u; \
    long long y = (long long)(int)w * (long long)(int)(w >> 9); \
    long long r = N##_callee((int)(w >> 3), y, (int)(w >> 17)); acc += r ^ (r >> 32); } \
  return (int)(acc ^ (acc >> 32)); }
struct tail { int c, p5, dlo, dhi; };

int rdpad_callee(int, long long, int, long long) __asm__("rdpad_sym");
NI int rdpad_def(int a, int p1, int blo, int bhi, int c, int p5, int dlo, int dhi) __asm__("rdpad_sym");
NI int rdpad_def(int a, int p1, int blo, int bhi, int c, int p5, int dlo, int dhi) {
  return a + blo * 3 + bhi * 5 + c * 7 + p5 * 11 + dlo * 13 + dhi * 17; }
STACK_CALLER(rdpad)

int fwd_callee(int, long long, int, long long) __asm__("fwd_sym");
NI int fwd_def(int a, int p1, int blo, int bhi, int c, int p5, int dlo, int dhi) __asm__("fwd_sym");
NI int fwd_def(int a, int p1, int blo, int bhi, int c, int p5, int dlo, int dhi) {
  return rdpad_def(a, p1, blo, bhi, c, p5, dlo, dhi); }
STACK_CALLER(fwd)

NI int sum(const struct tail *t) { return t->c + t->p5 * 3 + t->dlo * 5 + t->dhi * 7; }
int esc_callee(int, long long, int, long long) __asm__("esc_sym");
NI int esc_def(int a, int p1, int blo, int bhi, struct tail t) __asm__("esc_sym");
NI int esc_def(int a, int p1, int blo, int bhi, struct tail t) { return sum(&t) + a + blo + bhi; }
STACK_CALLER(esc)

int ok_callee(int, long long, int, long long) __asm__("ok_sym");
NI int ok_def(int a, int p1, int blo, int bhi, int c, int p5, int dlo, int dhi) __asm__("ok_sym");
NI int ok_def(int a, int p1, int blo, int bhi, int c, int p5, int dlo, int dhi) {
  return a + blo * 3 + bhi * 5 + c * 7 + dlo * 13 + dhi * 17; }
STACK_CALLER(ok)

long long rdr1_callee(int, long long, int) __asm__("rdr1_sym");
NI long long rdr1_def(int x, int p1, int ylo, int yhi, int z) __asm__("rdr1_sym");
NI long long rdr1_def(int x, int p1, int ylo, int yhi, int z) {
  return (long long)x * z + p1 * 9 + ylo + ((long long)yhi << 32); }
R1_CALLER(rdr1)

long long retr1_callee(int, long long, int) __asm__("retr1_sym");
NI long long retr1_def(int x, int p1, int ylo, int yhi, int z) __asm__("retr1_sym");
NI long long retr1_def(int x, int p1, int ylo, int yhi, int z) {
  return ((long long)p1 << 32) | (unsigned)(x * z + ylo + yhi); }
R1_CALLER(retr1)

extern int (*hook)(int);
long long ind_callee(int, long long, int) __asm__("ind_sym");
NI long long ind_def(int x, int p1, int ylo, int yhi, int z) __asm__("ind_sym");
NI long long ind_def(int x, int p1, int ylo, int yhi, int z) {
  return hook(x) + (long long)z + ylo + ((long long)yhi << 32); }
R1_CALLER(ind)
int (*hook)(int);
)C";
  const auto Source = tmpFile("padding-readers.c");
  const auto Object = tmpFile("padding-readers.o");
  std::ofstream(Source) << Kernel;
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "arm-linux-gnueabi",
                               "-mcpu=cortex-a15", "-mfloat-abi=softfp", "-O2",
                               "-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  const auto Decompiled = decompileToHighC(Object);
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  std::ifstream Input(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(Input.good());
  const std::string C((std::istreambuf_iterator<char>(Input)),
                      std::istreambuf_iterator<char>());
  for (const char *Reader : {"rdpad", "fwd", "esc", "rdr1", "retr1", "ind"}) {
    const std::string Body = definitionOf(C, Reader);
    ASSERT_FALSE(Body.empty()) << Reader << C;
    EXPECT_NE(Body.find("(__builtin_trap(), 0 /* no recovered semantics"),
              std::string::npos)
        << Reader << Body;
  }
  const std::string Unread = definitionOf(C, "ok");
  ASSERT_FALSE(Unread.empty()) << C;
  EXPECT_EQ(Unread.find("__builtin_trap()"), std::string::npos) << Unread;
}

// `lsreq r9, r1, r10; tsteq r9, #1` tests the value the first instruction
// computed: both select on one condition, so the test never reads what r9
// held before, which is the caller's on the first iteration.
TEST_F(ARM32_CallAbi, APredicatedTestReadsThePredicatedResultItFollows) {
  HostFlags = {"-m32"};
  expectHighCRunsLikeSource(SoftFp, R"C(
static const unsigned char br[32] = {1, 3, 5, 6, 4, 2, 1, 1, 2, 2, 3, 5, 6, 4, 5, 6,
                                     1, 3, 3, 4, 4, 2, 5, 1, 6, 2, 3, 5, 6, 4, 1, 2};
int paren(int a) {
  unsigned s = (unsigned)a, out = 0;
  for (int it = 0; it < 96; it++) {
    s = s * 1103515245u + 12345u;
    unsigned acc = s;
    unsigned st[32];
    int sp = 0;
    unsigned ok = 1u, maxd = 0u;
    for (int i = 0; i < 32; i++) {
      unsigned c = br[i];
      if (c == 1u || c == 3u || c == 5u) {
        if (sp < 32) { st[sp++] = c; if ((unsigned)sp > maxd) maxd = (unsigned)sp; }
      } else {
        if (sp > 0) { unsigned op = st[--sp]; if (op + 1u != c) ok = 0u; }
        else ok = 0u;
      }
      acc = acc * 131u + (unsigned)sp;
    }
    acc = acc * 131u + ok + maxd + (sp == 0 ? 1u : 0u);
    out = out * 1311u + acc;
  }
  return (int)out;
}
)C",
                            "paren", {"paren", "br"}, {0, 1, -1, 0x55AA, 77});
}

// The rewrite needs every reader to sit under the same condition.  r9's
// incoming value stays unknown where an unconditional instruction reads the
// predicated result (an add, a store); the predicated compare beside it
// reads the chosen arm.
TEST_F(ARM32_CallAbi, APredicatedResultReadOnEveryPathKeepsItsUnknownValue) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const std::string Kernel = R"C(
#define NK __attribute__((naked, noinline))
NK int later_read(int a, int b) { __asm__("push {r4, r9, lr}\n\ttst r0, #1\n\tlsreq r9, r1, #2\n\ttsteq r9, #1\n\tmoveq r0, #5\n\tadd r0, r0, r9\n\tpop {r4, r9, pc}"); }
NK int stored(int a, int *p) { __asm__("push {r4, r9, lr}\n\ttst r0, #1\n\tlsreq r9, r0, #2\n\tstr r9, [r1]\n\tmov r0, #0\n\tpop {r4, r9, pc}"); }
NK int only_tested(int a, int b) { __asm__("push {r4, r9, lr}\n\ttst r0, #1\n\tlsreq r9, r1, #2\n\ttsteq r9, #1\n\tmovne r0, #3\n\tmoveq r0, #4\n\tpop {r4, r9, pc}"); }
)C";
  const auto Source = tmpFile("predicated-readers.c");
  const auto Object = tmpFile("predicated-readers.o");
  std::ofstream(Source) << Kernel;
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "arm-linux-gnueabi",
                               "-mcpu=cortex-a15", "-mfloat-abi=softfp", "-O2",
                               "-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  const auto Decompiled = decompileToHighC(Object);
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  std::ifstream Input(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(Input.good());
  const std::string C((std::istreambuf_iterator<char>(Input)),
                      std::istreambuf_iterator<char>());
  for (const char *Observer : {"later_read", "stored"}) {
    const std::string Body = definitionOf(C, Observer);
    ASSERT_FALSE(Body.empty()) << Observer << C;
    EXPECT_NE(Body.find("(__builtin_trap(), 0 /* incoming register has no "
                        "definition"),
              std::string::npos)
        << Observer << Body;
  }
  const std::string Tested = definitionOf(C, "only_tested");
  ASSERT_FALSE(Tested.empty()) << C;
  EXPECT_EQ(Tested.find("__builtin_trap"), std::string::npos) << Tested;
}

// A function that returns nothing asks for no value of r0 at its end.  On
// the way through its first call each round has there what `free` left: no
// value at all, and no reason to stop.
TEST_F(ARM32_CallAbi, AVoidExitAsksForNothingAVoidCallLeft) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Assembly = tmpFile("void-exit.s");
  const auto Object = tmpFile("void-exit.o");
  std::ofstream(Assembly) << R"S(
.syntax unified
.thumb
.globl walk
.type walk,%function
.thumb_func
walk:
  push {r4,r5,r6,lr}
  mov r4,r0
1:ldr r0,[r4]
  cbz r0,2f
  bl free
2:ldr r5,[r4,#4]
  cbz r5,3f
  ldr r0,[r5]
  bl free
  mov r0,r5
  bl free
3:adds r4,#8
  ldr r1,[r4]
  cmp r1,#0
  bne 1b
  pop {r4,r5,r6,pc}
.size walk,.-walk
)S";
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"-target", "thumbv7-linux-gnueabihf", "-c",
                               Assembly.string(), "-o", Object.string()});
  ASSERT_EQ(Assembled.exitCode, 0) << Assembled.err;
  const auto Decompiled = decompileToHighC(Object);
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  std::ifstream Input(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(Input.good());
  const std::string C((std::istreambuf_iterator<char>(Input)),
                      std::istreambuf_iterator<char>());
  const std::string Walk = definitionOf(C, "walk");
  ASSERT_FALSE(Walk.empty()) << C;
  EXPECT_NE(C.find("void walk("), std::string::npos) << C;
  EXPECT_NE(Walk.find("free("), std::string::npos) << Walk;
  EXPECT_EQ(Walk.find("__builtin_trap"), std::string::npos) << Walk;
}

using namespace neverd;

namespace {
/// A Thumb PE image of \p Code at 0x401000, which starts with the thunk of
/// the import \p Imported, `movw ip, #0x2000; movt ip, #0x40; ldr.w pc,
/// [ip]`, registered as the loader registers it, and the function \p Name
/// at \p Entry when given.
BinaryImage thumbThunkImage(std::vector<uint8_t> Code, const char *Imported,
                            va_t Entry = 0, const char *Name = nullptr) {
  constexpr va_t Text = 0x401000, Slot = 0x402000;
  const std::vector<uint8_t> Thunk = {0x42, 0xF2, 0x00, 0x0C, 0xC0, 0xF2,
                                      0x40, 0x0C, 0xDC, 0xF8, 0x00, 0xF0};
  std::copy(Thunk.begin(), Thunk.end(), Code.begin());
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Mode = InstructionMode::Thumb;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x400000;
  Img.Entry = Entry ? Entry : Text;
  Segment Seg;
  Seg.Name = ".text";
  Seg.VA = Text;
  Seg.Size = Seg.FileSz = Code.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = std::move(Code);
  Img.Segments.push_back(std::move(Seg));
  Segment Idata;
  Idata.Name = ".idata";
  Idata.VA = Slot;
  Idata.Size = Idata.FileSz = 4;
  Idata.Data.resize(4);
  Idata.Flags = SegmentFlags::Readable;
  Img.Segments.push_back(std::move(Idata));
  Import Imp;
  Imp.Module = "api-ms-win-crt-stdio-l1-1-0.dll";
  Imp.Name = Imported;
  Imp.IATAddr = Slot;
  Img.Imports.push_back(std::move(Imp));
  if (Entry) {
    Symbol Function = Symbol::makeFunc(Entry);
    Function.Name = Name;
    Img.Symbols.push_back(std::move(Function));
  }
  scanImportThunks(Img);
  EXPECT_EQ(Img.ImportStubIndices.count(Text), 1u);
  return Img;
}

TEST(ARM32TrapTermination, OnlyTheTrapOfTheImagesCompilerEndsItsCaller) {
  constexpr va_t Entry = 0x401010;
  struct Example {
    std::vector<uint8_t> Trap;
    BinaryFormat Format;
    bool Stops;
    bool Relocatable = false;
  };
  for (const Example &E :
       {Example{{0xfb, 0xde}, BinaryFormat::COFF, true},
        Example{{0xfb, 0xde}, BinaryFormat::COFF, false, true},
        Example{{0xfe, 0xde}, BinaryFormat::COFF, false},
        Example{{0xfa, 0xde}, BinaryFormat::COFF, false},
        Example{{0xf0, 0xf7, 0xfb, 0xa0}, BinaryFormat::COFF, false},
        Example{{0xff, 0xde}, BinaryFormat::COFF, false},
        Example{{0x08, 0xbf, 0xfb, 0xde}, BinaryFormat::COFF, false},
        Example{{0xff, 0xde}, BinaryFormat::ELF, true},
        Example{{0xfe, 0xde}, BinaryFormat::ELF, true},
        Example{{0xff, 0xde}, BinaryFormat::ELF, true, true},
        Example{{0xfe, 0xde}, BinaryFormat::MachO, true},
        Example{{0xfb, 0xde}, BinaryFormat::ELF, false},
        Example{{0x00, 0xde}, BinaryFormat::ELF, false},
        Example{{0xf0, 0xf7, 0xff, 0xa0}, BinaryFormat::ELF, false},
        Example{{0x08, 0xbf, 0xff, 0xde}, BinaryFormat::ELF, false}}) {
    SCOPED_TRACE(testing::PrintToString(E.Trap));
    std::vector<uint8_t> Code(16);
    Code.insert(Code.end(), E.Trap.begin(), E.Trap.end());
    Code.insert(Code.end(), {0x70, 0x47}); // bx lr
    auto Img = thumbThunkImage(Code, "__acrt_iob_func", Entry, "check");
    Img.Format = E.Format;
    Img.IsRelocatable = E.Relocatable;
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    CFGBuilder Builder;
    const auto Low = Builder.build(Img, Dec, Entry);
    ASSERT_FALSE(Low.Blocks.empty());
    EXPECT_EQ(lowFunctionNeverReturns(Low, Arch::ARM), E.Stops);
    InternalNoReturnIndex Index(Img, nullptr, nullptr, nullptr, nullptr);
    EXPECT_EQ(Index.neverReturns(Entry, 0), E.Stops);
    if (!E.Stops)
      continue;
    EXPECT_TRUE(
        llvm::toString(validateLowInstructionBoundaries(
                           Low, LowInstructionBoundaryRequirement::Required))
            .empty());
    auto Changed = Low.Blocks.front();
    ASSERT_EQ(Changed.Ops.size(), 2u);
    Changed.Ops.front().Inputs[0] = NdVar::address(Entry, 4);
    EXPECT_FALSE(
        llvm::toString(validateLowInstructionBoundaries(Changed)).empty());
    Changed = Low.Blocks.front();
    Changed.Ops.back().Inputs[1] = NdVar::cst(0xfa, 2);
    EXPECT_FALSE(
        llvm::toString(validateLowInstructionBoundaries(Changed)).empty());
  }
}

/// The UCRT's header declaration of `__stdio_common_vfprintf`, which a
/// Windows image's calls of it follow.
class StdioHeader final : public NullDebugContext {
public:
  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    if (Name != "__stdio_common_vfprintf")
      return std::nullopt;
    FunctionSym Function;
    Function.Name = Name.str();
    Function.ReturnType = NdType::makeInt(4, true);
    Function.CallConv = DebugCallConv::Cdecl;
    Function.PrototypeFromHeader = true;
    // An ARM pointer is four bytes.
    const auto Pointer = [] {
      TypeRef Type = NdType::makePtr();
      Type->Size = 4;
      return Type;
    };
    Function.Params = {{"_Options", NdType::makeInt(8, false)},
                       {"_Stream", Pointer()},
                       {"_Format", Pointer()},
                       {"_Locale", Pointer()},
                       {"_ArgList", Pointer()}};
    return Function;
  }
};

/// The HighC of \p Img, whose imports \p Debug declares.
std::string thumbHighC(const BinaryImage &Img, DebugContext &Debug) {
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  const PipelineResult Result = Pipeline().run(Img, Context, Options, &Debug);
  EXPECT_TRUE(Result.Success) << Result.Error;
  CEmitterOptions C;
  C.TheArch = Img.Arch;
  C.Format = Img.Format;
  C.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C, &Debug));
  Out.flush();
  return Source;
}
} // namespace

namespace {
/// A Thumb PE image of \p Code at 0x401000 with the named functions.
BinaryImage
thumbImage(std::vector<uint8_t> Code,
           std::initializer_list<std::pair<va_t, const char *>> Functions) {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Mode = InstructionMode::Thumb;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x400000;
  Img.Entry = 0x401000;
  Segment Seg;
  Seg.Name = ".text";
  Seg.VA = 0x401000;
  Seg.Size = Seg.FileSz = Code.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = std::move(Code);
  Img.Segments.push_back(std::move(Seg));
  for (const auto &[Entry, Name] : Functions) {
    Symbol Function = Symbol::makeFunc(Entry);
    Function.Name = Name;
    Img.Symbols.push_back(std::move(Function));
  }
  return Img;
}
} // namespace

namespace {
/// `bl To` at \p From, as two Thumb halfwords.
std::vector<uint8_t> thumbBL(va_t From, va_t To) {
  const uint32_t Offset = static_cast<uint32_t>(To - (From + 4));
  const uint32_t S = (Offset >> 24) & 1, I1 = (Offset >> 23) & 1,
                 I2 = (Offset >> 22) & 1;
  const uint32_t J1 = (~I1 ^ S) & 1, J2 = (~I2 ^ S) & 1;
  const uint16_t High = 0xF000 | (S << 10) | ((Offset >> 12) & 0x3FF);
  const uint16_t Low =
      0xD000 | (J1 << 13) | (J2 << 11) | ((Offset >> 1) & 0x7FF);
  return {static_cast<uint8_t>(High), static_cast<uint8_t>(High >> 8),
          static_cast<uint8_t>(Low), static_cast<uint8_t>(Low >> 8)};
}
} // namespace

TEST(ARM32_DirectCalls, RegisterHomesAreNotAnExtraCallbackArgumentList) {
  constexpr va_t Caller = 0x401000;
  enum Setup { Homes, Extra, Reused, Forwarded };
  for (Setup Kind : {Homes, Extra, Reused, Forwarded}) {
    SCOPED_TRACE(int(Kind));
    // The incoming words go to private homes. One path returns without
    // calling. The other reloads each word to its original register and
    // passes it to the callback read from the first argument.
    const bool Separate = Kind == Extra || Kind == Forwarded;
    const bool Late = Kind == Extra || Kind == Reused;
    const uint8_t Base = Separate ? 1 : 0;
    std::vector<uint8_t> Code = {
        0xB0, 0xB5,             // push {r4,r5,r7,lr}
        0x86, 0xB0,             // sub sp,#24
        Base, 0xAF,             // add r7,sp,#4 or #0
        0xF8, 0x60, 0xB9, 0x60, // str r0,[r7,#12]; str r1,[r7,#8]
        0x7A, 0x60, 0x3B, 0x60, // str r2,[r7,#4]; str r3,[r7]
        0x04, 0x68};            // ldr r4,[r0]
    // A distinct stacked copy of r3 is a fifth argument even if it
    // too was stored by the predecessor and carries the same value.
    if (Kind == Forwarded)
      Code.insert(Code.end(), {0, 0x93}); // str r3,[sp]
    Code.insert(Code.end(),
                {0x00, 0x2C,                               // cmp r4,#0
                 static_cast<uint8_t>(Late ? 6 : 4), 0xD0, // beq out
                 0x3B, 0x68, 0x7A, 0x68,   // ldr r3,[r7]; ldr r2,[r7,#4]
                 0xB9, 0x68, 0xF8, 0x68}); // ldr r1,[r7,#8]; ldr r0,[r7,#12]
    // A fifth argument can occupy a slot below the homes or reuse one
    // after its last load. Neither store is a copy to a parameter home.
    if (Late)
      Code.insert(Code.end(), {17, 0x25, 0, 0x95}); // movs r5,#17; str r5,[sp]
    Code.insert(Code.end(), {0xA0, 0x47,            // blx r4
                             6, 0xB0, 0xB0, 0xBD}); // out: add sp,#24; pop
    auto Img = thumbImage(std::move(Code), {{Caller, "invoke"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.OnlyFunctionEntries = {Caller};
    const auto Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 1u);
    const auto &Call = Calls.front();
    EXPECT_TRUE(Call.IsIndirect);
    EXPECT_EQ(Call.Args.size(), Kind == Homes ? 4u : 5u);
    if (Late && Call.Args.size() > 4)
      EXPECT_TRUE(Call.Args[4].isConst() && Call.Args[4].ConstVal == 17);
    CEmitterOptions C;
    C.TheArch = Img.Arch;
    C.Format = Img.Format;
    C.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
    Out.flush();
    const auto Arguments = Kind == Homes ? "arg1, arg2, arg3);"
                           : Late        ? "arg1, arg2, arg3, 0x11);"
                                         : "arg1, arg2, arg3, arg3);";
    EXPECT_NE(Source.find(Arguments), std::string::npos) << Source;
  }
}

TEST(ARM32_DirectCalls, AJoinConsultsAnUnnamedThumbCallee) {
  constexpr va_t Caller = 0x401000, Callee = 0x401020;
  for (bool ReadsR0 : {false, true}) {
    // Set r1-r2, choose r0 along two paths and join at BL. Looking
    // only at reaching definitions makes all three look like arguments.
    std::vector<uint8_t> Code = {
        0x08, 0xB5, 2, 0x21, 3, 0x22, // push {r3,lr}; movs r1,#2; movs r2,#3
        0,    0x28, 1, 0xD0,          // cmp r0,#0; beq right
        7,    0x20, 0, 0xE0,          // movs r0,#7; b join
        8,    0x20};                  // right: movs r0,#8
    const size_t Join = Code.size();
    auto Finish = [&](bool Overwrite) {
      Code.resize(Join);
      if (Overwrite)
        Code.insert(Code.end(), {9, 0x20}); // movs r0,#9
      for (uint8_t Byte : thumbBL(Caller + Code.size(), Callee))
        Code.push_back(Byte);
      Code.insert(Code.end(), {0x08, 0xBD});
      Code.resize(Callee - Caller);
      // ADDS r0, #1 or MOVS r0, #1; BX lr.
      Code.insert(Code.end(),
                  {1, static_cast<uint8_t>(ReadsR0 ? 0x30 : 0x20), 0x70, 0x47});
    };
    Finish(false);
    auto Check = [&](bool MProfile, bool Source, va_t Patch, size_t Expected) {
      SCOPED_TRACE(::testing::Message()
                   << MProfile << " " << Source << " " << Patch);
      auto Img = thumbImage(Code, {{Caller, "caller"}});
      Img.Format = BinaryFormat::ELF;
      Img.ARMMicrocontrollerProfile = MProfile;
      if (Patch)
        Img.BytePatchRanges.emplace_back(Patch, 2);
      ASSERT_FALSE(Img.hasFunctionSymbolAt(Callee));
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.SourceProjection = Source;
      Options.MedAnalysisOnly = !Source;
      Options.OnlyFunctionEntries = {Caller};
      const auto Result = Pipeline().run(Img, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Calls = Result.MedFuncs.front().CallInfos;
      auto Call = llvm::find_if(Calls, [Callee](const MedCallInfo &C) {
        return !C.IsIndirect && C.TargetAddr == Callee;
      });
      ASSERT_NE(Call, Calls.end());
      EXPECT_EQ(Call->Args.size(), Expected);
      EXPECT_FALSE(Img.hasFunctionSymbolAt(Callee));
    };
    Check(true, true, 0, ReadsR0 ? 1u : 0u);
    Check(false, true, 0, 3);
    Check(true, false, 0, 3);
    Check(true, true, Caller + Join, 3);
    Check(true, true, Callee, 3);

    // This extra query cannot establish a wider signature.
    Code[Callee - Caller] = 0x40; // adds r0,r0,r1
    Code[Callee - Caller + 1] = 0x18;
    Check(true, true, 0, 3);

    // A fresh definition of r0 after the join ends this query.
    Finish(true);
    Check(true, true, 0, 3);

    // Instead join r2 (e.g. a timeout or a sampled flag), then set
    // r0 at the head of the call block. The callee does not read r2.
    Code[11] = Code[15] = 0x22; // movs r2,#7 or movs r2,#8
    // Do not discard an explicit r0 setup on evidence about r2 alone.
    Check(true, true, 0, ReadsR0 ? 1u : 3u);
    Check(true, true, Caller + Join + 2, 3);
    Check(false, true, 0, 3);
    Code[Callee - Caller] = 0x80; // adds r0,r0,r2
    Code[Callee - Caller + 1] = 0x18;
    Check(true, true, 0, 3);
  }
}

TEST(ARM32_DirectCalls, ASetupStoreIsNotAnImplicitStatusReturn) {
  constexpr va_t Root = 0x401000, Setup = Root + 0x20, Step = Setup + 0x20,
                 Next = Step + 0x10;
  enum Case {
    Direct,
    Tail,
    TailEntry,
    Use,
    ReadAtTail,
    ReturnAtTail,
    HandBack,
    Narrow,
    WrongBit,
    ExtraEffect,
    Unrelated,
    DifferentWidth,
    Clobber,
    Reused,
    ResultStored,
    ResultChanged,
    NoStore,
    DifferentBase,
    CallerPatch,
    LiteralPatch,
    CandidatePatch,
    External,
    Uncalled,
    Physical
  };
  for (int Index = Direct; Index <= Physical; ++Index) {
    const auto Mode = static_cast<Case>(Index);
    SCOPED_TRACE(Mode);
    std::vector<uint8_t> Code;
    auto Half = [&](uint16_t H) {
      Code.push_back(H & 255);
      Code.push_back(H >> 8);
    };
    auto Word = [&](uint32_t V) {
      Half(V & 65535);
      Half(V >> 16);
    };
    auto Transfer = [&](va_t Target, bool Tail = false) {
      auto Bytes = thumbBL(Root + Code.size(), Target);
      if (Tail)
        Bytes[3] &= ~0x40; // BL to B.W
      Code.insert(Code.end(), Bytes.begin(), Bytes.end());
    };
    Half(0xb508);
    if (Mode != Uncalled)
      Transfer(Setup);
    if (Mode == Tail || Mode == TailEntry || Mode == ReadAtTail ||
        Mode == ReturnAtTail) {
      Half(0xe8bd);
      Half(0x4008); // pop.w {r3,lr}
      Transfer(Next, true);
    } else {
      if (Mode == Use)
        Half(0x6008);
      if (Mode != HandBack)
        Half(0x2001);
      Half(0xbd08);
    }
    Code.resize(Setup - Root);
    Half(0xb508);
    Half(0x4804);
    Half(0x210c);
    Transfer(Step);
    Half(0x4b03);
    Half(Mode == ResultChanged ? 0x2002 : Mode == WrongBit ? 0x2210 : 0x2208);
    Half(Mode == NoStore        ? 0xbf00
         : Mode == ResultStored ? 0x80d8
         : Mode == Narrow       ? 0x719a
                                : 0x80da); // strh r2,[r3,#6]
    if (Mode == ExtraEffect)
      Half(0x80da);
    Half(0xbd08);
    if (Mode != ExtraEffect)
      Half(0xbf00);
    Word(0x60010003);
    Word(Mode == DifferentBase ? 0x50000000 : 0x60010000);
    Code.resize(Step - Root);
    if (Mode != Unrelated) {
      const uint16_t Mask = Mode == Narrow || Mode == DifferentWidth ? 7 : 15;
      Half(0xf020);
      Half(0x0200 | Mask); // bic.w r2,r0,#mask
      if (Mode == Clobber)
        Half(0x2004);
      if (Mode == Reused)
        Half(0x2200); // discard the bank
      Half(0xf000);
      Half(0x0300 | Mask); // and.w r3,r0,#mask
    }
    Half(0x2000);
    Half(0x4770);
    Code.resize(Next - Root);
    Half(0x2303);
    Half(0x4619);
    if (Mode == ReadAtTail)
      Half(0x4601);
    if (Mode != ReturnAtTail)
      Half(0x4618);
    Half(0x4770);
    if (Mode == External)
      Word(Setup | 1);
    // With a known separate entry the transfer is a tail call, an
    // implicit use until proved otherwise.
    auto Img = Mode == TailEntry
                   ? thumbImage(std::move(Code),
                                {{Setup, "initialize"}, {Next, "follow"}})
                   : thumbImage(std::move(Code), {{Setup, "initialize"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    if (Mode == CallerPatch)
      Img.BytePatchRanges.emplace_back(Root + 6, 2);
    if (Mode == LiteralPatch)
      Img.BytePatchRanges.emplace_back(Setup + 24, 2);
    if (Mode == CandidatePatch)
      Img.BytePatchRanges.emplace_back(Setup + 14, 2);
    PipelineOptions Opt;
    Opt.EmitDumpOutput = false;
    Opt.SourceProjection = Mode != Physical;
    Opt.MedAnalysisOnly = Mode == Physical;
    Opt.OnlyFunctionEntries = {Setup};
    llvm::LLVMContext C;
    auto R = Pipeline().run(Img, C, Opt);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    EXPECT_EQ(R.MedFuncs.front().ReturnsNoValue,
              Mode == Direct || Mode == Tail || Mode == Narrow);
  }
}

TEST(ARM32_DirectCalls, DrainCountNeedsAnUnobservedResultOnEveryPath) {
  constexpr va_t Root = 0x401000, Relay = Root + 0x20, Drain = Root + 0x40;
  enum Case {
    Direct,
    ThroughRelay,
    ThroughTwo,
    ReadsWord,
    ReadsByte,
    BranchUse,
    HandBack,
    UnknownCaller,
    Repeated,
    Mismatch,
    Changed,
    DifferentTest,
    Escaped,
    EscapedRelay,
    Patched,
    Physical,
    Mask,
    MaskReads,
    NarrowJump,
    ConditionalJump,
    Callback,
    MissingCallback,
    LatePatch,
    ExtraUse,
    HandBackRelay,
    Looped
  };
  for (auto Mode : {Direct,        ThroughRelay,    ThroughTwo, ReadsWord,
                    ReadsByte,     BranchUse,       HandBack,   UnknownCaller,
                    Repeated,      Mismatch,        Changed,    DifferentTest,
                    Escaped,       EscapedRelay,    Patched,    Physical,
                    Mask,          MaskReads,       NarrowJump, ConditionalJump,
                    Callback,      MissingCallback, LatePatch,  ExtraUse,
                    HandBackRelay, Looped}) {
    SCOPED_TRACE(Mode);
    std::vector<uint8_t> Code;
    auto Word = [&](uint16_t X) {
      Code.push_back(X & 255);
      Code.push_back(X >> 8);
    };
    auto Call = [&](va_t Address) {
      for (auto X : thumbBL(Root + Code.size(), Address))
        Code.push_back(X);
    };
    Word(0xb510);
    Word(0x4604); // push {r4,lr}; mov r4,r0
    if (Mode != UnknownCaller)
      Call(Mode == Direct ? Drain : (Mode == ThroughTwo ? Relay - 16 : Relay));
    if (Mode == BranchUse || Mode == ThroughTwo) {
      Word(0x2c00);                              // cmp r4,#0
      Word(0xd000);                              // beq overwrite
      Word(Mode == BranchUse ? 0x6020 : 0x2104); // str r0,[r4] or movs r1,#4
    }
    if (Mode == Mask || Mode == MaskReads) {
      Word(Mode == Mask ? 0xf384 : 0xf380);
      Word(0x8811); // msr BASEPRI,r4/r0
    }
    if (Mode == ReadsWord)
      Word(0x6020);
    if (Mode == ReadsByte)
      Word(0x7020);
    if (Mode != HandBack)
      Word(0x2001); // movs r0,#1
    if (Mode == Repeated)
      Call(Drain);
    Word(0xbd10);
    if (Mode == NarrowJump || Mode == ConditionalJump || Mode == ExtraUse) {
      Code.resize(16);
      if (Mode == ExtraUse) {
        Word(0xb510);
        Call(Drain);
        Word(0x6008);
        Word(0xbd10);
      } else
        Word(Mode == NarrowJump ? 0xe006 : 0xd006); // b or beq relay
    }
    if (Mode == ThroughTwo) {
      Code.resize(Relay - 16 - Root);
      Word(0xb510);
      Call(Relay);
      Word(0xbd10);
    }
    Code.resize(Relay - Root);
    if (Mode != Direct) {
      Word(0xb510);
      if (Mode == Looped)
        Call(Relay);
      Call(Drain);
      if (Mode == HandBackRelay)
        Word(0x4601);
      Word(0xbd10);
    }
    Code.resize(Drain - Root);
    Word(0xb510);
    Word(0xb082);
    Word(0x4604);                             // save r0 in r4
    Word(Mode == Mismatch ? 0xa900 : 0xa901); // add r1,sp,#4
    Call(Drain + 0x26);
    Word(0x2800);
    Word(0xd108);
    Word(0xe002); // cmp r0,#0; bne done; b test
    Word(0x4620);
    Call(Drain + 0x2e);                            // mov r0,r4; bl consume
    Word(0x9a01);                                  // test: ldr r2,[sp,#4]
    Word(Mode == Changed ? 0x1c93 : 0x1c53);       // adds r3,r2,#1
    Word(0x9301);                                  // str r3,[sp,#4]
    Word(Mode == DifferentTest ? 0x2800 : 0x2a00); // cmp r2,#0
    Word(0xddf7);
    Word(0xb002);
    Word(0xbd10); // ble consume; restore
    Word(0x6843);
    Word(0x600b);
    Word(0x6800);
    Word(0x4770); // *r1=r0[1]; return *r0
    Word(0x6883);
    Word(0x3301);
    Word(0x6083);
    Word(0x2000);
    Word(0x4770);
    if (Mode == Escaped || Mode == EscapedRelay) {
      auto Entry = Mode == Escaped ? Drain : Relay;
      Word(Entry | 1);
      Word(Entry >> 16);
    }
    if (Mode == Callback) {
      Word(static_cast<uint16_t>(Root | 1));
      Word(Root >> 16);
    }
    auto Img = thumbImage(std::move(Code), {{Drain, "drain"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    if (Mode == Callback || Mode == MissingCallback)
      Img.Entry = Drain + 0x26;
    if (Mode == LatePatch)
      Img.BytePatchRanges.emplace_back(Root + 8, 2);
    if (Mode == Patched)
      Img.BytePatchRanges.emplace_back(Relay + 2, 2);
    PipelineOptions Opt;
    Opt.EmitDumpOutput = false;
    Opt.SourceProjection = Mode != Physical;
    Opt.MedAnalysisOnly = Mode == Physical;
    Opt.OnlyFunctionEntries = {Drain};
    llvm::LLVMContext C;
    auto R = Pipeline().run(Img, C, Opt);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    EXPECT_EQ(R.MedFuncs.front().ReturnsNoValue,
              Mode == Direct || Mode == ThroughRelay || Mode == ThroughTwo ||
                  Mode == Mask || Mode == Callback);
  }
}

TEST(ARM32_DirectCalls, APredicateAndAStreamAddressAreNotAStatus) {
  constexpr va_t Caller = 0x401000, Task = Caller + 0x40,
                 Predicate = Caller + 0x80, Step = Caller + 0x90,
                 Leaf = Caller + 0xb0;
  enum Case {
    Discard,
    HandBack,
    Read,
    DifferentCaller,
    Changed,
    WrongPath,
    NoCaller,
    OtherMode,
    Physical,
    ChangedLeaf,
    PatchedCaller,
    PatchedStep,
    Recursive,
    AddressUse,
    UnrelatedStore,
    LostIndex,
    NoTrip
  };
  for (auto Mode :
       {Discard, HandBack, Read, DifferentCaller, Changed, WrongPath, NoCaller,
        OtherMode, Physical, ChangedLeaf, PatchedCaller, PatchedStep, Recursive,
        AddressUse, UnrelatedStore, LostIndex, NoTrip}) {
    SCOPED_TRACE(Mode);
    std::vector<uint8_t> Code;
    auto Put = [&](uint16_t X) {
      Code.push_back(X & 255);
      Code.push_back(X >> 8);
    };
    auto Call = [&](va_t Address) {
      for (auto X : thumbBL(Caller + Code.size(), Address))
        Code.push_back(X);
    };
    Put(0xb510); // push {r4,lr}
    Put(0x4604); // mov r4,r0
    Call(Mode == NoCaller ? Predicate : Task);
    if (Mode == Read)
      Put(0x6020); // str r0,[r4]
    if (Mode != HandBack)
      Put(0x8820); // ldrh r0,[r4]
    if (Mode == DifferentCaller)
      Call(Task);
    Put(0xbd10);
    Code.resize(Task - Caller);
    Put(0xb538); // push {r3,r4,r5,lr}
    Put(0x460c); // mov r4,r1
    Put(0x4605); // mov r5,r0
    Call(Predicate);
    Put(0xb100);                              // cbz r0,done
    Put(0xb904);                              // cbnz r4,init
    Put(0xbd38);                              // done: pop {r3,r4,r5,pc}
    Put(Mode == NoTrip ? 0x2402 : 0x2400);    // init: movs r4,#0
    Put(0x2c01);                              // test: cmp r4,#1
    Put(0xdcfb);                              // bgt done
    Put(0x00a0);                              // lsls r0,r4,#2
    Put(Mode == LostIndex ? 0x1d28 : 0x1940); // adds r0,r0,r5
    Call(Step);
    if (Mode == WrongPath)
      Put(0x2000);                            // movs r0,#0
    Put(0x3401);                              // adds r4,#1
    Put(Mode == WrongPath ? 0xe7f6 : 0xe7f7); // b test
    Code.resize(Predicate - Caller);
    Put(0x6800);
    Put(0x4770); // ldr r0,[r0]; bx lr
    Code.resize(Step - Caller);
    Put(0xb510);
    Put(0x4604); // push {r4,lr}; mov r4,r0
    Call(Mode == Recursive ? Step : Leaf);
    Put(0x2103);
    Put(Mode == UnrelatedStore ? 0x6069 : 0x6061); // movs r1,#3; str r1,[r4,#4]
    if (Mode == Changed)
      Put(0x2001);
    Put(0xbd10);
    Code.resize(Leaf - Caller);
    Put(0x6801);
    Put(0x3101);
    Put(0x6001); // ++*r0
    if (Mode == ChangedLeaf)
      Put(0x4608); // mov r0,r1
    Put(0x4770);
    if (Mode == AddressUse) {
      // A word in a table could supply an indirect caller.
      Put(uint16_t(Task | 1));
      Put(uint16_t(Task >> 16));
    }
    auto Img = thumbImage(std::move(Code), {{Task, "process_stream"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = Mode != OtherMode;
    if (Mode == PatchedCaller)
      Img.BytePatchRanges.emplace_back(Caller + 4, 2);
    if (Mode == PatchedStep)
      Img.BytePatchRanges.emplace_back(Step + 2, 2);
    PipelineOptions Opt;
    Opt.EmitDumpOutput = false;
    Opt.SourceProjection = Mode != Physical;
    Opt.MedAnalysisOnly = Mode == Physical;
    Opt.OnlyFunctionEntries = {Task};
    llvm::LLVMContext C;
    auto R = Pipeline().run(Img, C, Opt);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    EXPECT_EQ(R.MedFuncs.front().ReturnsNoValue, Mode == Discard);
    if (Mode == Physical) {
      // A second pass can bind the step result to S0. It now clobbers
      // the loop's R0 value instead of defining that word as its result.
      // Neither the presence of an FP call nor the shared exit alone
      // makes the value a discarded one.
      enum Rebound { Whole, Preserved, Unrelated, OtherVersion, Integer };
      for (auto How : {Whole, Preserved, Unrelated, OtherVersion, Integer}) {
        SCOPED_TRACE(How);
        PipelineResult Copy;
        Copy.MedFuncs = R.MedFuncs;
        auto &F = Copy.MedFuncs.front();
        const auto &TRI = getTargetRegInfo(Arch::ARM);
        bool ReboundCall = false;
        for (auto &Block : F.Blocks)
          for (auto &Op : Block.Ops) {
            if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
                !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != Step)
              continue;
            ASSERT_NE(Op.CallSiteId, 0u);
            ASSERT_EQ(Op.Output.RegOff, TRI.IntReturnReg);
            const auto Value = Op.Output;
            Op.Output.Id = med_calling_conv_detail::nextValueId(F);
            Op.Output.RegOff =
                How == Integer ? TRI.IntParamRegs[1] : TRI.FPReturnReg;
            Op.Output.SSAVer = 1;
            const size_t Count = F.CallClobbers.size();
            keepReplacedCallOutput(F, Op, Value);
            ASSERT_EQ(F.CallClobbers.size(), Count + 1);
            auto &Lost = F.CallClobbers.back();
            if (How == Unrelated)
              ++Lost.CallSiteId;
            if (How == OtherVersion)
              ++Lost.Value.SSAVer;
            if (How == Preserved)
              Lost.PreservedPrefixSize = 2;
            ReboundCall = true;
          }
        ASSERT_TRUE(ReboundCall);
        settleReturnContracts(Img, Copy, nullptr, MedStackProjection::Source);
        EXPECT_EQ(Copy.MedFuncs.front().ReturnsNoValue, How == Whole);
      }
    }
  }
}

TEST(ARM32_DirectCalls, OnlyUseABytePrototypeWithAnExtendedIncomingWord) {
  constexpr va_t Caller = 0x401000, Callee = 0x401040;
  enum Case {
    Bytes,
    ImmAndByte,
    OnlyImmediate,
    Mixed,
    Signed,
    WordUse,
    Patched,
    NoOwner,
    NotThumbOnly,
    CalledOwner,
    OtherCall,
    UnreachableSite
  };
  for (auto Mode :
       {Bytes, ImmAndByte, OnlyImmediate, Mixed, Signed, WordUse, Patched,
        NoOwner, NotThumbOnly, CalledOwner, OtherCall, UnreachableSite}) {
    SCOPED_TRACE(Mode);
    std::vector<uint8_t> Code;
    if (Mode == CalledOwner) {
      Code = {0x10, 0xb5};
      for (auto X : thumbBL(Caller + 2, Caller + 0x20))
        Code.push_back(X);
      Code.insert(Code.end(), {0x10, 0xbd});
      Code.resize(0x20);
    }
    // push {r4,lr}; mov r4,r0
    Code.insert(Code.end(), {0x10, 0xb5, 0x04, 0x46});
    auto Call = [&](uint8_t Low, uint8_t High) {
      Code.insert(Code.end(), {Low, High});
      for (auto X : thumbBL(Caller + Code.size(), Callee))
        Code.push_back(X);
    };
    if (Mode == OnlyImmediate)
      Call(4, 0x20);
    else
      Call(0x20, 0x78); // ldrb r0,[r4]
    if (Mode == Mixed)
      Call(0x20, 0x68); // ldr r0,[r4]
    else if (Mode == Signed)
      Call(0x60, 0xb2); // sxtb r0,r4
    else if (Mode == Bytes)
      Call(0x60, 0x78); // ldrb r0,[r4,#1]
    else if (Mode == OtherCall)
      Call(0x00, 0xbf); // nop: the earlier call clobbered r0
    else
      Call(14, 0x20);
    Code.insert(Code.end(), {0x10, 0xbd}); // pop {r4,pc}
    if (Mode == UnreachableSite)
      Call(0x60, 0x78); // BL-shaped bytes outside the caller
    Code.resize(Callee - Caller);
    Code.insert(Code.end(), {0x80, 0xb4, 0x81, 0xb0, 0x00,
                             0xaf}); // push {r7}; sub sp,#4; mov r7,sp
    Code.insert(Code.end(),
                {0x03, 0x46, 0xfb, 0x70}); // mov r3,r0; strb r3,[r7,#3]
    if (Mode == WordUse)
      Code.insert(Code.end(),
                  {0x00, 0x28, 0x00, 0xd0}); // cmp r0,#0; beq epilogue
    Code.insert(Code.end(), {0xf8, 0x78, 0x01, 0xb0, 0x80, 0xbc, 0x70, 0x47});
    auto Img = thumbImage(std::move(Code), {{Callee, "read_byte"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = Mode != NotThumbOnly;
    if (Mode == Patched)
      Img.BytePatchRanges.emplace_back(Caller + 4, 2);
    if (Mode == NoOwner)
      Img.Entry = 0;
    PipelineOptions Opt;
    Opt.EmitDumpOutput = false;
    Opt.SourceProjection = true;
    Opt.OnlyFunctionEntries = {Callee};
    llvm::LLVMContext C;
    auto Result = Pipeline().run(Img, C, Opt);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.HighFuncs.size(), 1u);
    auto &H = Result.HighFuncs.front();
    ASSERT_EQ(H.Params.size(), 1u);
    auto Type = H.Params.front().Type;
    ASSERT_TRUE(Type);
    ASSERT_EQ(Type->Kind, NdTypeKind::Int);
    if (Mode == Bytes || Mode == ImmAndByte || Mode == CalledOwner) {
      EXPECT_EQ(Type->Size, 1u);
      EXPECT_FALSE(Type->IsSigned);
    } else
      EXPECT_EQ(Type->Size, 4u);
  }
}

TEST(ARM32_DirectCalls, TwoConstantsCanFollowUnrelatedFrameStores) {
  constexpr va_t Caller = 0x401000, Callee = 0x401040;
  enum Example {
    Pair,
    Third,
    Fourth,
    Forward,
    Half,
    HalfStore,
    Patched,
    StackRead,
    Indirect,
    RealThird,
    Reserved
  };
  for (auto K : {Pair, Third, Fourth, Forward, Half, HalfStore, Patched,
                 StackRead, Indirect, RealThird, Reserved}) {
    SCOPED_TRACE(static_cast<int>(K));
    // Four private saves just before a two-register call do not give
    // the leaf four additional arguments above sp.
    std::vector<uint8_t> Code{
        0x80, 0xb5, 0x86, 0xb0,
        0x00, 0xaf, // push {r7,lr}; sub sp,#24; mov r7,sp
        0xb9, 0x60, 0x7a, 0x60,
        0x3b, 0x60,              // save r1,r2,r3
        0x03, 0x46, 0xfb, 0x73,  // mov r3,r0; strb r3,[r7,#15]
        0x09, 0x21, 0x03, 0x20}; // movs r1,#9; movs r0,#3
    for (uint8_t Byte : thumbBL(Caller + Code.size(), Callee))
      Code.push_back(Byte);
    Code.insert(Code.end(), {0x06, 0xb0, 0x80, 0xbd});
    Code.resize(Callee - Caller);
    if (K == StackRead) {
      Code.insert(Code.end(),
                  {0x00, 0x9a, 0x40, 0x18, 0x80, 0x18, 0x70,
                   0x47}); // ldr r2,[sp]; adds r0,r0,r1; adds r0,r0,r2; bx lr
    } else if (K == Indirect) {
      Code.insert(Code.end(),
                  {0x00, 0xb5, 0x40, 0x18, 0x98, 0x47, 0x00, 0xbd}); // blx r3
    } else if (K == RealThird) {
      Code.insert(Code.end(), {0xd2, 0xb2, 0x80, 0x18, 0x40, 0x18, 0x70,
                               0x47}); // uxtb r2,r2; reads three words
    } else if (K == Reserved) {
      Code.insert(Code.end(), {0x40, 0x18, 0x00, 0xde, 0x70, 0x47}); // UDF
    } else if (K == HalfStore) {
      Code.insert(Code.end(),
                  {0x80, 0xb4, 0x83, 0xb0,
                   0x00, 0xaf, // make a private frame
                   0x78, 0x60, 0x0b, 0x46,
                   0x7b, 0x80, // str r0,[r7,#4]; mov r3,r1; strh r3,[r7,#2]
                   0x7b, 0x88, 0x7a, 0x68,
                   0x13, 0x60, // store zero-extended half through r0
                   0x03, 0xb0, 0x80, 0xbc,
                   0x70, 0x47});
    } else if (K == Forward) {
      Code.insert(Code.end(), {0x00, 0xb5, 0x40, 0x18});
      for (uint8_t Byte : thumbBL(Caller + Code.size(), Callee + 10))
        Code.push_back(Byte);
      Code.insert(Code.end(), {0x00, 0xbd, 0x18, 0x46, 0x70, 0x47});
    } else {
      if (K == Third || K == Fourth)
        Code.insert(Code.end(),
                    {static_cast<uint8_t>(K == Third ? 0x80 : 0xc0), 0x18});
      if (K == Half)
        Code.insert(Code.end(), {0x89, 0xb2});           // uxth r1,r1
      Code.insert(Code.end(), {0x40, 0x18, 0x70, 0x47}); // adds r0,r0,r1; bx lr
    }
    auto Img = thumbImage(std::move(Code), {{Caller, "two_words"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    if (K == Patched)
      Img.BytePatchRanges.emplace_back(Callee, 2);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.OnlyFunctionEntries = {Caller};
    const auto Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 1u);
    const auto &Call = Calls.front();
    ASSERT_EQ(Call.TargetAddr, Callee);
    if (K == Pair || K == Half || K == HalfStore) {
      ASSERT_EQ(Call.Args.size(), 2u);
      ASSERT_TRUE(Call.Args[0].isConst() && Call.Args[1].isConst());
      EXPECT_EQ(Call.Args[0].ConstVal, 3u);
      EXPECT_EQ(Call.Args[1].ConstVal, 9u);
      EXPECT_EQ(Call.Args[1].Size, 4u);
    } else {
      EXPECT_GE(Call.Args.size(), 4u);
    }
    EXPECT_FALSE(Img.hasFunctionSymbolAt(Callee));
  }
}

TEST(ARM32_DirectCalls, AStackAddressCanLeaveAScratchCopyAfterTheArguments) {
  constexpr va_t Caller = 0x401000, Callee = 0x401030;
  // A temporary spelling of &out stays in r3 after r1 gets the same
  // address. The untouched r2 need not be an incoming argument at all.
  enum class Use { Pair, Third, Fourth, Forward, OtherSource };
  auto Check = [&](Use Reads, bool MProfile, va_t Patch, size_t Expected) {
    SCOPED_TRACE(::testing::Message()
                 << int(Reads) << ":" << MProfile << ":" << Patch);
    std::vector<uint8_t> Code = {
        0x00, 0xB5, 0x85, 0xB0, // push {lr}; sub sp,#20
        0x01, 0x90, 0x03, 0xAB, // str r0,[sp,#4]; add r3,sp,#12
        0x19, 0x46, 0x01, 0x98, // mov r1,r3; ldr r0,[sp,#4]
    };
    if (Reads == Use::OtherSource)
      Code[8] = 0x11; // mov r1,r2
    for (uint8_t Byte : thumbBL(Caller + Code.size(), Callee))
      Code.push_back(Byte);
    Code.insert(Code.end(), {0x05, 0xB0, 0x00, 0xBD}); // add sp,#20; pop {pc}
    Code.resize(Callee - Caller);
    if (Reads == Use::Forward) {
      Code.insert(Code.end(),
                  {0x00, 0xB5, 0x08, 0x60}); // push {lr}; str r0,[r1]
      for (uint8_t Byte : thumbBL(Caller + Code.size(), Callee + 10))
        Code.push_back(Byte);
      Code.insert(Code.end(), {0x00, 0xBD, 0x18, 0x46, 0x70,
                               0x47}); // pop {pc}; mov r0,r3; bx lr
    } else if (Reads == Use::Third || Reads == Use::Fourth)
      Code.insert(Code.end(),
                  {static_cast<uint8_t>(Reads == Use::Third ? 0x80 : 0xC0),
                   0x18}); // adds r0,r0,r2/r3
    Code.insert(Code.end(), {0x08, 0x60, 0x00, 0x20, 0x70,
                             0x47}); // str r0,[r1]; movs r0,#0; bx lr
    auto Img = thumbImage(std::move(Code), {{Caller, "copy_address"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = MProfile;
    if (Patch)
      Img.BytePatchRanges.emplace_back(Patch, 2);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.OnlyFunctionEntries = {Caller};
    const auto Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    auto Call = llvm::find_if(Calls, [Callee](const MedCallInfo &C) {
      return !C.IsIndirect && C.TargetAddr == Callee;
    });
    ASSERT_NE(Call, Calls.end());
    EXPECT_EQ(Call->Args.size(), Expected);
    EXPECT_FALSE(Img.hasFunctionSymbolAt(Callee));
  };
  Check(Use::Pair, true, 0, 2);
  Check(Use::Third, true, 0, 4);
  Check(Use::Fourth, true, 0, 4);
  Check(Use::Forward, true, 0, 4);
  Check(Use::OtherSource, true, 0, 4);
  Check(Use::Pair, false, 0, 4);
  Check(Use::Pair, true, Callee, 4);
  Check(Use::Pair, true, Caller + 8, 4);
}

TEST(ARM32_DirectCalls, ALoopTestCarriesThePreviousCallsClobber) {
  constexpr va_t Caller = 0x401000, Callee = 0x401020;
  // Compare the remaining count and limit in r2 and r3. At the loop
  // header r1 is either the original limit or the previous BL's clobber.
  // It is not an argument to the call in the body.
  std::vector<uint8_t> Code = {
      0x70, 0xB5, 0x04, 0x46, 0x0D, 0x46, // push; mov r4,r0; mov r5,r1
      0x03, 0xE0, 1,    0x20};            // b check; body: movs r0,#1
  for (uint8_t Byte : thumbBL(Caller + Code.size(), Callee))
    Code.push_back(Byte);
  Code.insert(Code.end(),
              {1, 0x3C,                  // subs r4,#1
               0x22, 0x46, 0x2B, 0x46,   // check: mov r2,r4; mov r3,r5
               0x9A, 0x42, 0xF7, 0xD8,   // cmp r2,r3; bhi body
               0x20, 0x46, 0x70, 0xBD}); // mov r0,r4; pop
  Code.resize(Callee - Caller);
  Code.insert(Code.end(), {1, 0x30, 0x70, 0x47}); // adds r0,#1; bx lr
  auto Check = [&](size_t Expected) {
    auto Img = thumbImage(Code, {{Caller, "caller"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.OnlyFunctionEntries = {Caller};
    const auto Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1U);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    ASSERT_EQ(Calls.size(), 1U);
    ASSERT_EQ(Calls.front().TargetAddr, Callee);
    EXPECT_EQ(Calls.front().Args.size(), Expected);
    EXPECT_FALSE(Img.hasFunctionSymbolAt(Callee));
  };
  Check(1);
  // The single instruction preparing r0 can also forward a register
  // or fetch the argument from the literal pool, not just a MOVS.
  Code[8] = 0x28;
  Code[9] = 0x46; // mov r0,r5
  Check(1);
  Code[8] = 6;
  Code[9] = 0x48; // ldr r0,[pc,#24]
  Code.insert(Code.end(), {0x20, 0x10, 0, 0});
  Check(1);
  Code.resize(Callee - Caller + 4);
  Code[8] = 1;
  Code[9] = 0x20;
  Code[Callee - Caller] = 0x40; // adds r0,r0,r1
  Code[Callee - Caller + 1] = 0x18;
  Check(4);
  // Keep the one-argument leaf, but explicitly restore r1 in the test.
  // This ends the clobber path even though the join still exists.
  Code[Callee - Caller] = 1;
  Code[Callee - Caller + 1] = 0x30;
  Code.erase(Code.begin() + 28, Code.begin() + 30); // padding
  Code.insert(Code.begin() + 16, {0x29, 0x46});     // mov r1,r5
  Code[24] = 0xF6;                                  // bhi body
  Check(4);
}

// h takes three arguments; g, f and e pass r0 to r2 on to the next link
// unread, and no ARM call has a register summary to give them their
// callee's: forwarder propagation does, one link after another.  The workers
// probe every body of a unit this large before that fixed point starts, f's
// while g still takes none, and a probe whose summaries have changed since
// must not stand: e's call passes what f's summary says f takes, as nothing
// in e sets those registers.
//   h: adds r0, r0, r1; adds r0, r0, r2; bx lr
//   g, f, e: push {r3, lr}; bl <the next link>; pop {r3, pc}
//   d: push {r3, lr}; movs r0, #1; movs r1, #2; movs r2, #3; bl e;
//      pop {r3, pc}
//   three leaves: movs r0, #0; bx lr
TEST(ARM32_CallAbiChain, AForwarderChainPassesTheArgumentsOfItsLastLink) {
  constexpr va_t H = 0x401000, G = 0x401010, F = 0x401020, E = 0x401030,
                 D = 0x401040;
  std::vector<uint8_t> Code(0x80, 0x00);
  const auto Put = [&](va_t At, const std::vector<uint8_t> &Bytes) {
    std::copy(Bytes.begin(), Bytes.end(), Code.begin() + (At - 0x401000));
  };
  Put(H, {0x40, 0x18, 0x80, 0x18, 0x70, 0x47});
  for (const auto &[From, To] :
       {std::pair{G, H}, std::pair{F, G}, std::pair{E, F}}) {
    std::vector<uint8_t> Link = {0x08, 0xB5};
    for (uint8_t B : thumbBL(From + 2, To))
      Link.push_back(B);
    Link.insert(Link.end(), {0x08, 0xBD});
    Put(From, Link);
  }
  std::vector<uint8_t> Setup = {0x08, 0xB5, 0x01, 0x20, 0x02, 0x21, 0x03, 0x22};
  for (uint8_t B : thumbBL(D + 8, E))
    Setup.push_back(B);
  Setup.insert(Setup.end(), {0x08, 0xBD});
  Put(D, Setup);
  for (va_t Leaf = 0x401050; Leaf < 0x401080; Leaf += 0x10)
    Put(Leaf, {0x00, 0x20, 0x70, 0x47});
  const BinaryImage Img = thumbImage(Code, {{H, "h_target"},
                                            {G, "g_link"},
                                            {F, "f_link"},
                                            {E, "e_link"},
                                            {D, "d_caller"},
                                            {0x401050, "leaf0"},
                                            {0x401060, "leaf1"},
                                            {0x401070, "leaf2"}});
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  const PipelineResult Result = Pipeline().run(Img, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Link = llvm::find_if(
      Result.MedFuncs, [](const MedFunc &M) { return M.Entry == E; });
  ASSERT_NE(Link, Result.MedFuncs.end());
  const auto Call = llvm::find_if(Link->CallInfos, [](const MedCallInfo &I) {
    return !I.IsIndirect && I.TargetAddr == F;
  });
  ASSERT_NE(Call, Link->CallInfos.end());
  EXPECT_EQ(Call->Args.size(), 3u);
}

// The first word of an aligned push can be a scratch save. The pop of
// r3 before a branch is not a read of a formal if the continuation
// overwrites r3 first.
TEST(ARM32_SavedRegisters, AReplacedScratchAfterThePopIsNotAParameter) {
  enum Mode {
    Keep,
    Reload,
    Overwrite,
    AlreadyRead,
    ImplicitCall,
    SplitRestore
  };
  for (auto M :
       {Keep, Reload, Overwrite, AlreadyRead, ImplicitCall, SplitRestore}) {
    SCOPED_TRACE(M);
    std::vector<uint8_t> Code = {0x38, 0xb5,             // push {r3,r4,r5,lr}
                                 0x04, 0x46,             // mov r4,r0
                                 0x01, 0x23,             // movs r3,#1
                                 0x63, 0x60,             // str r3,[r4,#4]
                                 0xbd, 0xe8, 0x38, 0x40, // pop.w {r3,r4,r5,lr}
                                 0x40, 0x81,             // strh r0,[r0,#10]
                                 0x00, 0xf0, 0x01, 0xb8, // b.w next
                                 0,    0xbf,             // nop
                                 0x10, 0xb5,             // next: push {r4,lr}
                                 0x03, 0x68,             // ldr r3,[r0]
                                 0xc0, 0x18,             // adds r0,r0,r3
                                 0x10, 0xbd};            // pop {r4,pc}
    if (M == Keep) {
      Code[22] = 0;
      Code[23] = 0xbf; // nop: the addition reads the restored r3
    } else if (M == Overwrite) {
      Code[22] = 9;
      Code[23] = 0x23; // movs r3,#9
    } else if (M == AlreadyRead) {
      Code[12] = 3;
      Code[13] = 0x60; // str r3,[r0] before branching
    } else if (M == ImplicitCall) {
      Code.insert(Code.begin() + 22, {0x88, 0x47}); // blx r1 before the load
    } else if (M == SplitRestore) {
      // Only the next instruction restores SP; r5 and lr never changed.
      Code[8] = 0x18;
      Code[9] = 0xbc; // pop {r3,r4}
      Code[10] = 2;
      Code[11] = 0xb0; // add sp,#8
    }
    auto Img = thumbImage(std::move(Code), {{0x401000, "prepare"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    NullDebugContext Debug;
    const auto C = thumbHighC(Img, Debug);
    const auto Def = definitionOf(C, "prepare");
    ASSERT_FALSE(Def.empty()) << C;
    const auto Signature = Def.substr(0, Def.find('{'));
    EXPECT_EQ(Signature.find("arg3") == std::string::npos,
              M == Reload || M == Overwrite)
        << C;
  }
}

// Restore the link, then enter a second prologue via an internal branch.
// Its push writes the same word back. A read as data must remain visible.
TEST(ARM32_SavedRegisters, ASecondSaveOfTheRestoredLinkIsNotALocal) {
  for (unsigned Read : {0, 1, 2}) {
    SCOPED_TRACE(Read);
    std::vector<uint8_t> Code = {0x38, 0xb5,             // push {r3,r4,r5,lr}
                                 0x04, 0x46,             // mov r4,r0
                                 0x01, 0x23,             // movs r3,#1
                                 0x63, 0x60,             // str r3,[r4,#4]
                                 0xbd, 0xe8, 0x38, 0x40, // pop.w {r3,r4,r5,lr}
                                 0x40, 0x81,             // strh r0,[r0,#10]
                                 0x00, 0xf0, 0x01, 0xb8, // b.w next
                                 0,    0xbf,             // nop
                                 0x10, 0xb5,             // next: push {r4,lr}
                                 0x03, 0x68,             // ldr r3,[r0]
                                 0xc0, 0x18,             // adds r0,r0,r3
                                 0x10, 0xbd};            // pop {r4,pc}
    if (Read == 1) {
      Code[24] = 1;
      Code[25] = 0x98; // ldr r0,[sp,#4]
    } else if (Read == 2) {
      Code[22] = 0x6b;
      Code[23] = 0x46; // mov r3,sp
      Code[24] = 0x98;
      Code[25] = 0x88; // ldrh r0,[r3,#4]
    }
    auto Img = thumbImage(std::move(Code), {{0x401000, "twice"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    NullDebugContext Debug;
    const auto C = thumbHighC(Img, Debug);
    const auto Def = definitionOf(C, "twice");
    ASSERT_FALSE(Def.empty()) << C;
    EXPECT_EQ(Def.find("__builtin_return_address") != std::string::npos,
              Read != 0)
        << C;
    EXPECT_EQ(Def.find("__builtin_trap"), std::string::npos) << C;
    if (!Read)
      EXPECT_EQ(Def.find("var_m4"), std::string::npos) << C;
  }
}

// In a focused run there is no full-image discovery to name the sibling.
// Reaching another push is not enough: the first frame must have ended.
TEST(ARM32_SavedRegisters, AJumpAfterAFullRestoreLeavesTheSelectedFrame) {
  constexpr va_t Caller = 0x401000, Tail = Caller + 0x18, Next = Caller + 0x20;
  enum TestCase {
    Thunk,
    Direct,
    DifferentList,
    LiveStack,
    Shared,
    NoSave,
    WrongReturn,
    Owned,
    Patch,
    Physical
  };
  for (auto Kind : {Thunk, Direct, DifferentList, LiveStack, Shared, NoSave,
                    WrongReturn, Owned, Patch, Physical}) {
    SCOPED_TRACE(Kind);
    std::vector<uint8_t> Code = {
        0x2d, 0xe9, 0x70, 0x40,          // push.w {r4-r6,lr}
        4,    0x46, 0xd,  0x46,          // mov r4,r0; mov r5,r1
        0,    0x28, 1,    0xd0,          // cmp r0,#0; beq restore
        0,    0xf0, 6,    0xf8,          // bl helper
        0x29, 0x46, 0x20, 0x46,          // restore: mov r1,r5; mov r0,r4
        0xbd, 0xe8, 0x70, 0x40,          // pop.w {r4-r6,lr}
        0,    0xf0, 2,    0xb8,          // b.w next
        1,    0x30, 0x70, 0x47,          // helper: adds r0,#1; bx lr
        8,    0x46,                      // next: mov r0,r1
        0,    0xf0, 1,    0xb8, 0, 0xbf, // b.w worker; nop
        0x10, 0xb5, 0x04, 0x46,          // worker: push {r4,lr}; mov r4,r0
        0xff, 0xf7, 0xf6, 0xff,          // bl helper
        0,    0x19, 0x10, 0xbd};         // adds r0,r0,r4; pop {r4,pc}
    if (Kind == Direct)
      Code[0x1a] = 6; // jump straight to worker
    if (Kind == DifferentList)
      Code[0x16] = 0xb0; // pop.w {r4,r5,r7,lr}
    if (Kind == LiveStack) {
      Code[4] = 0;
      Code[5] = 0x90; // str r0,[sp]
    }
    if (Kind == Shared)
      Code[0xa] = 9; // beq next
    if (Kind == NoSave) {
      Code[0x28] = 0;
      Code[0x29] = 0xbf; // nop
    }
    if (Kind == WrongReturn)
      Code[0x32] = 0x20; // pop {r5,pc}, not {r4,pc}
    auto Img = thumbImage(std::move(Code), {{Caller, "sequence"}});
    Img.Format = BinaryFormat::ELF;
    Img.ARMMicrocontrollerProfile = true;
    Img.ARMRequiredMode = InstructionMode::Thumb;
    if (Kind == Owned)
      Img.KnownCodeRanges.emplace_back(Caller, Caller + 0x34);
    if (Kind == Patch)
      Img.BytePatchRanges.emplace_back(Next, 2);
    PipelineOptions Opt;
    Opt.EmitDumpOutput = false;
    Opt.SourceProjection = Kind != Physical;
    Opt.MedAnalysisOnly = Kind == Physical;
    Opt.OnlyFunctionEntries = {Caller};
    llvm::LLVMContext C;
    const auto R = Pipeline().run(Img, C, Opt);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.LowFuncs.size(), 1U);
    const auto &F = R.LowFuncs.front();
    const bool Split = Kind == Thunk || Kind == Direct;
    EXPECT_EQ(F.AnalysisOnly, Split);
    EXPECT_EQ(
        llvm::any_of(
            F.Blocks,
            [&](const auto &B) {
              return llvm::any_of(B.InstructionBoundaries, [&](const auto &I) {
                return I.Address == Tail &&
                       I.Control == LowInstructionControl::TailCall &&
                       I.Immediate == (Kind == Direct ? Next + 8 : Next);
              });
            }),
        Split);
    EXPECT_EQ(
        llvm::any_of(F.Blocks,
                     [&](const auto &B) { return B.StartAddr == Next + 8; }),
        !Split);
  }
}

// MSVC ARM pushes r3 beside the registers it saves to keep the stack 8-byte
// aligned and pops it back unread, and its /Od code homes r0 and r1 unread:
// those take no argument.  A function that reads a slot back, lets the
// frame's address out or may return r0 as it came keeps the register.
//   f:  push {r3, lr}; bl g; movs r0, #0; pop {r3, pc}
//   f2: push {r3, lr}; ldr r0, [sp]; pop {r3, pc}
//   f3: push {r3, lr}; mov r0, sp; bl g; pop {r3, pc}
//   g:  bx lr
//   g2: push {r0, r1}; push.w {r11, lr}; ldr r11, [sp], #4;
//       ldr pc, [sp], #12
//   g3: the same with movs r0, #0 after the second push
//   h:  push {r2, r3, r4, lr}; mov r4, sp; movs r2, #1; strb r2, [r4];
//       ldrb r0, [r4]; pop {r2, r3, r4, pc}
//   h2: the same reading the word: ldr r0, [r4]
TEST(ARM32_SavedRegisters, AnAlignmentPushOfR3TakesNoArgument) {
  const BinaryImage Img = thumbImage(
      {0x08, 0xB5, 0x00, 0xF0, 0x0A, 0xF8, 0x00, 0x20, 0x08, 0xBD, // f
       0x08, 0xB5, 0x00, 0x98, 0x08, 0xBD,                         // f2
       0x08, 0xB5, 0x68, 0x46, 0x00, 0xF0, 0x01, 0xF8, 0x08, 0xBD, // f3
       0x70, 0x47,                                                 // g
       0x03, 0xB4, 0x2D, 0xE9, 0x00, 0x48, 0x5D, 0xF8, 0x04, 0xBB, // g2
       0x5D, 0xF8, 0x0C, 0xFB,                                     //
       0x03, 0xB4, 0x2D, 0xE9, 0x00, 0x48, 0x00, 0x20, 0x5D, 0xF8, // g3
       0x04, 0xBB, 0x5D, 0xF8, 0x0C, 0xFB,                         //
       0x1C, 0xB5, 0x6C, 0x46, 0x01, 0x22, 0x22, 0x70, 0x20, 0x78, // h
       0x1C, 0xBD,                                                 //
       0x1C, 0xB5, 0x6C, 0x46, 0x01, 0x22, 0x22, 0x70, 0x20, 0x68, // h2
       0x1C, 0xBD},
      {{0x401000, "f"},
       {0x40100A, "f2"},
       {0x401010, "f3"},
       {0x40101A, "g"},
       {0x40101C, "g2"},
       {0x40102A, "g3"},
       {0x40103A, "h"},
       {0x401046, "h2"}});
  NullDebugContext Debug;
  const std::string C = thumbHighC(Img, Debug);
  const auto Signature = [&](const std::string &Name) {
    const std::string Definition = definitionOf(C, Name);
    return Definition.substr(0, Definition.find('{'));
  };
  EXPECT_NE(Signature("f").find("f(void)"), std::string::npos) << C;
  EXPECT_NE(Signature("f2").find("arg3"), std::string::npos) << C;
  EXPECT_NE(Signature("f3").find("arg3"), std::string::npos) << C;
  EXPECT_NE(Signature("g2").find("arg0"), std::string::npos) << C;
  EXPECT_EQ(Signature("g2").find("arg1"), std::string::npos) << C;
  EXPECT_NE(Signature("g3").find("g3(void)"), std::string::npos) << C;
  // A reserved word written before it is read takes nothing; a read of
  // bytes no store overwrote takes them.
  EXPECT_NE(Signature("h").find("h(void)"), std::string::npos) << C;
  EXPECT_NE(Signature("h2").find("arg2"), std::string::npos) << C;
}

// The caller puts an unknown incoming r4 in r2.  The callee homes one
// byte of r2 and restores its frame with ADDS r7, #8. Unread flags do
// not make the frame escape. A read of the byte, an actual escape or a
// use of the flags still prevents the proof.
TEST(ARM32_SavedRegisters, UnreadFrameAdjustmentFlagsDoNotExposeASpill) {
  const auto Check = [](uint16_t Observer, bool NeedsByte,
                        bool TestFlags = false) {
    SCOPED_TRACE(Observer);
    SCOPED_TRACE(TestFlags);
    std::vector<uint8_t> Code{
        0x10, 0xb5, 0x22, 0x46, // push {r4,lr}; mov r2,r4
        0x00, 0xf0, 0x01, 0xf8,
        0x10, 0xbd, // bl use; pop {r4,pc}
        0x80, 0xb5, 0x82, 0xb0,
        0x00, 0xaf,             // push {r7,lr}; sub sp,#8; add r7,sp,#0
        0x3a, 0x71, 0x40, 0x18, // strb r2,[r7,#4]; adds r0,r0,r1
    };
    Code.push_back(static_cast<uint8_t>(Observer));
    Code.push_back(static_cast<uint8_t>(Observer >> 8));
    Code.insert(Code.end(), {0x08, 0x37}); // adds r7,#8
    if (TestFlags)
      Code.insert(Code.end(), {0x00, 0xd1, 0x00, 0x20}); // bne +0; movs r0,#0
    Code.insert(Code.end(), {0xbd, 0x46, 0x80, 0xbd}); // mov sp,r7; pop {r7,pc}
    const BinaryImage Img =
        thumbImage(std::move(Code), {{0x401000, "caller"}, {0x40100a, "use"}});
    NullDebugContext Debug;
    const std::string C = thumbHighC(Img, Debug);
    const std::string Caller = definitionOf(C, "caller");
    const std::string Use = definitionOf(C, "use");
    ASSERT_NE(Caller.find("use("), std::string::npos) << C;
    ASSERT_NE(Use.find("arg1"), std::string::npos) << C;
    EXPECT_EQ(Use.substr(0, Use.find('{')).find("arg2") != std::string::npos,
              NeedsByte || TestFlags)
        << C;
    if (!TestFlags)
      EXPECT_EQ(Caller.find("__builtin_trap") != std::string::npos, NeedsByte)
          << C;
    if (!NeedsByte && !TestFlags)
      EXPECT_NE(Caller.find("use(arg0, arg1)"), std::string::npos) << C;
  };
  Check(0xbf00, false); // nop
  Check(0x7938, true);  // ldrb r0,[r7,#4]
  Check(0x600f, true);  // str r7,[r1]
  Check(0xbf00, false, true);
}

// A filter or a termination handler the runtime runs out of line reads its
// parent's frame through the frame register the unwinder restores: a home
// one reads keeps its argument, `__except (q == 3)` reading the q /Od homed,
// and one that may reach the frame another way, through the establisher
// frame, keeps every saved register.  A filter that reads neither, or reads
// another word of the frame, or a home the parent overwrites before the
// protected range, or a catch-all scope, which runs no handler, lets the
// home go.
//   k:       push {r0, r1}; push {r7, lr}; mov r7, sp;
//            [movs r3, #5; str r3, [r7, #12]]; movs r3, #1; str r3, [r0];
//            nop | ldr r7, [sp], #4; ldr pc, [sp], #12
//   handler: ldr r0, [r7, #12] (the home of r1), ldr r0, [r1],
//            movs r0, #1 or ldr r0, [r7]; bx lr
TEST(ARM32_SavedRegisters, AHomeAHandlerRunOutOfLineReadsKeepsItsArgument) {
  struct Case {
    SEHScopeKind Kind;
    std::vector<uint8_t> Handler;
    bool Overwritten;
    bool Kept;
  };
  const Case Cases[] = {
      {SEHScopeKind::Filter, {0xF8, 0x68}, false, true},
      {SEHScopeKind::Finally, {0xF8, 0x68}, false, true},
      {SEHScopeKind::Filter, {0x08, 0x68}, false, true},
      {SEHScopeKind::Filter, {0x01, 0x20}, false, false},
      {SEHScopeKind::Filter, {0x38, 0x68}, false, false},
      {SEHScopeKind::Filter, {0xF8, 0x68}, true, false},
      {SEHScopeKind::CatchAll, {0xF8, 0x68}, false, false},
  };
  for (const Case &Each : Cases) {
    SCOPED_TRACE(testing::Message()
                 << static_cast<int>(Each.Kind) << " " << int(Each.Handler[0])
                 << " " << Each.Overwritten);
    std::vector<uint8_t> Code = {0x03, 0xB4, 0x80, 0xB5, 0x6F, 0x46};
    if (Each.Overwritten)
      Code.insert(Code.end(), {0x05, 0x23, 0xFB, 0x60});
    const va_t Guarded = 0x401000 + Code.size();
    Code.insert(Code.end(), {0x01, 0x23, 0x03, 0x60, 0x00, 0xBF});
    const va_t Continuation = 0x401000 + Code.size();
    Code.insert(Code.end(), {0x5D, 0xF8, 0x04, 0x7B, 0x5D, 0xF8, 0x0C, 0xFB});
    const va_t Handler = 0x401000 + Code.size();
    Code.insert(Code.end(), Each.Handler.begin(), Each.Handler.end());
    Code.insert(Code.end(), {0x70, 0x47});
    BinaryImage Img = thumbImage(std::move(Code), {{0x401000, "k"}});
    ExceptionFunction EH;
    EH.CodeRange = {0x401000, Handler};
    EH.Encoding = ExceptionEncoding::ARM32Unpacked;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    EH.SEH.emplace();
    SEHScopeRecord Scope;
    Scope.GuardedRange = {Guarded, Continuation};
    Scope.Kind = Each.Kind;
    Scope.FilterOrFinallyVA = Each.Kind == SEHScopeKind::CatchAll ? 0 : Handler;
    Scope.HandlerVA =
        Each.Kind == SEHScopeKind::Finally ? Handler : Continuation;
    EH.SEH->Scopes.push_back(Scope);
    Img.ExceptionMetadata.Functions.push_back(std::move(EH));
    Img.ExceptionMetadata.rebuildIndex();
    NullDebugContext Debug;
    const std::string C = thumbHighC(Img, Debug);
    const std::string Definition = definitionOf(C, "k");
    const std::string Signature = Definition.substr(0, Definition.find('{'));
    EXPECT_NE(Signature.find("arg0"), std::string::npos) << C;
    EXPECT_EQ(Signature.find("arg1") != std::string::npos, Each.Kept) << C;
  }
}

// A `goto` out of a `__finally` hands the frame to `__jump_unwind`, which
// runs the function's own termination handlers: that frame address goes
// nowhere else, and r1's /Od home, which neither the function nor its
// handler reads, takes no argument.  A frame address passed to another
// call keeps it.
//   thunk:   movw ip, #0x2000; movt ip, #0x40; ldr.w pc, [ip]
//   k:       push {r0, r1}; push {r7, lr}; mov r7, sp; movs r3, #1;
//            str r3, [r0]; add.w r0, r7, #16; movs r1, #0; bl thunk |
//            ldr r7, [sp], #4; ldr pc, [sp], #12
//   handler: bx lr
TEST(ARM32_SavedRegisters, AFrameAJumpOutOfAFinallyUnwindsWithTakesNoArgument) {
  for (const char *Callee : {"__jump_unwind", "frame_reader"}) {
    SCOPED_TRACE(Callee);
    std::vector<uint8_t> Code(0x10, 0x00);
    const std::vector<uint8_t> K = {
        0x03, 0xB4, 0x80, 0xB5, 0x6F, 0x46, 0x01, 0x23, 0x03, 0x60,
        0x07, 0xF1, 0x10, 0x00, 0x00, 0x21, 0xFF, 0xF7, 0xEE, 0xFF,
        0x5D, 0xF8, 0x04, 0x7B, 0x5D, 0xF8, 0x0C, 0xFB, 0x70, 0x47};
    Code.insert(Code.end(), K.begin(), K.end());
    BinaryImage Img = thumbThunkImage(std::move(Code), Callee, 0x401010, "k");
    Img.Imports.front().Module = "vcruntime140.dll";
    ExceptionFunction EH;
    EH.CodeRange = {0x401010, 0x40102C};
    EH.Encoding = ExceptionEncoding::ARM32Unpacked;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    EH.SEH.emplace();
    SEHScopeRecord Scope;
    Scope.GuardedRange = {0x401016, 0x40101A};
    Scope.Kind = SEHScopeKind::Finally;
    Scope.FilterOrFinallyVA = 0x40102C;
    Scope.HandlerVA = 0x40102C;
    EH.SEH->Scopes.push_back(Scope);
    Img.ExceptionMetadata.Functions.push_back(std::move(EH));
    Img.ExceptionMetadata.rebuildIndex();
    NullDebugContext Debug;
    const std::string C = thumbHighC(Img, Debug);
    const std::string Definition = definitionOf(C, "k");
    const std::string Signature = Definition.substr(0, Definition.find('{'));
    EXPECT_NE(Signature.find("arg0"), std::string::npos) << C;
    EXPECT_EQ(Signature.find("arg1") != std::string::npos,
              std::string(Callee) != "__jump_unwind")
        << C;
  }
}

// push {r0,r1}; push {r7,lr}; bl allocate; ldr r0,[sp,#12].
// The unwind record accounts for the extra word allocated by the helper.
// Without that word the load aliases r1 instead of the saved r0.
TEST(ARM32_SavedRegisters, ACheckedPrologueCallAllocatesOneWord) {
  constexpr va_t Entry = 0x401010;
  for (bool Unwind : {false, true})
    for (bool Aligned : {false, true})
      for (bool Proven : {false, true}) {
        SCOPED_TRACE(Unwind);
        SCOPED_TRACE(Proven);
        SCOPED_TRACE(Aligned);
        const va_t Helper = Entry + (Unwind ? 28 : 18);
        const auto Call = thumbBL(Entry + 4, Helper);
        std::vector<uint8_t> Code(16, 0);
        Code.insert(Code.end(), {0x03, 0xB4, 0x80, 0xB5});
        Code.insert(Code.end(), Call.begin(), Call.end());
        Code.insert(Code.end(), {0x03, 0x98});
        if (Unwind) {
          // A second path leaves through __jump_unwind. Its presence must
          // not change which home the ordinary return path reads.
          // cbnz r0, normal; add r0, sp, #20; movs r1, #0; bl thunk
          Code.insert(Code.end(), {0x18, 0xB9, 0x05, 0xA8, 0x00, 0x21});
          const auto Jump = thumbBL(Entry + 16, 0x401000);
          Code.insert(Code.end(), Jump.begin(), Jump.end());
        }
        Code.insert(Code.end(), {0x01, 0xB0, 0x80, 0xBC, 0x5D, 0xF8, 0x0C, 0xFB,
                                 0x81, 0xB0, 0x70, 0x47});
        BinaryImage Img =
            thumbThunkImage(std::move(Code), "__jump_unwind", Entry, "k");
        Img.Imports.front().Module = "vcruntime140.dll";
        Symbol Allocate = Symbol::makeFunc(Helper);
        Allocate.Name = "allocate";
        Img.Symbols.push_back(std::move(Allocate));
        ExceptionFunction EH;
        EH.CodeRange = {Entry, Helper};
        EH.Encoding = ExceptionEncoding::ARM32Unpacked;
        EH.ParseStatus = ExceptionParseStatus::Complete;
        EH.Kind = RuntimeFunctionKind::Primary;
        EH.PrologueSize = 8;
        EH.GSCookie.emplace();
        EH.GSCookie->ParseStatus = ExceptionParseStatus::Complete;
        EH.GSCookie->CookieOffset = -20;
        EH.GSCookie->HasAlignment = Aligned;
        EH.UnwindOperations.emplace_back().Kind =
            UnwindOperationKind::AllocateStack;
        EH.UnwindOperations.back().StackOffset = Proven ? 20 : 16;
        EH.UnwindOperations.emplace_back().Kind = UnwindOperationKind::End;
        Img.ExceptionMetadata.Functions.push_back(std::move(EH));
        Img.ExceptionMetadata.rebuildIndex();
        NullDebugContext Debug;
        const auto C = thumbHighC(Img, Debug);
        const auto Body = definitionOf(C, "k");
        ASSERT_FALSE(Body.empty()) << C;
        EXPECT_EQ(Body.find("arg1") == std::string::npos, Proven) << Body;
      }
}

TEST(ARM32_SavedRegisters, ThumbCatchReturnsTheRelocatedR0) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/arm/native/gs";
  for (bool Opt : {false, true}) {
    SCOPED_TRACE(Opt);
    const auto Path =
        Root / (Opt ? "o2/abi-probe/cxx_eh_probe-msvc-arm-native-gs-o2.exe"
                    : "o0/abi-probe/cxx_eh_probe-msvc-arm-native-gs-o0.exe");
    auto Reader = Loader::create(Path);
    ASSERT_TRUE(Reader);
    auto Img = Reader->load(Path);
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Img));
    CFGBuilder Builder;
    const va_t Entry = Opt ? 0x401b28 : 0x402550;
    auto F = Builder.build(*Img, Dec, Entry);
    ASSERT_FALSE(F.Blocks.empty());
    const auto It = llvm::find_if(F.Blocks, [](const auto &B) {
      return !B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN;
    });
    ASSERT_NE(It, F.Blocks.end());
    const auto Target = [&] {
      size_t Budget = limits::kMaxSEHEstablisherFrameWork;
      return thumbCatchTarget(*Img, F, *It, Budget);
    };
    EXPECT_EQ(Target(), Opt ? 0x401b64u : 0x402590u);
    size_t NoWork = 0;
    EXPECT_FALSE(thumbCatchTarget(*Img, F, *It, NoWork));
    const auto Transfer = It->Ops.back();
    It->Ops.back().Inputs[0] = NdVar::reg(armreg::R0, 4);
    EXPECT_FALSE(Target());
    It->Ops.back() = Transfer;
    if (Opt) {
      ASSERT_EQ(It->Preds.size(), 1u);
      auto &Path = F.Blocks[It->Preds.front()];
      ASSERT_FALSE(Path.Ops.empty());
      const auto Last = Path.Ops.back();
      Path.Ops.back().Opcode = NdOp::CALL;
      EXPECT_FALSE(Target());
      Path.Ops.back() = Last;
      Path.Ops.back().Output = NdVar::reg(armreg::R0, 4);
      EXPECT_FALSE(Target());
      Path.Ops.back() = Last;
      Path.Preds.push_back(It->Id);
      EXPECT_FALSE(Target());
      Path.Preds.pop_back();
      EXPECT_EQ(Target(), 0x401b64u);
      const auto M = Img->InstructionPageAddressFragments.find(0x401b2e);
      ASSERT_NE(M, Img->InstructionPageAddressFragments.end());
      ++M->second.TargetVA;
    } else {
      // Two adjacent entries name distinct locations in the same catch.
      // Only the one selected by this PC-relative operand can authorize it.
      ASSERT_EQ(Img->CodeAddressRelocOperands.erase(0x402568), 1u);
      EXPECT_EQ(Target(), 0x402590u);
      ASSERT_EQ(Img->CodeAddressRelocOperands.erase(0x40256c), 1u);
    }
    EXPECT_FALSE(Target());
  }
}

TEST(ARM32_SavedRegisters, ThumbCatchResumesOnlyInItsOwnFrame) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/arm/native/gs";
  for (bool Opt : {false, true}) {
    SCOPED_TRACE(Opt);
    const auto Input =
        Root / (Opt ? "o2/abi-probe/cxx_eh_probe-msvc-arm-native-gs-o2.exe"
                    : "o0/abi-probe/cxx_eh_probe-msvc-arm-native-gs-o0.exe");
    auto Reader = Loader::create(Input);
    ASSERT_TRUE(Reader);
    auto Img = Reader->load(Input);
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.DeferMedIR = true;
    auto Result = Pipeline().run(*Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Layouts = thumbCxxFrames(*Img, Result.LowFuncs);
    EXPECT_EQ(Layouts.size(), 12u);
    if (Opt)
      EXPECT_TRUE(llvm::any_of(Result.LowFuncs, [](const auto &F) {
        return F.Entry == 0x4010a0 && F.hasCompleteLiftCoverage();
      }));
    std::map<va_t, std::set<va_t>> Resumes;
    for (const auto &F : Result.LowFuncs) {
      if (F.ExceptionMetadata && F.ExceptionMetadata->Cxx)
        EXPECT_TRUE(Layouts.count(F.Entry)) << std::hex << F.Entry;
      for (const auto &R : F.CxxContinuationEntries)
        Resumes[F.Entry].insert(R.Target);
      if (!Opt && F.Entry == 0x401308) {
        const auto Cookie = seh_local_unwind::arm32CookieSites(*Img, F);
        EXPECT_TRUE(Cookie);
        if (Cookie) {
          EXPECT_EQ(Cookie->Save, 0x401312u);
          EXPECT_EQ(Cookie->Check, 0x401372u);
          EXPECT_EQ(Cookie->Offset, -24);
        }
      }
    }
    if (Opt) {
      EXPECT_EQ(Resumes[0x401b3e], std::set<va_t>{0x401b64});
      EXPECT_EQ(Resumes[0x401124],
                (std::set<va_t>{0x40116c, 0x401176, 0x401182}));
      EXPECT_EQ(Resumes[0x4010bc], std::set<va_t>{0x40111a});
      EXPECT_EQ(Resumes[0x4011a0], std::set<va_t>{0x4011c4});
    } else {
      EXPECT_EQ(Resumes[0x402570], std::set<va_t>{0x402590});
      EXPECT_EQ(Resumes[0x40122c],
                (std::set<va_t>{0x401294, 0x4012a2, 0x4012b6}));
      EXPECT_EQ(Resumes[0x401308], std::set<va_t>{0x40136a});
      EXPECT_EQ(Resumes[0x4012d0], std::set<va_t>{0x4012f6});
    }
    // The return address and sequence identify the same operation in both
    // directions. A stale pair disables this group, leaving the other
    // independent parent available.
    const va_t Outer = Opt ? 0x401124 : 0x40122c;
    const va_t Local = Opt ? 0x401b3e : 0x402570;
    const va_t Source = Opt ? 0x401b28 : 0x402550;
    const auto Find = [&](va_t Entry) {
      return llvm::find_if(Result.LowFuncs,
                           [&](const LowFunc &F) { return F.Entry == Entry; });
    };
    const auto Owner = Find(Local);
    const auto Catch = Find(Source);
    ASSERT_NE(Owner, Result.LowFuncs.end());
    ASSERT_NE(Catch, Result.LowFuncs.end());
    ASSERT_EQ(Owner->CxxContinuationEntries.size(), 1u);
    ASSERT_EQ(Catch->CxxContinuationExits.size(), 1u);
    auto &Entry = Owner->CxxContinuationEntries.front();
    auto &Exit = Catch->CxxContinuationExits.front();
    ASSERT_EQ(Entry.SourceEntry, Source);
    ASSERT_EQ(Exit.uniqueTarget(), Entry.Target);
    ASSERT_EQ(Exit.ReturnAddr, Entry.ReturnAddr);
    ASSERT_EQ(Exit.ReturnSeq, Entry.ReturnSeq);
    auto RejectGroup = [&] {
      const auto Changed = thumbCxxFrames(*Img, Result.LowFuncs);
      EXPECT_FALSE(Changed.count(Outer));
      EXPECT_FALSE(Changed.count(Local));
      EXPECT_FALSE(Changed.count(Source));
      EXPECT_TRUE(Changed.count(Opt ? 0x4010bc : 0x401308));
    };
    ++Entry.ReturnSeq;
    RejectGroup();
    ++Exit.ReturnSeq; // agreement between stale records is insufficient
    RejectGroup();
    --Entry.ReturnSeq;
    --Exit.ReturnSeq;
    Exit.Complete = false;
    RejectGroup();
    Exit.Complete = true;
    EXPECT_EQ(thumbCxxFrames(*Img, Result.LowFuncs).size(), Layouts.size());
  }
}

TEST(ARM32_SavedRegisters, ThumbCatchProjectionKeepsThePhysicalReturn) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/arm/native/gs/o2/abi-probe/"
                     "cxx_eh_probe-msvc-arm-native-gs-o2.exe";
  auto Reader = Loader::create(Input);
  ASSERT_TRUE(Reader);
  auto Img = Reader->load(Input);
  ASSERT_TRUE(bool(Img)) << toString(Img.takeError());
  constexpr va_t Catch = 0x401b28;
  constexpr va_t Resume = 0x401b64;
  for (bool Machine : {false, true}) {
    SCOPED_TRACE(Machine);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.DumpLow = true;
    Options.MedAnalysisOnly = Machine;
    Options.EmitDumpOutput = false;
    const auto Result = Pipeline().run(*Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Physical = llvm::find_if(
        Result.LowFuncs, [](const LowFunc &F) { return F.Entry == Catch; });
    ASSERT_NE(Physical, Result.LowFuncs.end());
    EXPECT_TRUE(llvm::any_of(Physical->Blocks, [](const LowBlock &B) {
      return !B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN &&
             B.Ops.back().NumInputs == 1 &&
             B.Ops.back().Inputs[0] == NdVar::reg(armreg::LR, 4);
    }));
    const auto Med = llvm::find_if(
        Result.MedFuncs, [](const MedFunc &F) { return F.Entry == Catch; });
    ASSERT_NE(Med, Result.MedFuncs.end());
    if (Machine) {
      EXPECT_TRUE(Physical->CxxContinuationExits.empty());
      EXPECT_TRUE(Med->CxxContinuationExits.empty());
      EXPECT_FALSE(catchFuncletReturns(*Med));
      continue;
    }
    ASSERT_EQ(Med->CxxContinuationExits.size(), 1u);
    const auto &Exit = Med->CxxContinuationExits.front();
    EXPECT_EQ(Exit.uniqueTarget(), Resume);
    EXPECT_TRUE(Exit.ReturnValue.isConst());
    EXPECT_EQ(Exit.ReturnValue.ConstVal, Resume);
    const auto Targets = catchFuncletReturns(*Med);
    ASSERT_TRUE(Targets);
    EXPECT_EQ(*Targets, std::vector<va_t>{Resume});
  }
}

TEST(ARM32_SavedRegisters, OnlyASinglePlainThrownWordHasKnownExtent) {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Format = BinaryFormat::COFF;
  Img.Bits = Bitness::Bits32;
  Img.Base = 0x400000;
  Img.Segments.reserve(2);
  auto &Data = Img.Segments.emplace_back();
  Data.VA = Img.Base + 0x100;
  Data.Size = Data.FileSz = 0x100;
  Data.Data.resize(Data.Size);
  Data.Flags = SegmentFlags::Readable;
  const auto Put = [&](size_t Offset, uint32_t V) {
    for (size_t I = 0; I < sizeof(V); ++I)
      Data.Data[Offset + I] = static_cast<uint8_t>(V >> (8 * I));
  };
  Put(12, 0x110);
  Put(16, 1);
  Put(20, 0x118);
  Put(28, 0x140);
  Put(36, UINT32_MAX);
  Put(44, 4);
  const auto Check = [&] {
    return coff_loader::armWordThrowType(Img, Data.VA);
  };
  EXPECT_EQ(Check(), Img.Base + 0x140);
  // A 32-bit descriptor has two 4-byte pointers before its name.
  // A printable tail at +16 must never become this catch's identity.
  const auto Name = [&] {
    return coff_loader::readTypeDescriptorName(Img, Img.Base + 0x140);
  };
  EXPECT_FALSE(Name());
  constexpr llvm::StringLiteral Type(".?AUValue@@");
  std::copy(Type.begin(), Type.end(), Data.Data.begin() + 0x48);
  ASSERT_TRUE(Name());
  EXPECT_EQ(*Name(), Type);
  Img.BytePatchRanges.emplace_back(Data.VA + 0x48 + Type.size(), 1);
  EXPECT_FALSE(Name());
  Img.BytePatchRanges.clear();
  Img.Arch = Arch::X86;
  EXPECT_FALSE(Name());
  Img.Arch = Arch::ARM;
  const auto Throw = coff_loader::readMsvcThrowInfo(Img, Data.VA);
  ASSERT_TRUE(Throw);
  EXPECT_TRUE(Throw->callbacks().empty());
  ASSERT_EQ(Throw->CatchableTypes.size(), 1u);
  EXPECT_EQ(Throw->CatchableTypes[0].TypeDescriptor, *Check());
  EXPECT_EQ(Throw->CatchableTypes[0].DecoratedName, Type);
  EXPECT_EQ(Throw->CatchableTypes[0].Size, sizeof(uint32_t));
  EXPECT_EQ(Throw->CatchableTypes[0].VBTableDisplacement, -1);
  EXPECT_FALSE(coff_loader::readX64ThrowInfo(Img, Data.VA));
  for (auto Field : {4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48}) {
    SCOPED_TRACE(Field);
    Data.Data[Field] ^= 4;
    EXPECT_FALSE(coff_loader::readMsvcThrowInfo(Img, Data.VA));
    if (Field == 28)
      EXPECT_NE(Check(), Img.Base + 0x140);
    else
      EXPECT_FALSE(Check());
    Data.Data[Field] ^= 4;
  }
  Img.Mode = InstructionMode::Thumb;
  Segment Code;
  Code.VA = Img.Base + 0x200;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = {0x70, 0x47, 0x70, 0x47};
  Code.Size = Code.FileSz = Code.Data.size();
  Put(4, 0x201);
  Put(48, 0x203);
  Img.Segments.push_back(Code);
  const auto WithCopy = coff_loader::readMsvcThrowInfo(Img, Data.VA);
  ASSERT_TRUE(WithCopy);
  EXPECT_EQ(WithCopy->Destructor, Code.VA);
  ASSERT_EQ(WithCopy->CatchableTypes.size(), 1u);
  EXPECT_EQ(WithCopy->CatchableTypes.front().CopyFunction, Code.VA + 2);
  for (auto Field : {4, 48}) {
    Data.Data[Field] ^= 1;
    EXPECT_FALSE(coff_loader::readMsvcThrowInfo(Img, Data.VA));
    Data.Data[Field] ^= 1;
  }
  Img.BytePatchRanges.emplace_back(Code.VA + 3, 1);
  EXPECT_FALSE(coff_loader::readMsvcThrowInfo(Img, Data.VA));
  Img.BytePatchRanges.clear();
  // The last halfword alone cannot hold a wide instruction.
  Img.Segments.back().Data[3] = 0xf0;
  EXPECT_FALSE(coff_loader::readMsvcThrowInfo(Img, Data.VA));
  Img.Segments.back().Data[3] = 0x47;
  Put(4, 0);
  Put(48, 0);
  Data.Flags = Data.Flags | SegmentFlags::Writable;
  EXPECT_FALSE(Check());
  EXPECT_FALSE(coff_loader::readMsvcThrowInfo(Img, Data.VA));
}

TEST(ARM32_SavedRegisters, APrivateWordIsNotAnAdjacentBorrowedWord) {
  enum class Case {
    OneWord,
    Adjacent,
    Escape,
    EarlyRead,
    Missing,
    Wide,
    Supplied,
    Forwarded,
    Indexed,
    StaleIndex,
    EscapedHome
  };
  for (Case Shape :
       {Case::OneWord, Case::Adjacent, Case::Escape, Case::EarlyRead,
        Case::Missing, Case::Wide, Case::Supplied, Case::Forwarded,
        Case::Indexed, Case::StaleIndex, Case::EscapedHome}) {
    SCOPED_TRACE(static_cast<int>(Shape));
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    const auto Reg = [](uint64_t Offset, int Version = 0) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.Id = static_cast<int>(Offset / 4) + 1;
      V.RegOff = Offset;
      V.SSAVer = Version;
      V.Size = 4;
      V.TheArch = Arch::ARM;
      return V;
    };
    const auto Word = [](uint64_t V) { return MedVar::makeConst(V, 4); };
    const auto Add = [&](MedFunc &F, NdOp Code, MedVar Output,
                         std::initializer_list<MedVar> Inputs) {
      auto &Op = F.Blocks.front().Ops.emplace_back();
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
    };
    std::vector<MedFunc> Funcs(3);
    auto &Caller = Funcs[0];
    auto &Body = Funcs[1];
    auto &Child = Funcs[2];
    std::map<va_t, const MedFunc *> Callees;
    for (unsigned I = 0; I < Funcs.size(); ++I) {
      auto &F = Funcs[I];
      F.Entry = 0x1000 + I * 0x100;
      F.CompleteLiftCoverage = true;
      F.Blocks.emplace_back().Id = 0;
      F.Blocks.front().StartAddr = F.Entry;
      Callees.emplace(F.Entry, &F);
    }
    if (Shape == Case::Missing)
      Callees.erase(Child.Entry);
    const bool Indexed = Shape == Case::Indexed || Shape == Case::StaleIndex;
    const auto Saved = Indexed ? armreg::R1 : armreg::R3;
    auto Clobber = Reg(Saved, 4);
    Caller.CallClobbers.emplace_back().Value = Clobber;
    Caller.CallClobbers.back().CallSiteId = 1;
    auto &Invoke = Caller.CallInfos.emplace_back();
    Invoke.BlockId = Invoke.OpIdx = 0;
    Invoke.TargetAddr = Body.Entry;
    Invoke.Args = {Word(1), Word(2), Word(3), Word(4)};
    if (Indexed)
      Invoke.Args.resize(2);
    Invoke.Args.back() = Shape == Case::Supplied ? Word(91) : Clobber;
    Invoke.IntegerRegisterArgCount = Invoke.Args.size();
    Add(Caller, NdOp::CALL, Reg(armreg::R0, 1), {Word(Body.Entry)});
    Body.FrameSize = Indexed ? 16 : 8;
    const auto R0 = Reg(armreg::R0), Incoming = Reg(Saved);
    const auto SP = Reg(armreg::SP), Base = Reg(armreg::SP, 1),
               Next = Reg(armreg::R7, 1);
    for (const auto R : {armreg::R0, armreg::R1, armreg::R2, armreg::R3}) {
      Body.Params.push_back(Reg(R));
      Body.Params.back().Kind = MedVar::Param;
    }
    if (Indexed)
      Body.Params.resize(2);
    Add(Body, NdOp::COPY, SP, {SP});
    Add(Body, NdOp::COPY, Incoming, {Incoming});
    Add(Body, NdOp::INT_SUB, Base, {SP, Word(Body.FrameSize)});
    Add(Body, NdOp::INT_ADD, Next, {Base, Word(Body.FrameSize - 4)});
    Add(Body, NdOp::STORE, {}, {Next, Incoming});
    if (Indexed) {
      // The mask has to precede the reload, not just the address use.
      const auto Slot = Reg(armreg::R6, 1), Masked = Reg(armreg::R4, 1),
                 Index = Reg(armreg::R5, 1), Byte = Reg(armreg::R8, 1);
      Add(Body, NdOp::INT_ADD, Slot, {Base, Word(8)});
      if (Shape == Case::StaleIndex)
        Add(Body, NdOp::LOAD, Index, {Slot});
      Add(Body, NdOp::INT_AND, Masked, {R0, Word(7)});
      Add(Body, NdOp::STORE, {}, {Slot, Masked});
      if (Shape == Case::Indexed)
        Add(Body, NdOp::LOAD, Index, {Slot});
      Add(Body, NdOp::INT_ADD, Byte, {Base, Index});
      Add(Body, NdOp::STORE, {}, {Byte, MedVar::makeConst(5, 1)});
    }
    if (Shape == Case::EarlyRead)
      Add(Body, NdOp::LOAD, Reg(armreg::R4, 1), {Next});
    Add(Body, NdOp::STORE, {}, {Base, Word(42)});
    Add(Body, NdOp::COPY, Reg(armreg::R0, 1), {Base});
    auto &Use = Body.CallInfos.emplace_back();
    Use.BlockId = 0;
    Use.OpIdx = static_cast<int>(Body.Blocks.front().Ops.size());
    Use.Args = {Base};
    Use.TargetAddr = Child.Entry;
    if (Shape == Case::Forwarded)
      Use.Args.push_back(Body.Params.back());
    Use.IntegerRegisterArgCount = Use.Args.size();
    Add(Body, NdOp::CALL, Reg(armreg::R0, 2), {Word(Child.Entry)});
    Add(Body, NdOp::RETURN, {}, {});
    Child.Params.push_back(R0);
    Child.Params.back().Kind = MedVar::Param;
    Add(Child, NdOp::COPY, R0, {R0});
    if (Shape == Case::EscapedHome) {
      // Reading the word through an escaped address of the spill also
      // gives the next routine the borrowed pointer.
      Child.FrameSize = 4;
      Add(Child, NdOp::INT_SUB, Base, {SP, Word(4)});
      Add(Child, NdOp::STORE, {}, {Base, R0});
      Add(Child, NdOp::STORE, {}, {Word(0x3010), Base});
    }
    auto Address = R0;
    if (Shape == Case::Adjacent) {
      Address = Reg(armreg::R2, 1);
      Add(Child, NdOp::INT_ADD, Address, {R0, Word(4)});
    }
    if (Shape == Case::Escape)
      Add(Child, NdOp::STORE, {}, {Word(0x3010), R0});
    auto Value = Reg(armreg::R0, 1);
    if (Shape == Case::Wide)
      Value.Size = 8;
    Add(Child, NdOp::LOAD, Value, {Address});
    Add(Child, NdOp::RETURN, {}, {});
    med_calling_conv_detail::settleARMSourceSpills(Image, Funcs, Callees, {});
    EXPECT_EQ(Invoke.Args.back(),
              (Shape == Case::OneWord || Shape == Case::Indexed)
                  ? MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar)
              : Shape == Case::Supplied ? Word(91)
                                        : Clobber);
  }
}

TEST(ARM32_SavedRegisters, EveryHomeMustBeOverwrittenBeforeItsFirstRead) {
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  const auto Reg = [](int Id, uint64_t Offset, int Version = 0) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.Id = Id;
    V.RegOff = Offset;
    V.SSAVer = Version;
    V.Size = 4;
    V.TheArch = Arch::ARM;
    return V;
  };
  const auto Word = [](uint64_t Value) { return MedVar::makeConst(Value, 4); };
  for (int ReadFirst : {-1, 0, 1}) {
    SCOPED_TRACE(ReadFirst);
    MedFunc F;
    F.Entry = 0x1000;
    auto &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = F.Entry;
    const auto Add = [&](NdOp Code, MedVar Output,
                         std::initializer_list<MedVar> Inputs) {
      auto &Op = B.Ops.emplace_back();
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
    };
    const auto SP = Reg(13, TRI.StackPointer);
    const auto R1 = Reg(1, armreg::R1);
    const MedVar Slots[] = {Reg(11, armreg::R11, 1), Reg(7, armreg::R7, 1)};
    Add(NdOp::COPY, SP, {SP});
    Add(NdOp::COPY, R1, {R1});
    for (int I : {0, 1}) {
      Add(NdOp::INT_SUB, Slots[I], {SP, Word(4 + 16 * I)});
      Add(NdOp::STORE, {}, {Slots[I], R1});
    }
    for (int I : {0, 1}) {
      if (ReadFirst != I)
        Add(NdOp::STORE, {}, {Slots[I], Word(41)});
      const auto Read = Reg(2, armreg::R2, I + 1);
      Add(NdOp::LOAD, Read, {Slots[I]});
      Add(NdOp::STORE, {}, {Word(0x5000), Read});
    }
    Add(NdOp::RETURN, {}, {});
    const auto Dropped =
        med_calling_conv_detail::dropOnlySavedArgumentRegisters(
            F, Arch::ARM, BinaryFormat::COFF,
            TRI.integerParamRegs(BinaryFormat::COFF), nullptr, nullptr);
    EXPECT_EQ(Dropped.contains(armreg::R1), ReadFirst == -1);
  }
}

// The frame pointer the unwinder restores at a handler meets the one the
// prologue set at a join, and that join meets the restored one again: no
// join is a frame address the analysis knows, but where no op takes one the
// address goes nowhere, and r1's home, which nothing loads, takes no
// argument.  A load through the last join takes the frame somewhere.
TEST(ARM32_SavedRegisters, FramePointerJoinsOnlyEachOtherReadLeaveAHomeUnread) {
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::ARM);
  const auto Reg = [](int Id, int Version, uint64_t Offset) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.Id = Id;
    V.SSAVer = Version;
    V.Size = 4;
    V.RegOff = Offset;
    V.TheArch = Arch::ARM;
    return V;
  };
  const auto Temp = [](int Id) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.Size = 4;
    V.TheArch = Arch::ARM;
    return V;
  };
  const auto Op = [](NdOp Opcode, MedVar Output, std::vector<MedVar> Inputs) {
    MedOp O;
    O.Opcode = Opcode;
    O.Output = Output;
    for (const MedVar &Input : Inputs)
      O.addInput(Input);
    return O;
  };
  const auto Const = [](uint64_t Value) { return MedVar::makeConst(Value, 4); };
  for (bool Read : {false, true}) {
    SCOPED_TRACE(Read);
    const MedVar SP = Reg(13, 0, TRI.StackPointer);
    const MedVar R1 = Reg(1, 0, armreg::R1);
    const MedVar Prologue = Reg(11, 1, armreg::R11);
    const MedVar Restored = Reg(11, 2, armreg::R11);
    const MedVar First = Reg(11, 3, armreg::R11);
    const MedVar Second = Reg(11, 4, armreg::R11);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = F.Entry + 0x10 * I;
    }
    // push {r1}; r11 = the entry stack pointer less 4; branch.
    F.Blocks[0].Ops = {Op(NdOp::COPY, SP, {SP}),
                       Op(NdOp::COPY, R1, {R1}),
                       Op(NdOp::INT_SUB, Temp(1), {SP, Const(4)}),
                       Op(NdOp::STORE, {}, {Temp(1), R1}),
                       Op(NdOp::INT_SUB, Prologue, {SP, Const(4)}),
                       Op(NdOp::COND_BR, {}, {Const(0x1020), Temp(2)})};
    F.Blocks[0].Succs = {1, 2};
    // The register as the unwinder restored it, then a branch.
    F.Blocks[1].Ops = {Op(NdOp::LOAD, Restored, {Const(0x5000)}),
                       Op(NdOp::COND_BR, {}, {Const(0x1030), Temp(3)})};
    F.Blocks[1].Preds = {0};
    F.Blocks[1].Succs = {2, 3};
    PhiNode Join;
    Join.Output = First;
    Join.Args = {{0, Prologue}, {1, Restored}};
    F.Blocks[2].Phis = {Join};
    F.Blocks[2].Preds = {0, 1};
    F.Blocks[2].Succs = {3};
    PhiNode Meet;
    Meet.Output = Second;
    Meet.Args = {{2, First}, {1, Restored}};
    F.Blocks[3].Phis = {Meet};
    F.Blocks[3].Preds = {2, 1};
    if (Read)
      F.Blocks[3].Ops.push_back(Op(NdOp::LOAD, Temp(4), {Second}));
    F.Blocks[3].Ops.push_back(Op(NdOp::RETURN, {}, {}));
    const std::set<uint64_t> Dropped =
        med_calling_conv_detail::dropOnlySavedArgumentRegisters(
            F, Arch::ARM, BinaryFormat::COFF,
            TRI.integerParamRegs(BinaryFormat::COFF), nullptr, nullptr);
    EXPECT_EQ(Dropped.count(armreg::R1) != 0, !Read);
  }
}

// AAPCS passes a 64-bit integer in an even-odd register pair, its low word
// first.  `__stdio_common_vfprintf(unsigned __int64 options, FILE *stream,
// ...)` takes the options in r0:r1 and the stream in r2: matched to its
// parameters one register each, a call passed the options' high word as
// the stream and dropped the va_list.
//   f: push {r4, r5, r7, lr}; sub sp, #8; movs r4, #0; str r4, [sp];
//      str r4, [sp, #4]; mov r2, r0; mov r3, r1; movs r0, #1; movs r1, #2;
//      bl thunk; add sp, #8; pop {r4, r5, r7, pc}
TEST(ARM32_ImportCalls, ADoublewordArgumentTakesAnEvenOddPair) {
  std::vector<uint8_t> Code(0x40, 0x00);
  const std::vector<uint8_t> F = {0xB0, 0xB5, 0x82, 0xB0, 0x00, 0x24, 0x00,
                                  0x94, 0x01, 0x94, 0x02, 0x46, 0x0B, 0x46,
                                  0x01, 0x20, 0x02, 0x21, 0xFF, 0xF7, 0xED,
                                  0xFF, 0x02, 0xB0, 0xB0, 0xBD};
  std::copy(F.begin(), F.end(), Code.begin() + 0x10);
  const BinaryImage Img =
      thumbThunkImage(Code, "__stdio_common_vfprintf", 0x401010, "f");
  StdioHeader Header;
  const std::string Source = thumbHighC(Img, Header);
  EXPECT_NE(Source.find("__stdio_common_vfprintf(((uint64_t)2 << 32 | 1), "
                        "(FILE *)arg0, (const char *)arg1, 0, 0)"),
            std::string::npos)
      << Source;
}

// No Windows header library covers an ARM32 image, so no header declares
// its UCRT imports: the C library's prototype table does, with
// `__stdio_common_vfprintf`'s options a uint64_t, and the call takes them
// as the pair.  With the table's parameter count alone, the options' high
// word was the stream.
TEST(ARM32_ImportCalls, AnImportNoHeaderDeclaresTakesItsTablesTypes) {
  std::vector<uint8_t> Code(0x40, 0x00);
  const std::vector<uint8_t> F = {0xB0, 0xB5, 0x82, 0xB0, 0x00, 0x24, 0x00,
                                  0x94, 0x01, 0x94, 0x02, 0x46, 0x0B, 0x46,
                                  0x01, 0x20, 0x02, 0x21, 0xFF, 0xF7, 0xED,
                                  0xFF, 0x02, 0xB0, 0xB0, 0xBD};
  std::copy(F.begin(), F.end(), Code.begin() + 0x10);
  const BinaryImage Img =
      thumbThunkImage(Code, "__stdio_common_vfprintf", 0x401010, "f");
  NullDebugContext NoHeaders;
  const std::string Source = thumbHighC(Img, NoHeaders);
  EXPECT_NE(Source.find("__stdio_common_vfprintf(((uint64_t)2 << 32 | 1), "
                        "(FILE *)arg0, (const char *)arg1, 0, 0)"),
            std::string::npos)
      << Source;
}

// An MSVC import thunk composes its slot's address, `movw r12, #lo; movt
// r12, #hi; ldr pc, [r12]`, and its call through the loaded word named no
// import.  Where no call of the image names the thunk either, as the
// exception directory alone names `__C_specific_handler`'s, the thunk took
// no argument and passed the import unknown values.  Folded to the slot,
// its call is the import's, and it forwards the six words a caller passes.
// So it does where a relocation names the slot, as an object file's does.
TEST(ARM32_ImportThunks, AThunkComposingItsSlotForwardsItsArguments) {
  for (const bool Relocated : {false, true}) {
    SCOPED_TRACE(Relocated);
    BinaryImage Img = thumbThunkImage(std::vector<uint8_t>(0x10, 0x00),
                                      "__stdio_common_vfprintf");
    if (Relocated)
      Img.InstructionPageAddressFragments[0x401004] = {0x402000, 0x402000};
    StdioHeader Header;
    const std::string Source = thumbHighC(Img, Header);
    EXPECT_NE(
        Source.find("__stdio_common_vfprintf(((uint64_t)((uint32_t)(arg1)) "
                    "<< 32 | (uint64_t)((uint32_t)(arg0))), (FILE *)arg2, "
                    "(const char *)arg3, (_locale_t)arg4, (char *)arg5)"),
        std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  }
}

// Windows on ARM passes and returns a double in d0 (AAPCS-VFP).  The
// arity table declares `exp`, which no header declares for an ARM32 image,
// yet no ARM declaration bound a floating call, and a thunk's jump to it
// read the result from r0: `int32_t thunk(double) { return bit_cast(exp()) }`.
//   f: push {r7, lr}; vadd.f64 d0, d0, d0; bl thunk; pop {r7, pc}
TEST(ARM32_ImportCalls, AFloatingImportTakesAndReturnsItsDoubleInD0) {
  std::vector<uint8_t> Code(0x20, 0x00);
  const std::vector<uint8_t> F = {0x80, 0xB5, 0x30, 0xEE, 0x00, 0x0B,
                                  0xFF, 0xF7, 0xF3, 0xFF, 0x80, 0xBD};
  std::copy(F.begin(), F.end(), Code.begin() + 0x10);
  BinaryImage Img = thumbThunkImage(Code, "exp", 0x401010, "f");
  Img.Imports.front().Module = "api-ms-win-crt-math-l1-1-0.dll";
  NullDebugContext NoHeaders;
  const std::string Source = thumbHighC(Img, NoHeaders);
  EXPECT_EQ(Source.find("__builtin_bit_cast"), std::string::npos) << Source;
  llvm::SmallVector<llvm::StringRef, 2> LinkFlags;
#if defined(__linux__)
  LinkFlags.push_back("-Wl,--no-as-needed");
#endif
#ifndef _WIN32
  LinkFlags.push_back("-lm");
#endif
  source_call_execution_test::compileAndRun(Source + R"C(
#include <math.h>
int main(void) {
  return fabs(sub_401000(1.0) - 2.718281828459045) > 1e-12 ||
         fabs(f(0.5) - 2.718281828459045) > 1e-12;
}
)C",
                                            LinkFlags);
}
