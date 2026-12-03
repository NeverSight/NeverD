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
#include "neverd/support/SHA256.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"

#include <filesystem>
#include <fstream>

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

  void load(Version V) {
    // All three encoded register fields differ. The trace supplies the address
    // only in the register selected by the ISA.
    std::vector<uint8_t> Text{0x8d, 0x43, 0, 0, 5,    0, 0, 0, 0x95, 0, 0, 0,
                              0,    0,    0, 0, 0x95, 0, 0, 0, 0,    0, 0, 0};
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
    Opt.StopAfter = AnalysisStage::Verification;
    Program = llvm::cantFail(analyze(Image, Opt));
  }

  void capture(llvm::ArrayRef<size_t> PCs, unsigned Reg, uint64_t Address) {
    RegisterBytes.assign(PCs.size() * kVMRegisterCount * sizeof(uint64_t), 0);
    Instructions.clear();
    for (size_t I = 0; I < PCs.size(); ++I) {
      auto *Row =
          RegisterBytes.data() + I * kVMRegisterCount * sizeof(uint64_t);
      llvm::support::endian::write64le(
          Row + kProgramCounterRegister * sizeof(uint64_t), PCs[I]);
      llvm::support::endian::write64le(Row + Reg * sizeof(uint64_t), Address);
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
} // namespace
