//===- AArch64_VariadicSaveAreaTests.cpp - AAPCS64 vector save area -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the C keeps of an AAPCS64 variadic function's register save area.
/// q0-q7 carry only the floating and vector arguments a caller passes, so a
/// function whose va_arg reads none leaves that half unread and neither C
/// route writes it; one that reads a double keeps it.  Windows ARM64 and
/// Apple arm64 save no vector register for va_arg.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include "neverd/backend/c/render/AArch64/AArch64AddressMemoryC.h"

#include "llvm/ADT/StringRef.h"

#include <fstream>
#include <initializer_list>
#include <iterator>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {

// Twelve ints: x1-x7 and five on the stack.
constexpr char kIntegerKernel[] = R"C(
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
)C";

// Doubles, and longs between doubles: both read the vector half.
constexpr char kFloatingKernel[] = R"C(
double vsumd(int n, ...) __attribute__((noinline));
long vmix(int n, ...) __attribute__((noinline));
int vsumd_e(int x) { return (int)vsumd(3, (double)x, x + 1.0, x * 2.0); }
long vmix_e(int x) { return vmix(4, (long)x, x * 0.5, (long)(x + 1), x * 0.25); }
double vsumd(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  double s = 0;
  for (int i = 0; i < n; i++)
    s = s * 3 + __builtin_va_arg(ap, double);
  __builtin_va_end(ap);
  return s;
}
long vmix(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  long s = 0;
  for (int i = 0; i < n; i++)
    s = s * 7 + ((i & 1) ? (long)(__builtin_va_arg(ap, double) * 8)
                         : __builtin_va_arg(ap, long));
  __builtin_va_end(ap);
  return s;
}
)C";

// Ints again, for code built without the vector registers (the Linux
// kernel's -mgeneral-regs-only): va_start saves x1-x7 and no q register.
// One caller passes two variadic ints, the other none.
constexpr char kGeneralRegisterKernel[] = R"C(
int vgsum(int n, ...) __attribute__((noinline));
int vgsum_two(int x) __attribute__((noinline));
int vgsum_none(void) __attribute__((noinline));
int vgsum(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  int s = 0;
  for (int i = 0; i < n; i++)
    s = s * 131 + __builtin_va_arg(ap, int);
  __builtin_va_end(ap);
  return s;
}
int vgsum_two(int x) { return vgsum(2, x, x + 1); }
int vgsum_none(void) { return vgsum(0); }
int vgsum_e(int x) { return vgsum_two(x) ^ vgsum_none(); }
)C";

std::string readText(const fs::path &Path) {
  std::ifstream Input(Path);
  return std::string(std::istreambuf_iterator<char>(Input), {});
}

// Four ints, counted by a constant only this file's caller passes.  Clang
// propagates the count into the static routine and unrolls the walk: it
// keeps __gr_top and __stack in registers rather than reload them from the
// va_list, reads each saved register with a register-offset load whose index
// is a constant in a register (`ldr w9, [x11, x12]`), and joins the
// addresses of the next argument in either area.
constexpr char kUnrolledIntegerKernel[] = R"C(
static int vfour(int n, ...) __attribute__((noinline));
int vfour_e(int x) {
  unsigned u = (unsigned)x;
  return vfour(4, (int)u, (int)(u * 3u + 1u), (int)(u ^ 0x55u), (int)(u + 7u));
}
static int vfour(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  int s = 0;
  for (int i = 0; i < n; i++)
    s = s * 31 + __builtin_va_arg(ap, int);
  __builtin_va_end(ap);
  return s;
}
)C";

// The same shape reading doubles: the unrolled walk loads __vr_offs and reads
// the vector half through a register-offset load from __vr_top.
constexpr char kUnrolledFloatingKernel[] = R"C(
static double vthree(int n, ...) __attribute__((noinline));
int vthree_e(int x) { return (int)vthree(3, (double)x, x + 1.0, x * 2.0); }
static double vthree(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  double s = 0;
  for (int i = 0; i < n; i++)
    s = s * 3 + __builtin_va_arg(ap, double);
  __builtin_va_end(ap);
  return s;
}
)C";

} // namespace

class AArch64_VariadicSaveArea : public NeverDLiftTest {
protected:
  /// \p Kernel compiled for \p Target at -O2 as an object, with \p Flags.
  fs::path compile(const std::string &Target, const std::string &Kernel,
                   const std::string &Name,
                   std::initializer_list<std::string> Flags = {}) {
    const auto Source = tmpFile(Name + ".c");
    const auto Object = tmpFile(Name + ".o");
    std::ofstream(Source) << Kernel;
    std::vector<std::string> Arguments{"-target", Target, "-O2",
                                       "-fno-stack-protector",
                                       "-fno-asynchronous-unwind-tables"};
    Arguments.insert(Arguments.end(), Flags);
    Arguments.insert(Arguments.end(),
                     {"-c", Source.string(), "-o", Object.string()});
    const auto Compiled = exec(NEVERD_TEST_CLANG, Arguments);
    EXPECT_EQ(Compiled.exitCode, 0) << Compiled.err;
    return Object;
  }

  /// The MedIR of function \p Name (with or without Mach-O's underscore).
  std::string medFunction(const fs::path &Object, const std::string &Name) {
    const auto Lifted = exec(ndBin(), {"lift", "-dump-med", Object.string()});
    EXPECT_EQ(Lifted.exitCode, 0) << Lifted.err;
    std::smatch Header;
    if (!std::regex_search(Lifted.out, Header,
                           std::regex("func _?" + Name + " @")))
      return {};
    const size_t Begin = static_cast<size_t>(Header.position(0));
    const size_t End = Lifted.out.find("\nfunc ", Begin + 1);
    return Lifted.out.substr(Begin, End == std::string::npos ? std::string::npos
                                                             : End - Begin);
  }

  /// How many entry values of the registers \p Registers matches \p Body
  /// stores: `Q[0-7]` for the vector half of the save area.
  static size_t spills(const std::string &Body, const std::string &Registers) {
    const std::regex Spill("\\s*STORE \\S+ \\S+ " + Registers);
    size_t Count = 0;
    std::istringstream Lines(Body);
    for (std::string Line; std::getline(Lines, Line);)
      Count += std::regex_match(Line, Spill);
    return Count;
  }

  /// Run \p C, the C of \p Kernel, against \p Kernel itself, renamed, at
  /// each of \p Values of \p Entry, which takes and returns an int.  As in
  /// HighCHostExecution.h, C that keeps an original AArch64 memory
  /// instruction runs only on an AArch64 host.
  void expectRunsLikeKernel(const std::string &C, const std::string &Kernel,
                            const std::string &Entry,
                            std::initializer_list<const char *> Names,
                            std::initializer_list<int> Values) {
#if !defined(__aarch64__)
    if (C.find(neverd::kAddressMemoryLoadCAsm) != std::string::npos ||
        C.find(neverd::kAddressMemoryStoreCAsm) != std::string::npos)
      GTEST_SKIP() << "the C retains original AArch64 memory instructions; "
                      "executing it requires an AArch64 host";
#endif
    std::string Reference = Kernel;
    for (const std::string Name : Names)
      Reference = std::regex_replace(
          Reference, std::regex("\\b" + Name + "\\b"), "ref_" + Name);
    std::string Main = "int main(void) {\n  static const int Values[] = {";
    for (int Value : Values)
      Main += std::to_string(Value) + ", ";
    Main += "};\n  for (unsigned I = 0; I != sizeof(Values) / sizeof(*Values);"
            " ++I)\n    if ((int)" +
            Entry + "(Values[I]) != ref_" + Entry +
            "(Values[I]))\n      return 1;\n  return 0;\n}\n";
    const auto ReferenceSource = tmpFile("reference.c");
    const auto ReferenceObject = tmpFile("reference.o");
    const auto HostSource = tmpFile("host.c");
    const auto Program = tmpFile("host.exe");
    std::ofstream(ReferenceSource) << Reference;
    std::ofstream(HostSource) << C << "\nextern int ref_" << Entry << "(int);\n"
                              << Main;
    const auto ReferenceBuilt =
        exec(NEVERD_TEST_CLANG,
             {"-std=gnu11", "-O0", "-fno-strict-aliasing", "-c",
              ReferenceSource.string(), "-o", ReferenceObject.string()});
    ASSERT_EQ(ReferenceBuilt.exitCode, 0) << ReferenceBuilt.err;
    const auto Built =
        exec(NEVERD_TEST_CLANG, {"-std=gnu11", "-O2", "-fno-strict-aliasing",
                                 HostSource.string(), ReferenceObject.string(),
#if defined(__linux__)
                                 // A target FMA may lower to a host libm call.
                                 "-lm",
#endif
                                 "-o", Program.string()});
    ASSERT_EQ(Built.exitCode, 0) << Built.err << "\n" << C;
    EXPECT_EQ(exec(Program.string(), {}).exitCode, 0) << C;
  }
};

// The walk reads ints from __gr_top and __stack only, never __vr_top or
// __vr_offs: q0-q7 are saved where nothing reads them.  Neither C route
// writes them, so neither traps on registers no caller set, and the LLVM C
// runs like the kernel, as the HighC does (AArch64_HighCExecution).
TEST_F(AArch64_VariadicSaveArea, AnIntegerWalkLeavesTheVectorHalfUnread) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Object = compile("aarch64-linux-gnu", kIntegerKernel, "ints");
  const std::string Body = medFunction(Object, "vmany");
  ASSERT_FALSE(Body.empty());
  EXPECT_EQ(spills(Body, "Q[0-7]"), 0u) << Body;
  EXPECT_EQ(spills(Body, "X[1-7]"), 7u) << Body;

  const auto High = decompileToHighC(Object);
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighC = readText(tmpFile("decompiled_high.c"));
  EXPECT_EQ(HighC.find("unknown"), std::string::npos) << HighC;

  const auto Low = decompileToC(Object);
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LLVMC = readText(tmpFile("decompiled.c"));
  ASSERT_EQ(LLVMC.find("unknown"), std::string::npos) << LLVMC;
  expectRunsLikeKernel(LLVMC, kIntegerKernel, "vmany_e", {"vmany_e", "vmany"},
                       {0, 1, -1, 0x15, 0x27, 0x3F, 0x12345678});
}

// An unrolled walk keeps __gr_top and __stack in registers.  Its loads are
// still at offsets the frame fixes: a register-offset load at __gr_top plus
// a constant, and loads through a join of the addresses the walk may have
// reached.  None reads the vector half, which neither C route writes.
TEST_F(AArch64_VariadicSaveArea,
       AnUnrolledIntegerWalkLeavesTheVectorHalfUnread) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Object =
      compile("aarch64-linux-gnu", kUnrolledIntegerKernel, "unrolled_ints");
  const std::string Body = medFunction(Object, "vfour");
  ASSERT_FALSE(Body.empty());
  // The shape this test is for: a register-offset load kept as its
  // instruction, from a frame address.
  ASSERT_NE(Body.find("INTRINSIC"), std::string::npos) << Body;
  EXPECT_EQ(spills(Body, "Q[0-7]"), 0u) << Body;
  EXPECT_EQ(spills(Body, "X[1-7]"), 7u) << Body;

  const auto High = decompileToHighC(Object);
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighC = readText(tmpFile("decompiled_high.c"));
  EXPECT_EQ(HighC.find("unknown"), std::string::npos) << HighC;

  // Both C routes keep the register-offset loads as their instructions, so
  // neither runs on another host (expectRunsLikeKernel would skip): the
  // semantic round trips VariadicAbi/A64VariadicAbiRT run this shape.
  const auto Low = decompileToC(Object);
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LLVMC = readText(tmpFile("decompiled.c"));
  EXPECT_EQ(LLVMC.find("unknown"), std::string::npos) << LLVMC;
}

// The unrolled walk of doubles reads __vr_offs and the saved vector
// registers, the latter through a register-offset load from __vr_top: the
// vector half stays, and the C still fails where it stores it.
TEST_F(AArch64_VariadicSaveArea, AnUnrolledFloatingWalkKeepsTheVectorHalf) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Object =
      compile("aarch64-linux-gnu", kUnrolledFloatingKernel, "unrolled_floats");
  const std::string Body = medFunction(Object, "vthree");
  ASSERT_FALSE(Body.empty());
  EXPECT_EQ(spills(Body, "Q[0-7]"), 8u) << Body;
  const auto High = decompileToHighC(Object);
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const auto Source = readText(tmpFile("decompiled_high.c"));
  EXPECT_NE(Source.find("incoming register has no definition"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("__builtin_trap()"), std::string::npos) << Source;
}

TEST_F(AArch64_VariadicSaveArea,
       NamedScalarAndAggregateSpillsRemainParameters) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const std::string Kernel = R"C(
struct Triple { float x, y, z; };
__attribute__((noinline)) int fixed(int a, long b, int c, long d,
    struct Triple p, struct Triple q, struct Triple r, float s, float t) {
  return a + (int)b * 3 + c * 5 + (int)d * 7 +
      (int)(p.x + p.y * 2 + p.z * 4 + q.x * 8 + q.y * 16 + q.z * 32 +
            r.x * 64 + r.y * 128 + r.z * 256 + s * 512 + t * 1024);
}
int fixed_e(int x) {
  struct Triple p = {x, x + 1, x + 2}, q = {x + 3, x + 4, x + 5};
  struct Triple r = {x + 6, x + 7, x + 8};
  return fixed(x, x + 1, x + 2, x + 3, p, q, r, x + 9, x + 10);
}
)C";
  // Darwin packs r.z and s into opposite halves of the same stack word;
  // Clang can store one from a GPR and the other from a vector register.
  for (const char *Target : {"aarch64-linux-gnu", "arm64-apple-macos11"}) {
    SCOPED_TRACE(Target);
    const auto Object = compile(Target, Kernel, "fixed", {"-O0"});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
      const auto Built = LLVM ? decompileToC(Object) : decompileToHighC(Object);
      ASSERT_EQ(Built.exitCode, 0) << Built.err;
      const auto C =
          readText(tmpFile(LLVM ? "decompiled.c" : "decompiled_high.c"));
      ASSERT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
      expectRunsLikeKernel(C, Kernel, "fixed_e", {"fixed_e", "fixed"},
                           {0, 1, -1, 7, -19, 127});
    }
  }
}

// With no vector half, the integer save area and the va_list that addresses
// it still make the function variadic: each call passes the arguments its
// caller sets, so a caller passing none takes no parameter for x1-x7 and no
// call reads a register nothing set.
TEST_F(AArch64_VariadicSaveArea, AnIntegerOnlySaveAreaIsVariadic) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Object = compile("aarch64-linux-gnu", kGeneralRegisterKernel,
                              "gprs", {"-mgeneral-regs-only"});
  const std::string Body = medFunction(Object, "vgsum");
  ASSERT_FALSE(Body.empty());
  EXPECT_EQ(spills(Body, "Q[0-7]"), 0u) << Body;
  EXPECT_EQ(spills(Body, "X[1-7]"), 7u) << Body;

  const auto High = decompileToHighC(Object);
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighC = readText(tmpFile("decompiled_high.c"));
  EXPECT_EQ(HighC.find("unknown"), std::string::npos) << HighC;
  EXPECT_TRUE(
      std::regex_search(HighC, std::regex(R"(\bvgsum_none\(void\) \{)")))
      << HighC;

  const auto Low = decompileToC(Object);
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LLVMC = readText(tmpFile("decompiled.c"));
  ASSERT_EQ(LLVMC.find("unknown"), std::string::npos) << LLVMC;
  expectRunsLikeKernel(LLVMC, kGeneralRegisterKernel, "vgsum_e",
                       {"vgsum_e", "vgsum_two", "vgsum_none", "vgsum"},
                       {0, 1, -1, 0x15, 0x27, 0x3F, 0x12345678});
}

// va_arg of a double reads __vr_offs and __vr_top, and then the saved
// vector registers: they stay, and the C still fails explicitly where it
// stores a value no caller is known to set rather than store zero.
TEST_F(AArch64_VariadicSaveArea, AFloatingWalkKeepsTheVectorHalf) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Object = compile("aarch64-linux-gnu", kFloatingKernel, "floats");
  for (const char *Name : {"vsumd", "vmix"}) {
    SCOPED_TRACE(Name);
    const std::string Body = medFunction(Object, Name);
    ASSERT_FALSE(Body.empty());
    EXPECT_EQ(spills(Body, "Q[0-7]"), 8u) << Body;
  }
  const auto High = decompileToHighC(Object);
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighC = readText(tmpFile("decompiled_high.c"));
  EXPECT_NE(HighC.find("incoming register has no definition"),
            std::string::npos)
      << HighC;
  EXPECT_EQ(HighC.find("unknown register"), std::string::npos) << HighC;
}

// Windows ARM64 passes floating varargs in integer registers and Apple
// arm64 every vararg on the stack: neither saves a vector register for
// va_arg, so there is no vector half to leave out and no floating
// parameter to take.
TEST_F(AArch64_VariadicSaveArea, WindowsAndAppleVariadicsSaveNoVectorHalf) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  for (const char *Target : {"aarch64-pc-windows-msvc", "arm64-apple-macos"}) {
    SCOPED_TRACE(Target);
    const auto Object = compile(Target, kFloatingKernel, "abi");
    const std::string Body = medFunction(Object, "vmix");
    ASSERT_FALSE(Body.empty());
    EXPECT_EQ(spills(Body, "Q[0-7]"), 0u) << Body;
    const auto High = decompileToHighC(Object);
    ASSERT_EQ(High.exitCode, 0) << High.err;
    const std::string C = readText(tmpFile("decompiled_high.c"));
    std::smatch Prototype;
    ASSERT_TRUE(
        std::regex_search(C, Prototype, std::regex(R"(\bvmix\(([^)]*)\) \{)")))
        << C;
    const std::string Parameters = Prototype[1].str();
    for (const char *Floating : {"double", "float", "__int128", "vector"})
      EXPECT_EQ(Parameters.find(Floating), std::string::npos) << Parameters;
    EXPECT_EQ(C.find("unknown"), std::string::npos) << C;
  }
}
