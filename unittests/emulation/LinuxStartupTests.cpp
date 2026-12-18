//===- LinuxStartupTests.cpp - C library startup calls and stdin ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Runs linux_startup.c on every user backend: the calls a C library makes
/// before main, the declared standard input pipe and stream observations, and
/// the processor the guest's CPUID reads, which AT_HWCAP must match.
///
//===----------------------------------------------------------------------===//

#include "HvfTestPolicy.h"
#include "gtest/gtest.h"
#include "os/linux/kernel/LinuxFiles.h"

#include "neverd/emulation/CPU.h"
#include "neverd/emulation/ExecutionConfiguration.h"
#include "neverd/emulation/ProcessReport.h"
#include "neverd/emulation/ProcessSession.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"

#include <filesystem>
#include <string>

namespace neverd::emulation {
namespace {
#define NEVERD_STARTUP_VALUE(Name, Value) constexpr uint64_t Name = Value;
#define NEVERD_STARTUP_TEXT(Name, Text) constexpr char Name[] = Text;
#include "fixtures/LinuxStartupCases.def"
#undef NEVERD_STARTUP_TEXT
#undef NEVERD_STARTUP_VALUE

struct Stop {
  char Mode;
  const char *Diagnostic;
};
constexpr Stop Stops[] = {
#define NEVERD_STARTUP_STOP(Mode, Text) {Mode, Text},
#include "fixtures/LinuxStartupCases.def"
#undef NEVERD_STARTUP_STOP
};

struct Profile {
  const char *Name;
  ExecutionBackendKind Backend;
  GuestArchitecture ISA;
};
constexpr Profile Profiles[] = {
#define NEVERD_USER_PROFILE(Name, Backend, ISA, Contract)                      \
  {#Name, ExecutionBackendKind::Backend, GuestArchitecture::ISA},
#include "UserExecutionCases.def"
#undef NEVERD_USER_PROFILE
};
void PrintTo(const Profile &P, std::ostream *OS) { *OS << P.Name; }

LinuxFileMetadata pipeMetadata(uint64_t Inode) {
  return {PipeDevice, Inode,         PipeMode, 1,      1000,   1000,
          0,          PipeBlockSize, 0,        {1, 2}, {1, 2}, {1, 2}};
}

// The getrandom stream: SHA-256 of the input's SHA-256, then the block index.
std::string randomStream(const std::filesystem::path &Path, uint64_t Size) {
  auto Buffer = llvm::MemoryBuffer::getFile(Path.string());
  if (!Buffer)
    return {};
  const auto Seed =
      llvm::SHA256::hash(llvm::arrayRefFromStringRef((*Buffer)->getBuffer()));
  std::string Stream;
  for (uint64_t Index = 0; Stream.size() < Size; ++Index) {
    uint8_t Counter[8];
    llvm::support::endian::write64le(Counter, Index);
    llvm::SHA256 Hash;
    Hash.update(llvm::ArrayRef<uint8_t>(Seed));
    Hash.update(llvm::ArrayRef<uint8_t>(Counter));
    const auto Block = Hash.final();
    Stream.append(Block.begin(), Block.end());
  }
  Stream.resize(Size);
  return Stream;
}

class LinuxStartup : public testing::TestWithParam<Profile> {
protected:
  ProcessOptions Options;
  std::filesystem::path Directory;
  void SetUp() override {
#ifndef NEVERD_PROCESS_FIXTURE_DIR
    GTEST_SKIP() << "Clang and ld.lld are required for ELF process fixtures";
#else
    Directory = NEVERD_PROCESS_FIXTURE_DIR;
    ExecutionConfiguration Configuration;
    Configuration.Backend = GetParam().Backend;
    Configuration.Architecture = GetParam().ISA;
    Configuration.Contract = GetParam().ISA == GuestArchitecture::X64
                                 ? ExecutionContract::CheckedUserX64
                                 : ExecutionContract::CheckedUserAArch64;
    auto Probe = probeExecutionBackend(Configuration);
    ASSERT_TRUE(bool(Probe)) << llvm::toString(Probe.takeError());
    if (Probe->Availability != BackendAvailability::Available) {
      if (requireHvf(GetParam().Backend, GetParam().ISA))
        FAIL() << Probe->Reason;
      GTEST_SKIP() << Probe->Reason;
    }
    Options.Backend = GetParam().Backend;
    ASSERT_EQ(Options.StackSize, StackBytes);
    Options.LinuxFiles.emplace();
    Options.LinuxFiles->DescriptorLimit = DescriptorLimit;
    Options.LinuxFiles->StandardInput.emplace(Input, Input + sizeof(Input) - 1);
    for (uint32_t FD = 0; FD < 3; ++FD)
      Options.LinuxFiles->StreamMetadata[FD] = pipeMetadata(PipeInode + FD);
    Options.LinuxKernel.emplace();
    Options.LinuxKernel->UnavailableSyscalls.insert(
        LinuxUnavailableSyscall::Rseq);
#endif
  }
  std::filesystem::path fixture(const char *Optimization) const {
    return Directory /
           (std::string(GetParam().ISA == GuestArchitecture::X64 ? "X64"
                                                                 : "AArch64") +
            "-startup-" + Optimization + ".elf");
  }
  ProcessResult run(const std::filesystem::path &Path, char Mode) {
    Options.Arguments = {Name, std::string(1, Mode)};
    auto R = emulateProcess(Path, ProcessProfile::LinuxELF64, Options);
    if (!R) {
      ADD_FAILURE() << llvm::toString(R.takeError());
      return {};
    }
    return std::move(*R);
  }
};

TEST_P(LinuxStartup, LibraryStartupCallsInputAndProcessorAgree) {
  for (const char *Optimization : {"O0", "O2"}) {
    SCOPED_TRACE(Optimization);
    const auto Path = fixture(Optimization);
    const auto R = run(Path, 's');
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
    std::string Expected = randomStream(Path, RandomBytes) + Input;
    if (GetParam().ISA == GuestArchitecture::X64) {
      // CPUID names the vendor whose branch decoding this backend measured.
      auto Probe = createExecutionBackend(
          GetParam().Backend, ExecutionContract::CheckedUserX64, StackBytes);
      ASSERT_TRUE(bool(Probe)) << llvm::toString(Probe.takeError());
      Expected += Probe->CPU->x64BranchModel() == X64BranchModel::AMD
                      ? AMDVendor
                      : IntelVendor;
    }
    EXPECT_EQ(R.StandardOutput, Expected);
  }
}

TEST_P(LinuxStartup, UndeclaredInputsAndUnmodeledRequestsStop) {
  const auto Path = fixture("O2");
  for (const auto &S : Stops) {
    SCOPED_TRACE(S.Mode);
    auto Saved = Options;
    if (S.Mode == 'i')
      Options.LinuxFiles->StandardInput.reset();
    if (S.Mode == 'f')
      Options.LinuxFiles->StreamMetadata.erase(2);
    if (S.Mode == 'r')
      Options.LinuxKernel.reset();
    const auto R = run(Path, S.Mode);
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    EXPECT_NE(R.Diagnostic.find(S.Diagnostic), std::string::npos)
        << R.Diagnostic;
    Options = std::move(Saved);
  }
}

INSTANTIATE_TEST_SUITE_P(Backends, LinuxStartup, testing::ValuesIn(Profiles),
                         [](const auto &Info) { return Info.param.Name; });

TEST(LinuxStartupOptions, StreamInputsParseAndPipesAreValidated) {
  auto O = processOptionsFromJSON(
      R"({"linux_files":{"files":[],"stdin_hex":"610a00",)"
      R"("stream_metadata":{"stdin":{"device":13,"inode":7,"mode":4480,)"
      R"("link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,)"
      R"("blocks":0,"access_time":{"seconds":1,"nanoseconds":2},)"
      R"("modification_time":{"seconds":1,"nanoseconds":2},)"
      R"("change_time":{"seconds":1,"nanoseconds":2}}}},)"
      R"("linux_kernel":{"unavailable_syscalls":["rseq"]}})");
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  EXPECT_EQ(*O->LinuxFiles->StandardInput,
            (std::vector<uint8_t>{0x61, 0x0a, 0x00}));
  ASSERT_EQ(O->LinuxFiles->StreamMetadata.count(0), 1u);
  EXPECT_EQ(O->LinuxFiles->StreamMetadata.at(0).Mode, uint32_t(PipeMode));
  EXPECT_TRUE(O->LinuxKernel->UnavailableSyscalls.contains(
      LinuxUnavailableSyscall::Rseq));
  // Validated input bytes earn wire capacity beyond the metadata allowance,
  // as regular-file bytes do.
  const std::string Large = R"({"linux_files":{"files":[],"stdin_hex":")" +
                            std::string(2 * 100000, 'a') + R"("}})";
  auto Wide = processOptionsFromJSON(Large);
  ASSERT_TRUE(bool(Wide)) << llvm::toString(Wide.takeError());
  EXPECT_EQ(Wide->LinuxFiles->StandardInput->size(), 100000u);
  for (const char *Bad :
       {R"({"linux_files":{"files":[],"stdin_hex":"6"}})",
        R"({"linux_files":{"files":[],"stdin_hex":"zz"}})",
        R"({"linux_files":{"files":[],"stdin_hex":1}})",
        R"({"linux_files":{"files":[],"stream_metadata":{"tty":{}}}})",
        R"({"linux_files":{"files":[],"stream_metadata":[]}})"}) {
    auto E = processOptionsFromJSON(Bad);
    EXPECT_FALSE(bool(E)) << Bad;
    if (!E)
      llvm::consumeError(E.takeError());
  }
  // A stream that is not a pipe, or a pipe with size, blocks or another block
  // size, contradicts pipefs.
  for (auto Change : {+[](LinuxFileMetadata &M) { M.Mode = 0100600; },
                      +[](LinuxFileMetadata &M) { M.Mode = 020620; },
                      +[](LinuxFileMetadata &M) { M.Size = 1; },
                      +[](LinuxFileMetadata &M) { M.Blocks = 1; },
                      +[](LinuxFileMetadata &M) { M.BlockSize = 512; }}) {
    LinuxFileOptions F;
    F.StreamMetadata[1] = pipeMetadata(PipeInode);
    EXPECT_FALSE(bool(linux_model::validateFileOptions(F)));
    Change(F.StreamMetadata[1]);
    auto E = linux_model::validateFileOptions(F);
    EXPECT_TRUE(bool(E));
    llvm::consumeError(std::move(E));
  }
  LinuxFileOptions Fourth;
  Fourth.StreamMetadata[3] = pipeMetadata(PipeInode);
  auto E = linux_model::validateFileOptions(Fourth);
  EXPECT_TRUE(bool(E));
  llvm::consumeError(std::move(E));
}
} // namespace
} // namespace neverd::emulation
