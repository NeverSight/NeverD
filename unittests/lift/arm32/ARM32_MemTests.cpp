#include "NeverDLiftFixture.h"

#include "neverd/decode/Decoder.h"
#include "neverd/lift/ARM/ARMLifter.h"

#include <fstream>
#include <iterator>

class ARM32_Mem : public NeverDLiftTest {};

static fs::path testObj() { return fs::path(TEST_OBJ_DIR) / "test_mem_arm.o"; }

TEST_F(ARM32_Mem, AllStagesPass) {
  ASSERT_TRUE(fs::exists(testObj())) << "test_mem_arm.o not built";
  verifyAllStages(testObj());
}

TEST_F(ARM32_Mem, NoUnlifted) { verifyNoUnlifted(testObj()); }

TEST_F(ARM32_Mem, LdrLifts) {
  verifyLowIRContains(testObj(), "test_ldr_str", "LOAD");
}

TEST_F(ARM32_Mem, StrLifts) {
  verifyLowIRContains(testObj(), "test_str", "STORE");
}

TEST_F(ARM32_Mem, LdrhLifts) {
  verifyLowIRContains(testObj(), "test_ldrh", "LOAD");
}

TEST_F(ARM32_Mem, LdrbLifts) {
  verifyLowIRContains(testObj(), "test_ldrb", "LOAD");
}

TEST_F(ARM32_Mem, PushPopLifts) {
  verifyLowIRContains(testObj(), "test_push_pop", "STORE");
}

TEST_F(ARM32_Mem, NoUnreachableInFunctions) {
  verifyLLVMIRNotContains(testObj(), "", "unreachable");
}

TEST(ARM32Exclusive, AStoreNeedsASeparateStatusRegister) {
  using namespace neverd;
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  const uint8_t Store[] = {0x41, 0xe8, 0x00, 0x23}; // strex r3, r2, [r1]
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Store, sizeof(Store), 0x1000, Insn), 4);
  auto &ARM = Insn.Raw->detail->arm;
  ASSERT_EQ(ARM.op_count, 3);
  ARMLifter L(Arch::ARM, InstructionMode::Thumb);
  std::vector<LowOp> Ops;
  for (bool Strict : {false, true}) {
    L.setStrict(Strict);
    for (auto Alias : {ARM_REG_R1, ARM_REG_R2}) {
      ARM.operands[0].reg = Alias;
      EXPECT_THROW(L.lift(Insn.Raw, Ops), UnliftedInstruction);
      EXPECT_TRUE(Ops.empty());
    }
    ARM.operands[0].reg = ARM_REG_R3;
    ARM.operands[2].mem.disp = 2;
    EXPECT_THROW(L.lift(Insn.Raw, Ops), UnliftedInstruction);
    EXPECT_TRUE(Ops.empty());
    ARM.operands[2].mem.disp = 0;
  }
}

// CLREX cancels the reservation even when nobody has changed the word.
// A store's status is a word regardless of how many bytes it may write.
TEST_F(ARM32_Mem, ExclusiveMonitorSurvivesBothCProjections) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Source = tmpFile("exclusive.s");
  const auto Object = tmpFile("exclusive.o");
  std::ofstream(Source) << R"ASM(
.syntax unified
.thumb
.text
.globl cancelled
.type cancelled,%function
.thumb_func
cancelled:
  ldrex r12, [r0, #4]
  clrex
  strex r3, r1, [r0, #4]
  str r3, [r2]
  bx lr
.size cancelled, .-cancelled

.globl narrow
.type narrow,%function
.thumb_func
narrow:
  ldaexb r1, [r0]
  adds r1, #1
  stlexb r2, r1, [r0]
  ldrexh r1, [r0]
  strexh r3, r1, [r0]
  adds r0, r2, r3
  bx lr
.size narrow, .-narrow
)ASM";
  const auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "armv8a-none-eabi", "-mthumb", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  const auto IR = liftToLLVMIR(Object);
  ASSERT_EQ(IR.exitCode, 0) << IR.err;
  for (const char *Op :
       {"llvm.arm.ldrex.", "llvm.arm.strex.", "llvm.arm.ldaex.",
        "llvm.arm.stlex.", "elementtype(i8)", "elementtype(i16)",
        "elementtype(i32)"})
    EXPECT_NE(IR.out.find(Op), std::string::npos) << Op << '\n' << IR.out;

  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto Result = LLVM ? decompileToC(Object) : decompileToHighC(Object);
    ASSERT_EQ(Result.exitCode, 0) << Result.err;
    const auto File = tmpFile(LLVM ? "decompiled.c" : "decompiled_high.c");
    std::ifstream Input(File);
    const std::string C((std::istreambuf_iterator<char>(Input)),
                        std::istreambuf_iterator<char>());
    const auto Load = C.find("__builtin_arm_ldrex((const volatile uint32_t *)");
    const auto Clear = C.find("__builtin_arm_clrex()");
    const auto Store = C.find("__builtin_arm_strex((uint32_t)");
    ASSERT_LT(Load, Clear) << C;
    ASSERT_LT(Clear, Store) << C;
    ASSERT_NE(Store, std::string::npos) << C;

    const auto Assembly = tmpFile("exclusive-roundtrip.s");
    const auto Built = runHighCClang(File,
                                     {"-target", "armv8a-none-eabi", "-mthumb",
                                      "-mfloat-abi=softfp", "-mfpu=neon",
                                      "-ffreestanding", "-fno-strict-aliasing"},
                                     {"-O2", "-S", "-o", Assembly.string()});
    ASSERT_EQ(Built.exitCode, 0) << Built.err << C;
    std::ifstream Rebuilt(Assembly);
    const std::string Text((std::istreambuf_iterator<char>(Rebuilt)),
                           std::istreambuf_iterator<char>());
    for (const char *Op : {"\tldrex\t", "\tstrex\t", "\tclrex", "\tldaexb\t",
                           "\tstlexb\t", "\tldrexh\t", "\tstrexh\t"})
      EXPECT_NE(Text.find(Op), std::string::npos) << Op << '\n' << Text;
  }
}

// STREXD reports success in its status register, so the retry loop around it
// runs once.  The flags `cmp rS, #0` sets from that constant status leave no
// reason to test the `adds` before the store instead: an odd x stores a
// nonzero low word, which would add again and carry it into the high word.
TEST_F(ARM32_Mem, ExclusiveStoreRetriesOnItsStatus) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target compilation requires Clang";
  const auto Source = tmpFile("strexd-retry.c");
  const auto Object = tmpFile("strexd-retry.o");
  std::ofstream(Source) << R"C(
unsigned long long counter;
int bump(int x) {
  counter = (unsigned long long)(unsigned)x << 40;
  __atomic_fetch_add(&counter, (unsigned long long)(x & 1) << 31,
                     __ATOMIC_RELAXED);
  return (int)counter;
}
)C";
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
  ASSERT_EQ(C.find("unknown"), std::string::npos) << C;

  const auto Program = tmpFile("strexd-retry-host.exe");
  std::ofstream(tmpFile("strexd-retry-host.c")) << C << R"C(
int main(void) {
  return bump(1) != (int)0x80000000u || bump(2) != 0 ||
         bump(3) != (int)0x80000000u;
}
)C";
  const auto Built =
      exec(NEVERD_TEST_CLANG,
           {"-std=gnu11", "-O2", tmpFile("strexd-retry-host.c").string(), "-o",
            Program.string()});
  ASSERT_EQ(Built.exitCode, 0) << Built.err << "\n" << C;
  EXPECT_EQ(exec(Program.string(), {}).exitCode, 0) << C;
}
