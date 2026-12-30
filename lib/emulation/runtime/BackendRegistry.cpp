//===- BackendRegistry.cpp - Backend selection---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "BackendRegistry.h"

#include "../arch/aarch64/CheckedAArch64Backend.h"
#include "../arch/x86_64/CheckedX64Backend.h"
#include "../backends/MachineFactories.h"
#include "HostEnvironment.h"

#ifdef NEVERD_EMULATION_UNICORN
#include "../backends/unicorn/UnicornBackend.h"
#endif
#include "../core/ExecutionDiagnostics.h"

#include "llvm/ADT/Twine.h"
#include "llvm/Support/ErrorHandling.h"

#include <atomic>
#include <optional>

namespace neverd::emulation {
llvm::Expected<ExecutionBackendKind>
parseExecutionBackend(llvm::StringRef Name) {
#define NEVERD_EXECUTION_BACKEND(ID, Text)                                     \
  if (Name == Text)                                                            \
    return ExecutionBackendKind::ID;
#include "neverd/emulation/ExecutionBackend.def"
#undef NEVERD_EXECUTION_BACKEND
  return diagnostic::error(diagnostic::BackendName);
}

llvm::Expected<ExecutionContract> parseExecutionContract(llvm::StringRef Name) {
#define NEVERD_EXECUTION_CONTRACT(ID, Text)                                    \
  if (Name == Text)                                                            \
    return ExecutionContract::ID;
#include "neverd/emulation/ExecutionBackend.def"
#undef NEVERD_EXECUTION_CONTRACT
  return diagnostic::error(diagnostic::ContractName);
}

const char *executionBackendName(ExecutionBackendKind Kind) {
  switch (Kind) {
#define NEVERD_EXECUTION_BACKEND(ID, Text)                                     \
  case ExecutionBackendKind::ID:                                               \
    return Text;
#include "neverd/emulation/ExecutionBackend.def"
#undef NEVERD_EXECUTION_BACKEND
  }
  return execution::Auto;
}

const char *executionContractName(ExecutionContract Contract) {
  switch (Contract) {
#define NEVERD_EXECUTION_CONTRACT(ID, Text)                                    \
  case ExecutionContract::ID:                                                  \
    return Text;
#include "neverd/emulation/ExecutionBackend.def"
#undef NEVERD_EXECUTION_CONTRACT
  }
  return execution::Legacy;
}

llvm::Expected<GuestArchitecture> parseGuestArchitecture(llvm::StringRef Name) {
#define NEVERD_GUEST_ARCHITECTURE(ID, Text)                                    \
  if (Name == Text)                                                            \
    return GuestArchitecture::ID;
#include "neverd/emulation/ExecutionBackend.def"
#undef NEVERD_GUEST_ARCHITECTURE
  return diagnostic::error(diagnostic::Architecture);
}
const char *guestArchitectureName(GuestArchitecture Architecture) {
  switch (Architecture) {
#define NEVERD_GUEST_ARCHITECTURE(ID, Text)                                    \
  case GuestArchitecture::ID:                                                  \
    return Text;
#include "neverd/emulation/ExecutionBackend.def"
#undef NEVERD_GUEST_ARCHITECTURE
  }
  llvm_unreachable(diagnostic::Architecture);
}
llvm::Expected<ExecutionBackendBuild>
queryExecutionBackendBuild(ExecutionBackendKind Kind, GuestArchitecture ISA) {
  using Availability = BackendAvailability;
  if (ISA != GuestArchitecture::X64 && ISA != GuestArchitecture::AArch64 &&
      ISA != GuestArchitecture::X86)
    return diagnostic::error(diagnostic::Architecture);
  switch (Kind) {
  case ExecutionBackendKind::Unicorn:
#ifndef NEVERD_EMULATION_UNICORN
    return ExecutionBackendBuild{Availability::BuildDisabled,
                                 diagnostic::UnicornDisabled};
#else
    return ExecutionBackendBuild{Availability::Available,
                                 diagnostic::BuildReady};
#endif
  case ExecutionBackendKind::KVM:
#if !defined(__linux__)
    return ExecutionBackendBuild{Availability::HostPlatformMismatch,
                                 diagnostic::HostPlatform};
#elif !defined(NEVERD_EMULATION_KVM)
    return ExecutionBackendBuild{Availability::BuildDisabled,
                                 diagnostic::NativeDisabled};
#endif
    break;
  case ExecutionBackendKind::HVF:
#if !defined(__APPLE__)
    return ExecutionBackendBuild{Availability::HostPlatformMismatch,
                                 diagnostic::HostPlatform};
#elif !defined(NEVERD_EMULATION_HVF)
    return ExecutionBackendBuild{Availability::BuildDisabled,
                                 diagnostic::NativeDisabled};
#endif
    break;
  case ExecutionBackendKind::WHP:
#if !defined(_WIN32)
    return ExecutionBackendBuild{Availability::HostPlatformMismatch,
                                 diagnostic::HostPlatform};
#elif !defined(NEVERD_EMULATION_WHP)
    return ExecutionBackendBuild{Availability::BuildDisabled,
                                 diagnostic::NativeDisabled};
#endif
    break;
  default:
    return diagnostic::error(diagnostic::BackendName);
  }
  if (!runtime::matchesHost(ISA))
    return ExecutionBackendBuild{Availability::HostISAMismatch,
                                 diagnostic::HostISA};
  return ExecutionBackendBuild{Availability::Available, diagnostic::BuildReady};
}
namespace {
llvm::Error checkBackendBuild(ExecutionBackendKind Kind,
                              GuestArchitecture ISA) {
  auto Build = queryExecutionBackendBuild(Kind, ISA);
  if (!Build)
    return Build.takeError();
  if (Build->Availability != BackendAvailability::Available)
    return llvm::make_error<BackendUnavailableError>(Build->Reason,
                                                     Build->Availability);
  return llvm::Error::success();
}

llvm::Expected<std::unique_ptr<ExecutionBackend>>
createCheckedBackend(ExecutionBackendKind Kind,
                     std::shared_ptr<AddressSpace> Space,
                     GuestArchitecture Architecture, bool UserMode,
                     const ExecutionCapabilities &Capabilities, bool Parallel,
                     const std::shared_ptr<const uint64_t> &EL0StackPointer) {
  auto Memory = MemoryProjection::create(Space);
  if (!Memory)
    return Memory.takeError();
  auto Lock = (*Memory)->lock();
  if (!Lock)
    return Lock.takeError();
  if (auto E = (*Memory)->mutableMemory())
    return E;
  if (Parallel)
    if (auto E = (*Memory)->enableParallel(Kind == ExecutionBackendKind::WHP))
      return E;
  if (Architecture == GuestArchitecture::X64) {
    auto Machine =
        Kind == ExecutionBackendKind::KVM
            ? createKvmMachine(**Memory, Capabilities.Contract ==
                                             ExecutionContract::DirectDriverX64)
        : Kind == ExecutionBackendKind::WHP ? createWhpMachine(**Memory)
        : Kind == ExecutionBackendKind::HVF
            ? createHvfX64Machine(**Memory)
            : createUnicornX64Machine(**Memory, UserMode);
    if (!Machine)
      return Machine.takeError();
    // A native profile without an instruction allowlist is a direct one.
    return CheckedX64Backend::create(
        std::move(*Memory), std::move(*Machine), UserMode,
        Capabilities.supports(ExecutionFeature::SIMDExceptions),
        !Capabilities.HasInstructionAllowlist);
  }
  auto Machine =
      Kind == ExecutionBackendKind::KVM   ? createKvmAArch64Machine(**Memory)
      : Kind == ExecutionBackendKind::WHP ? createWhpAArch64Machine(**Memory)
      : Kind == ExecutionBackendKind::HVF
          ? createHvfAArch64Machine(**Memory)
          : createUnicornAArch64Machine(**Memory, UserMode);
  if (!Machine)
    return Machine.takeError();
  return CheckedAArch64Backend::create(std::move(*Memory), std::move(*Machine),
                                       UserMode, EL0StackPointer);
}

// The availability a test gave the native backends, or -1 for the host's.
std::atomic<int> NativeUnavailableForTesting{-1};

bool nativeKind(ExecutionBackendKind Kind) {
  return Kind == ExecutionBackendKind::KVM ||
         Kind == ExecutionBackendKind::WHP || Kind == ExecutionBackendKind::HVF;
}

llvm::Expected<BackendSelection>
createResolvedBackend(ResolvedExecutionConfiguration Resolved,
                      std::shared_ptr<AddressSpace> Space,
                      const std::shared_ptr<const uint64_t> &EL0StackPointer) {
  const auto &Config = Resolved.Configuration;
  const auto Kind = Config.Backend;
  if (auto E = checkBackendBuild(Kind, Config.Architecture))
    return E;
  if (const int Override = NativeUnavailableForTesting.load();
      Override >= 0 && nativeKind(Kind))
    return diagnostic::unavailable(diagnostic::TestUnavailable,
                                   static_cast<BackendAvailability>(Override));
  if (!Resolved.Capabilities.SupportsNativeExecution) {
#ifdef NEVERD_EMULATION_UNICORN
    auto CPU = UnicornBackend::create(std::move(Space), Config.Architecture);
    if (!CPU)
      return CPU.takeError();
    return BackendSelection{std::move(*CPU), Kind,
                            std::move(Resolved.SelectionReason)};
#else
    return diagnostic::unavailable(diagnostic::UnicornDisabled,
                                   BackendAvailability::BuildDisabled);
#endif
  }
  auto CPU = createCheckedBackend(
      Kind, std::move(Space), Config.Architecture,
      Config.Privilege == ExecutionPrivilege::User, Resolved.Capabilities,
      (Config.RequiredFeatures & ExecutionFeature::ParallelCPUs) !=
          ExecutionFeature::None,
      EL0StackPointer);
  if (!CPU)
    return CPU.takeError();
  return BackendSelection{std::move(*CPU), Kind,
                          std::move(Resolved.SelectionReason)};
}

} // namespace

void setNativeBackendUnavailabilityForTesting(
    std::optional<BackendAvailability> Availability) {
  NativeUnavailableForTesting.store(
      Availability ? static_cast<int>(*Availability) : -1);
}

llvm::Expected<BackendSelection>
createExecutionBackend(const ExecutionConfiguration &Configuration,
                       std::shared_ptr<AddressSpace> Space) {
  return createExecutionBackend(Configuration, std::move(Space), {});
}

llvm::Expected<BackendSelection>
createExecutionBackend(const ExecutionConfiguration &Configuration,
                       std::shared_ptr<AddressSpace> Space,
                       const std::shared_ptr<const uint64_t> &EL0StackPointer) {
  if (EL0StackPointer &&
      Configuration.Contract != ExecutionContract::CheckedAArch64)
    return diagnostic::error(diagnostic::Register);
  auto Resolved = resolveExecutionConfiguration(Configuration);
  if (!Resolved)
    return Resolved.takeError();
  const auto Native = Resolved->Configuration.Backend;
  auto Selection = createResolvedBackend(*Resolved, Space, EL0StackPointer);
  if (Selection || Configuration.Backend != ExecutionBackendKind::Auto ||
      !nativeKind(Native))
    return Selection;
  // Auto prefers the host's hypervisor. A host that cannot provide it runs
  // the same request on Unicorn, which a failed native attempt left the
  // address space for; any other failure, or a request Unicorn does not
  // admit unchanged, keeps the native error.
  std::optional<BackendUnavailableError> Unavailable;
  auto Other = llvm::handleErrors(
      Selection.takeError(), [&](const BackendUnavailableError &E) {
        Unavailable.emplace(E.reason(), E.availability());
      });
  if (Other)
    return std::move(Other);
  const auto NativeError = [&] {
    return llvm::make_error<BackendUnavailableError>(
        Unavailable->reason(), Unavailable->availability());
  };
  auto Portable = portableFallback(Configuration, *Resolved);
  if (!Portable) {
    llvm::consumeError(Portable.takeError());
    return NativeError();
  }
  Portable->SelectionReason =
      (llvm::Twine(executionBackendName(Native)) + " (" +
       Unavailable->reason() + ") " + execution::HostUnavailableSelection)
          .str();
  auto Fallback = createResolvedBackend(std::move(*Portable), std::move(Space),
                                        EL0StackPointer);
  if (!Fallback) {
    llvm::consumeError(Fallback.takeError());
    return NativeError();
  }
  return Fallback;
}

llvm::Expected<BackendSelection>
createExecutionBackend(const ExecutionConfiguration &Configuration,
                       uint64_t Limit) {
  auto Resolved = resolveExecutionConfiguration(Configuration);
  if (!Resolved)
    return Resolved.takeError();
  if (auto E = checkBackendBuild(Resolved->Configuration.Backend,
                                 Resolved->Configuration.Architecture))
    return E;
  auto RAM = PhysicalMemory::create(Limit);
  if (!RAM)
    return RAM.takeError();
  auto Space = AddressSpace::create(std::move(*RAM), Limit);
  if (!Space)
    return Space.takeError();
  return createExecutionBackend(Configuration, std::move(*Space));
}
llvm::Expected<BackendSelection>
createExecutionBackend(ExecutionBackendKind Kind, ExecutionContract Contract,
                       std::shared_ptr<AddressSpace> Space,
                       GuestArchitecture Architecture) {
  ExecutionConfiguration Config;
  Config.Backend = Kind;
  Config.Contract = Contract;
  Config.Architecture = Architecture;
  return createExecutionBackend(Config, std::move(Space));
}
llvm::Expected<BackendSelection>
createExecutionBackend(ExecutionBackendKind Kind, ExecutionContract Contract,
                       uint64_t Limit, GuestArchitecture Architecture) {
  ExecutionConfiguration Config;
  Config.Backend = Kind;
  Config.Contract = Contract;
  Config.Architecture = Architecture;
  return createExecutionBackend(Config, Limit);
}
} // namespace neverd::emulation
