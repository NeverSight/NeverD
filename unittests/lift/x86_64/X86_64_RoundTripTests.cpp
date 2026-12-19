//===- X86_64_RoundTripTests.cpp - Round-trip checks ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// End-to-end tests: compile → lift → decompile and verify that the
/// decompiled output preserves key semantic properties of the original C.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

namespace {
#include "../fixtures/SignedTernaryFixture.inc"
} // namespace

class X86_64_RoundTrip : public NeverDLiftTest {};

static fs::path roundtripObj() {
  return fs::path(TEST_OBJ_DIR) / "test_roundtrip.o";
}

TEST_F(X86_64_RoundTrip, AllStagesSucceed) { verifyAllStages(roundtripObj()); }

TEST_F(X86_64_RoundTrip, NoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(roundtripObj());
}

TEST_F(X86_64_RoundTrip, NoConstantTrueBranches) {
  verifyNoConstantTrueBranch(roundtripObj());
}

TEST_F(X86_64_RoundTrip, DecompileProducesC) {
  auto R = decompileToHighC(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  auto CFile = tmpFile("decompiled_high.c");
  ASSERT_TRUE(fs::exists(CFile));
}

// The index can come before or after the base in the sum. Its sign or
// zero extension gives an integer offset, even with no scale factor.
TEST_F(X86_64_RoundTrip, ExtendedByteIndicesKeepIntegerParameters) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Assembly = tmpFile("byte_indices.s");
  const auto Object = tmpFile("byte_indices.o");
  std::ofstream(Assembly) << R"asm(
.text
.globl signed_at
.type signed_at, @function
signed_at:
  movslq %esi, %rax
  movzbl (%rdi,%rax), %eax
  retq
.size signed_at, .-signed_at
.globl unsigned_at
.type unsigned_at, @function
unsigned_at:
  movl %esi, %eax
  movzbl (%rdi,%rax), %eax
  retq
.size unsigned_at, .-unsigned_at
.globl signed_reversed
.type signed_reversed, @function
signed_reversed:
  movslq %edi, %rax
  movzbl (%rax,%rsi), %eax
  retq
.size signed_reversed, .-signed_reversed
.globl wide_at
.type wide_at, @function
wide_at:
  movzbl (%rdi,%rsi), %eax
  retq
.size wide_at, .-wide_at
)asm";
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "x86_64-linux-gnu", "-c",
                               Assembly.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  for (bool LLVMPath : {false, true}) {
    SCOPED_TRACE(LLVMPath);
    const auto Result =
        LLVMPath ? decompileToC(Object) : decompileToHighC(Object);
    ASSERT_EQ(Result.exitCode, 0) << Result.err;
    const auto Output =
        tmpFile(LLVMPath ? "decompiled.c" : "decompiled_high.c");
    std::ofstream(Output, std::ios::app) << R"C(
int main(void) {
  unsigned char data[] = {23, 7, 11, 29};
  return signed_at(data + 1, -1) != 23 ||
         unsigned_at(data, 2) != 11 ||
         signed_reversed(-2, data + 3) != 7 ||
         wide_at(data, 3) != 29;
}
)C";
    const auto Executable =
        tmpFile(std::string("indices") + neverd::test::executableSuffix());
    const auto Recompiled =
        exec(NEVERD_TEST_CLANG, {"-std=gnu11", "-O2", "-fno-strict-aliasing",
                                 "-Werror=int-conversion", Output.string(),
                                 "-o", Executable.string()});
    ASSERT_EQ(Recompiled.exitCode, 0) << Recompiled.err;
    EXPECT_TRUE(exec(Executable.string(), {}).ok());
  }
}

// Four byte elements travel together through a vector register. Every
// byte offset is valid for the input, including a misaligned start.
TEST_F(X86_64_RoundTrip, PackedByteReadsKeepByteAlignment) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Assembly = tmpFile("packed_bytes.s");
  const auto Object = tmpFile("packed_bytes.o");
  std::ofstream(Assembly) << R"asm(
.text
.globl sum_five
.type sum_five, @function
sum_five:
  pxor %xmm1, %xmm1
  movd (%rdi), %xmm0
  punpcklbw %xmm1, %xmm0
  punpcklwd %xmm1, %xmm0
  pshufd $0xee, %xmm0, %xmm1
  paddd %xmm0, %xmm1
  pshufd $0x55, %xmm1, %xmm0
  paddd %xmm1, %xmm0
  movd %xmm0, %eax
  movzbl 4(%rdi), %ecx
  addl %ecx, %eax
  retq
.size sum_five, .-sum_five
)asm";
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "x86_64-linux-gnu", "-c",
                               Assembly.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  for (bool LLVMPath : {false, true}) {
    SCOPED_TRACE(LLVMPath);
    const auto Result =
        LLVMPath ? decompileToC(Object) : decompileToHighC(Object);
    ASSERT_EQ(Result.exitCode, 0) << Result.err;
    const auto Output =
        tmpFile(LLVMPath ? "decompiled.c" : "decompiled_high.c");
    std::ifstream Input(Output);
    const std::string C((std::istreambuf_iterator<char>(Input)),
                        std::istreambuf_iterator<char>());
    Input.close();
    EXPECT_NE(C.find("sum_five(uint8_t* "), std::string::npos) << C;
    EXPECT_NE(C.find("__builtin_memcpy("), std::string::npos) << C;
    std::ofstream(Output, std::ios::app) << R"C(
int main(void) {
  _Alignas(16) uint8_t data[32];
  for (unsigned i=0; i<sizeof(data); ++i)
    data[i] = (uint8_t)(195 + i * 61);
  for (unsigned i=0; i < 16; ++i) {
    unsigned result=0;
    for (unsigned j=0; j<5; ++j) result+=data[i+j];
    if (sum_five(data+i)!=result)
      return 1;
  }
  return 0;
}
)C";
    const auto Executable =
        tmpFile(std::string("packed") + neverd::test::executableSuffix());
    const auto Recompiled = exec(
        NEVERD_TEST_CLANG,
        {"-std=gnu11", "-O2", "-fno-strict-aliasing", "-Werror=int-conversion",
         "-fsanitize=alignment", "-fsanitize-trap=alignment", Output.string(),
         "-o", Executable.string()});
    ASSERT_EQ(Recompiled.exitCode, 0) << Recompiled.err;
    EXPECT_TRUE(exec(Executable.string(), {}).ok());
  }
}

TEST_F(X86_64_RoundTrip, DecompiledCHasFunctionNames) {
  auto R = decompileToHighC(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  auto CFile = tmpFile("decompiled_high.c");
  std::ifstream Ifs(CFile);
  std::string Content((std::istreambuf_iterator<char>(Ifs)),
                      std::istreambuf_iterator<char>());
  EXPECT_TRUE(Content.find("rt_simple_add") != std::string::npos ||
              Content.find("sub_") != std::string::npos)
      << "Expected function names or sub_ prefixes in decompiled C";
}

TEST_F(X86_64_RoundTrip, HighIRHasControlFlowKeywords) {
  auto R = liftToHighIR(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  bool HasIf = R.out.find("if") != std::string::npos;
  bool HasReturn = R.out.find("return") != std::string::npos;
  EXPECT_TRUE(HasIf)
      << "Expected 'if' keyword in HighIR (from rt_if_else, rt_nested_if)";
  EXPECT_TRUE(HasReturn) << "Expected 'return' keyword in HighIR";
}

TEST_F(X86_64_RoundTrip, LLVMIRHasSwitchOrBranching) {
  auto R = liftToLLVMIRUnopt(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  bool HasBranch = R.out.find("br i1") != std::string::npos ||
                   R.out.find("icmp") != std::string::npos ||
                   R.out.find("switch") != std::string::npos;
  EXPECT_TRUE(HasBranch) << "Expected branching logic in LLVM IR";
}

TEST_F(X86_64_RoundTrip, LLVMIRHasArithOps) {
  auto R = liftToLLVMIRUnopt(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("add ")) << "Expected 'add' in LLVM IR";
}

TEST_F(X86_64_RoundTrip, LLVMIRHasBitwiseOps) {
  auto R = liftToLLVMIRUnopt(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  bool HasBitwise =
      R.contains("and ") || R.contains("or ") || R.contains("xor ");
  EXPECT_TRUE(HasBitwise) << "Expected bitwise ops in LLVM IR";
}

TEST_F(X86_64_RoundTrip, LLVMIRHasShifts) {
  auto R = liftToLLVMIRUnopt(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  bool HasShift =
      R.contains("shl ") || R.contains("lshr ") || R.contains("ashr ");
  EXPECT_TRUE(HasShift) << "Expected shift ops in LLVM IR";
}

TEST_F(X86_64_RoundTrip, MultipleFunctionsLifted) {
  auto R = liftToLowIR(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  int FuncCount = 0;
  std::string::size_type Pos = 0;
  while ((Pos = R.out.find("func ", Pos)) != std::string::npos) {
    ++FuncCount;
    ++Pos;
  }
  EXPECT_GE(FuncCount, 8) << "Expected at least 8 functions in LowIR";
}

TEST_F(X86_64_RoundTrip, LowIRHasExpectedOpcodes) {
  auto R = liftToLowIR(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("INT_ADD")) << "Expected INT_ADD in LowIR";
  EXPECT_TRUE(R.contains("COND_BR")) << "Expected COND_BR in LowIR";
  EXPECT_TRUE(R.contains("RETURN")) << "Expected RETURN in LowIR";
}

TEST_F(X86_64_RoundTrip, PatchRoundTrip) {
  auto ElfExe = fs::path(TEST_OBJ_DIR) / "test_roundtrip_elf";
  if (!fs::exists(ElfExe))
    GTEST_SKIP() << "ELF executable not built (ld.lld not available)";
  auto R = patchBinary(ElfExe);
  ASSERT_EQ(R.exitCode, 0) << "Patch failed: " << R.err;
  auto PatchedFile = tmpFile("patched");
  EXPECT_TRUE(fs::exists(PatchedFile)) << "Patched binary not created";
  if (fs::exists(PatchedFile))
    EXPECT_GT(fs::file_size(PatchedFile), 0u) << "Patched binary is empty";
}

TEST_F(X86_64_RoundTrip, DecompileLLVMRoute) {
  auto R = decompileToC(roundtripObj());
  ASSERT_EQ(R.exitCode, 0) << "LLVM-route decompile failed: " << R.err;
  auto CFile = tmpFile("decompiled.c");
  ASSERT_TRUE(fs::exists(CFile));
}

TEST_F(X86_64_RoundTrip, SignedTernaryComparesInputsOnBothCRoutes) {
  for (bool UseLLVM : {false, true}) {
    const auto CFile = tmpFile(UseLLVM ? "ternary_llvm.c" : "ternary_high.c");
    std::vector<std::string> Args = {"decompile"};
    if (UseLLVM)
      Args.push_back("--llvm");
    Args.insert(Args.end(), {"--func", "rt_ternary", "-o", CFile.string(),
                             roundtripObj().string()});
    auto R = exec(ndBin(), Args);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    std::ifstream Ifs(CFile);
    ASSERT_TRUE(Ifs.good()) << CFile;
    const std::string Source((std::istreambuf_iterator<char>(Ifs)),
                             std::istreambuf_iterator<char>());
    ASSERT_NE(Source.find("rt_ternary("), std::string::npos) << Source;

    const auto Harness = tmpFile("ternary_execute.c");
    std::ofstream(Harness) << Source << SignedTernaryExecutionHarness;
    for (const char *Optimization : {"-O0", "-O2"}) {
      SCOPED_TRACE(Optimization);
      const auto Executable = tmpFile(std::string("ternary_execute") +
                                      neverd::test::executableSuffix());
      const auto Recompiled = exec(
          NEVERD_TEST_CLANG, {"-std=c11", Optimization, "-fsanitize=undefined",
                              "-fsanitize-trap=undefined", Harness.string(),
                              "-o", Executable.string()});
      ASSERT_TRUE(Recompiled.ok()) << Recompiled.err << "\n" << Source;
      EXPECT_TRUE(exec(Executable.string(), {}).ok()) << Source;
    }
  }
}
