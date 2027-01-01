//===- LinuxRseq.cpp - Per-thread restartable sequence registration -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// kernel/rseq.c and include/uapi/linux/rseq.h. Model the idle registration
// area for LP64 tasks. Interrupting a user critical section needs the kernel's
// instruction-pointer fixup and signal protocol, so stop before resuming it.
//
//===----------------------------------------------------------------------===//

#include "LinuxKernelAvailability.h"
#include "LinuxTaskState.h"
#include "LinuxUserMemory.h"

#include "llvm/Support/Endian.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd::emulation::linux_model {
namespace {
using Reply = std::optional<uint64_t>;
constexpr uint32_t AreaSize = 32;
constexpr uint32_t Unregister = 1;
constexpr uint64_t CriticalSectionOffset = 8;

void unsupported(ProcessResult &Result, const char *Why) {
  Result.Stop = ProcessStopReason::UnsupportedService;
  Result.Diagnostic = Why;
}

llvm::Expected<Reply> criticalSection(ExecutionBackend &CPU, uint64_t Address) {
  std::array<uint8_t, 8> Bytes{};
  Address += CriticalSectionOffset;
  auto Accessible = CPU.canAccess(Address, Bytes.size(), Read | UserAccessible);
  if (!Accessible)
    return Accessible.takeError();
  if (!*Accessible)
    return Reply();
  if (auto E = CPU.read(Address, Bytes))
    return std::move(E);
  return llvm::support::endian::read64le(Bytes.data());
}

// Write the kernel-owned 32-bit words in order. Leave the critical-section
// pointer, flags, trailing padding and any extra user-provided space intact.
llvm::Expected<UserWriteResult>
publish(ExecutionBackend &CPU, const MemoryLayout &Layout,
        const LinuxRseqObservation &R, uint64_t Address,
        std::optional<std::array<uint32_t, 2>> Location) {
  const uint32_t ID = Location ? (*Location)[0] : 0;
  const uint32_t Node = Location ? (*Location)[1] : 0;
  const bool Extended = R.ABI != LinuxRseqABI::CPUId;
  const uint32_t CID = Location && Extended ? R.MMCIDs.at(ID) : 0;
  constexpr uint32_t Offsets[] = {0, 4, 20, 24};
  const uint32_t Values[] = {ID, Location ? ID : UINT32_MAX, Node, CID};
  for (unsigned I = 0; I != (Extended ? 4u : 2u); ++I) {
    uint8_t Bytes[4];
    llvm::support::endian::write32le(Bytes, Values[I]);
    auto Stored = writeUserMemory(CPU, Layout, Address + Offsets[I], Bytes);
    if (!Stored || *Stored != UserWriteResult::Stored)
      return Stored;
  }
  return UserWriteResult::Stored;
}
} // namespace

llvm::Expected<std::optional<uint64_t>>
LinuxTaskState::rseq(ExecutionBackend &CPU, const MemoryLayout &Layout,
                     uint64_t Task, const ProcessServiceEvent &Event,
                     const LinuxKernelOptions &Kernel, ProcessResult &Result) {
  const auto &A = Event.Arguments;
  const uint64_t Address = A[0];
  const uint32_t Length = A[1], Flags = A[2], Signature = A[3];
  const auto &R = *Kernel.Rseq;
  const bool V2 = R.ABI == LinuxRseqABI::V2;
  // Stable v2 kernels accept the default-on request even when slice
  // extension support is compiled out. No extension becomes available.
  constexpr uint32_t SliceDefaultOn = 2;
  if (Flags != 0 && Flags != Unregister && !(V2 && Flags == SliceDefaultOn))
    return Reply(uint64_t(0) - InvalidArgument);
  if (auto It = RseqAreas.find(Task); It != RseqAreas.end()) {
    const auto &Old = It->second;
    if (Address != Old.Address || Length != Old.Length)
      return Reply(uint64_t(0) - InvalidArgument);
    if (Signature != Old.Signature)
      return Reply(uint64_t(0) - PermissionDenied);
    if (Flags != Unregister)
      return Reply(uint64_t(0) - ResourceBusy);
    auto Reset = publish(CPU, Layout, R, Address, std::nullopt);
    if (!Reset)
      return Reset.takeError();
    if (*Reset != UserWriteResult::Stored) {
      if (!V2)
        return Reply(uint64_t(0) - BadAddress);
      // This ABI forces SIGSEGV after an unsuccessful reset.
      unsupported(Result, RseqDelivery);
      return Reply();
    }
    RseqAreas.erase(It);
    return Reply(0);
  }

  // The original 32-byte registration remains valid with every layout.
  const bool Original = Length == AreaSize;
  const uint32_t Align =
      Original ? AreaSize
               : rseqAuxValue(Kernel, AuxRseqAlign).value_or(AreaSize);
  if (Flags == Unregister || Length < AreaSize || Address % Align ||
      (!Original && (R.ABI == LinuxRseqABI::CPUId ||
                     Length < *rseqAuxValue(Kernel, AuxRseqFeatureSize))))
    return Reply(uint64_t(0) - InvalidArgument);
  if (!Layout.containsUserRange(Address, Length))
    return Reply(uint64_t(0) - BadAddress);
  if (V2) {
    // On kernels with the stable v2 layout and CONFIG_RSEQ_SLICE_EXTENSION=n,
    // registration clears rseq_cs and flags but leaves slice_ctrl alone.
    const uint8_t Zero[12] = {};
    auto Cleared =
        writeUserMemory(CPU, Layout, Address + CriticalSectionOffset, Zero);
    if (!Cleared)
      return Cleared.takeError();
    if (*Cleared != UserWriteResult::Stored)
      return Reply(uint64_t(0) - BadAddress);
  } else {
    auto CS = criticalSection(CPU, Address);
    if (!CS)
      return CS.takeError();
    if (!*CS) {
      if (R.ClearOnRegister)
        return Reply(uint64_t(0) - BadAddress);
      unsupported(Result, RseqDelivery);
      return Reply();
    }
    if (**CS) {
      if (!R.ClearOnRegister) {
        unsupported(Result, RseqActive);
        return Reply();
      }
      // The backport which clears stale TLS pointers on registration is
      // independent of the extension that added node_id and mm_cid.
      const uint8_t Zero[8] = {};
      auto Cleared =
          writeUserMemory(CPU, Layout, Address + CriticalSectionOffset, Zero);
      if (!Cleared)
        return Cleared.takeError();
      if (*Cleared != UserWriteResult::Stored)
        return Reply(uint64_t(0) - BadAddress);
    }
  }
  const auto Location = cpuAndNode(Task, *Kernel.CPU);
  auto Published = publish(CPU, Layout, R, Address, Location);
  if (!Published)
    return Published.takeError();
  if (*Published != UserWriteResult::Stored) {
    // A fault in notify_resume can force a signal after a successful
    // syscall. Returning -EFAULT here would tell the caller it could retry.
    unsupported(Result, RseqDelivery);
    return Reply();
  }
  RseqAreas.emplace(Task, RseqArea{Address, Length, Signature, Location[0]});
  return Reply(0);
}

llvm::Expected<bool>
LinuxTaskState::resumeRseq(ExecutionBackend &CPU, const MemoryLayout &Layout,
                           uint64_t Task, const LinuxKernelOptions &Kernel,
                           bool Signal, ProcessResult &Result) {
  const bool Switched = std::exchange(PreviousTask, Task) != Task;
  auto It = RseqAreas.find(Task);
  if (It == RseqAreas.end())
    return true;
  auto &Area = It->second;
  const auto Location = cpuAndNode(Task, *Kernel.CPU);
  if (!Switched && !Signal && Location[0] == Area.CPU)
    return true;
  auto CS = criticalSection(CPU, Area.Address);
  if (!CS)
    return CS.takeError();
  if (!*CS || **CS) {
    unsupported(Result, *CS ? RseqActive : RseqDelivery);
    return false;
  }
  auto Published = publish(CPU, Layout, *Kernel.Rseq, Area.Address, Location);
  if (!Published)
    return Published.takeError();
  if (*Published != UserWriteResult::Stored) {
    unsupported(Result, RseqDelivery);
    return false;
  }
  Area.CPU = Location[0];
  return true;
}
} // namespace neverd::emulation::linux_model
