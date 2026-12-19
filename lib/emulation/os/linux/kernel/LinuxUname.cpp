//===- LinuxUname.cpp - The utsname a Linux guest sees --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// newuname: the declared identity with the profile's system name and the
/// guest architecture's machine, copied whole to the caller as kernel/sys.c
/// copies its utsname. Without a declaration nothing is reported, since no
/// host identity is ever forwarded.
///
//===----------------------------------------------------------------------===//

#include "LinuxServices.h"
#include "LinuxUserMemory.h"

#include <algorithm>
#include <array>

namespace neverd::emulation::linux_model {
llvm::Expected<std::optional<uint64_t>>
LinuxServices::uname(const ProcessServiceEvent &Event, ProcessResult &Result) {
  using Reply = std::optional<uint64_t>;
  const auto Stop = [&Result](const char *Diagnostic) {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = Diagnostic;
    return Reply();
  };
  if (!Options.LinuxKernel || !Options.LinuxKernel->Identity)
    return Stop(UnameIdentity);
  const auto &Identity = *Options.LinuxKernel->Identity;
  llvm::StringRef System, Machine;
  switch (CPU.architecture()) {
#define NEVERD_LINUX_UTS(ISA, SystemName, MachineName)                         \
  case GuestArchitecture::ISA:                                                 \
    System = SystemName;                                                       \
    Machine = MachineName;                                                     \
    break;
#include "../LinuxValues.def"
#undef NEVERD_LINUX_UTS
  default:
    return failure(UnameMachine);
  }
  // Each field is NUL padded to its full width.
  std::array<uint8_t, UtsFieldBytes * UtsFieldCount> Bytes{};
  const llvm::StringRef Fields[UtsFieldCount] = {
      System,           Identity.NodeName, Identity.Release,
      Identity.Version, Machine,           Identity.DomainName};
  for (size_t Index = 0; Index < UtsFieldCount; ++Index)
    std::copy(Fields[Index].begin(), Fields[Index].end(),
              Bytes.begin() + Index * UtsFieldBytes);
  auto Stored = writeUserMemory(CPU, Layout, Event.Arguments[0], Bytes);
  if (!Stored)
    return Stored.takeError();
  switch (*Stored) {
  case UserWriteResult::Stored:
    return Reply(0);
  case UserWriteResult::BadAddress:
    return Reply(uint64_t(0) - BadAddress);
  case UserWriteResult::MixedAccess:
    break;
  }
  return Stop(UnameMixedAccess);
}
} // namespace neverd::emulation::linux_model
