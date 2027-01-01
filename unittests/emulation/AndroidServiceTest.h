//===- AndroidServiceTest.h - LP64 native service callers -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_UNITTESTS_EMULATION_ANDROIDSERVICETEST_H
#define NEVERD_UNITTESTS_EMULATION_ANDROIDSERVICETEST_H

#include "HvfTestPolicy.h"
#include "gtest/gtest.h"

#include "neverd/emulation/ExecutionConfiguration.h"
#include "neverd/emulation/ProcessSession.h"

#include <filesystem>
#include <tuple>

namespace neverd::emulation {
inline auto androidServiceInputs() {
  return testing::Combine(
      testing::Values(GuestArchitecture::AArch64, GuestArchitecture::X64),
      testing::Values("O0-none", "O0-android", "O0-relr", "O2-none",
                      "O2-android", "O2-relr"),
      testing::Values(ExecutionBackendKind::Unicorn, ExecutionBackendKind::HVF,
                      ExecutionBackendKind::KVM, ExecutionBackendKind::WHP));
}

/// Select the fixture, calling convention and checked CPU from the same
/// architecture parameter. A workload can switch callers without changing
/// its optimization, packing, architecture or transport.
class AndroidServiceTest
    : public testing::TestWithParam<
          std::tuple<GuestArchitecture, const char *, ExecutionBackendKind>> {
protected:
  std::filesystem::path Path;
  ProcessOptions Options;
  ProcessProfile Profile = ProcessProfile::AndroidNativeAArch64;
  GuestArchitecture Arch = GuestArchitecture::AArch64;

  void selectFixture(llvm::StringRef Name) {
#ifdef NEVERD_ANDROID_FIXTURE_DIR
    const auto Suffix = Arch == GuestArchitecture::X64 ? "-X64-" : "-";
    Path = std::filesystem::path(NEVERD_ANDROID_FIXTURE_DIR) /
           (Name.str() + Suffix + std::get<1>(GetParam()) + ".so");
#endif
  }

  void SetUp() final {
#ifndef NEVERD_ANDROID_FIXTURE_DIR
    GTEST_SKIP() << "Android fixture compiler unavailable";
#else
    Arch = std::get<0>(GetParam());
    Options.Backend = std::get<2>(GetParam());
    const bool X64 = Arch == GuestArchitecture::X64;
    Profile = X64 ? ProcessProfile::AndroidNativeX64
                  : ProcessProfile::AndroidNativeAArch64;
    ExecutionConfiguration C;
    C.Backend = Options.Backend;
    C.Architecture = Arch;
    C.Contract = X64 ? ExecutionContract::CheckedUserX64
                     : ExecutionContract::CheckedUserAArch64;
    auto Probe = probeExecutionBackend(C);
    ASSERT_TRUE(bool(Probe)) << llvm::toString(Probe.takeError());
    if (Probe->Availability != BackendAvailability::Available) {
      if (requireHvf(Options.Backend, Arch))
        FAIL() << Probe->Reason;
      GTEST_SKIP() << Probe->Reason;
    }
    Options.Android.emplace();
    Options.Android->Initialize = false;
    configure();
#endif
  }

  virtual void configure() = 0;

  ProcessResult run(const char *Entry, std::vector<uint64_t> Arguments = {}) {
    Options.Android->EntrySymbol = Entry;
    Options.Android->Arguments = std::move(Arguments);
    auto R = emulateProcess(Path, Profile, Options);
    if (R)
      return std::move(*R);
    ProcessResult Failure{Profile, Arch, Options.Backend, {}};
    Failure.Stop = ProcessStopReason::RuntimeFailure;
    Failure.Diagnostic = llvm::toString(R.takeError());
    ADD_FAILURE() << Failure.Diagnostic;
    return Failure;
  }
};
} // namespace neverd::emulation
#endif
