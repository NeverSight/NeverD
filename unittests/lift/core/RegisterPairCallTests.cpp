//===- RegisterPairCallTests.cpp - Pairs callers take in part or pass on --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A 32-bit function returns a 64-bit integer in r0:r1 (ARM) or edx:eax
// (i386).  A caller that reads only the high half, or passes the pair on to
// the next call, shows the callee's contract, which the callee's body confirms
// (test_register_pair_returns_*.s).  A callee that leaves the high register
// alone returns no pair, whatever its callers read after it.
//
//===----------------------------------------------------------------------===//

#include "CSourceText.h"
#include "NeverDLiftFixture.h"

#include <fstream>
#include <sstream>
#include <utility>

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

bool returnsPair(const std::string &Definition) {
  return Definition.rfind("int64_t ", 0) == 0 ||
         Definition.rfind("uint64_t ", 0) == 0;
}

} // namespace

class RegisterPairCall : public NeverDLiftTest {
protected:
  /// The unit a C route writes for \p Object.
  std::string source(const fs::path &Object, bool LLVM) {
    const auto R = LLVM ? decompileToC(Object) : decompileToHighC(Object);
    EXPECT_EQ(R.exitCode, 0) << R.err;
    return readText(tmpFile(LLVM ? "decompiled.c" : "decompiled_high.c"));
  }
};

TEST_F(RegisterPairCall, CallersShowTheCalleesPair) {
  const std::pair<const char *, const char *> Fixtures[] = {
      {"test_register_pair_returns_arm.o", "pair_read_tp"},
      {"test_register_pair_returns_i386.o", "pair_keeps_edx_callee"}};
  for (const auto &[Fixture, Keeper] : Fixtures)
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(std::string(Fixture) + (LLVM ? " LLVM C" : " HighC"));
      const std::string C = source(fs::path(TEST_OBJ_DIR) / Fixture, LLVM);
      // The high half alone (pair_high's call), and the pair passed on to the
      // next call (pair_sum3's first).
      for (const char *Name : {"pair_wide", "pair_add"})
        EXPECT_TRUE(returnsPair(definition(C, Name))) << Name << "\n" << C;
      const std::string High = definition(C, "pair_high");
      EXPECT_FALSE(returnsPair(High)) << C;
      EXPECT_NE(High.rfind("void ", 0), 0u) << C;
      EXPECT_NE(High.find("pair_wide("), std::string::npos) << C;
      EXPECT_NE(High.find(">> "), std::string::npos) << C;
      EXPECT_EQ(definition(C, "pair_sum3").find("__builtin_trap"),
                std::string::npos)
          << C;
      // A caller's read of the high register after a callee that leaves it
      // alone shows no pair.
      EXPECT_FALSE(returnsPair(definition(C, Keeper))) << C;
    }
}

TEST_F(RegisterPairCall, AHighHalfKeptAcrossACallIsTheFirstCallsOwn) {
  // pair_kept_high and pair_kept_junk keep pair_wide's high half in a
  // callee-saved register across a call to an int function and read it
  // there after.  Copy propagation names that read by the high register,
  // but past the second call it is no result of that call's: neither
  // pair_int nor pair_junk, which leaves a constant in the high register
  // on its way out, returns a pair.
  for (const char *Fixture : {"test_register_pair_returns_arm.o",
                              "test_register_pair_returns_i386.o"})
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(std::string(Fixture) + (LLVM ? " LLVM C" : " HighC"));
      const std::string C = source(fs::path(TEST_OBJ_DIR) / Fixture, LLVM);
      for (const char *Callee : {"pair_int", "pair_junk"})
        EXPECT_FALSE(returnsPair(definition(C, Callee))) << Callee << "\n" << C;
      for (const char *Name : {"pair_kept_high", "pair_kept_junk"}) {
        const std::string Kept = definition(C, Name);
        ASSERT_FALSE(Kept.empty()) << Name << "\n" << C;
        EXPECT_EQ(Kept.find("__builtin_trap"), std::string::npos) << Kept;
        EXPECT_EQ(Kept.find("(uint32_t)pair_int("), std::string::npos) << Kept;
        EXPECT_EQ(Kept.find("(uint32_t)pair_junk("), std::string::npos) << Kept;
        EXPECT_EQ(Kept.find("(uint32_t)(pair_wide("), std::string::npos)
            << Kept;
      }
    }
}

TEST_F(RegisterPairCall, ARMLoopMergeOfAnUnreadHighWordDoesNotProveAPair) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto C = source(
        fs::path(TEST_OBJ_DIR) / "test_register_pair_returns_arm.o", LLVM);
    for (const char *Name :
         {"scalar_loop_step", "unused_loop_step", "ignored_high_step"}) {
      const auto Body = definition(C, Name);
      ASSERT_FALSE(Body.empty()) << Name << "\n" << C;
      EXPECT_FALSE(returnsPair(Body)) << Body;
    }
    for (const char *Name :
         {"pair_loop_step", "pair_upper_step", "carried_high_step"})
      EXPECT_TRUE(returnsPair(definition(C, Name))) << Name << "\n" << C;
    EXPECT_NE(definition(C, "pair_upper_loop").find(">> "), std::string::npos)
        << C;
  }
}

TEST_F(RegisterPairCall, ALoopThatDropsTheResultsOfAStepProvesNoPair) {
  // Whatever a call leaves behind comes around a loop. The step writes the
  // high register before it returns, but no one takes the low one.
  for (const char *Fixture : {"test_register_pair_returns_arm.o",
                              "test_register_pair_returns_i386.o"})
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(std::string(Fixture) + (LLVM ? " LLVM C" : " HighC"));
      const auto C = source(fs::path(TEST_OBJ_DIR) / Fixture, LLVM);
      const auto Step = definition(C, "effect_step");
      ASSERT_FALSE(Step.empty()) << C;
      EXPECT_FALSE(returnsPair(Step)) << Step;
      EXPECT_NE(definition(C, "effect_loop").find("effect_step("),
                std::string::npos)
          << C;
    }
}

TEST_F(RegisterPairCall, ARMIndirectLoopKeepsTheHighWordForTheNextCall) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto C = source(
        fs::path(TEST_OBJ_DIR) / "test_register_pair_callback_arm.o", LLVM);
    EXPECT_TRUE(returnsPair(definition(C, "pair_callback_step"))) << C;
    // In the result registers themselves, or in others that a call keeps.
    for (const char *Name : {"pair_callback_loop", "kept_pair_loop"}) {
      const auto Loop = definition(C, Name);
      ASSERT_FALSE(Loop.empty()) << Name << "\n" << C;
      EXPECT_NE(Loop.find(">> "), std::string::npos) << Loop;
      EXPECT_EQ(Loop.find("__builtin_trap"), std::string::npos) << Loop;
    }
  }
}

TEST_F(RegisterPairCall, ARMStoreOfBothWordsDemandsEachProvenTailResult) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto C = source(
        fs::path(TEST_OBJ_DIR) / "test_register_pair_returns_arm.o", LLVM);
    for (const char *Name : {"stored_pair_wrapper", "stored_pair_leaf"}) {
      const auto Body = definition(C, Name);
      ASSERT_FALSE(Body.empty()) << Name;
      EXPECT_TRUE(returnsPair(Body)) << Body;
    }
    for (const char *Name : {"mixed_tail_wrapper", "unproved_tail_scratch",
                             "unproved_tail_scalar"}) {
      const auto Body = definition(C, Name);
      ASSERT_FALSE(Body.empty()) << Name;
      EXPECT_FALSE(returnsPair(Body)) << Body;
    }
    const auto Wrapper = definition(C, "stored_pair_wrapper");
    EXPECT_NE(Wrapper.find("stored_pair_leaf("), std::string::npos) << Wrapper;
    EXPECT_EQ(Wrapper.find("__builtin_trap"), std::string::npos) << Wrapper;
    const auto Stored = definition(C, "store_tail_result");
    EXPECT_NE(Stored.find("stored_pair_wrapper("), std::string::npos) << Stored;
    EXPECT_EQ(Stored.find("(uint32_t)stored_pair_wrapper("), std::string::npos)
        << Stored;
  }
}
