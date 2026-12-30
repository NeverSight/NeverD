//===- LinuxSystemQuery.cpp - Guest CPU and memory observations ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// LP64 system and scheduler services for raw traps and Bionic.
/// The kernel owns the target layout and writes only its own mask extent.

#include "../LinuxSysinfo.h"
#include "LinuxKernelAvailability.h"
#include "LinuxServices.h"
#include "LinuxUserMemory.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>

namespace neverd::emulation::linux_model {
namespace {
// include/uapi/linux/sysinfo.h for both supported LP64 targets. The
// six bytes following procs and four after mem_unit are zeroed by Linux.
std::array<uint8_t, 112> sysinfoBytes(const LinuxSystemInfo &Info) {
  using namespace llvm::support::endian;
  std::array<uint8_t, 112> Bytes{};
  write64le(Bytes.data(), uint64_t(Info.Uptime));
  for (size_t I = 0; I < Info.Loads.size(); ++I)
    write64le(Bytes.data() + (I + 1) * 8, Info.Loads[I]);
  const SysinfoMemory<8> Memory(Info);
  llvm::copy(Memory.RAM, Bytes.begin() + Memory.RAMOffset);
  write64le(Bytes.data() + 64, Info.TotalSwap);
  write64le(Bytes.data() + 72, Info.FreeSwap);
  write16le(Bytes.data() + 80, Info.Processes);
  llvm::copy(Memory.High, Bytes.begin() + Memory.HighOffset);
  return Bytes;
}

using Reply = std::optional<uint64_t>;
struct QueryOutput {
  ExecutionBackend &CPU;
  const MemoryLayout &Layout;
  ProcessResult &Result;

  Reply stop(const char *Why) const {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = Why;
    return {};
  }

  llvm::Expected<Reply> copy(uint64_t Address, llvm::ArrayRef<uint8_t> Bytes,
                             uint64_t Success = 0) const {
    auto Stored = writeUserMemory(CPU, Layout, Address, Bytes);
    if (!Stored)
      return Stored.takeError();
    if (*Stored == UserWriteResult::MixedAccess)
      return stop(SystemMixedAccess);
    return Reply(*Stored == UserWriteResult::Stored ? Success
                                                    : uint64_t(0) - BadAddress);
  }
};

llvm::Expected<Reply> groupList(const QueryOutput &Out,
                                const LinuxProcOptions *Proc, int32_t Count,
                                uint64_t Address) {
  if (Count < 0)
    return Reply(uint64_t(0) - InvalidArgument);
  if (!Proc || !Proc->Groups)
    return Out.stop(GroupsObservation);
  const auto &Groups = *Proc->Groups;
  if (!Count)
    return Reply(Groups.size());
  if (uint32_t(Count) < Groups.size())
    return Reply(uint64_t(0) - InvalidArgument);
  // groups_to_user commits one gid_t at a time up to the first fault.
  for (uint32_t ID : Groups) {
    uint8_t Word[4];
    llvm::support::endian::write32le(Word, ID);
    auto Stored = Out.copy(Address, Word);
    if (!Stored || !*Stored || **Stored)
      return Stored;
    Address += sizeof(Word);
  }
  return Reply(Groups.size());
}

constexpr uint64_t NSPerSecond = 1'000'000'000;

// The LP64 rusage contains two old_timeval pairs and fourteen longs.
// Linux leaves unused counters (e.g. swaps and signals) at zero.
std::array<uint8_t, 144> usageBytes(const LinuxUsageSample &S) {
  using llvm::support::endian::write64le;
  std::array<uint8_t, 144> Bytes{};
  auto Time = [&](size_t At, uint64_t NS) {
    write64le(Bytes.data() + At, NS / NSPerSecond);
    write64le(Bytes.data() + At + 8, NS % NSPerSecond / 1000);
  };
  Time(0, S.UserNS);
  Time(16, S.SystemNS);
  write64le(Bytes.data() + 32, S.MaxRSSKiB);
  write64le(Bytes.data() + 64, S.MinorFaults);
  write64le(Bytes.data() + 72, S.MajorFaults);
  write64le(Bytes.data() + 88, S.InputBlocks);
  write64le(Bytes.data() + 96, S.OutputBlocks);
  write64le(Bytes.data() + 128, S.VoluntarySwitches);
  write64le(Bytes.data() + 136, S.InvoluntarySwitches);
  return Bytes;
}

llvm::Expected<Reply> usageQuery(const QueryOutput &Out,
                                 const LinuxResourceUsage *Usage,
                                 ServiceKind Kind,
                                 const ProcessServiceEvent &Event,
                                 uint32_t Current) {
  const auto &A = Event.Arguments;
  if (Kind == ServiceKind::Times) {
    if (!Usage || !Usage->ElapsedTicks)
      return Out.stop(TimesObservation);
    if (!A[0])
      return Reply(*Usage->ElapsedTicks);
    if (!Usage->Self || !Usage->Children)
      return Out.stop(TimesCounters);
    // Kernel nsec_to_clock_t uses USER_HZ for the four counters.
    static_assert(NSPerSecond % ClockTicks == 0);
    const uint64_t NS[] = {Usage->Self->UserNS, Usage->Self->SystemNS,
                           Usage->Children->UserNS, Usage->Children->SystemNS};
    std::array<uint8_t, 32> Bytes;
    for (size_t I = 0; I < std::size(NS); ++I)
      llvm::support::endian::write64le(Bytes.data() + 8 * I,
                                       NS[I] / (NSPerSecond / ClockTicks));
    return Out.copy(A[0], Bytes, *Usage->ElapsedTicks);
  }

  const int32_t Who = A[0];
  if (Who != -1 && Who != 0 && Who != 1)
    return Reply(uint64_t(0) - InvalidArgument);
  if (!Usage)
    return Out.stop(UsageObservation);
  if (Who == 1) {
    auto It = Usage->Threads.find(Current);
    if (It == Usage->Threads.end())
      return Out.stop(UsageObservation);
    return Out.copy(A[1], usageBytes(It->second));
  }
  const auto &Sample = Who == 0 ? Usage->Self : Usage->Children;
  if (!Sample)
    return Out.stop(UsageObservation);
  return Out.copy(A[1], usageBytes(*Sample));
}

llvm::Expected<Reply>
schedulingQuery(const QueryOutput &Out, const ProcessOptions &Options,
                const LinuxPriority &Priority, ServiceKind Kind,
                const ProcessServiceEvent &Event, uint32_t Current,
                llvm::function_ref<bool(uint32_t)> IsLocal) {
  const auto &A = Event.Arguments;
  const int32_t PID = A[0];
  const uint32_t Size = A[2];
  // Unlike sched_getparam and sched_getattr, sched_rr_get_interval
  // checks its destination at copy-out, after task lookup.
  if (PID < 0 ||
      ((Kind == ServiceKind::SchedGetParam ||
        Kind == ServiceKind::SchedGetAttr) &&
       !A[1]) ||
      (Kind == ServiceKind::SchedGetAttr &&
       (Size < SchedAttrVersion0 || Size > processPageSize(Options) ||
        uint32_t(A[3]))))
    return Reply(uint64_t(0) - InvalidArgument);
  const auto &Kernel = Options.LinuxKernel;
  const uint32_t ID = PID ? uint32_t(PID) : Current;
  if (!Kernel)
    return Out.stop(SchedulingObservation);
  if (!IsLocal(ID)) {
    if (!Kernel->Tasks)
      return Out.stop(SchedulingObservation);
    if (!Kernel->Tasks->contains(ID))
      return Reply(uint64_t(0) - NoSuchProcess);
  }
  auto It = Kernel->Scheduling.find(ID);
  if (It == Kernel->Scheduling.end())
    return Out.stop(SchedulingObservation);
  const auto &S = It->second;
  if (Kind == ServiceKind::SchedGetScheduler)
    return Reply(S.Policy | (S.ResetOnFork ? SchedResetOnFork : 0));

  using namespace llvm::support::endian;
  if (Kind == ServiceKind::SchedRRGetInterval) {
    if (!S.RRIntervalNS)
      return Out.stop(SchedulingInterval);
    uint8_t Bytes[16];
    write64le(Bytes, *S.RRIntervalNS / NSPerSecond);
    write64le(Bytes + 8, *S.RRIntervalNS % NSPerSecond);
    return Out.copy(A[1], Bytes);
  }
  if (Kind == ServiceKind::SchedGetParam) {
    uint8_t Bytes[4];
    write32le(Bytes, S.Priority);
    return Out.copy(A[1], Bytes);
  }
  if (!S.Attributes)
    return Out.stop(SchedulingAttributes);
  const auto &Attr = *S.Attributes;
  std::array<uint8_t, SchedAttrVersion1> Bytes{};
  const uint32_t Count = std::min<uint32_t>(Size, Bytes.size());
  write32le(Bytes.data(), Count);
  write32le(Bytes.data() + 4, S.Policy);
  write64le(Bytes.data() + 8,
            Attr.DeadlineFlags | (S.ResetOnFork ? SchedFlagResetOnFork : 0));
  if (S.Policy != SchedDeadline && S.Policy != SchedFIFO &&
      S.Policy != SchedRR) {
    auto Nice = Priority.niceValue(ID);
    if (!Nice)
      return Out.stop(SchedulingNice);
    write32le(Bytes.data() + 16, uint32_t(*Nice));
  }
  write32le(Bytes.data() + 20, S.Priority);
  write64le(Bytes.data() + 24, Attr.RuntimeNS);
  write64le(Bytes.data() + 32, Attr.DeadlineNS);
  write64le(Bytes.data() + 40, Attr.PeriodNS);
  write32le(Bytes.data() + 48, Attr.UtilMin);
  write32le(Bytes.data() + 52, Attr.UtilMax);
  // sched_attr_copy_to_user only writes the common prefix, including
  // non-word-aligned sizes between the two published structure versions.
  return Out.copy(A[1], llvm::ArrayRef<uint8_t>(Bytes).take_front(Count));
}
} // namespace

std::optional<uint32_t> LinuxServices::currentCPU(uint64_t Task) const {
  if (!Options.LinuxKernel || !Options.LinuxKernel->CPU)
    return std::nullopt;
  return TaskState.cpuAndNode(Task, *Options.LinuxKernel->CPU)[0];
}

llvm::Expected<std::optional<uint64_t>>
LinuxServices::affinity(ServiceKind Kind, const ProcessServiceEvent &Event,
                        uint32_t Current) {
  const auto &Kernel = *Options.LinuxKernel;
  const auto &Initial = *Kernel.CPU;
  const auto &A = Event.Arguments;
  QueryOutput Out{CPU, Layout, Result};
  const uint32_t Length = A[1];
  const uint32_t Size = std::min(Length, Initial.MaskBytes);
  const bool Set = Kind == ServiceKind::SchedSetAffinity;
  std::vector<uint8_t> Bytes(Size);
  if (Set) {
    // get_user_cpu_mask takes byte lengths, truncates before the copy and
    // zero-extends short inputs. Even an unknown PID comes after the copy.
    if (Size) {
      if (!Layout.containsUserRange(A[2], Size))
        return Reply(uint64_t(0) - BadAddress);
      auto Readable = CPU.canAccess(A[2], Size, Read | UserAccessible);
      if (!Readable)
        return Readable.takeError();
      if (!*Readable)
        return Reply(uint64_t(0) - BadAddress);
      if (auto E = CPU.read(A[2], Bytes))
        return std::move(E);
    }
  } else if (Length * 8U < Initial.NRCPUIds || Length % 8) {
    // sched_getaffinity validates the unsigned-int length before task
    // lookup. Both the multiplication and the cast are 32-bit.
    return Reply(uint64_t(0) - InvalidArgument);
  }
  const int32_t PID = A[0];
  if (PID < 0)
    return Reply(uint64_t(0) - NoSuchProcess);
  const uint32_t Target = PID ? uint32_t(PID) : Current;
  const auto Local = Files.localTask(Target);
  if (Local == LocalTaskState::Reaped)
    return Reply(uint64_t(0) - NoSuchProcess);
  if (Local == LocalTaskState::Unknown && Target != Current) {
    if (Kernel.Tasks && !Kernel.Tasks->contains(Target))
      return Reply(uint64_t(0) - NoSuchProcess);
    return Out.stop(AffinityTarget);
  }
  if (Set) {
    if (Initial.AllowedCPUs.empty())
      return Out.stop(AffinityObservation);
    if (auto It = Kernel.Scheduling.find(Target);
        It != Kernel.Scheduling.end() && It->second.Policy == SchedDeadline)
      return Out.stop(AffinityDeadline);
    return Reply(TaskState.setAffinity(Target, Initial, Bytes));
  }
  if (const auto *P = TaskState.placement(Target))
    return Out.copy(A[2], llvm::ArrayRef<uint8_t>(P->Mask).take_front(Size),
                    Size);
  for (auto ID : Initial.Affinity)
    Bytes[ID / 8] |= uint8_t(1U << (ID % 8));
  return Out.copy(A[2], Bytes, Size);
}

llvm::Expected<std::optional<uint64_t>>
LinuxServices::systemQuery(ServiceKind Kind, const ProcessServiceEvent &Event,
                           ThreadContext *Thread) {
  const auto &A = Event.Arguments;
  const auto &Kernel = Options.LinuxKernel;
  QueryOutput Out{CPU, Layout, Result};
  const uint32_t Current = Thread ? Thread->ID : ThreadID;
  auto IsLocal = [&](uint32_t PID) {
    return PID == Current || PID == ProcessID ||
           (Tasks && llvm::any_of(Tasks(), [&](const ProcTask &Task) {
              return Task.ID == PID;
            }));
  };
  if (Kind == ServiceKind::GetResUID || Kind == ServiceKind::GetResGID) {
    // The guest has one real, effective and saved ID. Linux uses three
    // ordered put_user calls, so a later fault keeps earlier writes visible.
    uint8_t Word[4];
    llvm::support::endian::write32le(
        Word, Kind == ServiceKind::GetResUID ? UserID : GroupID);
    for (unsigned I = 0; I != 2; ++I) {
      auto Stored = Out.copy(A[I], Word);
      if (!Stored || !*Stored || **Stored)
        return Stored;
    }
    return Out.copy(A[2], Word);
  }
  const LinuxProcOptions *Proc =
      Options.LinuxFiles && Options.LinuxFiles->DynamicProc
          ? &*Options.LinuxFiles->DynamicProc
          : nullptr;
  if (Kind == ServiceKind::GetGroups)
    return groupList(Out, Proc, int32_t(A[0]), A[1]);
  if (Kind == ServiceKind::GetPGID || Kind == ServiceKind::GetPgrp ||
      Kind == ServiceKind::GetSID) {
    const uint32_t PID = Kind == ServiceKind::GetPgrp ? 0 : uint32_t(A[0]);
    if (PID && !IsLocal(PID)) {
      if (PID <= INT32_MAX && Kernel && Kernel->Tasks &&
          Kernel->Tasks->contains(PID))
        return Out.stop("foreign task job control IDs are unmodeled");
      return Reply(uint64_t(0) - NoSuchProcess);
    }
    if (Kind == ServiceKind::GetSID) {
      if (!Proc || !Proc->SessionID)
        return Out.stop(SessionObservation);
      return Reply(*Proc->SessionID);
    }
    if (!Proc || !Proc->ProcessGroupID)
      return Out.stop(ProcessGroupObservation);
    return Reply(*Proc->ProcessGroupID);
  }
  if (Kind == ServiceKind::GetPPID) {
    if (!Proc)
      return Out.stop(ParentObservation);
    return Reply(Proc->ParentPID);
  }
  if (Kind == ServiceKind::Prctl) {
    auto Name = TaskState.name(Current, Options.LinuxFiles);
    if (!Name)
      return Out.stop(TaskNameObservation);
    std::array<uint8_t, TaskCommLength> Bytes{};
    std::copy(Name->begin(), Name->end(), Bytes.begin());
    return Out.copy(A[1], Bytes);
  }
  if (Kind == ServiceKind::GetRobustList) {
    const uint32_t Target = uint32_t(A[0]) ? uint32_t(A[0]) : Current;
    if (!IsLocal(Target)) {
      if (Target <= INT32_MAX && Kernel && Kernel->Tasks &&
          Kernel->Tasks->contains(Target))
        return Out.stop("foreign task robust list is unmodeled");
      return Reply(uint64_t(0) - NoSuchProcess);
    }
    // Linux stores the size first. A fault writing the head leaves that
    // first store visible, and aliases finish with the head value.
    uint8_t Word[8];
    llvm::support::endian::write64le(Word, RobustListHeadSize);
    auto Size = Out.copy(A[2], Word);
    if (!Size || !*Size || **Size)
      return Size;
    llvm::support::endian::write64le(Word, TaskState.robustHead(Target));
    return Out.copy(A[1], Word);
  }
  if (Kind == ServiceKind::GetRusage || Kind == ServiceKind::Times)
    return usageQuery(Out,
                      Kernel && Kernel->ResourceUsage ? &*Kernel->ResourceUsage
                                                      : nullptr,
                      Kind, Event, Current);
  if (Kind == ServiceKind::SchedGetScheduler ||
      Kind == ServiceKind::SchedGetParam || Kind == ServiceKind::SchedGetAttr ||
      Kind == ServiceKind::SchedRRGetInterval)
    return schedulingQuery(Out, Options, Priority, Kind, Event, Current,
                           IsLocal);
  if (Kind == ServiceKind::Sysinfo) {
    if (!Kernel || !Kernel->Sysinfo)
      return Out.stop(SysinfoObservation);
    return Out.copy(A[0], sysinfoBytes(*Kernel->Sysinfo), 0);
  }
  if (Kind == ServiceKind::SchedGetPriorityMin ||
      Kind == ServiceKind::SchedGetPriorityMax) {
    // The policy is an int. These bounds do not depend on a task's nice
    // value or on the set of CPUs the task may run on.
    switch (uint32_t(A[0])) {
    case SchedFIFO:
    case SchedRR:
      return Reply(Kind == ServiceKind::SchedGetPriorityMin ? SchedRTMinimum
                                                            : SchedRTMaximum);
    case SchedNormal:
    case SchedBatch:
    case SchedIdle:
    case SchedDeadline:
      return Reply(0);
    case SchedExt:
      if (!Kernel || !Kernel->GKI)
        return Out.stop(SchedExtObservation);
      if (gkiRules(*Kernel->GKI)->SchedExt)
        return Reply(0);
      break;
    }
    return Reply(uint64_t(0) - InvalidArgument);
  }
  if (Kind == ServiceKind::GetCPU && !A[0] && !A[1])
    return Reply(0);
  if (!Kernel || !Kernel->CPU)
    return Out.stop(CPUObservation);
  if (Kind == ServiceKind::GetCPU) {
    const auto Values = TaskState.cpuAndNode(Current, *Kernel->CPU);
    // Two independent put_user calls. A fault in the first one does
    // not prevent the second store. The obsolete cache is ignored.
    uint64_t Error = 0;
    for (unsigned I = 0; I != 2; ++I) {
      if (!A[I])
        continue;
      uint8_t Bytes[4];
      llvm::support::endian::write32le(Bytes, Values[I]);
      auto R = Out.copy(A[I], Bytes, 0);
      if (!R || !*R)
        return R;
      Error |= **R;
    }
    return Reply(Error);
  }
  return affinity(Kind, Event, Current);
}
} // namespace neverd::emulation::linux_model
