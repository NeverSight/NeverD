//===- SBFRegisterTraceTests.cpp - Concrete CALLX witnesses --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SBFFixtureBuilder.h"
#include "SBFRegisterTrace.h"
#include "gtest/gtest.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/sbf/analysis/SBFAnalyzer.h"
#include "neverd/sbf/analysis/SBFCallXPath.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::sbf;

namespace {
constexpr llvm::StringLiteral ProgramID("11111111111111111111111111111111");

class SBFRegisterTraceTest : public ::testing::Test {
protected:
  std::filesystem::path Directory, Regs;
  std::vector<uint8_t> ELF, RegisterBytes, Instructions;
  SBFProgram Program;

  void SetUp() override {
    llvm::SmallString<128> Temp;
    ASSERT_FALSE(
        llvm::sys::fs::createUniqueDirectory("neverd-sbf-trace", Temp));
    Directory = Temp.str().str();
  }
  void TearDown() override { std::filesystem::remove_all(Directory); }

  void load(Version V, std::vector<uint8_t> Text = {
                           // All three encoded fields differ. Only the
                           // ISA-selected register holds
                           // the address in captures made with this fixture.
                           0x8d, 0x43, 0, 0, 5,    0, 0, 0, 0x95, 0, 0, 0,
                           0,    0,    0, 0, 0x95, 0, 0, 0, 0,    0, 0, 0}) {
    if (V == Version::V0) {
      test::LegacyELFOptions Opt;
      Opt.Text = Text;
      ELF = test::buildLegacyELF(Opt);
    } else {
      test::StrictELFOptions Opt;
      Opt.Text = Text;
      ELF = test::buildStrictELF(Opt);
    }
    ELFLoader Loader;
    auto Image = llvm::cantFail(Loader.loadBuffer(
        llvm::MemoryBufferRef(llvm::toStringRef(ELF), "trace.so")));
    AnalyzeOptions Opt;
    Opt.StopAfter = AnalysisStage::MedIR;
    Program = llvm::cantFail(analyze(Image, Opt));
  }

  void capture(llvm::ArrayRef<size_t> PCs, unsigned Reg, uint64_t Address) {
    capture(PCs, {{Reg, Address}});
  }

  void capture(llvm::ArrayRef<size_t> PCs,
               llvm::ArrayRef<std::pair<unsigned, uint64_t>> Values) {
    RegisterBytes.assign(PCs.size() * kVMRegisterCount * sizeof(uint64_t), 0);
    Instructions.clear();
    for (size_t I = 0; I < PCs.size(); ++I) {
      auto *Row =
          RegisterBytes.data() + I * kVMRegisterCount * sizeof(uint64_t);
      llvm::support::endian::write64le(
          Row + kProgramCounterRegister * sizeof(uint64_t), PCs[I]);
      for (auto [Reg, Value] : Values)
        llvm::support::endian::write64le(Row + Reg * sizeof(uint64_t), Value);
      auto Encoding = Program.Low.Instructions[PCs[I]].Encoding;
      Instructions.insert(Instructions.end(), Encoding.begin(), Encoding.end());
    }
    Regs = Directory /
           (llvm::toHex(sha256(RegisterBytes), true).substr(0, 16) + ".regs");
    write(".regs", llvm::toStringRef(RegisterBytes));
    write(".insns", llvm::toStringRef(Instructions));
    write(".exec.sha256", llvm::toHex(sha256(ELF), true));
    write(".program_id", ProgramID);
  }

  void write(const char *Extension, llvm::StringRef Bytes) {
    auto Path = Regs;
    std::ofstream Out(Path.replace_extension(Extension), std::ios::binary);
    Out.write(Bytes.data(), Bytes.size());
    ASSERT_TRUE(Out.good());
  }
  llvm::Expected<llvm::json::Object> check(uint64_t Budget = 4096) const {
    return checkRegisterTrace(Program, ELF, Regs, ProgramID, Budget);
  }
};

TEST_F(SBFRegisterTraceTest, ConfirmsVersionedRegisterAndSuccessor) {
  for (Version V : {Version::V0, Version::V3}) {
    load(V);
    const unsigned Reg = V == Version::V0 ? 5 : 3;
    capture({0, 2, 1}, Reg, Program.Low.TextAddress + 2 * kInstructionSize + 1);
    auto Result = llvm::cantFail(check());
    const auto &Edges = *Result.getArray("observed_edges");
    ASSERT_EQ(Edges.size(), 1U);
    EXPECT_EQ(Edges[0].getAsObject()->getInteger("register"), Reg);
    EXPECT_EQ(Edges[0].getAsObject()->getInteger("target_slot"), 2);
    EXPECT_EQ(Edges[0].getAsObject()->getInteger("occurrences"), 1);
  }
}

TEST_F(SBFRegisterTraceTest, ChecksBranchOperandsWideFallthroughAndReturns) {
  load(Version::V0, {0x18, 0, 0, 0, 2, 0, 0, 0, // 0: lddw r0, 2
                     0x00, 0, 0, 0, 0, 0, 0, 0,
                     0x15, 1, 1, 0, 2, 0, 0, 0,   // 2: jeq r1, 2, +1
                     0x05, 0, 2, 0, 0, 0, 0, 0,   // 3: ja +2
                     0x8d, 0, 0, 0, 5, 0, 0, 0,   // 4: callx r5
                     0x95, 0, 0, 0, 0, 0, 0, 0,   // 5: exit
                     0x95, 0, 0, 0, 0, 0, 0, 0}); // 6: exit
  capture({0, 2, 4}, 1, 2);
  EXPECT_EQ(llvm::cantFail(check()).getInteger("checked_pc_transitions"), 2);
  capture({0, 2, 3, 6}, 1, 3);
  EXPECT_EQ(llvm::cantFail(check()).getInteger("checked_pc_transitions"), 3);
  auto Reject = [&](llvm::ArrayRef<size_t> PCs, uint64_t Value,
                    llvm::StringRef Reason) {
    capture(PCs, 1, Value);
    auto Result = check();
    ASSERT_FALSE(Result);
    EXPECT_TRUE(
        llvm::StringRef(llvm::toString(Result.takeError())).contains(Reason));
  };
  Reject({0, 4}, 2, "expects slot 2");
  Reject({0, 2, 4}, 3, "expects slot 3");
  Reject({0, 2, 3, 4}, 3, "expects slot 6");
  Reject({0, 2, 3, 6, 4}, 3, "after the entry returned");
}

TEST_F(SBFRegisterTraceTest, RequiresMatchingNestedGuestCallsAndReturns) {
  load(Version::V3, {0x85, 0x10, 0, 0, 2, 0, 0, 0,   // 0: call 3
                     0x95, 0,    0, 0, 0, 0, 0, 0,   // 1: entry exit
                     0x95, 0,    0, 0, 0, 0, 0, 0,   // 2: indirect callee exit
                     0x8d, 3,    0, 0, 0, 0, 0, 0,   // 3: callx r3
                     0x95, 0,    0, 0, 0, 0, 0, 0}); // 4: direct callee exit
  const uint64_t Target = Program.Low.TextAddress + 2 * kInstructionSize;
  capture({0, 3, 2, 4, 1}, 3, Target);
  EXPECT_EQ(llvm::cantFail(check()).getInteger("checked_pc_transitions"), 4);
  for (const std::vector<size_t> &PCs :
       {std::vector<size_t>{0, 1}, {0, 3, 2, 1}, {0, 3, 2, 4, 2}}) {
    capture(PCs, 3, Target);
    auto Result = check();
    ASSERT_FALSE(Result);
    EXPECT_TRUE(llvm::StringRef(llvm::toString(Result.takeError()))
                    .contains("expects slot"));
  }
}

TEST_F(SBFRegisterTraceTest, ConditionalPathStartsWithUnknownRegisters) {
  // Read the actual fixture text address so the embedded constant uses the
  // same loader layout as the target ELF.
  std::vector<uint8_t> Code{0x15, 1, 2, 0, 0, 0, 0, 0, // 0: jeq r1, 0, +2
                            0x18, 5, 0, 0, 0, 0, 0, 0, // 1: lddw r5, target
                            0,    0, 0, 0, 0, 0, 0, 0,
                            0x8d, 0, 0, 0, 5, 0, 0, 0,  // 3: callx r5
                            0x95, 0, 0, 0, 0, 0, 0, 0}; // 4: exit
  load(Version::V0, Code);
  const uint64_t Address = Program.Low.TextAddress + 4 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 20,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V0, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXPath(Program, {0, 1, 3})), 4U);
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {0, 3})));
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {3})));
  for (const std::vector<unsigned> &Path :
       {std::vector<unsigned>{}, {0, 2, 3}, {2, 3}, {0, 1}, {3, 4, 3}}) {
    auto Result = proveCallXPath(Program, Path);
    ASSERT_FALSE(Result);
    llvm::consumeError(Result.takeError());
  }
}

TEST_F(SBFRegisterTraceTest, PathBindsOnlyDistinctFullWidthEqualityEdges) {
  std::vector<uint8_t> Code{0x18, 0x01, 0, 0, 0, 0, 0, 0, // 0: lddw r1, target
                            0,    0,    0, 0, 0, 0, 0, 0,
                            0x1d, 0x12, 1, 0, 0, 0, 0, 0, // 2: jeq r2, r1, +1
                            0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 3: callx r2
                            0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 4: callx r2
                            0x95, 0,    0, 0, 0, 0, 0, 0};
  load(Version::V3, Code);
  const uint64_t Address = Program.Low.TextAddress + 5 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 4,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V3, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXPath(Program, {0, 2, 4})), 5U);
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {0, 2, 3})));
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {2, 4})));

  Code[16] = 0x5d; // jne r1, r2: the fallthrough is now the equality edge.
  Code[17] = 0x21;
  load(Version::V3, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3})), 5U);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 4})));
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 4})));

  Code[16] = 0x1e; // jeq32 does not constrain the upper bits.
  load(Version::V3, Code);
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {0, 2, 4})));
  Code[16] = 0x1d;
  Code[18] = 0; // Both comparison outcomes lead to slot 3.
  load(Version::V3, Code);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3})));
}

TEST_F(SBFRegisterTraceTest, EqualityBindsSurvivingFullWidthCopies) {
  std::vector<uint8_t> Code{
      0x18, 0x01, 0, 0, 0, 0, 0, 0, // 0: lddw r1, target
      0,    0,    0, 0, 0, 0, 0, 0,
      0xbf, 0x26, 0, 0, 0, 0, 0, 0, // 2: mov r6, r2
      0xbf, 0x67, 0, 0, 0, 0, 0, 0, // 3: mov r7, r6
      0xbf, 0x46, 0, 0, 0, 0, 0, 0, // 4: replace r6, not r7
      0x1d, 0x12, 1, 0, 0, 0, 0, 0, // 5: jeq r2, r1, +1
      0x8d, 0x07, 0, 0, 0, 0, 0, 0, // 6: callx r7
      0x8d, 0x07, 0, 0, 0, 0, 0, 0, // 7: callx r7
      0x95, 0,    0, 0, 0, 0, 0, 0};
  load(Version::V3, Code);
  const uint64_t Address = Program.Low.TextAddress + 8 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 4,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V3, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXPath(Program, {0, 2, 3, 4, 5, 7})), 8U);
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 4, 5, 7})), 8U);
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {0, 2, 3, 4, 5, 6})));

  Code[33] = 0x47; // The last copy itself was overwritten.
  load(Version::V3, Code);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 4, 5, 7})));
  Code[33] = 0x46;
  Code[16] = 0xbc; // mov32 r6, r2 does not copy the high half.
  load(Version::V3, Code);
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {0, 2, 3, 4, 5, 7})));
}

TEST_F(SBFRegisterTraceTest,
       EqualityJoinsUnknownsButDoesNotSurviveCallClobbers) {
  load(Version::V3, {0x5d, 0x32, 4, 0, 0, 0, 0, 0, // 0: jne r2, r3, +4
                     0x1d, 0x36, 1, 0, 0, 0, 0, 0, // 1: jeq r6, r3, +1
                     0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 2: callx r2
                     0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 3: callx r2
                     0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 4: callx r2
                     0x95, 0,    0, 0, 0, 0, 0, 0});
  MachineState Initial;
  Initial.Registers[6] = {RegisterValue::Kind::Constant,
                          Program.Low.TextAddress + 5 * kInstructionSize};
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 1, 3}, &Initial)), 5U);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 1, 2}, &Initial)));
  EXPECT_FALSE(
      llvm::cantFail(proveCallXRoute(Program, {0, 1, 3, 4}, &Initial)));

  load(Version::V3, {0xbf, 0x27, 0, 0, 0, 0, 0, 0, // 0: mov r7, r2
                     0x85, 0x10, 0, 0, 3, 0, 0, 0, // 1: call 5
                     0x5d, 0x62, 1, 0, 0, 0, 0, 0, // 2: jne r2, r6, +1
                     0x8d, 0x07, 0, 0, 0, 0, 0, 0, // 3: callx r7
                     0x95, 0,    0, 0, 0, 0, 0, 0, 0x95, 0, 0, 0, 0, 0, 0, 0});
  EXPECT_FALSE(
      llvm::cantFail(proveCallXRoute(Program, {0, 1, 2, 3}, &Initial)));
}

TEST_F(SBFRegisterTraceTest, EqualityRejectsContradictorySavedRegisterEdge) {
  load(Version::V0, {0xbf, 0x67, 0, 0, 0, 0, 0, 0, // 0: mov r7, r6
                     0x8d, 0,    0, 0, 3, 0, 0, 0, // 1: callx r3
                     0x5d, 0x76, 2, 0, 0, 0, 0, 0, // 2: jne r6, r7, +2
                     0x5d, 0x86, 1, 0, 0, 0, 0, 0, // 3: jne r6, r8, +1
                     0x8d, 0,    0, 0, 7, 0, 0, 0, // 4: callx r7
                     0x8d, 0,    0, 0, 7, 0, 0, 0, // 5: callx r7
                     0x95, 0,    0, 0, 0, 0, 0, 0});
  MachineState Initial;
  Initial.Registers[8] = {RegisterValue::Kind::Constant,
                          Program.Low.TextAddress + 6 * kInstructionSize};
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 1, 2, 3, 4}, &Initial)),
            6U);
  // Both copies survive the call. Only equality with r8 supplies a target.
  EXPECT_FALSE(
      llvm::cantFail(proveCallXRoute(Program, {0, 1, 2, 3, 5}, &Initial)));
  auto Invalid = proveCallXRoute(Program, {0, 1, 2, 5}, &Initial);
  ASSERT_FALSE(Invalid);
  EXPECT_TRUE(llvm::StringRef(llvm::toString(Invalid.takeError()))
                  .contains("inconsistent path successor"));
}

TEST_F(SBFRegisterTraceTest, RoutePropagatesImmediateEqualityUntilClobber) {
  load(Version::V3, {0x55, 0x02, 3, 0, 0, 0, 0, 0, // 0: jne r2, 0, +3
                     0x0f, 0x12, 0, 0, 0, 0, 0, 0, // 1: add r2, r1
                     0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 2: callx r2
                     0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 3: callx r2
                     0x95, 0,    0, 0, 0, 0, 0, 0});
  MachineState Initial;
  Initial.Registers[1] = {RegisterValue::Kind::Constant,
                          Program.Low.TextAddress + 4 * kInstructionSize};
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 1, 2}, &Initial)), 4U);
  EXPECT_FALSE(
      llvm::cantFail(proveCallXRoute(Program, {0, 1, 2, 3}, &Initial)));
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {1, 2}, &Initial)));
}

TEST_F(SBFRegisterTraceTest, RouteChecksGuestEntryAndNormalReturn) {
  std::vector<uint8_t> Code{0x18, 0x01, 0, 0, 0, 0, 0, 0, // 0: lddw r1, target
                            0,    0,    0, 0, 0, 0, 0, 0,
                            0xbf, 0x16, 0, 0, 0, 0, 0, 0, // 2: mov r6, r1
                            0x85, 0x10, 0, 0, 3, 0, 0, 0, // 3: call 7
                            0x8d, 0x06, 0, 0, 0, 0, 0, 0, // 4: callx r6
                            0x8d, 0x01, 0, 0, 0, 0, 0, 0, // 5: callx r1
                            0x95, 0,    0, 0, 0, 0, 0, 0,
                            0x8d, 0x01, 0, 0, 0, 0, 0, 0, // 7: callx r1
                            0x95, 0,    0, 0, 0, 0, 0, 0};
  load(Version::V3, Code);
  uint64_t Address = Program.Low.TextAddress + 8 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 4,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V3, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 7})), 8U);
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 4})), 8U);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 4, 5})));
  auto Invalid = proveCallXRoute(Program, {0, 2, 3, 5});
  ASSERT_FALSE(Invalid);
  llvm::consumeError(Invalid.takeError());
}

TEST_F(SBFRegisterTraceTest, CallbackPremiseCarriesOnlyExistingObjectFacts) {
  std::vector<uint8_t> Code{
      0x18, 0x01, 0,    0,    0, 0, 0, 0, // 0: lddw r1, target
      0,    0,    0,    0,    0, 0, 0, 0,
      0x7b, 0x1a, 0xf8, 0xff, 0, 0, 0, 0, // 2: [r10-8] = r1
      0xbf, 0xa2, 0,    0,    0, 0, 0, 0, // 3: r2 = r10
      0x8d, 0,    0,    0,    3, 0, 0, 0, // 4: callx r3
      0x95, 0,    0,    0,    0, 0, 0, 0,
      0x79, 0x24, 0xf8, 0xff, 0, 0, 0, 0, // 6: r4 = [r2-8]
      0x8d, 0,    0,    0,    4, 0, 0, 0, // 7: callx r4
      0x95, 0,    0,    0,    0, 0, 0, 0,
      0x8d, 0,    0,    0,    3, 0, 0, 0}; // 9: callx r3
  load(Version::V0, Code);
  uint64_t Address = Program.Low.TextAddress + 8 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 4,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V0, Code);
  const unsigned Path[] = {0, 2, 3, 4, 6, 7};
  auto Strict = proveCallXRoute(Program, Path);
  ASSERT_FALSE(Strict);
  llvm::consumeError(Strict.takeError());
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, Path, nullptr, 3)), 8U);
  EXPECT_FALSE(
      llvm::cantFail(proveCallXRoute(Program, {3, 4, 6, 7}, nullptr, 1)));
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {4, 9}, nullptr, 0)));
  MachineState Known;
  Known.Registers[3] = {RegisterValue::Kind::Constant, Address, 0};
  auto Conflict = proveCallXRoute(Program, Path, &Known, 3);
  ASSERT_FALSE(Conflict);
  llvm::consumeError(Conflict.takeError());
}

TEST_F(SBFRegisterTraceTest, CallbackPremiseRequiresAnEarlierGuestDescent) {
  load(Version::V0,
       {0x8d, 0, 0, 0, 3, 0, 0, 0,                            // 0: callx r3
        0x8d, 0, 0, 0, 4, 0, 0, 0,                            // 1: callx r4
        0x18, 1, 0, 0, 1, 0, 0, 0,                            // 2: lddw r1, 1
        0,    0, 0, 0, 0, 0, 0, 0, 0x8d, 0, 0, 0, 5, 0, 0, 0, // 4: callx r5
        0x95, 0, 0, 0, 0, 0, 0, 0});
  auto Reject = [&](llvm::ArrayRef<unsigned> Path, size_t Step) {
    auto Result = proveCallXRoute(Program, Path, nullptr, Step);
    ASSERT_FALSE(Result);
    llvm::consumeError(Result.takeError());
  };
  Reject({}, 0);
  Reject({0, 4}, 2);
  Reject({0}, 0);
  Reject({0, 0}, 0);
  Reject({2, 4}, 0);
  Reject({0, 1}, 0);
  Reject({0, 3, 4}, 0);
  Reject({0, 5, 4}, 0);
}

TEST_F(SBFRegisterTraceTest, RouteReadsOnlySurvivingInitializedWords) {
  std::vector<uint8_t> Code{
      0x18, 0x02, 0,    0,    0, 0, 0, 0, // 0: lddw r2, target
      0,    0,    0,    0,    0, 0, 0, 0,
      0x7b, 0x2a, 0xf8, 0xff, 0, 0, 0, 0, // 2: store r2 at [r10-8]
      0x15, 0x01, 1,    0,    0, 0, 0, 0, // 3: optionally overwrite one byte
      0x72, 0x0a, 0xff, 0xff, 1, 0, 0, 0,
      0x79, 0xa3, 0xf8, 0xff, 0, 0, 0, 0, // 5: load [r10-8]
      0x8d, 0,    0,    0,    3, 0, 0, 0, // 6: callx r3
      0x95, 0,    0,    0,    0, 0, 0, 0};
  load(Version::V0, Code);
  uint64_t Address = Program.Low.TextAddress + 7 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 4,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V0, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 5, 6})), 7U);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 4, 5, 6})));
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {3, 5, 6})));
}
TEST_F(SBFRegisterTraceTest, RouteExitRestoresOnlyItsMatchingCaller) {
  load(Version::V3,
       {0x85, 0x10, 0, 0, 2, 0, 0, 0,                            // 0: call 3
        0x8d, 6,    0, 0, 0, 0, 0, 0,                            // 1: callx r6
        0x95, 0,    0, 0, 0, 0, 0, 0, 0xb7, 6, 0, 0, 0, 0, 0, 0, // 3: mov r6, 0
        0x95, 0,    0, 0, 0, 0, 0, 0});
  MachineState Initial;
  Initial.Registers[6] = {RegisterValue::Kind::Constant,
                          Program.Low.TextAddress + 2 * kInstructionSize, 0};
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 3, 4, 1}, &Initial)),
            2U);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 3, 4, 1})));
  for (const std::vector<unsigned> &Path :
       {std::vector<unsigned>{0, 3, 4, 2, 1}, {4, 1}}) {
    auto Result = proveCallXRoute(Program, Path, &Initial);
    ASSERT_FALSE(Result);
    llvm::consumeError(Result.takeError());
  }
}

TEST_F(SBFRegisterTraceTest, ProjectedWordNeedsASurvivingObservation) {
  load(Version::V0, {0x7a, 4, 0, 0, 23, 0, 0, 0, // 0: [r4] = 23 (u64)
                     0x72, 4, 6, 0, 1,  0, 0, 0, // 1: [r4 + 6] = 1 (u8)
                     0x95, 0, 0, 0, 0,  0, 0, 0});
  capture({0, 1, 2}, 4, kHeapStart);
  const std::array<uint64_t, 2> Words{kHeapStart, kHeapStart + 8};
  const unsigned Selected[] = {4};
  RegisterTraceOrigin Origin{1, 1, Selected, Words};
  auto Check = [&] {
    return checkRegisterTrace(Program, ELF, Regs, ProgramID, 4096, &Origin);
  };
  (void)llvm::cantFail(Check());
  EXPECT_EQ(Origin.Facts.Registers[4].Value, kHeapStart);
  EXPECT_EQ(Origin.Facts.Registers[0].ValueKind, RegisterValue::Kind::Unknown);
  auto Word = [&](uint64_t Address) {
    return Origin.Facts.Scratch.Values
        .loadValues(RegisterValue{RegisterValue::Kind::Constant, Address, 0},
                    sizeof(uint64_t))
        .singleton();
  };
  EXPECT_EQ(Word(kHeapStart).ValueKind, RegisterValue::Kind::Constant);
  EXPECT_EQ(Word(kHeapStart).Value, 23U);
  EXPECT_EQ(Word(kHeapStart + 8).ValueKind, RegisterValue::Kind::Unknown);
  Origin.Step = Origin.Slot = 2;
  (void)llvm::cantFail(Check());
  EXPECT_EQ(Word(kHeapStart).ValueKind, RegisterValue::Kind::Constant);
  EXPECT_EQ(Word(kHeapStart).Value, 23U + (1ULL << 48));
  Origin.Step = 0;
  auto Invalid = Check();
  ASSERT_FALSE(Invalid);
  llvm::consumeError(Invalid.takeError());
}

TEST_F(SBFRegisterTraceTest, ProjectedWordsRequireEveryByteInOneLifetime) {
  load(Version::V0, {0x62, 4, 1, 0, 1, 2, 3, 4, // [r4 + 1] = low half
                     0x62, 4, 5, 0, 5, 6, 7, 8, // [r4 + 5] = high half
                     0x95, 0, 0, 0, 0, 0, 0, 0});
  capture({0, 1, 2}, 4, kHeapStart);
  const unsigned Selected[] = {4, 6};
  const uint64_t Words[] = {kHeapStart + 1, kHeapStart + 9};
  RegisterTraceOrigin Origin{1, 1, Selected, Words};
  auto Check = [&] {
    (void)llvm::cantFail(
        checkRegisterTrace(Program, ELF, Regs, ProgramID, 4096, &Origin));
    return Origin.Facts.Scratch.Values
        .loadValues({RegisterValue::Kind::Constant, Words[0], 0}, 8)
        .singleton();
  };
  EXPECT_EQ(Check().ValueKind, RegisterValue::Kind::Unknown);
  Origin.Step = Origin.Slot = 2;
  const auto Complete = Check();
  EXPECT_EQ(Complete.ValueKind, RegisterValue::Kind::Constant);
  EXPECT_EQ(Complete.Value, 0x0807060504030201ULL);
  EXPECT_EQ(Origin.Facts[6].ValueKind, RegisterValue::Kind::Constant);
  EXPECT_EQ(Origin.Facts[5].ValueKind, RegisterValue::Kind::Unknown);
  const unsigned Invalid[] = {4, kRegisterCount};
  Origin.Registers = Invalid;
  auto Bad = checkRegisterTrace(Program, ELF, Regs, ProgramID, 4096, &Origin);
  ASSERT_FALSE(Bad);
  llvm::consumeError(Bad.takeError());
}

TEST_F(SBFRegisterTraceTest, OverlappingSnapshotWordsCoexist) {
  load(Version::V0, {0x7a, 4, 0, 0, 1, 2, 3, 4, // [r4] = 0x04030201
                     0x72, 4, 8, 0, 9, 0, 0, 0, // [r4 + 8] = 9
                     0x95, 0, 0, 0, 0, 0, 0, 0});
  capture({0, 1, 2}, 4, kHeapStart);
  const uint64_t Words[] = {kHeapStart + 1, kHeapStart};
  const unsigned Selected[] = {4};
  RegisterTraceOrigin Origin{2, 2, Selected, Words};
  (void)llvm::cantFail(
      checkRegisterTrace(Program, ELF, Regs, ProgramID, 4096, &Origin));
  auto Word = [&](uint64_t Address) {
    return Origin.Facts.Scratch.Values
        .loadValues({RegisterValue::Kind::Constant, Address, 0}, 8)
        .singleton();
  };
  EXPECT_EQ(Word(kHeapStart).Value, 0x04030201U);
  EXPECT_EQ(Word(kHeapStart + 1).Value, 0x0900000000040302ULL);
}

TEST_F(SBFRegisterTraceTest, ProjectsWordsOutsideSyscallWrites) {
  constexpr uint64_t Word = kHeapStart + 16;
  constexpr uint64_t Value = kHeapStart + 64;
  const uint64_t Words[] = {Word};
  const unsigned Selected[] = {5};
  auto Read = [&](Syscall ID, uint64_t Destination, uint64_t Size) {
    std::vector<uint8_t> Text = {0x7b, 0x25, 0, 0, 0, 0, 0, 0, // [r5] = r2
                                 0x85, 0,    0, 0, 0, 0, 0, 0, // host call
                                 0x95, 0,    0, 0, 0, 0, 0, 0};
    llvm::support::endian::write32le(Text.data() + 12,
                                     getSyscallInfo(ID)->Hash);
    load(Version::V3, std::move(Text));
    capture({0, 1, 2},
            {{1, Destination}, {2, Value}, {3, Size}, {4, Word}, {5, Word}});
    RegisterTraceOrigin Origin{2, 2, Selected, Words};
    (void)llvm::cantFail(
        checkRegisterTrace(Program, ELF, Regs, ProgramID, 4096, &Origin));
    return Origin.Facts.Scratch.Values
        .loadValues({RegisterValue::Kind::Constant, Word, 0}, 8)
        .singleton();
  };
  using Kind = RegisterValue::Kind;
  EXPECT_EQ(Read(Syscall::Memcpy, Word - 4, 4).Value, Value);
  EXPECT_EQ(Read(Syscall::Memcpy, Word + 8, 4).Value, Value);
  EXPECT_EQ(Read(Syscall::Memmove, Word + 1, 0).Value, Value);
  EXPECT_EQ(Read(Syscall::Memcpy, Word - 4, 5).ValueKind, Kind::Unknown);
  EXPECT_EQ(Read(Syscall::Memset, Word + 7, 1).ValueKind, Kind::Unknown);
  EXPECT_EQ(Read(Syscall::Memcpy, UINT64_MAX, 2).ValueKind, Kind::Unknown);
  // memcmp writes its fixed-size result through r4, not its first argument.
  EXPECT_EQ(Read(Syscall::Memcmp, Word + 8, 0).ValueKind, Kind::Unknown);
  EXPECT_EQ(Read(Syscall::GetClockSysvar, Word, 0).ValueKind, Kind::Unknown);
  EXPECT_EQ(Read(Syscall::LogComputeUnits, Word, 0).Value, Value);
}

TEST_F(SBFRegisterTraceTest, DiscardsObservedBytesFromReturnedFrame) {
  load(Version::V3, {0x85, 0x10, 0,    0,    2, 0, 0, 0, // 0: call 3
                     0x95, 0,    0,    0,    0, 0, 0, 0, // 1: entry exit
                     0x95, 0,    0,    0,    0, 0, 0, 0,
                     0x61, 0xa2, 0xf8, 0xff, 0, 0, 0, 0, // [r10-8]
                     0x61, 0xa3, 0xfc, 0xff, 0, 0, 0, 0, // [r10-4]
                     0x95, 0,    0,    0,    0, 0, 0, 0});
  const uint64_t Top = kStackStart + 2 * Program.Config.StackFrameSize;
  capture({0, 3, 4, 5, 1}, kFramePointerRegister, Top);
  const uint64_t Words[] = {Top - 8};
  const unsigned Selected[] = {2};
  RegisterTraceOrigin Origin{3, 5, Selected, Words};
  auto Read = [&] {
    (void)llvm::cantFail(
        checkRegisterTrace(Program, ELF, Regs, ProgramID, 4096, &Origin));
    return Origin.Facts.Scratch.Values
        .loadValues({RegisterValue::Kind::Constant, Words[0], 0}, 8)
        .singleton();
  };
  EXPECT_EQ(Read().ValueKind, RegisterValue::Kind::Constant);
  Origin.Step = 4;
  Origin.Slot = 1;
  EXPECT_EQ(Read().ValueKind, RegisterValue::Kind::Unknown);
}

TEST_F(SBFRegisterTraceTest, RouteRequiresBothProjectedOperands) {
  load(Version::V0, {0x0f, 0x62, 0, 0, 0, 0, 0, 0, // add r2, r6
                     0x8d, 0,    0, 0, 2, 0, 0, 0, 0x95, 0, 0, 0, 0, 0, 0, 0});
  capture({0}, 2, Program.Low.TextAddress + 2 * kInstructionSize);
  const unsigned Selected[] = {2, 6};
  RegisterTraceOrigin Origin{0, 0, Selected, {}};
  auto Replay = [&](llvm::ArrayRef<unsigned> RegsToKeep) {
    Origin.Registers = RegsToKeep;
    (void)llvm::cantFail(
        checkRegisterTrace(Program, ELF, Regs, ProgramID, 4096, &Origin));
    return llvm::cantFail(proveCallXRoute(Program, {0, 1}, &Origin.Facts));
  };
  EXPECT_EQ(Replay(Selected), 2U);
  EXPECT_FALSE(Replay(llvm::ArrayRef(Selected).take_front()));
  EXPECT_FALSE(Replay(llvm::ArrayRef(Selected).take_back()));
}

TEST_F(SBFRegisterTraceTest, LastCallHasNoObservedTarget) {
  load(Version::V0);
  capture({0}, 5, Program.Low.TextAddress + kInstructionSize);
  auto Result = llvm::cantFail(check());
  EXPECT_TRUE(Result.getArray("observed_edges")->empty());
  EXPECT_EQ(Result.getInteger("terminal_callx_slot"), 0);
}

TEST_F(SBFRegisterTraceTest, RejectsMismatchedAndIncompleteCaptures) {
  load(Version::V0);
  const uint64_t Target = Program.Low.TextAddress + 2 * kInstructionSize;
  auto Reject = [&](llvm::StringRef Reason, uint64_t Budget = 4096) {
    auto Result = check(Budget);
    ASSERT_FALSE(Result);
    EXPECT_TRUE(
        llvm::StringRef(llvm::toString(Result.takeError())).contains(Reason));
  };
  capture({0, 1}, 5, Target);
  Reject("differs from next trace PC");
  capture({2, 1}, 5, Target);
  Reject("does not start");
  capture({0, 2, 1}, 5, Target);
  Reject("budget", 1);
  write(".exec.sha256", "unrelated ELF");
  Reject("executable SHA-256");
  write(".exec.sha256", llvm::toHex(sha256(ELF), true));
  write(".program_id", "another deployment");
  Reject("program ID");
  write(".program_id", ProgramID);
  write(".insns", llvm::toStringRef(Instructions).drop_back());
  Reject("mismatched register and instruction rows");
  Instructions[0] ^= 1;
  write(".insns", llvm::toStringRef(Instructions));
  Reject("trace instruction");
  RegisterBytes[0] ^= 1;
  write(".regs", llvm::toStringRef(RegisterBytes));
  Reject("register digest");
}
TEST_F(SBFRegisterTraceTest, RouteKeepsStackWordPastFixedPointCellBudget) {
  // Store a code address, write more stack cells than a fixed-point state
  // retains, then reload the address. The exact route keeps the word; an
  // overlapping or possibly aliasing store still forgets it.
  constexpr unsigned Fillers = 2 * kMaxModeledScratchBytes / sizeof(uint64_t);
  auto Build = [](uint64_t Target, llvm::ArrayRef<uint8_t> Extra) {
    std::vector<uint8_t> Code{0x18, 0x01, 0, 0, 0, 0, 0, 0, // 0: lddw r1
                              0,    0,    0, 0, 0, 0, 0, 0,
                              0x7b, 0x1a, 0x00, 0xf0, 0, 0, 0, 0}; // 2: stxdw
    llvm::support::endian::write32le(Code.data() + 4,
                                     static_cast<uint32_t>(Target));
    llvm::support::endian::write32le(Code.data() + 12,
                                     static_cast<uint32_t>(Target >> 32));
    // [r10-4096] holds the address; the fillers cover [r10-2048, r10).
    for (unsigned J = 1; J <= Fillers; ++J) {
      std::array<uint8_t, 8> Store{0x7a, 0x0a}; // stdw [r10-8*J], J
      llvm::support::endian::write16le(
          Store.data() + 2, static_cast<uint16_t>(-8 * static_cast<int>(J)));
      llvm::support::endian::write32le(Store.data() + 4, J);
      Code.insert(Code.end(), Store.begin(), Store.end());
    }
    Code.insert(Code.end(), Extra.begin(), Extra.end());
    Code.insert(Code.end(), {0x79, 0xa2, 0x00, 0xf0, 0, 0, 0, 0, // ldxdw r2
                             0x8d, 0,    0,    0,    2, 0, 0, 0, // callx r2
                             0x95, 0,    0,    0,    0, 0, 0, 0}); // exit
    return Code;
  };
  // Begin at the LDDW, or after the store so the word was never written.
  auto Prove = [&](llvm::ArrayRef<uint8_t> Extra, unsigned Begin = 0) {
    const size_t Call = 3 + Fillers + Extra.size() / kInstructionSize + 1;
    load(Version::V0, Build(0, Extra));
    load(Version::V0,
         Build(Program.Low.TextAddress + (Call + 1) * kInstructionSize, Extra));
    std::vector<unsigned> Slots;
    if (Begin == 0)
      Slots = {0, 2};
    for (unsigned Slot = 3; Slot <= Call; ++Slot)
      Slots.push_back(Slot);
    return llvm::cantFail(proveCallXRoute(Program, Slots));
  };

  EXPECT_EQ(Prove({}), 3 + Fillers + 2);
  EXPECT_FALSE(Prove({}, 3));
  // stb [r10-4089], 0 overwrites the last byte of the word.
  EXPECT_FALSE(Prove({0x72, 0x0a, 0x07, 0xf0, 0, 0, 0, 0}));
  // stxdw [r3+0], r4 may alias the stack word.
  EXPECT_FALSE(Prove({0x7b, 0x43, 0, 0, 0, 0, 0, 0}));
}

// A target word spilled to the frame, an unresolved callback passed over, the
// word reloaded and called. Middle holds the instructions between the spill
// and the callback; the route lists every slot.
class SBFFrameDisciplineRouteTest : public SBFRegisterTraceTest {
protected:
  std::optional<size_t> prove(std::vector<std::array<uint8_t, 8>> Middle,
                              bool AssumeFrameDiscipline) {
    std::vector<uint8_t> Code{
        0x18, 0x01, 0,    0,    0, 0, 0, 0, // 0: lddw r1, target
        0,    0,    0,    0,    0, 0, 0, 0,
        0x7b, 0x1a, 0xf8, 0xff, 0, 0, 0, 0}; // 2: [r10-8] = r1
    for (const auto &I : Middle)
      Code.insert(Code.end(), I.begin(), I.end());
    const size_t Callback = 3 + Middle.size();
    const std::array<uint8_t, 8> Tail[] = {
        {0x8d, 0, 0, 0, 5, 0, 0, 0},       // callx r5 (unresolved)
        {0x79, 0xa2, 0xf8, 0xff, 0, 0, 0, 0}, // r2 = [r10-8]
        {0x8d, 0, 0, 0, 2, 0, 0, 0},       // callx r2
        {0x95, 0, 0, 0, 0, 0, 0, 0},
        {0x95, 0, 0, 0, 0, 0, 0, 0}};      // the target
    for (const auto &I : Tail)
      Code.insert(Code.end(), I.begin(), I.end());
    load(Version::V0, Code);
    const uint64_t Address =
        Program.Low.TextAddress + (Callback + 4) * kInstructionSize;
    llvm::support::endian::write32le(Code.data() + 4,
                                     static_cast<uint32_t>(Address));
    llvm::support::endian::write32le(Code.data() + 12,
                                     static_cast<uint32_t>(Address >> 32));
    load(Version::V0, Code);
    std::vector<unsigned> Path{0, 2};
    for (size_t Slot = 3; Slot <= Callback + 2; ++Slot)
      Path.push_back(Slot);
    return llvm::cantFail(proveCallXRoute(Program, Path, nullptr, std::nullopt,
                                          AssumeFrameDiscipline));
  }
};

TEST_F(SBFFrameDisciplineRouteTest, UnexposedFrameSurvivesPassedOverCallback) {
  EXPECT_FALSE(prove({}, false));
  EXPECT_EQ(prove({}, true), 7U);
  // A store through an unknown pointer without frame provenance reaches only
  // exposed frames: stxdw [r4+0], r0.
  EXPECT_FALSE(prove({{0x7b, 0x04, 0, 0, 0, 0, 0, 0}}, false));
  EXPECT_EQ(prove({{0x7b, 0x04, 0, 0, 0, 0, 0, 0}}, true), 8U);
}

TEST_F(SBFFrameDisciplineRouteTest, ExposedFrameIsForgotten) {
  // The callback receives a frame pointer: r1 = r10.
  EXPECT_FALSE(prove({{0xbf, 0xa1, 0, 0, 0, 0, 0, 0}}, true));
  // A frame-derived pointer in a callee-saved register is handed over too.
  EXPECT_FALSE(prove({{0xbf, 0xa6, 0, 0, 0, 0, 0, 0}, // r6 = r10
                      {0x07, 0x06, 0, 0, 0xf0, 0xff, 0xff, 0xff}}, // r6 -= 16
                     true));
  // A frame pointer stored through an unknown pointer leaves the frame:
  // r3 = r10; [r4+0] = r3.
  EXPECT_FALSE(prove({{0xbf, 0xa3, 0, 0, 0, 0, 0, 0},
                      {0x7b, 0x34, 0, 0, 0, 0, 0, 0}},
                     true));
  // Moved into the frame and back out again, it still escapes:
  // r3 = r10; [r10-16] = r3; r3 = 0; r1 = [r10-16].
  EXPECT_FALSE(prove({{0xbf, 0xa3, 0, 0, 0, 0, 0, 0},
                      {0x7b, 0x3a, 0xf0, 0xff, 0, 0, 0, 0},
                      {0xb7, 0x03, 0, 0, 0, 0, 0, 0},
                      {0x79, 0xa1, 0xf0, 0xff, 0, 0, 0, 0}},
                     true));
  // A spilled frame pointer that stays in its own frame is not handed over.
  EXPECT_EQ(prove({{0xbf, 0xa3, 0, 0, 0, 0, 0, 0},
                   {0x7b, 0x3a, 0xf0, 0xff, 0, 0, 0, 0},
                   {0xb7, 0x03, 0, 0, 0, 0, 0, 0}},
                  true),
            10U);
}

TEST_F(SBFFrameDisciplineRouteTest, FrameDerivedStoreForgetsOnlyItsFrame) {
  // r3 = r10; r3 += r4 (unknown); [r3+0] = r0 may overwrite the spilled word.
  EXPECT_FALSE(prove({{0xbf, 0xa3, 0, 0, 0, 0, 0, 0},
                      {0x0f, 0x43, 0, 0, 0, 0, 0, 0},
                      {0x7b, 0x03, 0, 0, 0, 0, 0, 0}},
                     true));
}

TEST_F(SBFFrameDisciplineRouteTest, CalleeSpillExposesCallerFrame) {
  // The caller spills the target and passes r10 to a guest the route enters,
  // which stores it in its own frame and passes over a callback: the caller's
  // word is forgotten. If the guest instead drops the pointer before the
  // callback, the word survives the call and the return.
  std::vector<uint8_t> Code{
      0x18, 0x01, 0,    0,    0, 0, 0, 0, // 0: lddw r1, target
      0,    0,    0,    0,    0, 0, 0, 0,
      0x7b, 0x1a, 0xf8, 0xff, 0, 0, 0, 0, // 2: [r10-8] = r1
      0xbf, 0xa1, 0,    0,    0, 0, 0, 0, // 3: r1 = r10
      0x85, 0x10, 0,    0,    4, 0, 0, 0, // 4: call 9
      0x79, 0xa2, 0xf8, 0xff, 0, 0, 0, 0, // 5: r2 = [r10-8]
      0x8d, 0,    0,    0,    2, 0, 0, 0, // 6: callx r2
      0x95, 0,    0,    0,    0, 0, 0, 0, // 7
      0x95, 0,    0,    0,    0, 0, 0, 0, // 8: the target
      0x7b, 0x1a, 0xf8, 0xff, 0, 0, 0, 0, // 9: [r10-8] = r1
      0x8d, 0,    0,    0,    5, 0, 0, 0, // 10: callx r5 (unresolved)
      0x95, 0,    0,    0,    0, 0, 0, 0}; // 11
  load(Version::V0, Code);
  const uint64_t Address = Program.Low.TextAddress + 8 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 4,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V0, Code);
  const unsigned Path[] = {0, 2, 3, 4, 9, 10, 11, 5, 6};
  EXPECT_FALSE(llvm::cantFail(
      proveCallXRoute(Program, Path, nullptr, std::nullopt, true)));
  const uint8_t Drop[] = {0xb7, 0x01, 0, 0, 0, 0, 0, 0}; // 9: r1 = 0
  std::copy(std::begin(Drop), std::end(Drop), Code.begin() + 9 * 8);
  load(Version::V0, Code);
  EXPECT_FALSE(llvm::cantFail(
      proveCallXRoute(Program, Path, nullptr, std::nullopt, false)));
  EXPECT_EQ(llvm::cantFail(
                proveCallXRoute(Program, Path, nullptr, std::nullopt, true)),
            8U);
}

TEST_F(SBFFrameDisciplineRouteTest, RequiresGappedFramesAndAPlainRoute) {
  load(Version::V3, {0x8d, 0x05, 0, 0, 0, 0, 0, 0, // 0: callx r5
                     0x95, 0,    0, 0, 0, 0, 0, 0});
  auto Contiguous =
      proveCallXRoute(Program, {0}, nullptr, std::nullopt, true);
  ASSERT_FALSE(Contiguous);
  llvm::consumeError(Contiguous.takeError());
  load(Version::V0, {0x8d, 0, 0, 0, 3, 0, 0, 0, // 0: callx r3
                     0x8d, 0, 0, 0, 4, 0, 0, 0, // 1: callx r4
                     0x95, 0, 0, 0, 0, 0, 0, 0});
  MachineState Origin;
  auto WithOrigin =
      proveCallXRoute(Program, {0, 1}, &Origin, std::nullopt, true);
  ASSERT_FALSE(WithOrigin);
  llvm::consumeError(WithOrigin.takeError());
  auto WithCallback = proveCallXRoute(Program, {0, 1}, nullptr, 0, true);
  ASSERT_FALSE(WithCallback);
  llvm::consumeError(WithCallback.takeError());
}

} // namespace
