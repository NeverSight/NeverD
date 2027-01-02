//===- LinuxKernelAvailability.cpp - Explicit kernel absence --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxKernelAvailability.h"

#include "../LinuxSysinfo.h"

#include "neverd/emulation/Limits.h"

namespace neverd::emulation::linux_model {
const GKIRules *gkiRules(AndroidGKIKernel Kernel) {
  switch (Kernel) {
#define NEVERD_LINUX_GKI_KERNEL(                                               \
    Name, Label, Bool, ExtraTick, EmptyOF, ScanByte, WaitPriority, WakeCount,  \
    SeparateExclusive, WaitState, NextArgs, ClampNth, StackNumber, KVKernel,   \
    DebugFSDentry, Flags, Import, NonLeader, NameFirst, ExactWrite, Query,     \
    SelfGroup, FutexMode, ModeFirst, TimerIter, Epoll2, NullStat, ExtPolicy,   \
    RseqFields, MemFDExec, RejectDirectoryCreate, StripNonotify, NoAppend,     \
    Fchmod2)                                                                   \
  case AndroidGKIKernel::Name: {                                               \
    static constexpr GKIRules Rules{                                           \
        Flags,                                                                 \
        IOVectorImportKind::Import,                                            \
        NonLeader,                                                             \
        NameFirst ? LinuxXAttrQueryImport::NameBeforeTarget                    \
                  : LinuxXAttrQueryImport::TargetBeforeName,                   \
        ExactWrite,                                                            \
        Query,                                                                 \
        SelfGroup,                                                             \
        FutexABI::FutexMode,                                                   \
        ModeFirst,                                                             \
        TimerIter,                                                             \
        Epoll2,                                                                \
        StatusNullPath::NullStat,                                              \
        ExtPolicy,                                                             \
        RseqFields,                                                            \
        MemFDExec,                                                             \
        RejectDirectoryCreate,                                                 \
        StripNonotify,                                                         \
        NoAppend,                                                              \
        Fchmod2};                                                              \
    return &Rules;                                                             \
  }
#include "neverd/emulation/LinuxGKIKernels.def"
#undef NEVERD_LINUX_GKI_KERNEL
  }
  return nullptr;
}
std::optional<uint32_t> rseqAuxValue(const LinuxKernelOptions &Kernel,
                                     uint64_t Type) {
  if (!Kernel.Rseq || Kernel.Rseq->ABI == LinuxRseqABI::CPUId)
    return std::nullopt;
  const bool V2 = Kernel.Rseq->ABI == LinuxRseqABI::V2;
  if (Type == AuxRseqFeatureSize)
    return V2 ? 33u : 28u;
  if (Type == AuxRseqAlign)
    return V2 ? 64u : 32u;
  return std::nullopt;
}

std::optional<bool> eventFDExactWrite(const LinuxKernelOptions &Options) {
  if (!Options.GKI)
    return Options.EventFDExactWrite;
  if (const auto *Rules = gkiRules(*Options.GKI))
    return Rules->EventFDExactWrite;
  return std::nullopt;
}
std::optional<LinuxXAttrQueryImport>
xattrQueryImport(const LinuxKernelOptions &Options) {
  if (Options.XAttrQueryImport) {
    if (Options.GKI)
      return std::nullopt;
    switch (*Options.XAttrQueryImport) {
    case LinuxXAttrQueryImport::TargetBeforeName:
    case LinuxXAttrQueryImport::NameBeforeTarget:
      return Options.XAttrQueryImport;
    }
    return std::nullopt;
  }
  if (!Options.GKI)
    return std::nullopt;
  if (const auto *Rules = gkiRules(*Options.GKI))
    return Rules->XAttrQueryImport;
  return std::nullopt;
}
namespace {
bool validUsage(const LinuxResourceUsage &Usage, uint64_t PageSize) {
  auto Valid = [&](const LinuxUsageSample &S) {
    return S.UserNS <= INT64_MAX && S.SystemNS <= INT64_MAX &&
           S.MaxRSSKiB <= INT64_MAX && S.MaxRSSKiB % (PageSize / 1024) == 0 &&
           S.MinorFaults <= INT64_MAX && S.MajorFaults <= INT64_MAX &&
           S.InputBlocks <= INT64_MAX && S.OutputBlocks <= INT64_MAX &&
           S.VoluntarySwitches <= INT64_MAX &&
           S.InvoluntarySwitches <= INT64_MAX;
  };
  if ((!Usage.Self && !Usage.Children && !Usage.ElapsedTicks &&
       Usage.Threads.empty()) ||
      (Usage.Self && !Valid(*Usage.Self)) ||
      (Usage.Children && !Valid(*Usage.Children)) ||
      Usage.ElapsedTicks.value_or(0) > INT64_MAX ||
      Usage.Threads.size() > KernelTaskLimit)
    return false;
  for (const auto &[ID, S] : Usage.Threads)
    if (ID < ThreadID || ID > INT32_MAX || !Valid(S) ||
        (Usage.Self && S.MaxRSSKiB != Usage.Self->MaxRSSKiB))
      return false;
  return true;
}

bool validScheduling(const LinuxSchedulingObservation &S, bool Ext) {
  const bool RT = S.Policy == SchedFIFO || S.Policy == SchedRR;
  if (RT) {
    if (S.Priority < SchedRTMinimum || S.Priority > SchedRTMaximum)
      return false;
  } else if (S.Priority ||
             (S.Policy != SchedNormal && S.Policy != SchedBatch &&
              S.Policy != SchedIdle && S.Policy != SchedDeadline &&
              !(S.Policy == SchedExt && Ext))) {
    return false;
  }
  if (!S.Attributes)
    return true;
  const auto &A = *S.Attributes;
  if (A.UtilMin > A.UtilMax || A.UtilMax > SchedUtilLimit)
    return false;
  if (S.Policy == SchedDeadline)
    return A.RuntimeNS && A.RuntimeNS <= A.DeadlineNS &&
           A.DeadlineNS <= A.PeriodNS && A.PeriodNS <= INT64_MAX &&
           !(A.DeadlineFlags & ~SchedDeadlineFlags);
  // Non-real-time policies can report a time slice in sched_runtime.
  return !(A.PeriodNS || A.DeadlineNS || A.DeadlineFlags) &&
         (!RT || !A.RuntimeNS);
}
} // namespace

llvm::Error validateKernelOptions(const LinuxKernelOptions &Options) {
  using namespace neverd::limits::emulation;
  const uint64_t PageSize =
      Options.PageSize.value_or(LinuxKernelOptions::DefaultPageSize);
  // The narrower x86-64 constraint is checked once the ISA is known.
  if (!validPageSize(PageSize, GuestArchitecture::AArch64))
    return failure(KernelPageSize);
  if (Options.CPU) {
    const auto &C = *Options.CPU;
    if (C.NRCPUIds > KernelCPULimit || !C.Online || C.Online > C.Configured ||
        C.Configured > C.NRCPUIds || C.Node > INT32_MAX || C.MaskBytes % 8 ||
        C.MaskBytes > KernelCPULimit / 8 || C.MaskBytes * 8 < C.NRCPUIds ||
        !C.Affinity.contains(C.Current) || C.Affinity.size() > C.Online ||
        *C.Affinity.rbegin() >= C.NRCPUIds)
      return failure(KernelCPUInput);
    if (!C.AllowedCPUs.empty()) {
      if (C.AllowedCPUs.size() > C.Online)
        return failure(KernelCPUInput);
      for (const auto &[ID, Node] : C.AllowedCPUs)
        if (ID >= C.NRCPUIds || Node > INT32_MAX ||
            (ID == C.Current && Node != C.Node))
          return failure(KernelCPUInput);
      for (uint32_t ID : C.Affinity)
        if (!C.AllowedCPUs.contains(ID))
          return failure(KernelCPUInput);
    }
  }
  if (Options.Sysinfo) {
    const auto &S = *Options.Sysinfo;
    if (S.Uptime < 0 || !S.MemUnit || S.MemUnit > PageSize ||
        (S.MemUnit & (S.MemUnit - 1)) || !validRAMCounts(S) ||
        S.FreeSwap > S.TotalSwap)
      return failure(KernelSysinfoInput);
  }
  if (Options.ResidencyObservations) {
    if (Options.ResidencyObservations->size() > kMaxLinuxResidencyObservations)
      return failure(KernelOptions);
    uint64_t Total = 0;
    for (const auto &Observation : *Options.ResidencyObservations) {
      const uint64_t Size = Observation.Pages.size();
      if (!Size || Size > kMaxLinuxResidencyPages ||
          Observation.Address % PageSize ||
          Observation.Address > UINT64_MAX - Size * PageSize ||
          Size > kMaxLinuxResidencyObservationBytes - Total)
        return failure(KernelOptions);
      for (uint8_t State : Observation.Pages)
        if (State > 1)
          return failure(KernelOptions);
      Total += Size;
    }
  }
  if (Options.AnonymousVMANames &&
      *Options.AnonymousVMANames != LinuxAnonymousVMANames::AndroidUserPointer)
    return failure(KernelOptions);
  if (Options.XAttrQueryImport && !xattrQueryImport(Options))
    return failure(KernelOptions);
  if (Options.GKI) {
    const auto *Rules = gkiRules(*Options.GKI);
    const auto &Absent = Options.UnavailableSyscalls;
    if (!Rules || Options.EventFDExactWrite ||
        Absent.contains(LinuxUnavailableSyscall::PidFDOpen) ||
        Absent.contains(LinuxUnavailableSyscall::CloseRange) ||
        Absent.contains(LinuxUnavailableSyscall::Statx) ||
        Absent.contains(LinuxUnavailableSyscall::FaccessAt2) ||
        (Rules->FchmodAt2 &&
         Absent.contains(LinuxUnavailableSyscall::FchmodAt2)) ||
        (Rules->EpollPwait2 &&
         Absent.contains(LinuxUnavailableSyscall::EpollPwait2)))
      return failure(KernelOptions);
  }
  if (Options.Rseq) {
    const auto &R = *Options.Rseq;
    if (!Options.CPU ||
        Options.UnavailableSyscalls.contains(LinuxUnavailableSyscall::Rseq) ||
        (Options.GKI &&
         (R.ABI == LinuxRseqABI::V2 || gkiRules(*Options.GKI)->ExtendedRseq !=
                                           (R.ABI == LinuxRseqABI::Extended))))
      return failure(KernelRseqInput);
    const auto &C = *Options.CPU;
    if (R.ABI == LinuxRseqABI::CPUId) {
      if (!R.MMCIDs.empty())
        return failure(KernelRseqInput);
    } else {
      if (R.ABI != LinuxRseqABI::Extended &&
          (R.ABI != LinuxRseqABI::V2 || !R.ClearOnRegister))
        return failure(KernelRseqInput);
      const size_t Required = C.AllowedCPUs.empty() ? 1 : C.AllowedCPUs.size();
      if (R.MMCIDs.size() != Required)
        return failure(KernelRseqInput);
      for (const auto &[ID, CID] : R.MMCIDs)
        if (CID >= C.NRCPUIds ||
            (ID != C.Current && !C.AllowedCPUs.contains(ID)))
          return failure(KernelRseqInput);
    }
  }
  if (Options.ResourceUsage && !validUsage(*Options.ResourceUsage, PageSize))
    return failure(KernelUsageInput);
  if (Options.Scheduling.size() > KernelTaskLimit)
    return failure(KernelSchedulingInput);
  for (const auto &[ID, S] : Options.Scheduling)
    if (!ID || ID > INT32_MAX ||
        !validScheduling(S, Options.GKI && gkiRules(*Options.GKI)->SchedExt))
      return failure(KernelSchedulingInput);
  if (Options.Tasks) {
    if (Options.Tasks->size() > KernelTaskLimit)
      return failure(KernelOptions);
    for (const auto &[ID, Task] : *Options.Tasks)
      if (!ID || ID > INT32_MAX || (ID == ProcessID && !Task.GroupLeader))
        return failure(KernelOptions);
  }
  for (auto Call : Options.UnavailableSyscalls) {
    switch (Call) {
#define NEVERD_LINUX_UNAVAILABLE_SYSCALL(Name, Label, X64, ARM, Count)         \
  case LinuxUnavailableSyscall::Name:                                          \
    break;
#include "neverd/emulation/LinuxUnavailableSyscalls.def"
#undef NEVERD_LINUX_UNAVAILABLE_SYSCALL
    default:
      return failure(KernelOptions);
    }
  }
  return llvm::Error::success();
}
llvm::Error validateKernelPageInputs(const ProcessOptions &Options) {
  const uint64_t PageSize = processPageSize(Options);
  if (Options.LinuxFiles) {
    for (const auto &[FD, Metadata] : Options.LinuxFiles->StreamMetadata)
      if (Metadata.BlockSize != PageSize)
        return failure(StreamOptions);
    for (const auto &[Path, Device] : Options.LinuxFiles->Devices) {
      if (Device.KGSL && PageSize != LinuxKernelOptions::DefaultPageSize)
        return failure("KGSL requires 4096-byte guest pages");
      for (const auto &Mapping : Device.ReadOnlyMappings)
        if (Mapping.Offset % PageSize || Mapping.Bytes.size() % PageSize)
          return failure(DeviceOptions);
    }
  }
  if (Options.Android && Options.Android->AuxiliaryVector &&
      Options.LinuxKernel) {
    const auto &K = *Options.LinuxKernel;
    for (const auto &Entry : *Options.Android->AuxiliaryVector) {
      if (K.PageSize && Entry.Type == AuxPageSize && Entry.Value != PageSize)
        return failure("AT_PAGESZ disagrees with linux_kernel.page_size");
      if ((Entry.Type == AuxRseqFeatureSize || Entry.Type == AuxRseqAlign) &&
          (K.Rseq ||
           K.UnavailableSyscalls.contains(LinuxUnavailableSyscall::Rseq)) &&
          rseqAuxValue(K, Entry.Type) != Entry.Value)
        return failure(KernelRseqInput);
    }
  }
  return llvm::Error::success();
}
llvm::Error validateKernelTaskInputs(const ProcessOptions &Options) {
  if (!Options.LinuxKernel)
    return llvm::Error::success();
  const auto &Kernel = *Options.LinuxKernel;
  const uint64_t Count = Options.Android ? Options.Android->ThreadLimit : 1;
  auto Local = [&](uint32_t ID) {
    return ID >= ThreadID && ID - ThreadID < Count;
  };
  if (Kernel.ResourceUsage)
    for (const auto &[ID, Sample] : Kernel.ResourceUsage->Threads)
      if (!Local(ID))
        return failure(KernelUsageInput);
  for (const auto &[ID, Sample] : Kernel.Scheduling)
    if (!Local(ID) && (!Kernel.Tasks || !Kernel.Tasks->contains(ID)))
      return failure(KernelSchedulingInput);
  if (!Kernel.Tasks)
    return llvm::Error::success();
  // Static foreign observations must not occupy identities the guest thread
  // owner can publish later. The running group leader remains authoritative.
  if (Options.Android && Options.Android->ThreadLimit > 1)
    for (const auto &[ID, Task] : *Options.LinuxKernel->Tasks)
      if (ID > ThreadID &&
          uint64_t(ID) - ThreadID < Options.Android->ThreadLimit)
        return failure(KernelOptions);
  if (Options.LinuxPriority)
    for (const auto &[ID, Nice] : Options.LinuxPriority->Tasks)
      if (ID != ProcessID && !Options.LinuxKernel->Tasks->contains(ID))
        return failure(KernelOptions);
  return llvm::Error::success();
}
bool unavailableKernelService(
    ServiceKind Kind, const std::optional<LinuxKernelOptions> &Options) {
  if (!Options)
    return false;
  if (Options->GKI &&
      (Kind == ServiceKind::EpollPwait2 || Kind == ServiceKind::FchmodAt2))
    if (const auto *Rules = gkiRules(*Options->GKI))
      return Kind == ServiceKind::EpollPwait2 ? !Rules->EpollPwait2
                                              : !Rules->FchmodAt2;
  switch (Kind) {
#define NEVERD_LINUX_UNAVAILABLE_SYSCALL(Name, Label, X64, ARM, Count)         \
  case ServiceKind::Name:                                                      \
    return Options->UnavailableSyscalls.contains(LinuxUnavailableSyscall::Name);
#include "neverd/emulation/LinuxUnavailableSyscalls.def"
#undef NEVERD_LINUX_UNAVAILABLE_SYSCALL
  default:
    return false;
  }
}
} // namespace neverd::emulation::linux_model
