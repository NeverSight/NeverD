//===- X86_64_DebugParamTests.cpp - Debug parameters by location ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// DWARF lists a function's parameters in source order, but System V passes
/// them by class: `f(double x, int n)` has n in EDI and x in XMM0, a 16-byte
/// record arrives in two registers, a complex number in two vector registers
/// and integers past the sixth on the stack.  Each recovered parameter is
/// named after the source parameter the convention put there, in HighC and
/// in LLVM-C.  The decompiled functions take their arguments in the same
/// registers, so callers built from the source declarations get the
/// source's results.
///
//===----------------------------------------------------------------------===//

#include "../../HostCompiler.h"
#include "NeverDLiftFixture.h"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

class X86_64_DebugParams : public NeverDLiftTest {};

static fs::path debugParamsObj() {
  return fs::path(TEST_OBJ_DIR) / "test_debug_params.o";
}

/// Calls the decompiled functions through their source declarations.
static const char *const SourceCallers = R"c(
struct Pair {
  long a, b;
};
double dp_scale(double x, int n);
long dp_pair_sum(struct Pair p, long k);
double dp_complex_mix(_Complex double z, int n);
long dp_stack_tail(long a, long b, long c, long d, long e, long f, long g,
                   long h);

int main(void) {
  struct Pair p = {1, 2};
  _Complex double z = 1.5;
  __imag__ z = 2.0;
  if (dp_scale(2.5, 3) != 10.5)
    return 1;
  if (dp_pair_sum(p, 3) != 16)
    return 2;
  if (dp_complex_mix(z, 4) != 8.0)
    return 3;
  if (dp_stack_tail(1, 2, 3, 4, 5, 6, 7, 8) != 204)
    return 4;
  return 0;
}
)c";

TEST_F(X86_64_DebugParams, ParametersAreNamedWhereTheConventionPassesThem) {
  ASSERT_TRUE(fs::exists(debugParamsObj())) << debugParamsObj();
  const auto CFile = tmpFile("debug_params.c");
  const auto R = exec(
      ndBin(), {"decompile", "-o", CFile.string(), debugParamsObj().string()});
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::ifstream Ifs(CFile);
  ASSERT_TRUE(Ifs.good()) << CFile;
  const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                           std::istreambuf_iterator<char>());
  for (const char *Definition :
       {"double dp_scale(int32_t n, double x)",
        "int64_t dp_pair_sum(int64_t p_a, int64_t p_b, int64_t k)",
        "double dp_complex_mix(int32_t n, double z, double z_8)",
        "int64_t dp_stack_tail(int64_t a, int64_t b, int64_t c, int64_t d, "
        "int64_t e, int64_t f, int64_t g, int64_t h)"})
    EXPECT_NE(Source.find(Definition), std::string::npos) << Definition << "\n"
                                                          << Source;

#if defined(_WIN32)
  GTEST_SKIP() << "Microsoft x64 passes arguments by position, not by class";
#endif
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to build the callers";
  if (const auto Reason = neverd::test::cannotRunX86C(Source))
    GTEST_SKIP() << *Reason;
  const auto Callers = tmpFile("debug_params_callers.c");
  std::ofstream(Callers) << SourceCallers;
  const auto Executable =
      tmpFile(std::string("debug_params") + neverd::test::executableSuffix());
  const auto Built =
      exec(NEVERD_TEST_CLANG,
           {"-std=c11", "-O0", "-fno-strict-aliasing", "-Werror=int-conversion",
            CFile.string(), Callers.string(), "-o", Executable.string()});
  ASSERT_TRUE(Built.ok()) << Built.err << "\n" << Source;
  const auto Run = exec(Executable.string(), {});
  EXPECT_TRUE(Run.ok()) << "exit " << Run.exitCode << "\n" << Source;
}

TEST_F(X86_64_DebugParams, LLVMCNamesArgumentsWhereTheConventionPassesThem) {
  // The lifted functions record where each argument arrives, and LLVM-C binds
  // the debug signature by those places as HighC does: n before x, the
  // record's second register p_b rather than k, and g and h on the stack.
  // dp_scale sits at address zero, as an object's first function does.
  ASSERT_TRUE(fs::exists(debugParamsObj())) << debugParamsObj();
  const auto CFile = tmpFile("debug_params_llvm.c");
  const auto R = exec(ndBin(), {"decompile", "--llvm", "-o", CFile.string(),
                                debugParamsObj().string()});
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::ifstream Ifs(CFile);
  ASSERT_TRUE(Ifs.good()) << CFile;
  const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                           std::istreambuf_iterator<char>());
  auto Signature = [&](const std::string &Name) {
    const size_t Start = Source.find(" " + Name + "(");
    const size_t End = Source.find(") {", Start);
    return Start == std::string::npos || End == std::string::npos
               ? std::string()
               : Source.substr(Start, End - Start + 1);
  };
  const std::string Scale = Signature("dp_scale");
  EXPECT_NE(Scale.find("(uint32_t n, "), std::string::npos) << Source;
  EXPECT_NE(Scale.find(" x)"), std::string::npos) << Source;
  EXPECT_NE(
      Signature("dp_pair_sum").find("(uint64_t p_a, uint64_t p_b, uint64_t k)"),
      std::string::npos)
      << Source;
  const std::string Mix = Signature("dp_complex_mix");
  EXPECT_NE(Mix.find("(uint32_t n, "), std::string::npos) << Source;
  EXPECT_NE(Mix.find(" z, "), std::string::npos) << Source;
  EXPECT_NE(Mix.find(" z_8)"), std::string::npos) << Source;
  EXPECT_NE(Signature("dp_stack_tail")
                .find("(uint64_t a, uint64_t b, uint64_t c, uint64_t d, "
                      "uint64_t e, uint64_t f, uint64_t g, uint64_t h)"),
            std::string::npos)
      << Source;
}

static fs::path frameArgumentExe() {
  return fs::path(TEST_OBJ_DIR) / "test_debug_frame_argument.exe";
}

// Both paths put the same buffer address in the argument register. HighC
// spells it as an integer for dfa_sum's long and a pointer for dfa_first's
// const char *, whether the buffer is an array or a field of a frame record.
TEST_F(X86_64_DebugParams, CallsPassTheFrameAddressTheirArgumentHolds) {
  const auto Exe = frameArgumentExe();
  if (!fs::exists(Exe))
    GTEST_SKIP() << "ld.lld did not link " << Exe.string();
  const auto CFile = tmpFile("debug_frame_argument.c");
  const auto R =
      exec(ndBin(), {"decompile", "-o", CFile.string(), Exe.string()});
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::ifstream Ifs(CFile);
  ASSERT_TRUE(Ifs.good()) << CFile;
  const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                           std::istreambuf_iterator<char>());
  for (const char *Expected : {"dfa_sum((uintptr_t)", "dfa_first((int8_t*)"})
    EXPECT_NE(Source.find(Expected), std::string::npos) << Expected << "\n"
                                                        << Source;
}

// Each callee reads the first byte of its caller's buffer and adds the
// branch-dependent second argument. Exercise both paths to each call.
TEST_F(X86_64_DebugParams, MergedFrameAddressesReachBothCallees) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "the fixture's entry point uses a Linux x86-64 syscall";
#else
  const auto Exe = frameArgumentExe();
  if (!fs::exists(Exe))
    GTEST_SKIP() << "ld.lld did not link " << Exe.string();
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "no C compiler to build the callers";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto CFile = tmpFile(LLVM ? "llvm.c" : "high.c");
    std::vector<std::string> Args{"decompile"};
    if (LLVM)
      Args.push_back("--llvm");
    Args.insert(Args.end(), {"-o", CFile.string(), Exe.string()});
    const auto R = exec(ndBin(), Args);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    ASSERT_TRUE(fs::exists(CFile)) << CFile;
    std::ofstream(CFile, std::ios::app) << R"c(
int main(void) {
  if (dfa_caller(0) != 19 + 2 || dfa_caller(1) != 19 + 1)
    return 1;
  if (dfa_pointer_caller(0) != 37 + 2 || dfa_pointer_caller(1) != 37 + 1)
    return 2;
  return 0;
}
)c";
    const auto Executable = tmpExecutable(LLVM ? "llvm" : "high");
    const auto Built = exec(NEVERD_TEST_CLANG,
                            {"-std=c11", "-O0", "-fno-strict-aliasing",
                             "-Werror=int-conversion", "-Werror=uninitialized",
                             CFile.string(), "-o", Executable.string()});
    ASSERT_TRUE(Built.ok()) << Built.err;
    const auto Run = exec(Executable.string(), {});
    EXPECT_TRUE(Run.ok()) << "exit " << Run.exitCode << "\n" << Run.err;
  }
#endif
}

static fs::path debugLevelExe(const char *Level) {
  return fs::path(TEST_OBJ_DIR) / (std::string("test_debug_") + Level + ".exe");
}

// A unit built with line tables only names the functions that hold inlined
// code and records the type of none.  That silence is no void return and no
// empty parameter list: dlt_caller still passes dlt_add both arguments, and
// dlt_add still returns its sum.  Built with -g, every declaration the DWARF
// records stays, `void dfs_none(void)` included.
TEST_F(X86_64_DebugParams, LineTablesOnlyRecordNoSignature) {
  for (const char *Level : {"line_tables", "full_signatures"})
    if (!fs::exists(debugLevelExe(Level)))
      GTEST_SKIP() << "ld.lld did not link " << debugLevelExe(Level).string();
  const auto Decompile = [&](const char *Level) {
    const auto CFile = tmpFile(std::string("debug_") + Level + ".c");
    const auto R = exec(ndBin(), {"decompile", "-o", CFile.string(),
                                  debugLevelExe(Level).string()});
    EXPECT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    return std::string((std::istreambuf_iterator<char>(Ifs)),
                       std::istreambuf_iterator<char>());
  };

  const std::string LineTables = Decompile("line_tables");
  for (const char *Expected :
       {"int64_t dlt_add(int64_t arg0, int64_t arg1)", "dlt_add(arg0, 7)",
        "int64_t dlt_caller(int64_t arg0)"})
    EXPECT_NE(LineTables.find(Expected), std::string::npos) << Expected << "\n"
                                                            << LineTables;
  EXPECT_EQ(LineTables.find("void dlt_"), std::string::npos) << LineTables;
  EXPECT_EQ(LineTables.find("no recovered semantics"), std::string::npos)
      << LineTables;

  const std::string Full = Decompile("full_signatures");
  for (const char *Expected :
       {"void dfs_none(void)", "int64_t dfs_add(int64_t a, int64_t b)",
        "dfs_add(x, 7)"})
    EXPECT_NE(Full.find(Expected), std::string::npos) << Expected << "\n"
                                                      << Full;
}
