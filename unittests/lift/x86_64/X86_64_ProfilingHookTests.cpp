//===- X86_64_ProfilingHookTests.cpp - -pg profiling hooks ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// gcc's -pg code calls mcount past the frame setup -pg forces, and with
// -mfentry calls __fentry__ first of all (test_profiling_hooks_x64.s).
// glibc's hooks count the call arc and keep every register an argument or
// a result can be in.  The program observes nothing of them: both C routes
// keep the arguments past them and call no hook, which compiling the C with
// -pg calls again.
//
//===----------------------------------------------------------------------===//

#include "CSourceText.h"
#include "NeverDLiftFixture.h"

#include <fstream>
#include <sstream>

namespace {

std::string readText(const fs::path &Path) {
  std::ifstream In(Path);
  std::ostringstream Text;
  Text << In.rdbuf();
  return Text.str();
}

/// The definition of \p Name in C source \p C, from its return type.
std::string definition(const std::string &C, const std::string &Name) {
  const size_t At = neverd::test::cDefinitionAt(C, Name);
  if (At == std::string::npos)
    return {};
  const size_t Begin = C.rfind('\n', At) + 1;
  return C.substr(Begin, C.find("\n}", At) - Begin);
}

} // namespace

class X86_64_ProfilingHook : public NeverDLiftTest {
protected:
  /// The unit a C route writes for the fixture.
  std::string source(bool LLVM) {
    const fs::path Object =
        fs::path(TEST_OBJ_DIR) / "test_profiling_hooks_x64.o";
    const auto R = LLVM ? decompileToC(Object) : decompileToHighC(Object);
    EXPECT_EQ(R.exitCode, 0) << R.err;
    return readText(tmpFile(LLVM ? "decompiled.c" : "decompiled_high.c"));
  }
};

TEST_F(X86_64_ProfilingHook, ArgumentsOutliveTheHook) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const std::string C = source(LLVM);
    const std::string Scaled = definition(C, "add_scaled");
    const std::string Mix = definition(C, "mix");
    ASSERT_FALSE(Scaled.empty()) << C;
    ASSERT_FALSE(Mix.empty()) << C;
    // mcount, past `push rbp; mov rbp, rsp`, keeps RDI and RSI.
    EXPECT_NE(Scaled.find("arg1"), std::string::npos) << C;
    // __fentry__, first of all, keeps RDI, RSI, RDX and RCX.
    EXPECT_NE(Mix.find("arg3"), std::string::npos) << C;
    EXPECT_EQ(C.find("mcount("), std::string::npos) << C;
    EXPECT_EQ(C.find("__fentry__("), std::string::npos) << C;
    EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
    const auto File = tmpFile(LLVM ? "hooks_llvm.c" : "hooks_high.c");
    std::ofstream(File) << C;
    const auto Built = exec(
        "clang", {"-ffreestanding", "-c", File.string(), "-o",
                  tmpFile(LLVM ? "hooks_llvm.o" : "hooks_high.o").string()});
    EXPECT_EQ(Built.exitCode, 0) << Built.err << "\n" << C;
  }
}
