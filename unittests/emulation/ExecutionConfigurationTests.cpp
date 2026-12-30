//===- ExecutionConfigurationTests.cpp - CPU requirements and live probes ===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "gtest/gtest.h"
#include "runtime/HostEnvironment.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"
#include "neverd/emulation/ExecutionReport.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/JSON.h"

#include <algorithm>

namespace neverd::emulation {
namespace {
#define NEVERD_CONFIGURATION_VALUE(Name, Value) constexpr uint64_t Name = Value;
#define NEVERD_CONFIGURATION_X64(Name, ...)                                    \
  constexpr uint8_t Name[] = {__VA_ARGS__};
#define NEVERD_CONFIGURATION_ARM(Name, ...)                                    \
  constexpr uint32_t Name[] = {__VA_ARGS__};
#include "ExecutionConfigurationCases.def"
#undef NEVERD_CONFIGURATION_ARM
#undef NEVERD_CONFIGURATION_X64
#undef NEVERD_CONFIGURATION_VALUE

ExecutionConfiguration checked(GuestArchitecture ISA) {
  ExecutionConfiguration Config;
  Config.Backend = ExecutionBackendKind::Unicorn;
  Config.Architecture = ISA;
  Config.Contract = ISA == GuestArchitecture::X64
                        ? ExecutionContract::CheckedX64
                        : ExecutionContract::CheckedAArch64;
  return Config;
}
TEST(ExecutionConfiguration, I386ResolvesOnlyToThe32BitSoftwareProfile) {
  ExecutionConfiguration Config;
  Config.Architecture = GuestArchitecture::X86;
  const auto R = llvm::cantFail(resolveExecutionConfiguration(Config));
  EXPECT_EQ(R.Configuration.Backend, ExecutionBackendKind::Unicorn);
  EXPECT_EQ(R.Configuration.VirtualAddressBits, 32u);
  EXPECT_EQ(R.Capabilities.Privilege, ExecutionPrivilege::Flat);
  EXPECT_EQ(R.Capabilities.AddressModel, ExecutionAddressModel::Flat);
  EXPECT_EQ(R.Capabilities.PageSize, 4096u);
  EXPECT_TRUE(R.Capabilities.supports(ExecutionFeature::ScalarInteger));
  EXPECT_FALSE(R.Capabilities.supports(ExecutionFeature::MemoryPreflight));
  EXPECT_FALSE(R.Capabilities.supports(ExecutionFeature::ThreadPointer));
  EXPECT_FALSE(R.Capabilities.SupportsNativeExecution);
  auto Reject = [](const ExecutionConfiguration &C) {
    auto Result = resolveExecutionConfiguration(C);
    EXPECT_FALSE(bool(Result));
    llvm::consumeError(Result.takeError());
  };
  Config.VirtualAddressBits = 64;
  Reject(Config);
  Config.VirtualAddressBits = 32;
  for (auto Backend : {ExecutionBackendKind::KVM, ExecutionBackendKind::WHP,
                       ExecutionBackendKind::HVF}) {
    Config.Backend = Backend;
    Reject(Config);
  }
  Config.Backend = ExecutionBackendKind::Unicorn;
  for (auto Contract :
       {ExecutionContract::CheckedX64, ExecutionContract::CheckedAArch64,
        ExecutionContract::CheckedUserX64, ExecutionContract::Legacy}) {
    Config.Contract = Contract;
    Reject(Config);
  }
}

TEST(ExecutionConfiguration, NativeDriverProfilesAreBackendQualified) {
  for (auto Backend : {ExecutionBackendKind::KVM, ExecutionBackendKind::WHP,
                       ExecutionBackendKind::HVF}) {
    const auto C = llvm::cantFail(executionCapabilities(
        ExecutionContract::Legacy, GuestArchitecture::X64, Backend));
    EXPECT_EQ(C.Contract, ExecutionContract::Legacy);
    EXPECT_EQ(C.Privilege, ExecutionPrivilege::Supervisor);
    EXPECT_EQ(C.AddressModel, ExecutionAddressModel::Canonical);
    EXPECT_EQ(C.VirtualAddressBits, NativeAddressBits);
    EXPECT_TRUE(C.SupportsNativeExecution);
    EXPECT_TRUE(C.HasInstructionAllowlist);
    EXPECT_FALSE(C.InstructionFamilies.empty());
    EXPECT_TRUE(C.supports(ExecutionFeature::MemoryPreflight));
    EXPECT_EQ(C.MemoryObservation,
              ExecutionMemoryObservation::InstructionPreflight);
    EXPECT_EQ(C.ControlPrecision,
              ExecutionControlPrecision::InstructionBoundary);
    ExecutionConfiguration Config;
    Config.Backend = Backend;
    Config.Contract = ExecutionContract::Legacy;
    Config.RequiredFeatures = ExecutionFeature::MemoryPreflight;
    const auto R = llvm::cantFail(resolveExecutionConfiguration(Config));
    EXPECT_EQ(R.Configuration.Backend, Backend);
    EXPECT_EQ(R.Configuration.Privilege, C.Privilege);
    EXPECT_EQ(R.Configuration.VirtualAddressBits, C.VirtualAddressBits);
    EXPECT_EQ(R.Capabilities.Contract, Config.Contract);
  }
  const auto C = llvm::cantFail(
      executionCapabilities(ExecutionContract::Legacy, GuestArchitecture::X64,
                            ExecutionBackendKind::Unicorn));
  EXPECT_EQ(C.Privilege, ExecutionPrivilege::Flat);
  EXPECT_EQ(C.VirtualAddressBits, PortableAddressBits);
  EXPECT_FALSE(C.SupportsNativeExecution);
  EXPECT_FALSE(C.HasInstructionAllowlist);
  EXPECT_EQ(C.MemoryObservation, ExecutionMemoryObservation::EngineCallbacks);
}

TEST(ExecutionConfiguration,
     DirectDriverProfileRequiresKvmSupervisorExecution) {
  const auto C = llvm::cantFail(
      executionCapabilities(ExecutionContract::DirectDriverX64,
                            GuestArchitecture::X64, ExecutionBackendKind::KVM));
  EXPECT_EQ(C.Privilege, ExecutionPrivilege::Supervisor);
  EXPECT_EQ(C.AddressModel, ExecutionAddressModel::Canonical);
  EXPECT_EQ(C.VirtualAddressBits, NativeAddressBits);
  EXPECT_TRUE(C.SupportsNativeExecution);
  EXPECT_FALSE(C.HasInstructionAllowlist);
  EXPECT_TRUE(C.InstructionFamilies.empty());
  EXPECT_EQ(C.MemoryObservation, ExecutionMemoryObservation::Unobserved);
  EXPECT_EQ(C.ControlPrecision, ExecutionControlPrecision::InstructionBoundary);
  EXPECT_EQ(llvm::cantFail(parseExecutionContract("direct-driver-x64-v1")),
            ExecutionContract::DirectDriverX64);
  for (auto Backend : {ExecutionBackendKind::Unicorn, ExecutionBackendKind::WHP,
                       ExecutionBackendKind::HVF}) {
    auto Result = executionCapabilities(ExecutionContract::DirectDriverX64,
                                        GuestArchitecture::X64, Backend);
    ASSERT_FALSE(bool(Result));
    llvm::consumeError(Result.takeError());
  }
  auto RAM = llvm::cantFail(PhysicalMemory::create(MemoryLimit));
  auto Space = llvm::cantFail(AddressSpace::create(RAM, MemoryLimit));
  llvm::cantFail(Space->map(Code, PageSize, Read | Write));
  const auto Generation = Space->mappingGeneration();
  for (auto Feature :
       {ExecutionFeature::InstructionObservation,
        ExecutionFeature::MemoryPreflight, ExecutionFeature::MMIO,
        ExecutionFeature::MMIOAtomics, ExecutionFeature::ParallelCPUs,
        ExecutionFeature::UserSupervisorIsolation,
        ExecutionFeature::ServiceTraps}) {
    EXPECT_FALSE(C.supports(Feature));
    ExecutionConfiguration Config;
    Config.Backend = ExecutionBackendKind::KVM;
    Config.Contract = ExecutionContract::DirectDriverX64;
    Config.RequiredFeatures = Feature;
    auto Result = createExecutionBackend(Config, Space);
    ASSERT_FALSE(bool(Result));
    auto E = Result.takeError();
    EXPECT_FALSE(E.isA<BackendUnavailableError>());
    llvm::consumeError(std::move(E));
    EXPECT_EQ(RAM->allocatedBytes(), PageSize);
    EXPECT_EQ(Space->mappingGeneration(), Generation);
  }
}

TEST(ExecutionConfiguration, StringFamiliesArePublishedOnceForCheckedProfiles) {
  for (auto Backend :
       {ExecutionBackendKind::KVM, ExecutionBackendKind::WHP,
        ExecutionBackendKind::HVF, ExecutionBackendKind::Unicorn})
    for (auto Contract :
         {ExecutionContract::CheckedX64, ExecutionContract::CheckedUserX64,
          ExecutionContract::Legacy}) {
      if (Contract == ExecutionContract::Legacy &&
          Backend == ExecutionBackendKind::Unicorn)
        continue;
      const auto C = llvm::cantFail(
          executionCapabilities(Contract, GuestArchitecture::X64, Backend));
#define NEVERD_CONFIGURATION_STRING_INSTRUCTION(Name)                          \
  EXPECT_EQ(std::count_if(C.InstructionFamilies.begin(),                       \
                          C.InstructionFamilies.end(),                         \
                          [](const char *Text) {                               \
                            return llvm::StringRef(Text) == #Name;             \
                          }),                                                  \
            1);
#include "ExecutionConfigurationCases.def"
#undef NEVERD_CONFIGURATION_STRING_INSTRUCTION
    }
}

TEST(ExecutionConfiguration, NativeDriverRequirementsFailBeforeRAMMutation) {
  auto RAM = llvm::cantFail(PhysicalMemory::create(MemoryLimit));
  auto Space = llvm::cantFail(AddressSpace::create(RAM, MemoryLimit));
  llvm::cantFail(Space->map(Code, PageSize, Read | Write));
  const auto Generation = Space->mappingGeneration();
  for (auto Backend : {ExecutionBackendKind::KVM, ExecutionBackendKind::WHP,
                       ExecutionBackendKind::HVF}) {
    for (bool Address : {false, true}) {
      ExecutionConfiguration Config;
      Config.Backend = Backend;
      Config.Contract = ExecutionContract::Legacy;
      if (Address)
        Config.VirtualAddressBits = PortableAddressBits;
      else
        Config.Privilege = ExecutionPrivilege::Flat;
      auto Result = createExecutionBackend(Config, Space);
      ASSERT_FALSE(bool(Result));
      auto Error = Result.takeError();
      EXPECT_FALSE(Error.isA<BackendUnavailableError>());
      llvm::consumeError(std::move(Error));
      EXPECT_EQ(RAM->allocatedBytes(), PageSize);
      EXPECT_EQ(Space->mappingGeneration(), Generation);
    }
  }
}

TEST(ExecutionConfiguration, UnsupportedRequirementsDoNotChangeAddressSpace) {
  auto RAM = llvm::cantFail(PhysicalMemory::create(MemoryLimit));
  auto Space = llvm::cantFail(AddressSpace::create(RAM, MemoryLimit));
  ASSERT_EQ(llvm::toString(Space->map(Code, PageSize, Read | Write)), "");
  const auto Generation = Space->mappingGeneration();
  for (auto ISA : {GuestArchitecture::X64, GuestArchitecture::AArch64}) {
#define NEVERD_CONFIGURATION_REJECTION(Name, Field, Value)                     \
  {                                                                            \
    auto Config = checked(ISA);                                                \
    Config.Field = Value;                                                      \
    auto Result = createExecutionBackend(Config, Space);                       \
    ASSERT_FALSE(bool(Result));                                                \
    auto E = Result.takeError();                                               \
    EXPECT_FALSE(E.isA<BackendUnavailableError>());                            \
    llvm::consumeError(std::move(E));                                          \
    EXPECT_EQ(RAM->allocatedBytes(), PageSize);                                \
    EXPECT_EQ(Space->mappedBytes(), PageSize);                                 \
    EXPECT_EQ(Space->mappingGeneration(), Generation);                         \
  }
#include "ExecutionConfigurationCases.def"
#undef NEVERD_CONFIGURATION_REJECTION
  }
}
TEST(ExecutionConfiguration,
     CheckedCapabilitiesExposeInstructionAndControlBoundaries) {
  for (auto ISA : {GuestArchitecture::X64, GuestArchitecture::AArch64}) {
    const auto Config = checked(ISA);
    auto Capabilities =
        llvm::cantFail(executionCapabilities(Config.Contract, ISA));
    EXPECT_TRUE(Capabilities.supports(ExecutionFeature::VectorRegisterState));
    EXPECT_TRUE(Capabilities.supports(ExecutionFeature::ThreadPointer));
    EXPECT_TRUE(Capabilities.supports(ExecutionFeature::FloatingPoint));
    EXPECT_TRUE(Capabilities.supports(ExecutionFeature::SIMD));
    EXPECT_TRUE(Capabilities.supports(ExecutionFeature::CooperativeCPUs));
    EXPECT_FALSE(Capabilities.supports(ExecutionFeature::ParallelCPUs));
    EXPECT_TRUE(Capabilities.HasInstructionAllowlist);
    EXPECT_FALSE(Capabilities.InstructionFamilies.empty());
    EXPECT_EQ(Capabilities.MemoryObservation,
              ExecutionMemoryObservation::InstructionPreflight);
    EXPECT_EQ(Capabilities.ControlPrecision,
              ExecutionControlPrecision::InstructionBoundary);
    EXPECT_FALSE(Capabilities.HardWallClockBound);
    auto Resolved = llvm::cantFail(resolveExecutionConfiguration(Config));
    EXPECT_EQ(Resolved.Configuration.Privilege, ExecutionPrivilege::Supervisor);
    EXPECT_EQ(Resolved.Configuration.PageSize, Capabilities.PageSize);
    EXPECT_EQ(Resolved.Configuration.VirtualAddressBits,
              Capabilities.VirtualAddressBits);
  }
}
TEST(ExecutionConfiguration, BoundedFeaturesDependOnISAAndPrivilege) {
  for (auto ISA : {GuestArchitecture::X64, GuestArchitecture::AArch64}) {
    for (bool User : {false, true}) {
      auto Config = checked(ISA);
      if (User) {
        Config.Privilege = ExecutionPrivilege::User;
        Config.Contract = ISA == GuestArchitecture::X64
                              ? ExecutionContract::CheckedUserX64
                              : ExecutionContract::CheckedUserAArch64;
      }
      for (auto Feature : {ExecutionFeature::FloatingPoint,
                           ExecutionFeature::SIMD, ExecutionFeature::MMIO}) {
        Config.RequiredFeatures = Feature;
        auto Resolved = resolveExecutionConfiguration(Config);
        const bool Supported = Feature != ExecutionFeature::MMIO ||
                               (ISA == GuestArchitecture::X64 && !User);
        EXPECT_EQ(bool(Resolved), Supported);
        if (!Resolved)
          llvm::consumeError(Resolved.takeError());
        else
          EXPECT_TRUE(Resolved->Capabilities.supports(Feature));
      }
    }
  }
}
TEST(ExecutionConfiguration, ParallelAndAtomicFeaturesAreBackendQualified) {
  for (auto Backend :
       {ExecutionBackendKind::KVM, ExecutionBackendKind::WHP,
        ExecutionBackendKind::Unicorn, ExecutionBackendKind::HVF})
    for (auto ISA : {GuestArchitecture::X64, GuestArchitecture::AArch64})
      for (bool User : {false, true}) {
        auto Config = checked(ISA);
        Config.Backend = Backend;
        if (User) {
          Config.Contract = ISA == GuestArchitecture::X64
                                ? ExecutionContract::CheckedUserX64
                                : ExecutionContract::CheckedUserAArch64;
          Config.Privilege = ExecutionPrivilege::User;
        }
        for (auto Feature :
             {ExecutionFeature::ParallelCPUs, ExecutionFeature::MMIOAtomics}) {
          Config.RequiredFeatures = Feature;
          auto Resolved = resolveExecutionConfiguration(Config);
          EXPECT_EQ(bool(Resolved),
                    Backend != ExecutionBackendKind::HVF &&
                        (Feature == ExecutionFeature::ParallelCPUs || !User));
          if (!Resolved)
            llvm::consumeError(Resolved.takeError());
        }
      }
}
TEST(ExecutionConfiguration,
     UnknownISAAndMismatchedContractAreConfigurationErrors) {
  auto Config = checked(GuestArchitecture::X64);
  Config.Architecture = GuestArchitecture::AArch64;
  auto Mismatch = probeExecutionBackend(Config);
  ASSERT_FALSE(bool(Mismatch));
  llvm::consumeError(Mismatch.takeError());
  Config.Architecture = static_cast<GuestArchitecture>(-1);
  auto Unknown = resolveExecutionConfiguration(Config);
  ASSERT_FALSE(bool(Unknown));
  llvm::consumeError(Unknown.takeError());
}
// Auto prefers the host's hypervisor. On a host that cannot provide it the
// same request runs on Unicorn, and the selection, the probe and the report
// say why; an explicit native choice and a request Unicorn would run with
// another privilege keep the native error.
TEST(ExecutionConfiguration, AutoRunsOnUnicornWithoutTheHostHypervisor) {
  auto Restore = llvm::scope_exit(
      [] { setNativeBackendUnavailabilityForTesting(std::nullopt); });
  ExecutionConfiguration Config;
  // A cross-ISA request selects Unicorn before the native probe runs.
  const bool Arm = runtime::matchesHost(GuestArchitecture::AArch64);
  Config.Architecture =
      Arm ? GuestArchitecture::AArch64 : GuestArchitecture::X64;
  Config.Contract = Arm ? ExecutionContract::CheckedUserAArch64
                        : ExecutionContract::CheckedUserX64;
  const auto Native = llvm::cantFail(resolveExecutionConfiguration(Config));
  if (Native.Configuration.Backend == ExecutionBackendKind::Unicorn)
    GTEST_SKIP() << "no native backend for this host";
  const auto Portable = llvm::cantFail(queryExecutionBackendBuild(
      ExecutionBackendKind::Unicorn, Config.Architecture));
  if (Portable.Availability != BackendAvailability::Available)
    GTEST_SKIP() << "Unicorn is not in this build";
  setNativeBackendUnavailabilityForTesting(BackendAvailability::DeviceAccess);
  auto CPU = createExecutionBackend(Config, MemoryLimit);
  ASSERT_TRUE(bool(CPU)) << llvm::toString(CPU.takeError());
  EXPECT_EQ(CPU->Kind, ExecutionBackendKind::Unicorn);
  const std::string NativeName =
      executionBackendName(Native.Configuration.Backend);
  EXPECT_EQ(CPU->Reason.rfind(NativeName, 0), 0u) << CPU->Reason;
  EXPECT_NE(CPU->Reason.find(execution::HostUnavailableSelection),
            std::string::npos)
      << CPU->Reason;
  const auto Fallback = llvm::cantFail(portableFallback(Config, Native));
  EXPECT_EQ(Fallback.Configuration.Backend, ExecutionBackendKind::Unicorn);
  EXPECT_EQ(Fallback.Configuration.Architecture, Config.Architecture);
  EXPECT_EQ(Fallback.Configuration.Privilege, Native.Configuration.Privilege);
  EXPECT_EQ(Fallback.Configuration.PageSize, Native.Configuration.PageSize);
  EXPECT_EQ(Fallback.Configuration.VirtualAddressBits,
            Native.Configuration.VirtualAddressBits);

  const auto Probe = llvm::cantFail(probeExecutionBackend(Config));
  EXPECT_EQ(Probe.Availability, BackendAvailability::Available);
  EXPECT_EQ(Probe.Selected, ExecutionBackendKind::Unicorn);
  EXPECT_EQ(Probe.Reason, CPU->Reason);
  // Resolution stays static: it names the host's preference.
  EXPECT_EQ(Probe.Resolved.Configuration.Backend, Native.Configuration.Backend);
  auto Report = executionCapabilitiesJSON(Config, /*ProbeHost=*/true);
  ASSERT_TRUE(bool(Report)) << llvm::toString(Report.takeError());
  auto Parsed = llvm::json::parse(*Report);
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  const auto *Host = Parsed->getAsObject()->getObject(execution_report::Host);
  ASSERT_NE(Host, nullptr);
  EXPECT_EQ(Host->getString(execution_report::Backend), "unicorn");
  // The rest of the report describes the backend that ran, too.
  const auto *Described =
      Parsed->getAsObject()->getObject(execution_report::Configuration);
  ASSERT_NE(Described, nullptr);
  EXPECT_EQ(Described->getString(execution_report::Backend), "unicorn");
  EXPECT_EQ(Parsed->getAsObject()->getString(execution_report::SelectionReason),
            CPU->Reason);

  const auto Refused = [&](ExecutionConfiguration Request) {
    auto Result = createExecutionBackend(Request, MemoryLimit);
    ASSERT_FALSE(bool(Result));
    bool Unavailable = false;
    llvm::handleAllErrors(
        Result.takeError(), [&](const BackendUnavailableError &E) {
          Unavailable = true;
          EXPECT_EQ(E.availability(), BackendAvailability::DeviceAccess);
        });
    EXPECT_TRUE(Unavailable);
  };
  // A backend named explicitly is never replaced.
  auto Explicit = Config;
  Explicit.Backend = Native.Configuration.Backend;
  Refused(Explicit);
  auto NotAuto = portableFallback(Explicit, Native);
  EXPECT_FALSE(bool(NotAuto));
  llvm::consumeError(NotAuto.takeError());
  // The driver profile runs at supervisor privilege natively and flat on
  // Unicorn: not the same request.
  ExecutionConfiguration Driver;
  Driver.Contract = ExecutionContract::Legacy;
  Driver.Architecture = GuestArchitecture::X64;
  if (llvm::cantFail(resolveExecutionConfiguration(Driver))
          .Configuration.Backend != ExecutionBackendKind::Unicorn)
    Refused(Driver);
}

TEST(ExecutionConfiguration,
     StaticSupportIsSeparateFromHostPlatformAvailability) {
  auto Config = checked(GuestArchitecture::X64);
#if defined(_WIN32)
  Config.Backend = ExecutionBackendKind::KVM;
#else
  Config.Backend = ExecutionBackendKind::WHP;
#endif
  auto Resolved = resolveExecutionConfiguration(Config);
  ASSERT_TRUE(bool(Resolved));
  EXPECT_TRUE(Resolved->Capabilities.SupportsNativeExecution);
  auto Probe = probeExecutionBackend(Config);
  ASSERT_TRUE(bool(Probe));
  EXPECT_EQ(Probe->Availability, BackendAvailability::HostPlatformMismatch);
  auto CPU = createExecutionBackend(Config, MemoryLimit);
  ASSERT_FALSE(bool(CPU));
  llvm::handleAllErrors(CPU.takeError(), [&](const BackendUnavailableError &E) {
    EXPECT_EQ(E.availability(), Probe->Availability);
    EXPECT_EQ(E.reason(), Probe->Reason);
  });
}

TEST(ExecutionConfiguration, InvalidBudgetsDoNotStartNativeCPU) {
#if defined(__aarch64__) || defined(_M_ARM64)
  auto Config = checked(GuestArchitecture::AArch64);
#else
  auto Config = checked(GuestArchitecture::X64);
#endif
#if defined(__APPLE__)
  Config.Backend = ExecutionBackendKind::HVF;
#elif defined(__linux__)
  Config.Backend = ExecutionBackendKind::KVM;
#else
  Config.Backend = ExecutionBackendKind::WHP;
#endif
  const auto Probe = llvm::cantFail(probeExecutionBackend(Config));
  if (Probe.Availability != BackendAvailability::Available)
    GTEST_SKIP() << Probe.Reason;
  auto Created = llvm::cantFail(createExecutionBackend(Config, MemoryLimit));
  auto &CPU = *Created.CPU;
  llvm::cantFail(CPU.map(Code, PageSize, Read | Write | Execute));
  const auto PC = Config.Architecture == GuestArchitecture::X64
                      ? CPURegister::X64PC
                      : CPURegister::AArch64PC;
  if (Config.Architecture == GuestArchitecture::X64) {
    llvm::cantFail(CPU.write(Code, LoopX64));
  } else {
    std::vector<uint8_t> Bytes(sizeof(LoopARM));
    llvm::support::endian::write32le(Bytes.data(), LoopARM[0]);
    llvm::cantFail(CPU.write(Code, Bytes));
  }
  const auto Before = llvm::cantFail(CPU.readRegister(PC));
  unsigned Observations = 0;
  BackendHooks Hooks;
  Hooks.Instruction = [&](uint64_t, uint32_t) {
    if (Observations++)
      CPU.stop();
  };
  llvm::cantFail(CPU.installHooks(std::move(Hooks)));
  constexpr uint64_t Invalid[] = {
#define NEVERD_CONFIGURATION_INVALID_TIMEOUT(Name, Value) Value,
#include "ExecutionConfigurationCases.def"
#undef NEVERD_CONFIGURATION_INVALID_TIMEOUT
  };
  for (const uint64_t Budget : Invalid) {
    auto Exit = CPU.runUntilExit(Code, Budget);
    ASSERT_FALSE(bool(Exit));
    llvm::consumeError(Exit.takeError());
    EXPECT_EQ(llvm::cantFail(CPU.readRegister(PC)), Before);
    EXPECT_FALSE(CPU.fault());
    EXPECT_FALSE(CPU.timedOut());
  }
  EXPECT_EQ(Observations, 0u);
  const auto Exit = llvm::cantFail(CPU.runUntilExit(Code, Timeout));
  EXPECT_EQ(Exit.Kind, ExecutionExitKind::Stopped);
  EXPECT_EQ(Observations, 2u);
}
TEST(ExecutionConfiguration,
     ReportedSoftwareMMIOExecutesThroughGuestInstructions) {
  for (auto ISA : {GuestArchitecture::X86, GuestArchitecture::X64,
                   GuestArchitecture::AArch64}) {
    ExecutionConfiguration Config;
    Config.Backend = ExecutionBackendKind::Unicorn;
    Config.Architecture = ISA;
    Config.RequiredFeatures = ExecutionFeature::MMIO;
    const auto Caps =
        llvm::cantFail(executionCapabilities(Config.Contract, ISA));
    EXPECT_TRUE(Caps.supports(Config.RequiredFeatures));
    EXPECT_FALSE(Caps.SupportsNativeExecution);
    EXPECT_FALSE(Caps.HasInstructionAllowlist);
    EXPECT_EQ(Caps.MemoryObservation,
              ExecutionMemoryObservation::EngineCallbacks);
    EXPECT_EQ(Caps.ControlPrecision, ExecutionControlPrecision::EngineRequest);
    EXPECT_FALSE(Caps.HardWallClockBound);
    auto Probe = probeExecutionBackend(Config);
    ASSERT_TRUE(bool(Probe));
#ifndef NEVERD_TEST_UNICORN
    EXPECT_EQ(Probe->Availability, BackendAvailability::BuildDisabled);
    GTEST_SKIP() << Probe->Reason;
#else
    ASSERT_EQ(Probe->Availability, BackendAvailability::Available)
        << Probe->Reason;
#endif
    auto Created = createExecutionBackend(Config, MemoryLimit);
    ASSERT_TRUE(bool(Created)) << llvm::toString(Created.takeError());
    auto &CPU = *Created->CPU;
    unsigned DeviceReads = 0;
    GuestMMIOCallbacks IO;
    IO.Validate = [](uint64_t, uint64_t, bool) {
      return llvm::Error::success();
    };
    IO.Read = [&](uint64_t, unsigned) -> llvm::Expected<uint64_t> {
      ++DeviceReads;
      return DeviceValue;
    };
    IO.Write = [](uint64_t, unsigned, uint64_t) {
      return llvm::Error::success();
    };
    ASSERT_EQ(llvm::toString(CPU.map(Code, PageSize, Read | Write | Execute)),
              "");
    ASSERT_EQ(llvm::toString(CPU.mapMMIO(Device, PageSize, std::move(IO))), "");
    if (ISA == GuestArchitecture::X86 || ISA == GuestArchitecture::X64) {
      // MOV EAX, [ECX] uses the same bytes with RCX in long mode.
      ASSERT_EQ(llvm::toString(CPU.write(Code, LoadDeviceX64)), "");
      auto Address = ISA == GuestArchitecture::X86 ? CPURegister::X86ECX
                                                   : CPURegister::X64CX;
      ASSERT_EQ(llvm::toString(CPU.writeRegister(Address, {Device, 0})), "");
    } else {
      std::vector<uint8_t> Bytes(sizeof(LoadDeviceARM));
      for (size_t I = 0; I < std::size(LoadDeviceARM); ++I)
        llvm::support::endian::write32le(Bytes.data() + I * sizeof(uint32_t),
                                         LoadDeviceARM[I]);
      ASSERT_EQ(llvm::toString(CPU.write(Code, Bytes)), "");
      ASSERT_EQ(llvm::toString(CPU.setReg(AArch64Register::X1, Device)), "");
    }
    unsigned Instructions = 0;
    BackendHooks Hooks;
    Hooks.Instruction = [&](uint64_t, uint32_t) {
      if (Instructions++)
        CPU.stop();
    };
    ASSERT_EQ(llvm::toString(CPU.installHooks(std::move(Hooks))), "");
    ASSERT_EQ(llvm::toString(CPU.run(Code, Timeout)), "");
    EXPECT_FALSE(CPU.fault());
    const auto Result = llvm::cantFail(CPU.readRegister(
        ISA == GuestArchitecture::X86   ? CPURegister::X86EAX
        : ISA == GuestArchitecture::X64 ? CPURegister::X64AX
                                        : CPURegister::AArch64X0));
    EXPECT_EQ(Result[0], DeviceValue);
    EXPECT_EQ(DeviceReads, 1u);
  }
}
} // namespace
} // namespace neverd::emulation
