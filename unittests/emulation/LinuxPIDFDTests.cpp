//===- LinuxPIDFDTests.cpp - Released GKI process descriptors ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "HvfTestPolicy.h"
#include "LinuxFileTestMetadata.h"
#include "LinuxPageTestData.h"
#include "LinuxSystemTestData.h"
#include "gtest/gtest.h"
#include "os/linux/kernel/LinuxFiles.h"
#include "os/linux/kernel/LinuxKernelAvailability.h"
#include "os/linux/kernel/LinuxTime.h"

#include "neverd/emulation/ExecutionConfiguration.h"
#include "neverd/emulation/ProcessReport.h"
#include "neverd/emulation/ProcessReportFields.h"

namespace neverd::emulation {
namespace {
using namespace linux_model;
struct KernelCase {
  AndroidGKIKernel Kernel;
  const char *Label;
  bool ThreadFlag, SingleBuffer;
  uint32_t NonLeader;
};
constexpr KernelCase Kernels[] = {
#define NEVERD_GKI_RELEASE_CASE(Name, Label, ThreadFlag, SingleBuffer, Error,  \
                                NameFirst)                                     \
  {AndroidGKIKernel::Name, Label, ThreadFlag, SingleBuffer, Error},
#include "GKIReleaseCases.def"
#undef NEVERD_GKI_RELEASE_CASE
};
TEST(LinuxPIDFD, GuestGroupsRejectMalformedOrContradictoryObservations) {
  for (auto Field :
       {R"("groups":null)", R"("groups":7)", R"("groups":[-1])",
        R"("groups":[4294967295])", R"("groups":[4294967296])",
        R"("groups":[false])", R"("process_group_id":2147483648)",
        R"("session_id":-2)", R"("session_id":1000,"process_group_id":42)",
        R"("groups":[],"typo":1)"}) {
    SCOPED_TRACE(Field);
    auto O = processOptionsFromJSON(
        std::string(
            R"({"linux_files":{"files":[],"dynamic_proc":{"name":"fixture","parent_pid":0,)") +
        Field + "}}}");
    EXPECT_FALSE(bool(O));
    llvm::consumeError(O.takeError());
  }
  LinuxFileOptions F;
  F.DynamicProc = LinuxProcOptions{"fixture", 0};
  auto &G = F.DynamicProc->Groups.emplace(SupplementaryGroupLimit, 0);
  llvm::cantFail(validateFileOptions(F));
  G.push_back(1);
  EXPECT_EQ(llvm::toString(validateFileOptions(F)),
            "invalid live proc supplementary groups");
}

TEST(LinuxPIDFD, VersionInputsRejectContradictionsBeforeLoading) {
  for (const auto &K : Kernels) {
    auto O = processOptionsFromJSON(
        std::string("{\"linux_kernel\":{\"gki\":\"") + K.Label + "\"}}");
    ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
    ASSERT_TRUE(O->LinuxKernel);
    EXPECT_EQ(O->LinuxKernel->GKI, K.Kernel);
    ASSERT_NE(gkiRules(K.Kernel), nullptr);
    EXPECT_EQ(gkiRules(K.Kernel)->PidFDFlags, K.ThreadFlag ? 0x880u : 0x800u);
    O->LinuxKernel->UnavailableSyscalls.insert(
        LinuxUnavailableSyscall::PidFDOpen);
    auto R =
        emulateProcess("missing.elf", ProcessProfile::AndroidNativeAArch64, *O);
    ASSERT_FALSE(bool(R));
    EXPECT_EQ(llvm::toString(R.takeError()), KernelOptions);
  }
  for (const char *Value :
       {R"({"gki":null})", R"({"gki":510})", R"({"gki":"android-mainline"})",
        R"({"gki":"android17-6.18-rc1"})",
        R"({"gki":"android12-5.10","unavailable_syscalls":["pidfd_open"]})"}) {
    auto O =
        processOptionsFromJSON(std::string("{\"linux_kernel\":") + Value + "}");
    ASSERT_FALSE(bool(O)) << Value;
    llvm::consumeError(O.takeError());
  }
  ProcessOptions O;
  O.LinuxKernel.emplace().GKI = static_cast<AndroidGKIKernel>(99);
  auto R = emulateProcess("missing.elf", ProcessProfile::LinuxELF64, O);
  ASSERT_FALSE(bool(R));
  EXPECT_EQ(llvm::toString(R.takeError()), KernelOptions);
}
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
class LinuxPIDFDProcess : public testing::TestWithParam<Profile> {
protected:
  ProcessOptions Options;
  void SetUp() override {
#ifndef NEVERD_PROCESS_FIXTURE_DIR
    GTEST_SKIP() << "Clang and ld.lld process fixtures unavailable";
#else
    Options.Backend = GetParam().Backend;
    ExecutionConfiguration C;
    C.Backend = Options.Backend;
    C.Architecture = GetParam().ISA;
    C.Contract = GetParam().ISA == GuestArchitecture::X64
                     ? ExecutionContract::CheckedUserX64
                     : ExecutionContract::CheckedUserAArch64;
    auto Probe = probeExecutionBackend(C);
    ASSERT_TRUE(bool(Probe)) << llvm::toString(Probe.takeError());
    if (Probe->Availability != BackendAvailability::Available) {
      if (requireHvf(GetParam().Backend, GetParam().ISA))
        FAIL() << Probe->Reason;
      GTEST_SKIP() << Probe->Reason;
    }
    auto &Files = Options.LinuxFiles.emplace();
    Files.DescriptorLimit = 5;
    Files.Files["/catalog/input"] = {0xa5, 0x5a};
#endif
  }
  ProcessResult run(char Mode, const char *Opt, uint32_t Truth = 0,
                    const char *Fixture = "pidfd") {
    Options.Arguments = {Fixture, std::string(1, Mode), std::to_string(Truth)};
#ifdef NEVERD_PROCESS_FIXTURE_DIR
    auto Path =
        std::filesystem::path(NEVERD_PROCESS_FIXTURE_DIR) /
        (std::string(GetParam().ISA == GuestArchitecture::X64 ? "X64"
                                                              : "AArch64") +
         "-" + Fixture + "-" + Opt + ".elf");
#else
    std::filesystem::path Path;
#endif
    return llvm::cantFail(
        emulateProcess(Path, ProcessProfile::LinuxELF64, Options));
  }
};
TEST_P(LinuxPIDFDProcess, LocalDescriptorTransfersAndVersionedSignalScopes) {
  Options.LinuxSignals.emplace().InitialMask = 1u << 9;
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    const unsigned Release = K.Kernel == AndroidGKIKernel::Android16_6_12   ? 1
                             : K.Kernel == AndroidGKIKernel::Android17_6_18 ? 2
                                                                            : 0;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('s', Opt, Release);
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
}
TEST_P(LinuxPIDFDProcess, ForeignDescriptorsAndExplicitSiginfoStayUnsupported) {
  auto &Kernel = Options.LinuxKernel.emplace();
  Kernel.GKI = AndroidGKIKernel::Android16_6_12;
  Kernel.Tasks.emplace().emplace(2000, LinuxKernelTask{true});
  for (char Mode : {'x', 'y', 'i'}) {
    auto R = run(Mode, "O2");
    ASSERT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    EXPECT_NE(R.Diagnostic.find(Mode == 'i' ? "siginfo" : "local guest task"),
              std::string::npos);
  }
}
TEST(LinuxGuestPages, ChecksKernelAndDependentInputsTogether) {
  for (const char *Bad : {"0", "8192", "32768", "4294971392", "true", "null"}) {
    auto Parsed = processOptionsFromJSON(
        std::string(R"({"linux_kernel":{"page_size":)") + Bad + "}}");
    ASSERT_FALSE(bool(Parsed)) << Bad;
    llvm::consumeError(Parsed.takeError());
  }
  auto Valid = processOptionsFromJSON(
      R"({"linux_kernel":{"page_size":16384,"residency_observations":[{"address":65536,"pages":[1]}]}})");
  ASSERT_TRUE(bool(Valid)) << llvm::toString(Valid.takeError());
  ASSERT_TRUE(Valid->LinuxKernel);
  EXPECT_EQ(Valid->LinuxKernel->PageSize, 16384u);
  auto Invalid = processOptionsFromJSON(
      R"({"linux_kernel":{"residency_observations":[{"address":69632,"pages":[1]}],"page_size":65536}})");
  ASSERT_FALSE(bool(Invalid));
  llvm::consumeError(Invalid.takeError());
  ProcessOptions Options;
  preparePageWorkload(Options, 16384);
  EXPECT_FALSE(bool(validateKernelPageInputs(Options)));
  auto &Mapping =
      Options.LinuxFiles->Devices.at("/fixture/pages").ReadOnlyMappings[0];
  Mapping.Offset = 4096;
  EXPECT_EQ(llvm::toString(validateKernelPageInputs(Options)), DeviceOptions);
  Mapping.Offset = 16384;
  Mapping.Bytes.resize(4096);
  EXPECT_EQ(llvm::toString(validateKernelPageInputs(Options)), DeviceOptions);
  Mapping.Bytes.resize(16384);
  Options.Android.emplace().AuxiliaryVector =
      std::vector<AndroidAuxiliaryValue>{{6, 4096}};
  EXPECT_NE(llvm::toString(validateKernelPageInputs(Options)).find("AT_PAGESZ"),
            std::string::npos);
}

TEST_P(LinuxPIDFDProcess, RemapResizesAndRelocatesGuestPages) {
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && GetParam().ISA != GuestArchitecture::AArch64)
      continue;
    SCOPED_TRACE(Page);
    Options.LinuxKernel.emplace().PageSize = Page;
    for (auto Opt : {"O0", "O2"}) {
      auto R = run('r', Opt, 0, "remap");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
}

TEST_P(LinuxPIDFDProcess, GuestPageSizeReachesStackMappingsAndDescriptors) {
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && GetParam().ISA != GuestArchitecture::AArch64)
      continue;
    SCOPED_TRACE(Page);
    preparePageWorkload(Options, Page);
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('p', Opt, 0, "pages");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, Page / 1024) << Opt;
    }
  }
}

TEST_P(LinuxPIDFDProcess, StatxStatusAndAccessFollowGKI) {
  Options.LinuxFiles->Files["/fixture/data"] = {};
  Options.LinuxFiles->Metadata["/fixture/data"] = fileTestMetadata();
  for (auto [Release, Mode] : {std::pair{AndroidGKIKernel::Android12_5_10, 'o'},
                               {AndroidGKIKernel::Android16_6_12, 'n'},
                               {AndroidGKIKernel::Android17_6_18, 'f'}}) {
    Options.LinuxKernel.emplace().GKI = Release;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run(Mode, Opt, 0, "statx");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Mode << Opt;
    }
  }
}

TEST(LinuxSystemQueries, ChecksAllowedCPUsAgainstAffinityAndPlacement) {
  auto O = processOptionsFromJSON(AffinityObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  ASSERT_TRUE(O->LinuxKernel && O->LinuxKernel->CPU);
  auto &CPU = *O->LinuxKernel->CPU;
  ASSERT_EQ(CPU.AllowedCPUs.size(), 6u);
  EXPECT_EQ(CPU.AllowedCPUs.at(70), CPU.Node);
  auto Invalid = [](llvm::StringRef Field, llvm::StringRef Replacement) {
    std::string Input = AffinityObservations.str();
    auto Pos = Input.find(Field.str());
    ASSERT_NE(Pos, std::string::npos);
    Input.replace(Pos, Field.size(), Replacement.str());
    auto Parsed = processOptionsFromJSON(Input);
    ASSERT_FALSE(bool(Parsed)) << Input;
    llvm::consumeError(Parsed.takeError());
  };
  Invalid(R"("allowed_cpus")", R"("unknown")");
  Invalid(R"("allowed_cpus":[)", R"("allowed_cpus":[],"unknown":[)");
  Invalid(R"("cpu":7,)", "");
  Invalid(R"("cpu":7,)", R"("cpu":false,)");
  Invalid(R"("cpu":7,)", R"("cpu":71,)");
  Invalid(R"("cpu":7,)", R"("cpu":72,)");
  Invalid(R"("cpu":7,)", R"("cpu":7,"extra":7,)");
  Invalid(R"("cpu":1,)", R"("cpu":3,)");
  Invalid(R"("node":6)", R"("node":-1)");
  Invalid(R"("node":6)", R"("node":2147483648)");
  Invalid(R"("cpu":70,"node":5)", R"("cpu":70,"node":4)");
  Invalid(R"("online":19)", R"("online":5)");
  CPU.AllowedCPUs.erase(CPU.Current);
  EXPECT_EQ(llvm::toString(validateKernelOptions(*O->LinuxKernel)),
            KernelCPUInput);
  CPU.AllowedCPUs.clear();
  EXPECT_FALSE(bool(validateKernelOptions(*O->LinuxKernel)));
}

TEST(LinuxSystemQueries, RseqRequiresConsistentABIAndConcurrencyIDs) {
  auto O = processOptionsFromJSON(RseqObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  ASSERT_TRUE(O->LinuxKernel && O->LinuxKernel->Rseq);
  auto &K = *O->LinuxKernel;
  EXPECT_TRUE(K.Rseq->ABI == LinuxRseqABI::Extended && K.Rseq->ClearOnRegister);
  EXPECT_EQ(K.Rseq->MMCIDs.at(7), 3u);
  auto Invalid = [](llvm::StringRef Field, llvm::StringRef Replacement) {
    std::string Input = RseqObservations.str();
    auto Pos = Input.find(Field.str());
    ASSERT_NE(Pos, std::string::npos);
    Input.replace(Pos, Field.size(), Replacement.str());
    auto Parsed = processOptionsFromJSON(Input);
    ASSERT_FALSE(bool(Parsed)) << Input;
    llvm::consumeError(Parsed.takeError());
  };
  Invalid("extended", "cpu_id");
  Invalid("extended", "unknown");
  Invalid("true", "1");
  Invalid("mm_cids", "ids");
  Invalid(R"("mm_cid":3)", R"("mm_cid":72)");
  Invalid(R"("mm_cid":3)", R"("mm_cid":-1)");
  Invalid(R"({"cpu":7,"mm_cid":3},)", "");
  Invalid(R"({"cpu":7,"mm_cid":3})", R"({"cpu":8,"mm_cid":3})");
  Invalid(R"({"cpu":7,"mm_cid":3})", R"({"cpu":70,"mm_cid":3})");
  Invalid(R"("rseq":)", R"("unavailable_syscalls":["rseq"],"rseq":)");
  Invalid(R"("rseq":)", R"("gki":"android14-6.1","rseq":)");
  Invalid(R"("abi":"extended","clear_on_register":true)",
          R"("abi":"v2","clear_on_register":false)");
  Invalid(R"("rseq":{"abi":"extended")",
          R"("gki":"android16-6.12","rseq":{"abi":"v2")");
  auto &Android = O->Android.emplace();
  Android.AuxiliaryVector =
      std::vector<AndroidAuxiliaryValue>{{27, 28}, {28, 32}};
  EXPECT_FALSE(bool(validateKernelPageInputs(*O)));
  Android.AuxiliaryVector->at(1).Value = 64;
  EXPECT_EQ(llvm::toString(validateKernelPageInputs(*O)), KernelRseqInput);
  O->Android.reset();
  K.CPU->AllowedCPUs.clear();
  EXPECT_EQ(llvm::toString(validateKernelOptions(K)), KernelRseqInput);
  K.Rseq->MMCIDs.erase(7);
  EXPECT_FALSE(bool(validateKernelOptions(K)));
  K.CPU.reset();
  EXPECT_EQ(llvm::toString(validateKernelOptions(K)), KernelRseqInput);
  auto Legacy = processOptionsFromJSON(
      R"({"linux_kernel":{"gki":"android14-6.1","rseq":{"abi":"cpu_id","clear_on_register":false},)"
      R"("cpu":{"current":0,"node":0,"nr_cpu_ids":1,"mask_bytes":8,"configured":1,"online":1,"affinity":[0]}}})");
  ASSERT_TRUE(bool(Legacy)) << llvm::toString(Legacy.takeError());
  EXPECT_EQ(Legacy->LinuxKernel->Rseq->ABI, LinuxRseqABI::CPUId);
  EXPECT_FALSE(Legacy->LinuxKernel->Rseq->ClearOnRegister);
}

TEST(LinuxSystemQueries, ValidatesObservationShapeRangesAndRelationships) {
  auto O = processOptionsFromJSON(SystemObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  ASSERT_TRUE(O->LinuxKernel && O->LinuxKernel->CPU && O->LinuxKernel->Sysinfo);
  EXPECT_EQ(O->LinuxKernel->Sysinfo->Loads[2], UINT64_MAX);
  EXPECT_EQ(O->LinuxKernel->CPU->Affinity.size(), 8u);
  auto Invalid = [](llvm::StringRef Field, llvm::StringRef Replacement) {
    std::string Input = SystemObservations.str();
    auto Pos = Input.find(Field.str());
    ASSERT_NE(Pos, std::string::npos);
    Input.replace(Pos, Field.size(), Replacement.str());
    auto Parsed = processOptionsFromJSON(Input);
    ASSERT_FALSE(bool(Parsed)) << Input;
    llvm::consumeError(Parsed.takeError());
  };
  Invalid(R"("current":70)", R"("current":69)");
  Invalid(R"("node":5,)", "");
  Invalid(R"("node":5)", R"("node":4294967296)");
  Invalid(R"("nr_cpu_ids":72)", R"("nr_cpu_ids":8193)");
  Invalid(R"("mask_bytes":16)", R"("mask_bytes":8)");
  Invalid(R"("mask_bytes":16)", R"("mask_bytes":17)");
  Invalid(R"("configured":72)", R"("configured":73)");
  Invalid(R"("online":19)", R"("online":7)");
  Invalid("64,70]", "64,70,72]");
  Invalid("64,70]", "64,70,70]");
  Invalid("[0,1,7,8,31,63,64,70]", "[]");
  Invalid("4294967315", "-1");
  Invalid("65535,4294967424,", "65535,");
  Invalid("18446744073709551615", "18446744073709551616");
  Invalid("65530", "65536");
  Invalid(R"("mem_unit":4096)", R"("mem_unit":0)");
  Invalid(R"("mem_unit":4096)", R"("mem_unit":3)");
  Invalid(R"("mem_unit":4096)", R"("mem_unit":8192)");
  Invalid(R"("mem_unit":4096)", R"("mem_unit":4096,"unused":1)");
  Invalid("144470", "1048868");
  Invalid("9029", "79226");
  Invalid("290,", "4661,");
  O->LinuxKernel->CPU->Affinity.clear();
  EXPECT_EQ(llvm::toString(validateKernelOptions(*O->LinuxKernel)),
            KernelCPUInput);
  O->LinuxKernel->CPU.reset();
  O->LinuxKernel->Sysinfo->MemUnit = 0;
  EXPECT_EQ(llvm::toString(validateKernelOptions(*O->LinuxKernel)),
            KernelSysinfoInput);
}

TEST(LinuxTaskQueries, ValidateAccountingAndSchedulingInputs) {
  auto O = processOptionsFromJSON(TaskObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  ASSERT_TRUE(O->LinuxKernel && O->LinuxKernel->ResourceUsage &&
              O->LinuxPriority);
  auto &K = *O->LinuxKernel;
  EXPECT_EQ(K.Scheduling.size(), 3u);
  EXPECT_EQ(K.Scheduling.at(1000).RRIntervalNS, 0u);
  EXPECT_EQ(K.Scheduling.at(2000).RRIntervalNS, 1234567890u);
  EXPECT_FALSE(K.Scheduling.at(2001).RRIntervalNS);
  EXPECT_EQ(K.ResourceUsage->ElapsedTicks, 4294967299ULL);
  EXPECT_EQ(K.ResourceUsage->Threads.at(1000).UserNS, 1234567899u);

  auto Invalid = [](llvm::StringRef Field, llvm::StringRef Replacement) {
    std::string Input = TaskObservations.str();
    auto Pos = Input.find(Field.str());
    ASSERT_NE(Pos, std::string::npos);
    Input.replace(Pos, Field.size(), Replacement.str());
    auto Parsed = processOptionsFromJSON(Input);
    ASSERT_FALSE(bool(Parsed)) << Input;
    llvm::consumeError(Parsed.takeError());
  };
  Invalid("4294967299", "-1");
  Invalid("4294967299", "9223372036854775808");
  Invalid("2019999999", "null");
  Invalid("1234567890", "-1");
  Invalid("1234567890", "null");
  Invalid("1234567890", R"("18446744073709551616")");
  Invalid(R"("nvcsw":6,)", "");
  Invalid(R"("majflt":3)", R"("majflt":3,"unused":1)");
  Invalid(R"("maxrss_kib":8192)", R"("maxrss_kib":8193)");
  Invalid(R"("maxrss_kib":8192)", R"("maxrss_kib":4096)");
  Invalid(R"("id":1000,"user_ns")", R"("id":0,"user_ns")");
  Invalid(R"("policy":0)", R"("policy":4)");
  Invalid(R"("policy":0)", R"("policy":7)");
  Invalid(R"("priority":87)", R"("priority":100)");
  Invalid(R"("priority":87)", R"("priority":0)");
  Invalid(R"("priority":0)", R"("priority":1)");
  Invalid(R"("reset_on_fork":false)", R"("reset_on_fork":0)");
  Invalid(R"("id":2000,"policy")", R"("id":1000,"policy")");
  Invalid(R"("util_max":768)", R"("util_max":1025)");
  Invalid(R"("util_max":768)", R"("util_max":127)");
  Invalid(R"("deadline_flags":6)", R"("deadline_flags":7)");
  Invalid(R"("deadline_ns":3000)", R"("deadline_ns":4001)");
  Invalid(R"("runtime_ns":1000)", R"("runtime_ns":3001)");
  Invalid(R"("period_ns":4000)", R"("period_ns":0)");
  K.ResourceUsage->Threads[1001] = K.ResourceUsage->Threads.at(1000);
  EXPECT_EQ(llvm::toString(validateKernelTaskInputs(*O)), KernelUsageInput);
  K.ResourceUsage->Threads.erase(1001);
  K.Scheduling[1000].Policy = SchedExt;
  K.GKI = AndroidGKIKernel::Android16_6_12;
  EXPECT_EQ(llvm::toString(validateKernelOptions(K)), "");
  K.GKI = AndroidGKIKernel::Android15_6_6;
  EXPECT_EQ(llvm::toString(validateKernelOptions(K)), KernelSchedulingInput);
  K.Scheduling[1000].Policy = SchedNormal;
  K.Scheduling[3000] = {};
  EXPECT_EQ(llvm::toString(validateKernelTaskInputs(*O)),
            KernelSchedulingInput);
}

TEST_P(LinuxPIDFDProcess, GuestIDsUseOrdered32BitStores) {
  for (auto Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('u', Opt, 0, "task");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, GuestGroupsAndJobControlIDsUseProcObservations) {
  auto O = processOptionsFromJSON(GroupObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxFiles = O->LinuxFiles;
  for (auto Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('p', Opt, 0, "task");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, TaskIdentityAgreesWithLiveProcAndRobustHead) {
  Options.LinuxFiles->DynamicProc = LinuxProcOptions{"fixture", 12};
  for (auto Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('m', Opt, 0, "task");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, TaskQueriesShareCountersAndLiveNiceState) {
  auto O = processOptionsFromJSON(TaskObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  Options.LinuxPriority = O->LinuxPriority;
  const bool X64 = GetParam().ISA == GuestArchitecture::X64;
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && X64)
      continue;
    Options.LinuxKernel->PageSize = Page;
    for (const char *Opt : {"O0", "O2"}) {
      SCOPED_TRACE(Opt);
      SCOPED_TRACE(Page);
      auto Usage = run('r', Opt, 0, "task");
      ASSERT_EQ(Usage.Stop, ProcessStopReason::Exited) << Usage.Diagnostic;
      EXPECT_EQ(Usage.ExitStatus, 0u);
      ASSERT_EQ(Usage.Services.size(), 11u);
      EXPECT_EQ(Usage.Services[0].Number, X64 ? 98u : 165u);
      EXPECT_EQ(Usage.Services[7].Number, X64 ? 100u : 153u);
      EXPECT_EQ(Usage.Services[7].Result, 4294967299ULL);
      auto Sched = run('s', Opt, 0, "task");
      ASSERT_EQ(Sched.Stop, ProcessStopReason::Exited) << Sched.Diagnostic;
      EXPECT_EQ(Sched.ExitStatus, 0u);
      ASSERT_GE(Sched.Services.size(), 5u);
      EXPECT_EQ(Sched.Services[0].Number, X64 ? 145u : 120u);
      EXPECT_EQ(Sched.Services[1].Result, 0x40000002u);
      EXPECT_EQ(Sched.Services[3].Number, X64 ? 143u : 121u);
      auto RR = run('i', Opt, 0, "task");
      ASSERT_EQ(RR.Stop, ProcessStopReason::Exited) << RR.Diagnostic;
      EXPECT_EQ(RR.ExitStatus, 0u);
      ASSERT_EQ(RR.Services.size(), 6u);
      EXPECT_EQ(RR.Services.front().Number, X64 ? 148u : 127u);
      EXPECT_EQ(RR.Services[3].Result, uint64_t(-3));
      auto Bounds = run('b', Opt, 0, "task");
      ASSERT_EQ(Bounds.Stop, ProcessStopReason::Exited) << Bounds.Diagnostic;
      EXPECT_EQ(Bounds.ExitStatus, Page == 4096 ? 0u : 1u);
      EXPECT_EQ(Bounds.Services.front().Number, X64 ? 315u : 275u);
    }
  }
}

TEST_P(LinuxPIDFDProcess, TaskQueriesRejectMissingObservations) {
  auto Reject = [&](char Mode, const char *Why) {
    auto R = run(Mode, "O2", 0, "task");
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    EXPECT_EQ(R.Diagnostic, Why);
  };
  auto Invalid = run('n', "O2", 0, "task");
  ASSERT_EQ(Invalid.Stop, ProcessStopReason::Exited) << Invalid.Diagnostic;
  EXPECT_EQ(Invalid.ExitStatus, 0u);
  Reject('j', UsageObservation);
  Reject('t', TimesObservation);
  Reject('a', SchedulingObservation);
  auto &K = Options.LinuxKernel.emplace();
  K.ResourceUsage.emplace().ElapsedTicks = 4294967299ULL;
  auto T = run('t', "O2", 0, "task");
  ASSERT_EQ(T.Stop, ProcessStopReason::Exited) << T.Diagnostic;
  EXPECT_EQ(T.ExitStatus, 0u);
  Reject('c', TimesCounters);
  Reject('j', UsageObservation);
  K.Scheduling[1000] = {};
  Reject('z', SchedulingInterval);
  Reject('g', SchedulingAttributes);
  K.Scheduling[1000].Attributes.emplace();
  Reject('g', SchedulingNice);
}

TEST_P(LinuxPIDFDProcess, SchedYieldResumesTheOnlyTask) {
  for (const char *Opt : {"O0", "O2"}) {
    auto R = run('y', Opt, 0, "system");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
    ASSERT_EQ(R.Services.size(), 2u);
    EXPECT_EQ(R.Services.front().Number,
              GetParam().ISA == GuestArchitecture::X64 ? 24u : 124u);
    EXPECT_EQ(R.Services.front().Result, 0u);
  }
}

TEST(LinuxExtendedAttributes, JSONRequiresIndependentExplicitObservations) {
  auto Parse = [](llvm::StringRef Value) {
    return processOptionsFromJSON(
        std::string(
            R"({"linux_files":{"files":[{"path":"/file","bytes_hex":"","extended_attributes":)") +
        Value.str() + "}]}}");
  };
  for (
      const char *Value :
      {"null", "{}", "[]", R"({"queries":[]})",
       R"({"queries":[{"name":"user.a","bytes_hex":"ff","errno":1}]})",
       R"({"queries":[{"name":"user.a","bytes_hex":"0"}]})",
       R"({"queries":[{"name":"user.a","bytes_hex":"zz"}]})",
       R"({"queries":[{"name":"user.a","errno":0}]})",
       R"({"queries":[{"name":"user.a","errno":-1}]})",
       R"({"queries":[{"name":"user.a","errno":1},{"name":"user.a","errno":1}]})",
       R"({"queries":[{"name":"","bytes_hex":""}]})",
       R"({"queries":[{"name":"user.a\u0000b","bytes_hex":""}]})",
       R"({"list":[""]})", R"({"list":["user.a","user.a"]})",
       R"({"list":["a"],"list_errno":95})", R"({"list_errno":4096})",
       R"({"list":false})", R"({"list":[],"extra":[]})"}) {
    auto O = Parse(Value);
    ASSERT_FALSE(bool(O)) << Value;
    llvm::consumeError(O.takeError());
  }
  for (const char *Value :
       {R"({"list":[]})", R"({"list_errno":95})",
        R"({"queries":[{"name":"user.a","errno":4095}]})"}) {
    auto O = Parse(Value);
    ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
    EXPECT_TRUE(O->LinuxFiles->ExtendedAttributes.contains("/file"));
  }
}

TEST(LinuxExtendedAttributes, PayloadAllowanceKeepsTheMetadataLimit) {
  // Each name takes 255 bytes and the guest list adds one NUL.
  std::string List;
  for (unsigned I = 0; I != 256; ++I) {
    if (I)
      List += ',';
    List += '"' + std::string(251, 'n') + std::to_string(1000 + I) + '"';
  }
  const std::string Hex(2 * 65536, 'f');
  auto Request = [&](const std::string &ExtraValue,
                     const std::string &ExtraName) {
    return std::string(
               R"({"linux_files":{"files":[{"path":"/file","bytes_hex":"","extended_attributes":{"queries":[{"name":"user.a","bytes_hex":")") +
           Hex + ExtraValue + R"("}],"list":[)" + List + ExtraName + "]} }]}}";
  };
  std::string Text = Request("", "");
  const size_t Limit = process_report::JSONMetadataLimit + Hex.size() +
                       llvm::StringRef("user.a").size() + 256 * 255;
  ASSERT_LT(Text.size(), Limit);
  Text.resize(Limit, ' ');
  auto O = processOptionsFromJSON(Text);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  const auto &A = O->LinuxFiles->ExtendedAttributes.at("/file");
  EXPECT_EQ(std::get<std::vector<uint8_t>>(A.Queries.at("user.a")).size(),
            65536u);
  EXPECT_EQ(std::get<std::vector<std::string>>(A.List).size(), 256u);
  auto TooLarge = processOptionsFromJSON(Text + " ");
  ASSERT_FALSE(bool(TooLarge));
  EXPECT_EQ(llvm::toString(TooLarge.takeError()), process_report::TooLarge);
  for (const auto &Bad : {Request("00", ""), Request("", R"(,"x")")}) {
    auto Rejected = processOptionsFromJSON(Bad);
    ASSERT_FALSE(bool(Rejected));
    llvm::consumeError(Rejected.takeError());
  }
}

TEST_P(LinuxPIDFDProcess, ExtendedAttributeResultsRespectSizeAndCursor) {
  auto O = processOptionsFromJSON(XAttrObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  Options.LinuxFiles = O->LinuxFiles;
  const bool X64 = GetParam().ISA == GuestArchitecture::X64;
  for (auto Order : {LinuxXAttrQueryImport::TargetBeforeName,
                     LinuxXAttrQueryImport::NameBeforeTarget}) {
    Options.LinuxKernel->XAttrQueryImport = Order;
    for (const char *Opt : {"O0", "O2"}) {
      SCOPED_TRACE(Opt);
      auto R = run('q', Opt, 0, "xattrs");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      ASSERT_EQ(R.ExitStatus, 0u);
      ASSERT_GT(R.Services.size(), 8u);
      EXPECT_EQ(R.Services[2].Number, X64 ? 191u : 8u);
      EXPECT_EQ(R.Services[2].Result, 3u);
      EXPECT_EQ(R.Services[8].Number, X64 ? 194u : 11u);
      EXPECT_EQ(R.Services[8].Result, 22u);
    }
    auto Unknown = run('u', "O2", 0, "xattrs");
    EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService);
    EXPECT_EQ(Unknown.Diagnostic, XAttrObservation);
  }
  Options.LinuxKernel.reset();
  auto &A = Options.LinuxFiles->ExtendedAttributes.at("/fixture/attrs");
  A.List = std::vector<std::string>{};
  auto Empty = run('l', "O0", 0, "xattrs");
  ASSERT_EQ(Empty.Stop, ProcessStopReason::Exited) << Empty.Diagnostic;
  EXPECT_EQ(Empty.ExitStatus, 0u);
  A.List = 95u;
  auto Denied = run('e', "O2", 0, "xattrs");
  ASSERT_EQ(Denied.Stop, ProcessStopReason::Exited) << Denied.Diagnostic;
  EXPECT_EQ(Denied.ExitStatus, 0u);
  A.List = std::monostate{};
  auto Omitted = run('l', "O2", 0, "xattrs");
  EXPECT_EQ(Omitted.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(Omitted.Diagnostic, XAttrObservation);
}

TEST_P(LinuxPIDFDProcess, PositionedFileIOPreservesSharedCursors) {
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/positioned"] = {'a', 'b', 'c'};
  Options.LinuxFiles->WriteLimits["/fixture/positioned"] = 32;
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('x', Opt, 0, "positioned");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, SyncModesSurviveOpenAndVectorIO) {
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/truncate"] = {'a', 'b', 'c'};
  Options.LinuxFiles->WriteLimits["/fixture/truncate"] = 7;
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('d', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, SyncPreservesBytesAndReturnsRawErrno) {
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/truncate"] = {'a', 'b', 'c'};
  Options.LinuxFiles->WriteLimits["/fixture/truncate"] = 7;
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('f', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, TruncatePreservesCursorsAndDiscardsBytes) {
  Options.LinuxFiles->DescriptorLimit = 16;
  Options.LinuxFiles->Files["/fixture/truncate"] = {'a', 'b', 'c',
                                                    'd', 'e', 'f'};
  Options.LinuxFiles->WriteLimits["/fixture/truncate"] = 7;
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('x', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, CreationQueryTracksWhichOpenCreatedTheFile) {
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    const bool Available = K.Kernel == AndroidGKIKernel::Android16_6_12 ||
                           K.Kernel == AndroidGKIKernel::Android17_6_18;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('q', Opt, Available, "truncate");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
  Options.LinuxKernel.reset();
  auto Unknown = run('q', "O2", 0, "truncate");
  EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_NE(Unknown.Diagnostic.find("F_CREATED_QUERY"), std::string::npos);
}

TEST_P(LinuxPIDFDProcess, MemFDSealsAndAllocationFollowTheGuestPage) {
  Options.LinuxFiles.emplace().MemFD = LinuxMemFDOptions{7, 131072, 3};
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && GetParam().ISA != GuestArchitecture::AArch64)
      continue;
    Options.LinuxKernel.emplace().PageSize = Page;
    for (auto K :
         {AndroidGKIKernel::Android14_6_1, AndroidGKIKernel::Android15_6_6}) {
      Options.LinuxKernel->GKI = K;
      for (const char *Opt : {"O0", "O2"}) {
        SCOPED_TRACE(Page);
        SCOPED_TRACE(Opt);
        auto R = run(K == AndroidGKIKernel::Android15_6_6 ? 'M' : 'm', Opt, 0,
                     "truncate");
        ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
        EXPECT_EQ(R.ExitStatus, 0u);
      }
    }
  }
}

TEST_P(LinuxPIDFDProcess, OpenAt2UsesTheGuestRootAndStrictArguments) {
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->SymbolicLinks["/fixture/link"] = {'d', 'a', 't', 'a'};
  for (auto K :
       {AndroidGKIKernel::Android12_5_10, AndroidGKIKernel::Android17_6_18}) {
    Options.LinuxKernel.emplace().GKI = K;
    for (const char *Opt : {"O0", "O2"}) {
      SCOPED_TRACE(Opt);
      auto R = run(K == AndroidGKIKernel::Android17_6_18 ? 'H' : 'h', Opt, 0,
                   "truncate");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  }
}

TEST_P(LinuxPIDFDProcess, OrdinaryOpenFlagsPreserveLookupErrors) {
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->SymbolicLinks["/fixture/link"] = {'d', 'a', 't', 'a'};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('o', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, PathDescriptorsRetainNamesAndSkipDataOperations) {
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->SymbolicLinks["/fixture/link"] = {'d', 'a', 't', 'a'};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('p', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, FallocateTracksReservationsAndHolePunches) {
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->WriteLimits["/fixture/data"] = 16384;
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('a', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, ExtentSeeksFollowTrackedPages) {
  Options.LinuxFiles = fileWriteTestInput();
  Options.LinuxFiles->WriteLimits["/fixture/data"] = 16384;
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('s', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, FileTransfersRespectOffsetsAndOpenDescriptions) {
  Options.LinuxFiles = fileReplacementTestInput();
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('c', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, RenameAt2MovesBothNamesAndRetainsTheReplacedInode) {
  Options.LinuxFiles = fileReplacementTestInput();
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('r', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, UnlinkLeavesOldDescriptorsIndependentOfNameReuse) {
  Options.LinuxFiles = fileCreationTestInput();
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    auto R = run('u', Opt, 0, "truncate");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, ResourceAndPolicyQueriesUseTheLP64ABI) {
  Options.StackSize = 524288;
  Options.LinuxFiles->DescriptorLimit = 19;
  const bool X64 = GetParam().ISA == GuestArchitecture::X64;
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    Options.LinuxKernel.reset();
    auto Limits = run('l', Opt, 0, "system");
    ASSERT_EQ(Limits.Stop, ProcessStopReason::Exited) << Limits.Diagnostic;
    ASSERT_EQ(Limits.ExitStatus, 0u);
    ASSERT_EQ(Limits.Services.size(), 10u);
    EXPECT_EQ(Limits.Services[0].Number, X64 ? 97u : 163u);
    EXPECT_EQ(Limits.Services[2].Number, X64 ? 302u : 261u);
    EXPECT_EQ(Limits.Services[4].Result, uint64_t(0) - 22);
    EXPECT_EQ(Limits.Services[6].Result, uint64_t(0) - 14);
    EXPECT_EQ(Limits.Services[8].Result, uint64_t(0) - 3);

    auto Common = run('p', Opt, 0, "system");
    ASSERT_EQ(Common.Stop, ProcessStopReason::Exited) << Common.Diagnostic;
    ASSERT_EQ(Common.ExitStatus, 0u);
    ASSERT_EQ(Common.Services.size(), 19u);
    EXPECT_EQ(Common.Services[0].Number, X64 ? 147u : 126u);
    EXPECT_EQ(Common.Services[1].Number, X64 ? 146u : 125u);
    EXPECT_EQ(Common.Services[2].Result, 1u);
    EXPECT_EQ(Common.Services[3].Result, 99u);
    for (char Mode : {'e', 'u', 'w'}) {
      SCOPED_TRACE(Mode);
      auto R = run(Mode, Opt, 0, "system");
      EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
      if (Mode == 'e')
        EXPECT_EQ(R.Diagnostic, SchedExtObservation);
      if (Mode == 'w')
        EXPECT_EQ(R.Diagnostic, ResourceLimitWrite);
    }
    for (const auto &K : Kernels) {
      SCOPED_TRACE(K.Label);
      Options.LinuxKernel.emplace().GKI = K.Kernel;
      const bool Ext = K.Kernel == AndroidGKIKernel::Android16_6_12 ||
                       K.Kernel == AndroidGKIKernel::Android17_6_18;
      auto R = run(Ext ? 'e' : 'o', Opt, 0, "system");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  }
}

TEST_P(LinuxPIDFDProcess, AffinityChangesRespectCPUSetsAndUserCopyOrder) {
  auto O = processOptionsFromJSON(AffinityObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && GetParam().ISA != GuestArchitecture::AArch64)
      continue;
    SCOPED_TRACE(Page);
    Options.LinuxKernel->PageSize = Page;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('a', Opt, 0, "system");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
  auto Unsupported = [&](char Mode, const char *Why) {
    auto R = run(Mode, "O2", 0, "system");
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    EXPECT_EQ(R.Diagnostic, Why);
  };
  Unsupported('i', AffinityTarget);
  Options.LinuxKernel->Scheduling[ThreadID].Policy = SchedDeadline;
  Unsupported('b', AffinityDeadline);
  Options.LinuxKernel->Scheduling.clear();
  Options.LinuxKernel->CPU->AllowedCPUs.clear();
  Unsupported('b', AffinityObservation);
  Options.LinuxKernel->CPU.reset();
  Unsupported('b', CPUObservation);
}

TEST_P(LinuxPIDFDProcess, RseqWritesOnlySelectedFieldsAcrossGKIBranches) {
  auto O = processOptionsFromJSON(RseqObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel = O->LinuxKernel;
    auto &Guest = *Options.LinuxKernel;
    Guest.GKI = K.Kernel;
    bool Extended = K.Kernel == AndroidGKIKernel::Android15_6_6 ||
                    K.Kernel == AndroidGKIKernel::Android16_6_12 ||
                    K.Kernel == AndroidGKIKernel::Android17_6_18;
    if (!Extended) {
      Guest.Rseq->ABI = LinuxRseqABI::CPUId;
      Guest.Rseq->MMCIDs.clear();
    }
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run(Extended ? 'e' : 'l', Opt, 0, "rseq");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
    Guest.Rseq.reset();
    Guest.UnavailableSyscalls.insert(LinuxUnavailableSyscall::Rseq);
    auto N = run('n', "O2", 0, "rseq");
    ASSERT_EQ(N.Stop, ProcessStopReason::Exited) << N.Diagnostic;
    EXPECT_EQ(N.ExitStatus, 0u);
  }
}

TEST_P(LinuxPIDFDProcess, RseqRegistrationAndReturnFaultsAreDistinct) {
  auto O = processOptionsFromJSON(RseqObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  auto Probe = [&](char Mode, const char *Stop = nullptr) {
    SCOPED_TRACE(Mode);
    auto R = run(Mode, "O2", 0, "rseq");
    if (Stop) {
      EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
      EXPECT_EQ(R.Diagnostic, Stop);
    } else {
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  };
  Probe('c');
  Probe('f');
  Probe('w', RseqDelivery);
  Probe('a', RseqActive);
  Options.LinuxKernel->Rseq->ClearOnRegister = false;
  Probe('d', RseqActive);
  Probe('z');
  Options.LinuxKernel->Rseq->ABI = LinuxRseqABI::V2;
  Options.LinuxKernel->Rseq->ClearOnRegister = true;
  Probe('v');
}

TEST_P(LinuxPIDFDProcess, SystemQueriesPreserveGuestLayoutAndErrno) {
  auto O = processOptionsFromJSON(SystemObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  for (uint32_t Page : {4096u, 16384u, 65536u}) {
    if (Page != 4096 && GetParam().ISA != GuestArchitecture::AArch64)
      continue;
    SCOPED_TRACE(Page);
    Options.LinuxKernel->PageSize = Page;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('x', Opt, 0, "system");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
}

TEST_P(LinuxPIDFDProcess, SystemQueriesRejectUnobservedState) {
  for (char Mode : {'s', 'c', 'm'}) {
    auto R = run(Mode, "O2", 0, "system");
    EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService) << R.Diagnostic;
    EXPECT_EQ(R.Diagnostic, Mode == 's' ? SysinfoObservation : CPUObservation);
  }
  auto N = run('n', "O2", 0, "system");
  ASSERT_EQ(N.Stop, ProcessStopReason::Exited) << N.Diagnostic;
  EXPECT_EQ(N.ExitStatus, 0u);
  auto O = processOptionsFromJSON(SystemObservations);
  ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
  Options.LinuxKernel = O->LinuxKernel;
  auto F = run('f', "O2", 0, "system");
  EXPECT_EQ(F.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(F.Diagnostic, AffinityTarget);
}

TEST_P(LinuxPIDFDProcess, DescriptorRangeAndEpollTimespecFollowGKI) {
  auto &Time = Options.LinuxTime.emplace();
  Time.AdvanceOnIdle = true;
  Time.Clocks[1] = {100, 0};
  for (bool Old : {true, false}) {
    Options.LinuxKernel.emplace().GKI = Old ? AndroidGKIKernel::Android12_5_10
                                            : AndroidGKIKernel::Android14_5_15;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run(Old ? 'o' : 'n', Opt, 0, "range");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
}

TEST_P(LinuxPIDFDProcess, PipePagesPacketsAndDescriptorRollback) {
  for (const char *Opt : {"O0", "O2"}) {
    auto R = run('g', Opt, 0, "pipe");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u) << Opt;
  }
}
TEST_P(LinuxPIDFDProcess, BrokenPipeUsesTheGuestWritersSignalDisposition) {
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android16_6_12;
  auto Unknown = run('b', "O0", 0, "pipe");
  EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService);
  auto &S = Options.LinuxSignals.emplace();
  for (const char *Opt : {"O0", "O2"}) {
    S.InitialMask = 0;
    S.Actions[13].Handler = 0;
    auto Terminated = run('b', Opt, 0, "pipe");
    ASSERT_EQ(Terminated.Stop, ProcessStopReason::Signaled)
        << Terminated.Diagnostic;
    EXPECT_EQ(Terminated.TerminationSignal, 13);
    S.Actions[13].Handler = 1;
    auto Ignored = run('b', Opt, 0, "pipe");
    ASSERT_EQ(Ignored.Stop, ProcessStopReason::Exited) << Ignored.Diagnostic;
    EXPECT_EQ(Ignored.ExitStatus, 0u);
    S.InitialMask = 1u << 12;
    S.Actions[13].Handler = 0;
    auto Masked = run('b', Opt, 0, "pipe");
    ASSERT_EQ(Masked.Stop, ProcessStopReason::Exited) << Masked.Diagnostic;
    EXPECT_EQ(Masked.ExitStatus, 0u);
  }
}
TEST_P(LinuxPIDFDProcess, FutexRequeueAndWakeOpPreserveLinuxErrorOrder) {
  for (const char *Opt : {"O0", "O2"}) {
    auto R = run('g', Opt, 0, "futex");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u) << Opt;
  }
}
TEST_P(LinuxPIDFDProcess, FutexWaitVectorAndSeparateCallsFollowGKIReleases) {
  Options.LinuxTime.emplace().Clocks[1] = {100, 0};
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    unsigned Release = 0;
    if (K.Kernel == AndroidGKIKernel::Android14_6_1 ||
        K.Kernel == AndroidGKIKernel::Android15_6_6)
      Release = 1;
    if (K.Kernel == AndroidGKIKernel::Android16_6_12 ||
        K.Kernel == AndroidGKIKernel::Android17_6_18)
      Release = 2;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('v', Opt, Release, "futex");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
  Options.LinuxKernel->GKI = AndroidGKIKernel::Android17_6_18;
  auto Placement = run('p', "O2", 2, "futex");
  EXPECT_EQ(Placement.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(Placement.Diagnostic, FutexPlacementUnsupported);
}
TEST_P(LinuxPIDFDProcess, ReadVPreservesRecordsAndSharedFilePositions) {
  Options.LinuxFiles->StandardInput = std::vector<uint8_t>{0x33, 0x44};
  Options.LinuxFiles->DynamicProc = LinuxProcOptions{"fixture", 12};
  for (const char *Opt : {"O0", "O2"}) {
    SCOPED_TRACE(Opt);
    for (char Mode : {'g', 'f'}) {
      SCOPED_TRACE(Mode);
      auto R = run(Mode, Opt, 0, "vectors");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  }
}

TEST_P(LinuxPIDFDProcess, ReadVTimerDeliveryFollowsEachKernelRelease) {
  Options.LinuxTime.emplace().AdvanceOnIdle = true;
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    const bool Iter = K.Kernel == AndroidGKIKernel::Android16_6_12 ||
                      K.Kernel == AndroidGKIKernel::Android17_6_18;
    for (const char *Opt : {"O0", "O2"}) {
      SCOPED_TRACE(Opt);
      auto R = run('v', Opt, Iter, "timerfd");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  }
}
TEST_P(LinuxPIDFDProcess, TimerFDUsesElapsedTimeAndAnExplicitAbsoluteEpoch) {
  Options.LinuxTime.emplace().AdvanceOnIdle = true;
  for (const char *Opt : {"O0", "O2"}) {
    auto R = run('g', Opt, 0, "timerfd");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u) << Opt;
  }
  auto Unknown = run('t', "O2", 0, "timerfd");
  EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService);
  Options.LinuxTime->Clocks[1] = {100, 0};
  for (const char *Opt : {"O0", "O2"}) {
    auto R = run('t', Opt, 0, "timerfd");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u) << Opt;
  }
}
TEST_P(LinuxPIDFDProcess, EventFDSharedCounterAndFaultOrder) {
  for (const char *Opt : {"O0", "O2"}) {
    auto R = run('g', Opt, 0, "eventfd");
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u) << Opt;
  }
  auto Unknown = run('w', "O2", 0, "eventfd");
  EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_NE(Unknown.Diagnostic.find("eventfd_exact_write"), std::string::npos);
  Options.LinuxFiles.reset();
  auto Missing = run('g', "O0", 0, "eventfd");
  EXPECT_EQ(Missing.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(Missing.Diagnostic, FileInputsMissing);
}
TEST_P(LinuxPIDFDProcess, DescriptorAndSharedFlagsWithReleaseSpecificQuery) {
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    bool Query = K.Kernel == AndroidGKIKernel::Android16_6_12 ||
                 K.Kernel == AndroidGKIKernel::Android17_6_18;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('f', Opt, Query, "eventfd");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u) << Opt;
    }
  }
  Options.LinuxKernel.reset();
  auto Unknown = run('f', "O0", 0, "eventfd");
  EXPECT_EQ(Unknown.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_NE(Unknown.Diagnostic.find("F_DUPFD_QUERY"), std::string::npos);
}
TEST_P(LinuxPIDFDProcess, EventFDWriteLengthUsesSelectedObservation) {
  auto Check = [&](bool Exact) {
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('w', Opt, Exact, "eventfd");
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  };
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    Check(K.Kernel == AndroidGKIKernel::Android16_6_12 ||
          K.Kernel == AndroidGKIKernel::Android17_6_18);
  }
  for (bool Exact : {false, true}) {
    auto Parsed = processOptionsFromJSON(
        Exact ? R"({"linux_kernel":{"eventfd_exact_write":true}})"
              : R"({"linux_kernel":{"eventfd_exact_write":false}})");
    ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
    Options.LinuxKernel = Parsed->LinuxKernel;
    Check(Exact);
  }
}
TEST(LinuxEventFD, RejectsAmbiguousOrMistypedWriteRule) {
  for (
      const auto *JSON :
      {R"({"linux_kernel":{"eventfd_exact_write":1}})",
       R"({"linux_kernel":{"eventfd_exact_write":null}})",
       R"({"linux_kernel":{"gki":"android12-5.10","eventfd_exact_write":false}})",
       R"({"linux_kernel":{"eventfd_exact_write":true,"gki":"android16-6.12"}})"}) {
    auto O = processOptionsFromJSON(JSON);
    ASSERT_FALSE(bool(O)) << JSON;
    llvm::consumeError(O.takeError());
  }
}
TEST_P(LinuxPIDFDProcess,
       EveryReleasedKernelSharesDescriptorOwnershipAndErrors) {
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('l', Opt,
                   K.Kernel == AndroidGKIKernel::Android16_6_12 ||
                       K.Kernel == AndroidGKIKernel::Android17_6_18);
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      ASSERT_EQ(R.ExitStatus, 0u);
    }
  }
}
TEST_P(LinuxPIDFDProcess, ThreadFlagAndDescriptorLimitsFollowSelectedKernel) {
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    for (const char *Opt : {"O0", "O2"}) {
      Options.LinuxFiles->DescriptorLimit = 5;
      auto T = run('t', Opt, K.ThreadFlag);
      ASSERT_EQ(T.Stop, ProcessStopReason::Exited) << T.Diagnostic;
      EXPECT_EQ(T.ExitStatus, 0u);
      Options.LinuxFiles->DescriptorLimit = 3;
      auto D = run('d', Opt);
      ASSERT_EQ(D.Stop, ProcessStopReason::Exited) << D.Diagnostic;
      EXPECT_EQ(D.ExitStatus, 0u);
    }
  }
}
TEST_P(LinuxPIDFDProcess, VectorImportPreservesReleasedKernelErrorOrder) {
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    Options.LinuxKernel.emplace().GKI = K.Kernel;
    for (const char *Opt : {"O0", "O2"}) {
      SCOPED_TRACE(Opt);
      const bool ModeFirst = K.Kernel == AndroidGKIKernel::Android16_6_12 ||
                             K.Kernel == AndroidGKIKernel::Android17_6_18;
      auto V = run('v', Opt, K.SingleBuffer | (ModeFirst ? 2u : 0u));
      ASSERT_EQ(V.Stop, ProcessStopReason::Exited) << V.Diagnostic;
      EXPECT_EQ(V.ExitStatus, 0u);
      EXPECT_TRUE(V.StandardOutput.empty());
      EXPECT_TRUE(V.StandardError.empty());

      Options.OutputLimit = 1;
      auto B = run('b', Opt);
      if (K.SingleBuffer)
        EXPECT_EQ(B.Stop, ProcessStopReason::OutputLimit) << B.Diagnostic;
      else {
        ASSERT_EQ(B.Stop, ProcessStopReason::Exited) << B.Diagnostic;
        EXPECT_EQ(B.ExitStatus, 0u);
      }
      EXPECT_TRUE(B.StandardOutput.empty());
      EXPECT_TRUE(B.StandardError.empty());
      Options.OutputLimit = 1024;
    }
  }
  // Missing kernel selection retains the established single-buffer policy.
  Options.LinuxKernel.reset();
  Options.OutputLimit = 1;
  EXPECT_EQ(run('b', "O2").Stop, ProcessStopReason::OutputLimit);
}
TEST_P(LinuxPIDFDProcess, UnknownTargetsAndMissingObservationsStayUnsupported) {
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android17_6_18;
  auto U = run('u', "O2");
  EXPECT_EQ(U.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(U.Diagnostic, PidFDTargetMissing);
  Options.LinuxFiles.reset();
  auto F = run('m', "O2");
  EXPECT_EQ(F.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(F.Diagnostic, FileInputsMissing);
  Options.LinuxFiles.emplace();
  Options.LinuxKernel.reset();
  auto K = run('m', "O2");
  EXPECT_EQ(K.Stop, ProcessStopReason::UnsupportedService);
  ASSERT_FALSE(K.Services.empty());
  EXPECT_FALSE(K.Services.back().Result);
}
TEST_P(LinuxPIDFDProcess, ClosedTaskCatalogueRetainsLookupAndReservationOrder) {
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    auto &Kernel = Options.LinuxKernel.emplace();
    Kernel.GKI = K.Kernel;
    Kernel.Tasks.emplace().emplace(2000, LinuxKernelTask{true});
    Kernel.Tasks->emplace(3000, LinuxKernelTask{false});
    for (const char *Opt : {"O0", "O2"}) {
      auto R =
          run('c', Opt, uint32_t(K.ThreadFlag) | (K.NonLeader == 2 ? 2 : 0));
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
      EXPECT_TRUE(R.StandardOutput.empty());
      EXPECT_TRUE(R.StandardError.empty());
      // An explicitly empty catalogue still includes the running group leader.
      Kernel.Tasks->clear();
      R = run('e', Opt);
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
      Kernel.Tasks->emplace(2000, LinuxKernelTask{true});
      Kernel.Tasks->emplace(3000, LinuxKernelTask{false});
    }
  }
}
TEST(LinuxPIDFD, ClosedTaskCatalogueInputsRejectAmbiguityBeforeLoading) {
  auto Good = processOptionsFromJSON(
      R"({"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true},{"id":3000,"group_leader":false}]}})");
  ASSERT_TRUE(bool(Good)) << llvm::toString(Good.takeError());
  ASSERT_TRUE(Good->LinuxKernel->Tasks);
  EXPECT_TRUE(Good->LinuxKernel->Tasks->at(2000).GroupLeader);
  EXPECT_FALSE(Good->LinuxKernel->Tasks->at(3000).GroupLeader);
  auto Empty = processOptionsFromJSON(
      R"({"linux_kernel":{"gki":"android12-5.10","tasks":[]}})");
  ASSERT_TRUE(bool(Empty)) << llvm::toString(Empty.takeError());
  ASSERT_TRUE(Empty->LinuxKernel->Tasks);
  EXPECT_TRUE(Empty->LinuxKernel->Tasks->empty());
  for (const char *Tasks :
       {"null", "{}", R"([{"id":1}])", R"([{"group_leader":true}])",
        R"([{"id":0,"group_leader":true}])",
        R"([{"id":-1,"group_leader":true}])",
        R"([{"id":2147483648,"group_leader":true}])",
        R"([{"id":1000,"group_leader":false}])",
        R"([{"id":1,"group_leader":0}])",
        R"([{"id":1,"group_leader":true,"extra":0}])",
        R"([{"id":1,"group_leader":true},{"id":1,"group_leader":false}])"}) {
    auto Bad = processOptionsFromJSON(
        std::string(
            "{\"linux_kernel\":{\"gki\":\"android17-6.18\",\"tasks\":") +
        Tasks + "}}");
    EXPECT_FALSE(bool(Bad)) << Tasks;
    if (!Bad)
      llvm::consumeError(Bad.takeError());
  }
  auto WithoutGKI = processOptionsFromJSON(R"({"linux_kernel":{"tasks":[]}})");
  ASSERT_TRUE(bool(WithoutGKI)) << llvm::toString(WithoutGKI.takeError());
  EXPECT_FALSE(WithoutGKI->LinuxKernel->GKI);
  ASSERT_TRUE(WithoutGKI->LinuxKernel->Tasks);
  EXPECT_TRUE(WithoutGKI->LinuxKernel->Tasks->empty());
  ProcessOptions O;
  auto &K = O.LinuxKernel.emplace();
  K.GKI = AndroidGKIKernel::Android17_6_18;
  K.Tasks.emplace().emplace(1000, LinuxKernelTask{false});
  auto Bad = emulateProcess("missing.elf", ProcessProfile::LinuxELF64, O);
  ASSERT_FALSE(bool(Bad));
  EXPECT_EQ(llvm::toString(Bad.takeError()), KernelOptions);
  K.Tasks->clear();
  for (uint32_t I = 1; I <= 4097; ++I)
    K.Tasks->emplace(I, LinuxKernelTask{true});
  Bad = emulateProcess("missing.elf", ProcessProfile::LinuxELF64, O);
  ASSERT_FALSE(bool(Bad));
  EXPECT_EQ(llvm::toString(Bad.takeError()), KernelOptions);
  K.Tasks->clear();
  O.LinuxPriority.emplace().Tasks.emplace(2000, 0);
  Bad = emulateProcess("missing.elf", ProcessProfile::LinuxELF64, O);
  ASSERT_FALSE(bool(Bad));
  EXPECT_EQ(llvm::toString(Bad.takeError()), KernelOptions);
  O.LinuxPriority.reset();
  O.Android.emplace().ThreadLimit = 2;
  K.Tasks->emplace(1001, LinuxKernelTask{true});
  Bad = emulateProcess("missing.elf", ProcessProfile::AndroidNativeAArch64, O);
  ASSERT_FALSE(bool(Bad));
  EXPECT_EQ(llvm::toString(Bad.takeError()), KernelOptions);
}
TEST(LinuxPIDFD, IndependentTaskCatalogueRetainsTypedAndWireValidation) {
  for (const char *Tasks :
       {"null", "{}", R"([{"id":0,"group_leader":true}])",
        R"([{"id":2147483648,"group_leader":true}])",
        R"([{"id":1000,"group_leader":false}])",
        R"([{"id":1,"group_leader":0}])",
        R"([{"id":1,"group_leader":true,"extra":0}])",
        R"([{"id":1,"group_leader":true},{"id":1,"group_leader":false}])"}) {
    auto Bad = processOptionsFromJSON(
        std::string("{\"linux_kernel\":{\"tasks\":") + Tasks + "}}");
    EXPECT_FALSE(bool(Bad)) << Tasks;
    if (!Bad)
      llvm::consumeError(Bad.takeError());
  }
  LinuxKernelOptions Kernel;
  Kernel.Tasks.emplace();
  for (uint32_t I = 0; I != KernelTaskLimit; ++I)
    Kernel.Tasks->emplace(I + 1, LinuxKernelTask{true});
  ASSERT_FALSE(bool(validateKernelOptions(Kernel)));
  Kernel.Tasks->emplace(KernelTaskLimit + 1, LinuxKernelTask{true});
  auto TooMany = validateKernelOptions(Kernel);
  ASSERT_TRUE(bool(TooMany));
  EXPECT_EQ(llvm::toString(std::move(TooMany)), KernelOptions);

  ProcessOptions Options;
  Options.Android.emplace().ThreadLimit = 3;
  auto &Tasks = Options.LinuxKernel.emplace().Tasks.emplace();
  Tasks.emplace(ThreadID + 1, LinuxKernelTask{true});
  auto Collision = validateKernelTaskInputs(Options);
  ASSERT_TRUE(bool(Collision));
  EXPECT_EQ(llvm::toString(std::move(Collision)), KernelOptions);
  Tasks.clear();
  Options.LinuxPriority.emplace().Tasks.emplace(2000, 0);
  auto Missing = validateKernelTaskInputs(Options);
  ASSERT_TRUE(bool(Missing));
  EXPECT_EQ(llvm::toString(std::move(Missing)), KernelOptions);
  Tasks.emplace(2000, LinuxKernelTask{true});
  EXPECT_FALSE(bool(validateKernelTaskInputs(Options)));
}

TEST_P(LinuxPIDFDProcess, ProcessCPUClocksRetainIdentityAndIdleSeparation) {
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    auto &Kernel = Options.LinuxKernel.emplace();
    Kernel.GKI = K.Kernel;
    Kernel.Tasks.emplace().emplace(2000, LinuxKernelTask{true});
    Kernel.Tasks->emplace(3000, LinuxKernelTask{false});
    auto &Time = Options.LinuxTime.emplace();
    Time.AdvanceOnIdle = true;
    Time.Clocks = {{1, {10, 999999999}}, {2, {3, 4}},       {-16006, {7, 9}},
                   {-16007, {8, 10}},    {-16008, {9, 11}}, {-8, {13, 15}},
                   {-8007, {16, 17}}};
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('p', Opt);
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  }
}
TEST_P(LinuxPIDFDProcess, ProcessCPUClocksAdmitIndependentTaskObservations) {
  auto &Kernel = Options.LinuxKernel.emplace();
  Kernel.UnavailableSyscalls.insert(LinuxUnavailableSyscall::PidFDOpen);
  Kernel.Tasks.emplace().emplace(2000, LinuxKernelTask{true});
  Kernel.Tasks->emplace(3000, LinuxKernelTask{false});
  auto &Time = Options.LinuxTime.emplace();
  Time.AdvanceOnIdle = true;
  Time.Clocks = {{1, {10, 999999999}}, {2, {3, 4}},       {-16006, {7, 9}},
                 {-16007, {8, 10}},    {-16008, {9, 11}}, {-8, {13, 15}},
                 {-8007, {16, 17}}};
  for (const char *Opt : {"O0", "O2"}) {
    auto R = run('p', Opt);
    ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
}
TEST_P(LinuxPIDFDProcess, TaskCatalogueDoesNotSelectPIDFDKernelSemantics) {
  Options.LinuxKernel.emplace().Tasks.emplace();
  auto R = run('t', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  ASSERT_FALSE(R.Services.empty());
  EXPECT_EQ(R.Services.back().Number, 434u);
  EXPECT_FALSE(R.Services.back().Result);
}
TEST_P(LinuxPIDFDProcess, ZeroTimeoutPollRetainsReadinessAndOrderedCopies) {
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    auto &Kernel = Options.LinuxKernel.emplace();
    Kernel.GKI = K.Kernel;
    Kernel.Tasks.emplace().emplace(2000, LinuxKernelTask{true});
    Kernel.Tasks->emplace(3000, LinuxKernelTask{false});
    Options.LinuxTime.emplace().Clocks[1] = {31, 0};
    Options.LinuxTime->AdvanceOnIdle = true;
    for (const char *Opt : {"O0", "O2"}) {
      SCOPED_TRACE(Opt);
      auto R = run('o', Opt, K.ThreadFlag);
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << processResultJSON(R);
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  }
}
TEST_P(LinuxPIDFDProcess, PollUsesGenericFilesButRetainsUnknownBoundaries) {
  auto R = run('h', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
  EXPECT_EQ(R.ExitStatus, 0u);
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android17_6_18;
  R = run('j', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(R.Diagnostic, PollSignalMaskUnsupported);
  EXPECT_FALSE(R.Services.back().Result);
  R = run('k', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(R.Diagnostic, "positive poll timeout requires virtual idle time");
  Options.LinuxTime.emplace().AdvanceOnIdle = true;
  for (char Mode : {'k', 'r'}) {
    R = run(Mode, "O2");
    EXPECT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
    EXPECT_EQ(R.ExitStatus, 0u);
  }
  Options.LinuxFiles.reset();
  R = run('h', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(R.Diagnostic, PollLimitMissing);
}

TEST_P(LinuxPIDFDProcess, ClockResolutionAndThreadIdentityAcrossGKI) {
  auto &Time = Options.LinuxTime.emplace();
  Time.TickHz = 300;
  Time.HRTimerResolutionNS = 700;
  Time.AlarmRTC = true;
  Time.Clocks = {{-4, {12, 13}}, {-8003, {14, 15}}, {-8002, {16, 17}}};
  for (const auto &K : Kernels) {
    SCOPED_TRACE(K.Label);
    auto &Kernel = Options.LinuxKernel.emplace();
    Kernel.GKI = K.Kernel;
    Kernel.Tasks.emplace().emplace(2000, LinuxKernelTask{true});
    Kernel.Tasks->emplace(3000, LinuxKernelTask{false});
    for (const char *Opt : {"O0", "O2"}) {
      auto R = run('a', Opt);
      ASSERT_EQ(R.Stop, ProcessStopReason::Exited) << R.Diagnostic;
      EXPECT_EQ(R.ExitStatus, 0u);
    }
  }
}
TEST_P(LinuxPIDFDProcess, ProcessCPUClocksKeepMissingObservationBoundaries) {
  auto &Kernel = Options.LinuxKernel.emplace();
  Kernel.GKI = AndroidGKIKernel::Android17_6_18;
  Kernel.Tasks.emplace().emplace(2000, LinuxKernelTask{true});
  Options.LinuxTime.emplace().Clocks.emplace(2, LinuxTimespec{3, 4});
  auto R = run('q', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_FALSE(R.Services.back().Result);
  EXPECT_EQ(R.Diagnostic,
            "Linux clock -16006 has no explicit linux_time input");
  Kernel.Tasks.reset();
  R = run('q', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(R.Diagnostic, TimeCPUTargetMissing);
  R = run('z', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(R.Diagnostic, TimeDynamicClock);
  R = run('w', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(R.Diagnostic, "Linux clock 3 has no explicit linux_time input");
  Options.LinuxKernel.reset();
  R = run('q', "O2");
  EXPECT_EQ(R.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(R.Diagnostic, TimeDynamicClock);
}
TEST(LinuxPIDFD, ProcessCPUClockValuesRequireLiveObservedGroupsBeforeLoading) {
  for (
      const char *Value :
      {R"({"linux_kernel":{"tasks":[]},"linux_time":{"clocks":[{"id":-14,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_kernel":{"tasks":[]},"linux_time":{"clocks":[{"id":-8010,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_kernel":{"tasks":[{"id":1,"group_leader":true}]},"linux_time":{"clocks":[{"id":-10,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_time":{"clocks":[{"id":-2,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_kernel":{"tasks":[{"id":1,"group_leader":false}]},"linux_time":{"clocks":[{"id":-14,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_time":{"clocks":[{"id":-14,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_kernel":{"gki":"android17-6.18"},"linux_time":{"clocks":[{"id":-14,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_kernel":{"gki":"android17-6.18","tasks":[]},"linux_time":{"clocks":[{"id":-14,"seconds":0,"nanoseconds":0}]}})",
       R"({"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":1,"group_leader":false}]},"linux_time":{"clocks":[{"id":-14,"seconds":0,"nanoseconds":0}]}})"}) {
    auto O = processOptionsFromJSON(Value);
    ASSERT_TRUE(bool(O)) << llvm::toString(O.takeError());
    auto R = emulateProcess("missing.elf", ProcessProfile::LinuxELF64, *O);
    ASSERT_FALSE(bool(R));
    EXPECT_EQ(llvm::toString(R.takeError()), TimeCPUObservation);
  }
  for (
      const char *Clocks :
      {R"([{"id":2,"seconds":3,"nanoseconds":4},{"id":-6,"seconds":3,"nanoseconds":4}])",
       R"([{"id":-8,"seconds":3,"nanoseconds":4},{"id":-8008,"seconds":3,"nanoseconds":4}])",
       R"([{"id":-29,"seconds":0,"nanoseconds":0}])",
       R"([{"id":-2,"seconds":0,"nanoseconds":0},{"id":3,"seconds":1,"nanoseconds":0}])",
       R"([{"id":-4,"seconds":0,"nanoseconds":0},{"id":-8004,"seconds":1,"nanoseconds":0}])",
       R"([{"id":-1,"seconds":0,"nanoseconds":0}])",
       R"([{"id":-14,"seconds":-1,"nanoseconds":0}])"}) {
    auto Bad = processOptionsFromJSON(
        std::string("{\"linux_time\":{\"clocks\":") + Clocks + "}}");
    EXPECT_FALSE(bool(Bad)) << Clocks;
    if (!Bad)
      llvm::consumeError(Bad.takeError());
  }
}
INSTANTIATE_TEST_SUITE_P(Backends, LinuxPIDFDProcess,
                         testing::ValuesIn(Profiles));
} // namespace
} // namespace neverd::emulation
