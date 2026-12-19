//===- ARM32_ProfilingHookTests.cpp - GCC's -pg hook ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// GCC's -pg code calls __gnu_mcount_nc after `push {lr}`.  The hook counts
// the call arc, keeps every argument register, and pops the pushed word
// back into LR, which a leaf returns through (test_profiling_hook_arm.s).
// The program observes nothing of it: both C routes keep the arguments
// past it, return where the function returns, and call no hook, which
// compiling the C with -pg calls again.
//
//===----------------------------------------------------------------------===//

#include "../../HostCompiler.h"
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

class ARM32_ProfilingHook : public NeverDLiftTest {
protected:
  /// The unit a C route writes for the fixture.
  std::string source(bool LLVM) {
    const fs::path Object =
        fs::path(TEST_OBJ_DIR) / "test_profiling_hook_arm.o";
    const auto R = LLVM ? decompileToC(Object) : decompileToHighC(Object);
    EXPECT_EQ(R.exitCode, 0) << R.err;
    return readText(tmpFile(LLVM ? "decompiled.c" : "decompiled_high.c"));
  }
};

TEST_F(ARM32_ProfilingHook, TheHookKeepsArgumentsAndPopsTheLinkRegister) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const std::string C = source(LLVM);
    const std::string Scaled = definition(C, "add_scaled");
    const std::string Plus = definition(C, "scaled_plus");
    ASSERT_FALSE(Scaled.empty()) << C;
    ASSERT_FALSE(Plus.empty()) << C;
    // What the hook leaves in r0 and r1 is the arguments, and the leaf
    // returns through the LR it pops.
    EXPECT_NE(Scaled.find("arg1"), std::string::npos) << C;
    EXPECT_EQ(Scaled.find(">> 32"), std::string::npos) << C;
    EXPECT_NE(Scaled.find("return"), std::string::npos) << C;
    // The pop keeps the stack balanced: the epilogue's pop returns.
    EXPECT_NE(Plus.find("add_scaled(arg0, arg1)"), std::string::npos) << C;
    EXPECT_NE(Plus.find("return"), std::string::npos) << C;
    EXPECT_EQ(Scaled.find("__gnu_mcount_nc("), std::string::npos) << C;
    EXPECT_EQ(Plus.find("__gnu_mcount_nc("), std::string::npos) << C;
    EXPECT_NE(definition(C, "ordinary_call").find("__gnu_mcount_nc("),
              std::string::npos)
        << C;
    EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
    if (hasCrossTargetClang()) {
      const auto File = tmpFile(LLVM ? "mcount_llvm.c" : "mcount_high.c");
      std::ofstream(File) << C;
      const auto Built =
          exec("clang",
               {"--target=armv7a-linux-gnueabihf", "-mcpu=cortex-a15",
                "-ffreestanding", "-c", File.string(), "-o",
                tmpFile(LLVM ? "mcount_llvm.o" : "mcount_high.o").string()});
      if (Built.exitCode != 0 && neverd::test::lacksCrossHeaders(Built.err))
        GTEST_SKIP() << "no headers for ARM Linux: " << Built.err;
      EXPECT_EQ(Built.exitCode, 0) << Built.err << "\n" << C;
    }
  }
}
