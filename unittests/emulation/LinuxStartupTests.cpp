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

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace neverd::emulation {
namespace {
#define NEVERD_STARTUP_VALUE(Name, Value) constexpr uint64_t Name = Value;
#define NEVERD_STARTUP_TEXT(Name, Text) constexpr char Name[] = Text;
#include "fixtures/LinuxStartupCases.def"
#undef NEVERD_STARTUP_TEXT
#undef NEVERD_STARTUP_VALUE
#define NEVERD_INTERPRETER_VALUE(Name, Value) constexpr uint64_t Name = Value;
#define NEVERD_INTERPRETER_TEXT(Name, Text) constexpr char Name[] = Text;
#include "fixtures/LinuxInterpreterCases.def"
#undef NEVERD_INTERPRETER_TEXT
#undef NEVERD_INTERPRETER_VALUE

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

std::vector<uint8_t> fileBytes(const std::filesystem::path &Path) {
  auto Buffer = llvm::MemoryBuffer::getFile(Path.string());
  if (!Buffer)
    return {};
  const auto Text = (*Buffer)->getBuffer();
  return {Text.begin(), Text.end()};
}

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
  std::string isa(bool Other = false) const {
    return (GetParam().ISA == GuestArchitecture::X64) != Other ? "X64"
                                                               : "AArch64";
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

TEST_P(LinuxStartup, PrivateFileMappingsCopyBytesAndKeepTheTailUnmapped) {
  std::vector<uint8_t> Bytes(MapPage, MapHead);
  Bytes.resize(MapPage + MapTail, MapRest);
  Options.LinuxFiles->Files[MapPath] = Bytes;
  for (const char *Optimization : {"O0", "O2"}) {
    SCOPED_TRACE(Optimization);
    auto R = run(fixture(Optimization), 'm');
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
    // A page wholly past the end of the file faults where Linux raises
    // SIGBUS.
    R = run(fixture(Optimization), 'b');
    EXPECT_EQ(R.Stop, ProcessStopReason::CPUFailure) << R.Diagnostic;
  }
}

// ProcessFixtures.cmake links the hosted program to the x86-64 interpreter.
// Keep both ISAs in LinuxStartup for the freestanding programs.
class LinuxHostedStartup : public LinuxStartup {};
std::vector<Profile> hostedProfiles() {
  std::vector<Profile> Result;
  for (const auto &P : Profiles)
    if (P.ISA == GuestArchitecture::X64)
      Result.push_back(P);
  return Result;
}

TEST_P(LinuxHostedStartup, HostedProgramRunsThroughTheHostInterpreter) {
#ifndef NEVERD_PROCESS_HOSTED_FIXTURE
  GTEST_SKIP() << "no hosted x86-64 Linux C library to build against";
#else
  ASSERT_EQ(GetParam().ISA, GuestArchitecture::X64);
  for (const char *Library : {
#define NEVERD_STARTUP_HOSTED_LIBRARY(Path) Path,
#include "fixtures/LinuxStartupCases.def"
#undef NEVERD_STARTUP_HOSTED_LIBRARY
       }) {
    auto Buffer = llvm::MemoryBuffer::getFile(Library);
    if (!Buffer)
      GTEST_SKIP() << Library << " is not on this host";
    const auto Text = (*Buffer)->getBuffer();
    Options.LinuxFiles->Files[Library].assign(Text.begin(), Text.end());
    // The interpreter identifies each library it opens by its status.
    Options.LinuxFiles->Metadata[Library] = {
        LibraryDevice,
        LibraryInode + Options.LinuxFiles->Metadata.size(),
        LibraryMode,
        1,
        0,
        0,
        Text.size(),
        PipeBlockSize,
        (Text.size() + 511) / 512,
        {1, 2},
        {1, 2},
        {1, 2}};
  }
  Options.Limits.Instructions = HostedInstructions;
  Options.Limits.TimeoutMicroseconds = HostedMicroseconds;
  Options.LinuxFiles->StandardInput.emplace(
      HostedInput, HostedInput + sizeof(HostedInput) - 1);
  Options.Arguments = {Name, HostedArgument};
  auto R = emulateProcess(Directory / "X64-hosted.elf",
                          ProcessProfile::LinuxELF64, Options);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  ASSERT_EQ(R->Stop, ProcessStopReason::Exited) << R->Diagnostic;
  EXPECT_EQ(R->ExitStatus, 0u);
  // The program hashes its line the same way.
  const std::string Line(HostedInput, sizeof(HostedInput) - 2);
  unsigned Sum = 0;
  for (unsigned char C : Line)
    Sum = Sum * 31 + C;
  char Expected[128];
  std::snprintf(Expected, sizeof Expected, "%s %zu %08x %s\n", Name,
                Line.size(), Sum, HostedArgument);
  EXPECT_EQ(R->StandardOutput, Expected);
#endif
}

INSTANTIATE_TEST_SUITE_P(Backends, LinuxHostedStartup,
                         testing::ValuesIn(hostedProfiles()),
                         [](const auto &Info) { return Info.param.Name; });

TEST_P(LinuxStartup, InterpreterEntersTheProgramFromItsOwnBase) {
  Options.LinuxFiles->Files[InterpreterPath] =
      fileBytes(Directory / (isa() + "-interpreter.elf"));
  // The interpreter reports its base and enters the program, which checks
  // that its auxiliary vector still describes it.
  char Expected[64];
  std::snprintf(Expected, sizeof Expected, "%s%016llx\n%s", InterpreterPrefix,
                static_cast<unsigned long long>(InterpreterBase), ProgramLine);
  for (const char *Kind : {"dynamic", "dynamic-exec"}) {
    SCOPED_TRACE(Kind);
    Options.Arguments = {Kind};
    auto R = emulateProcess(Directory / (isa() + "-" + Kind + ".elf"),
                            ProcessProfile::LinuxELF64, Options);
    ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
    ASSERT_EQ(R->Stop, ProcessStopReason::Exited) << R->Diagnostic;
    EXPECT_EQ(R->ExitStatus, 0u);
    EXPECT_EQ(R->StandardOutput, Expected);
  }
}

TEST_P(LinuxStartup, InterpretersOutsideTheContractAreRefused) {
  struct Case {
    std::string File;
    const char *Diagnostic;
  };
  // No catalogue file, another architecture's interpreter, one that names
  // an interpreter of its own, and a fixed executable.
  const Case Cases[] = {
      {"", "is not a linux_files catalogue file"},
      {isa(true) + "-interpreter.elf", "is not a loadable ELF64 image"},
      {isa() + "-dynamic.elf", "is not a loadable ELF64 image"},
      {isa() + "-startup-O0.elf", "is not a loadable ELF64 image"}};
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.File);
    Options.LinuxFiles->Files.erase(InterpreterPath);
    if (!C.File.empty())
      Options.LinuxFiles->Files[InterpreterPath] =
          fileBytes(Directory / C.File);
    auto R = emulateProcess(Directory / (isa() + "-dynamic.elf"),
                            ProcessProfile::LinuxELF64, Options);
    ASSERT_FALSE(bool(R));
    const auto Message = llvm::toString(R.takeError());
    EXPECT_NE(Message.find(C.Diagnostic), std::string::npos) << Message;
  }
}

TEST_P(LinuxStartup, TracedTasksStopWhereTheirTracerWouldWait) {
  Options.LinuxSignals.emplace();
  Options.LinuxSignals->InitialMask = 0;
  Options.LinuxSignals->AlternateStackDisabled = true;
  Options.LinuxSignals->Actions[KillSignal] = {};
  for (const char *Optimization : {"O0", "O2"}) {
    SCOPED_TRACE(Optimization);
    // Linux would stop the traced task for its tracer, which is unmodeled.
    auto R = run(fixture(Optimization), 'K');
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    EXPECT_NE(R.Diagnostic.find(TracedStop), std::string::npos) << R.Diagnostic;
    // SIGKILL never waits for a tracer.
    R = run(fixture(Optimization), 'X');
    EXPECT_EQ(R.Stop, ProcessStopReason::Signaled) << R.Diagnostic;
    EXPECT_EQ(R.TerminationSignal, uint32_t(KillSignal));
  }
}

TEST_P(LinuxStartup, RelativeNamesStartAtTheWorkingDirectory) {
  std::vector<uint8_t> Bytes(MapPage, MapHead);
  Options.LinuxFiles->Files[MapPath] = Bytes;
  Options.LinuxFiles->Metadata[MapPath] = {LibraryDevice,
                                           LibraryInode,
                                           LibraryMode,
                                           1,
                                           0,
                                           0,
                                           Bytes.size(),
                                           PipeBlockSize,
                                           (Bytes.size() + 511) / 512,
                                           {1, 2},
                                           {1, 2},
                                           {1, 2}};
  Options.LinuxFiles->Directories.push_back(MapDirectory);
  Options.LinuxFiles->WorkingDirectory = MapDirectory;
  for (const char *Optimization : {"O0", "O2"}) {
    SCOPED_TRACE(Optimization);
    const auto R = run(fixture(Optimization), 'R');
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxStartup, IntervalTimersAndClockSleepsShareElapsedTime) {
  // Relative clock_nanosleep advances the declared monotonic clock, and the
  // workload's ITIMER_REAL runs down with it; alarm rounds what is left.
  LinuxTimeOptions Time;
  Time.Clocks[1] = {BootSeconds, 0};
  Time.AdvanceOnIdle = true;
  Options.LinuxTime = Time;
  for (const char *Optimization : {"O0", "O2"}) {
    SCOPED_TRACE(Optimization);
    const auto R = run(fixture(Optimization), 'I');
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxStartup, UnameCopiesTheDeclaredIdentity) {
  Options.LinuxKernel->Identity =
      LinuxKernelIdentity{NodeName, Release, KernelVersion, DomainName};
  // The profile's system name and the architecture's machine complete it,
  // each field NUL padded to 65 bytes.
  std::string Expected;
  for (const char *Field :
       {"Linux", NodeName, Release, KernelVersion,
        GetParam().ISA == GuestArchitecture::X64 ? "x86_64" : "aarch64",
        DomainName}) {
    std::string Padded(Field);
    Padded.resize(65, '\0');
    Expected += Padded;
  }
  for (const char *Optimization : {"O0", "O2"}) {
    SCOPED_TRACE(Optimization);
    const auto R = run(fixture(Optimization), 'U');
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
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
    if (S.Mode == 'M')
      Options.LinuxFiles.reset();
    // Only a declared idle policy lets these sleeps reach their own stops.
    if (S.Mode == 'A' || S.Mode == 'N') {
      Options.LinuxTime.emplace();
      Options.LinuxTime->AdvanceOnIdle = true;
    }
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

TEST(LinuxStartupOptions, KernelIdentityNeedsFourFieldsThatFitUtsname) {
  const std::string Prefix = R"j({"linux_kernel":{"uname":{)j";
  const std::string Fields =
      R"j("nodename":"guest","release":"6.12.0","version":"#1",)j";
  auto O =
      processOptionsFromJSON(Prefix + Fields + R"j("domainname":"(none)"}}})j");
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  ASSERT_TRUE(O->LinuxKernel && O->LinuxKernel->Identity);
  EXPECT_EQ(O->LinuxKernel->Identity->Release, "6.12.0");
  EXPECT_EQ(O->LinuxKernel->Identity->DomainName, "(none)");
  // A missing or extra field, a field the kernel's 65-byte field cannot
  // terminate, and an embedded NUL are refused.
  const std::string Long(65, 'x');
  for (const std::string &Rest :
       {std::string("}}}"), std::string(R"j("domainname":"x","extra":"y"}}})j"),
        R"j("domainname":")j" + Long + R"j("}}})j",
        std::string(R"j("domainname":"a\u0000b"}}})j")}) {
    SCOPED_TRACE(Rest);
    auto Bad = processOptionsFromJSON(Prefix + Fields + Rest);
    EXPECT_FALSE(bool(Bad));
    if (!Bad)
      llvm::consumeError(Bad.takeError());
  }
  auto Fit = processOptionsFromJSON(Prefix + Fields + R"j("domainname":")j" +
                                    std::string(64, 'x') + R"j("}}})j");
  EXPECT_TRUE(bool(Fit)) << (Fit ? "" : llvm::toString(Fit.takeError()));
}
} // namespace
} // namespace neverd::emulation
