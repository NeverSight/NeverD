//===- ARM32_APCSFrameTests.cpp - APCS frame epilogues --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// GCC's -mapcs-frame code leaves a function by `ldmdb fp, {fp, sp, pc}`,
// which restores the stack pointer the function was entered with and
// returns through the saved LR (test_apcs_frame_arm.s).  Both C routes
// return there.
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

class ARM32_APCSFrame : public NeverDLiftTest {
protected:
  /// The unit a C route writes for the fixture.
  std::string source(bool LLVM) {
    const fs::path Object = fs::path(TEST_OBJ_DIR) / "test_apcs_frame_arm.o";
    const auto R = LLVM ? decompileToC(Object) : decompileToHighC(Object);
    EXPECT_EQ(R.exitCode, 0) << R.err;
    return readText(tmpFile(LLVM ? "decompiled.c" : "decompiled_high.c"));
  }
};

TEST_F(ARM32_APCSFrame, AFrameRestoringLoadReturns) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const std::string C = source(LLVM);
    // The frame-restoring load returns, rather than calling the saved LR.
    for (const char *Name : {"add_scaled", "twice_scaled"}) {
      const std::string Body = definition(C, Name);
      ASSERT_FALSE(Body.empty()) << Name << "\n" << C;
      EXPECT_EQ(Body.find("__builtin_return_address(0))("), std::string::npos)
          << Name << "\n"
          << C;
      EXPECT_EQ(Body.find("(*)("), std::string::npos) << Name << "\n" << C;
    }
    EXPECT_NE(definition(C, "add_scaled").find("arg1"), std::string::npos) << C;
    EXPECT_NE(definition(C, "twice_scaled").find("add_scaled(arg0, arg0)"),
              std::string::npos)
        << C;
    EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
    if (hasCrossTargetClang()) {
      const auto File = tmpFile(LLVM ? "apcs_llvm.c" : "apcs_high.c");
      std::ofstream(File) << C;
      const auto Built = exec(
          "clang", {"--target=armv7a-linux-gnueabihf", "-mcpu=cortex-a15",
                    "-ffreestanding", "-c", File.string(), "-o",
                    tmpFile(LLVM ? "apcs_llvm.o" : "apcs_high.o").string()});
      if (Built.exitCode != 0 && neverd::test::lacksCrossHeaders(Built.err))
        GTEST_SKIP() << "no headers for ARM Linux: " << Built.err;
      EXPECT_EQ(Built.exitCode, 0) << Built.err << "\n" << C;
    }
  }
}
