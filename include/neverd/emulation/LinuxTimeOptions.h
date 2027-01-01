//===- LinuxTimeOptions.h - Explicit guest clock observations ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXTIMEOPTIONS_H
#define NEVERD_EMULATION_LINUXTIMEOPTIONS_H

#include <cstdint>
#include <map>
#include <optional>

namespace neverd::emulation {
struct LinuxTimespec {
  int64_t Seconds = 0;
  int64_t Nanoseconds = 0;
};
struct LinuxTimezone {
  int32_t MinutesWest = 0;
  int32_t DSTTime = 0;
};
/// Explicit observations for Linux ELF64 and Android native workloads. Keys
/// are Linux clock IDs. An absent clock/timezone has no modeled value; zero
/// must be supplied explicitly. Encoded CPU clocks require a released GKI
/// contract or a closed task catalogue. Foreign process samples require
/// observed group leaders. Thread samples refer to local guest tasks and
/// the initial thread supplies the zero-target alias. Reads use no host time.
struct LinuxTimeOptions {
  std::map<int32_t, LinuxTimespec> Clocks;
  std::optional<LinuxTimezone> Timezone;
  /// Opt in to relative nanosleep without signals. Time advances to the next
  /// sleep deadline only when no guest thread can run. Realtime, monotonic,
  /// monotonic raw and boottime advance from independent declared epochs;
  /// CPU observations remain fixed.
  bool AdvanceOnIdle = false;
  /// Explicit deterministic virtual wall-time rate. Zero preserves a frozen
  /// clock during CPU execution. Account admitted instructions at stopped
  /// execution boundaries; this is not measured hardware or process CPU time.
  uint64_t NanosecondsPerInstruction = 0;
  /// Runtime hrtimer_resolution, in nanoseconds, and the target kernel's
  /// CONFIG_HZ. The two inputs are independent of virtual time advancement.
  std::optional<uint32_t> HRTimerResolutionNS;
  std::optional<uint32_t> TickHz;
  /// Observed availability of the RTC backing both alarm clocks. A supplied
  /// alarm timestamp also establishes availability.
  std::optional<bool> AlarmRTC;
};
} // namespace neverd::emulation
#endif
