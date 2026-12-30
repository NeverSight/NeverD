//===- LinuxResourceLimits.cpp - Resource limit queries ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// getrlimit and prlimit64 following kernel/sys.c: task lookup, do_prlimit's
/// resource check, then the copy of the old limit. RLIMIT_STACK is the fixed
/// stack mapping, which never grows; RLIMIT_NOFILE is the declared
/// descriptor ceiling.
///
//===----------------------------------------------------------------------===//

#include "LinuxResourceLimits.h"

#include "LinuxUserMemory.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"

#include <array>

namespace neverd::emulation::linux_model {
llvm::Expected<std::optional<uint64_t>>
resourceLimit(ExecutionBackend &CPU, const MemoryLayout &Layout,
              const ProcessOptions &Options, ServiceKind Kind,
              const ProcessServiceEvent &Event,
              const std::function<bool(int32_t)> &TaskExists,
              ProcessResult &Result) {
  const bool Get = Kind == ServiceKind::GetResourceLimit;
  const auto &A = Event.Arguments;
  const int32_t Task = Get ? 0 : int32_t(uint32_t(A[0]));
  const uint32_t Resource = Get ? A[0] : A[1];
  const uint64_t OldLimit = Get ? A[1] : A[3];
  auto Unsupported = [&](std::string Text) {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = std::move(Text);
    return std::optional<uint64_t>();
  };
  if (!Get && A[2])
    return Unsupported(ResourceLimitWrite);
  if (Task && !TaskExists(Task))
    return std::optional<uint64_t>(uint64_t(0) - NoSuchProcess);
  if (Resource >= ResourceLimitCount)
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  // Only prlimit64 makes the output optional. getrlimit must attempt the
  // copy, even when the caller supplied a null pointer.
  if (!Get && !OldLimit)
    return std::optional<uint64_t>(0);
  uint64_t Limit;
  if (Resource == ResourceLimitStack)
    Limit = Options.StackSize;
  else if (Resource == ResourceLimitFiles && Options.LinuxFiles)
    Limit = Options.LinuxFiles->DescriptorLimit;
  else
    return Unsupported(llvm::formatv(ResourceLimitValue, Resource).str());
  std::array<uint8_t, ResourceLimitSize> Bytes;
  llvm::support::endian::write64le(Bytes.data(), Limit);
  llvm::support::endian::write64le(Bytes.data() + 8, Limit);
  auto Stored = writeUserMemory(CPU, Layout, OldLimit, Bytes);
  if (!Stored)
    return Stored.takeError();
  switch (*Stored) {
  case UserWriteResult::Stored:
    return std::optional<uint64_t>(0);
  case UserWriteResult::BadAddress:
    return std::optional<uint64_t>(uint64_t(0) - BadAddress);
  case UserWriteResult::MixedAccess:
    return Unsupported(ResourceLimitPartialOutput);
  }
  llvm_unreachable("unknown Linux user-copy outcome");
}
} // namespace neverd::emulation::linux_model
