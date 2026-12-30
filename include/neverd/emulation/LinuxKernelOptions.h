//===- LinuxKernelOptions.h - Explicit Linux kernel contracts ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELOPTIONS_H
#define NEVERD_EMULATION_LINUXKERNELOPTIONS_H
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace neverd::emulation {
enum class AndroidGKIKernel {
#define NEVERD_LINUX_GKI_KERNEL(Name, Label, ...) Name,
#include "neverd/emulation/LinuxGKIKernels.def"
#undef NEVERD_LINUX_GKI_KERNEL
};
enum class LinuxUnavailableSyscall {
#define NEVERD_LINUX_UNAVAILABLE_SYSCALL(Name, Label, X64, ARM, Count) Name,
#include "neverd/emulation/LinuxUnavailableSyscalls.def"
#undef NEVERD_LINUX_UNAVAILABLE_SYSCALL
};
/// A live task in the guest PID namespace, observed at workload start.
struct LinuxKernelTask {
  bool GroupLeader = true;
};
/// The observed import order for getxattr/lgetxattr/fgetxattr requests.
enum class LinuxXAttrQueryImport { TargetBeforeName, NameBeforeTarget };
/// Legacy Android VMA names borrow a guest pointer until proc reads the name.
enum class LinuxAnonymousVMANames { AndroidUserPointer };
/// Query-time states for an exact rounded mincore request, consumed once.
/// Each byte is zero or one; these are not initial RAM contents.
struct LinuxResidencyObservation {
  uint64_t Address = 0;
  std::vector<uint8_t> Pages;
};
/// The identity uname reports beyond the system name and machine, which the
/// profile and the guest architecture fix: each field at most 64 bytes, the
/// kernel's __NEW_UTS_LEN, with no NUL.
struct LinuxKernelIdentity {
  std::string NodeName, Release, Version, DomainName;
};
/// Initial placement and effective affinity of the entry task.
/// The observed kernel mask width can exceed the rounded CPU ID range.
/// Configured and Online are system counts, independent of the task mask.
struct LinuxCPUObservation {
  uint32_t Current = 0, Node = 0, NRCPUIds = 0, MaskBytes = 0;
  uint32_t Configured = 0, Online = 0;
  std::set<uint32_t> Affinity;
  /// Active CPUs permitted by the task's cpuset, mapped to NUMA nodes.
  /// An empty map leaves placement read-only.
  std::map<uint32_t, uint32_t> AllowedCPUs;
};
/// Kernel layouts for LP64 restartable sequences. V2 selects a 33-byte
/// feature area on a stable kernel built without time slice extensions.
enum class LinuxRseqABI { CPUId, Extended, V2 };
/// Extended layouts also publish a NUMA node and one concurrency ID per
/// allowed CPU. These IDs are fixed observations for this guest address space.
struct LinuxRseqObservation {
  LinuxRseqABI ABI = LinuxRseqABI::CPUId;
  bool ClearOnRegister = false;
  std::map<uint32_t, uint32_t> MMCIDs;
};
/// Values returned by the LP64 sysinfo syscall. Loads use SI_LOAD_SHIFT,
/// memory counts use MemUnit bytes, and uptime is already in whole seconds.
struct LinuxSystemInfo {
  int64_t Uptime = 0;
  std::array<uint64_t, 3> Loads{};
  uint64_t TotalRAM = 0, FreeRAM = 0, SharedRAM = 0, BufferRAM = 0;
  uint64_t TotalSwap = 0, FreeSwap = 0;
  uint16_t Processes = 0;
  uint64_t TotalHigh = 0, FreeHigh = 0;
  uint32_t MemUnit = 0;
};
/// A fixed Linux rusage observation. Both getrusage and times derive their
/// time fields from the same nanosecond counters.
struct LinuxUsageSample {
  uint64_t UserNS = 0, SystemNS = 0, MaxRSSKiB = 0;
  uint64_t MinorFaults = 0, MajorFaults = 0;
  uint64_t InputBlocks = 0, OutputBlocks = 0;
  uint64_t VoluntarySwitches = 0, InvoluntarySwitches = 0;
};
struct LinuxResourceUsage {
  std::optional<LinuxUsageSample> Self, Children;
  std::map<uint32_t, LinuxUsageSample> Threads;
  /// Return value of times in USER_HZ units, independent of CONFIG_HZ.
  std::optional<uint64_t> ElapsedTicks;
};

/// Additional values observed by sched_getattr. Fair policies read the
/// live nice value from LinuxPriority so changes stay visible to queries.
struct LinuxSchedulingAttributes {
  uint64_t RuntimeNS = 0, DeadlineNS = 0, PeriodNS = 0;
  uint32_t UtilMin = 0, UtilMax = 0, DeadlineFlags = 0;
};
struct LinuxSchedulingObservation {
  uint32_t Policy = 0, Priority = 0;
  bool ResetOnFork = false;
  std::optional<LinuxSchedulingAttributes> Attributes;
  /// Observed sched_rr_get_interval result. Zero is an unlimited slice.
  std::optional<uint64_t> RRIntervalNS;
};

/// Explicit Linux kernel contracts and observed absent kernel interfaces.
/// Unmodeled interfaces retain their unsupported execution boundary.
struct LinuxKernelOptions {
  std::set<LinuxUnavailableSyscall> UnavailableSyscalls;
  /// Explicit released Android common kernel contract. Android API levels
  /// alone do not select a kernel. Only implemented services use this value.
  std::optional<AndroidGKIKernel> GKI;
  /// Independent xattr query import order, mutually exclusive with GKI.
  /// It supplies no attribute values, namespace policy or other kernel rules.
  std::optional<LinuxXAttrQueryImport> XAttrQueryImport;
  /// Optional closed catalogue of additional live tasks. The running process
  /// is always a live group leader. An absent catalogue leaves foreign task
  /// lookup unsupported; an explicitly empty one observes no additional tasks.
  /// Independent of GKI: this supplies CPU-clock task identities, not pidfd
  /// release rules or observations for other services.
  std::optional<std::map<uint32_t, LinuxKernelTask>> Tasks;
  /// Independent, opt-in anonymous VMA naming contract. Neither an Android
  /// API level nor GKI selects this legacy user-pointer representation.
  std::optional<LinuxAnonymousVMANames> AnonymousVMANames;
  /// Missing or exhausted observations do not imply residency. Only live
  /// anonymous allocations made through the Linux memory owner are admitted.
  std::optional<std::vector<LinuxResidencyObservation>> ResidencyObservations;
  /// The declared utsname; without it, uname stops.
  std::optional<LinuxKernelIdentity> Identity;
  std::optional<LinuxCPUObservation> CPU;
  std::optional<LinuxSystemInfo> Sysinfo;
  /// Whether eventfd rejects writes larger than eight bytes. GKI supplies
  /// this rule when selected. Ordinary eight-byte transfers need neither.
  std::optional<bool> EventFDExactWrite;
  /// Userspace translation granule in bytes. AArch64 also admits 16 and
  /// 64 KiB. Absence keeps the 4 KiB layout without supplying an auxv entry.
  static constexpr uint32_t DefaultPageSize = 4096;
  std::optional<uint32_t> PageSize;
  std::optional<LinuxResourceUsage> ResourceUsage;
  /// Scheduling queries require a live task and a sample for its exact ID.
  std::map<uint32_t, LinuxSchedulingObservation> Scheduling;
  /// Omit for unknown rseq support. A disabled syscall is declared separately.
  std::optional<LinuxRseqObservation> Rseq;
};
} // namespace neverd::emulation
#endif
