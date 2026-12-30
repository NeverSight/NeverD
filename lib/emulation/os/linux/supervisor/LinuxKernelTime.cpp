//===- LinuxKernelTime.cpp - LP64 module time helpers --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A call observes one immutable set of clocks. Keep the arithmetic of
/// kernel/time/time.c, including its unsigned intermediate widths and the
/// different rounding conventions of the individual conversions.

#include "../LinuxTicks.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

#include <numeric>

namespace neverd::emulation::linux_supervisor {
namespace {
constexpr uint64_t Nanos = 1000000000, Micros = 1000000, Millis = 1000;
constexpr uint64_t MaxOffset = (INT64_MAX >> 1) - 1;
constexpr uint64_t UserHz = 100;

uint32_t fromTicks(uint64_t Ticks, uint64_t Hz, uint64_t Scale) {
  const auto Common = std::gcd(Scale, Hz);
  const auto Divisor = Hz / Common;
  const auto Bias = Scale == Millis ? Divisor - 1 : 0;
  return uint32_t((Ticks * (Scale / Common) + Bias) / Divisor);
}

uint64_t toTicks(uint32_t Value, uint64_t Hz, uint64_t Scale) {
  if (Scale == Millis && Value > INT32_MAX)
    return MaxOffset;
  if ((Scale == Micros || Hz > Scale) &&
      Value > fromTicks(MaxOffset, Hz, Scale))
    return MaxOffset;
  if (Scale % Hz == 0)
    return (Value + Scale / Hz - 1) / (Scale / Hz);
  if (Hz % Scale == 0)
    return Value * (Hz / Scale);

  // Reproduce the generated *_TO_HZ_MUL32/ADJ32/SHR32 constants from
  // kernel/time/timeconst.bc. The adjustment uses the reduced denominator.
  // Exact rational division can disagree near the unsigned upper limit.
  uint64_t Power = 1;
  while (Power * Hz <= uint64_t(INT32_MAX) * Scale)
    Power *= 2;
  const auto Multiplier = (Power * Hz + Scale - 1) / Scale;
  const auto Divisor = Scale / std::gcd(Scale, Hz);
  const auto Adjust = Power - (Power + Divisor - 1) / Divisor;
  return (Value * Multiplier + Adjust) / Power;
}

uint64_t nanosToTicks(uint64_t NS, uint64_t Hz) {
  if (Nanos % Hz == 0)
    return NS / (Nanos / Hz);
  if (Hz % 512 == 0)
    return NS * Hz / 512 / (Nanos / 512);
  return NS * 9 / ((Nanos * 9 + Hz / 2) / Hz);
}

uint64_t ticksToClock(uint64_t Ticks, uint64_t Hz) {
  const auto Tick = linux_model::tickNanoseconds(Hz);
  if (Tick % (Nanos / UserHz) == 0)
    return Hz < UserHz ? Ticks * (UserHz / Hz) : Ticks / (Hz / UserHz);
  return Ticks * Tick / (Nanos / UserHz);
}

uint64_t clockToTicks(uint64_t Value, uint64_t Hz) {
  if (Hz % UserHz == 0) {
    const auto Ratio = Hz / UserHz;
    return Value >= UINT64_MAX / Ratio ? UINT64_MAX : Value * Ratio;
  }
  return Value >= UINT64_MAX / Hz * UserHz ? UINT64_MAX : Value * Hz / UserHz;
}

llvm::Expected<uint64_t> convert(llvm::StringRef Name, uint64_t Value,
                                 std::optional<uint64_t> Hz) {
  if (!Hz)
    return failure(Name + " requires a tick_hz observation");
  if (Name == "__msecs_to_jiffies" || Name == "__usecs_to_jiffies")
    return toTicks(uint32_t(Value), *Hz,
                   Name == "__msecs_to_jiffies" ? Millis : Micros);
  if (Name == "jiffies_to_msecs" || Name == "jiffies_to_usecs")
    return fromTicks(Value, *Hz, Name == "jiffies_to_msecs" ? Millis : Micros);
  if (Name == "nsecs_to_jiffies" || Name == "nsecs_to_jiffies64")
    return nanosToTicks(Value, *Hz);
  if (Name == "jiffies_to_clock_t")
    return ticksToClock(Value, *Hz);
  if (Name == "clock_t_to_jiffies")
    return clockToTicks(Value, *Hz);
  return failure("unmodeled kernel import: " + Name);
}

llvm::Expected<uint64_t> sample(const KernelTime &Time, llvm::StringRef Name,
                                uint32_t Selector) {
  auto Read = [](std::optional<uint64_t> Value,
                 llvm::StringRef Key) -> llvm::Expected<uint64_t> {
    if (!Value)
      return failure("kernel time requires a " + Key + " observation");
    return *Value;
  };
  // enum tk_offsets from include/linux/timekeeping.h.
  if (Name == "ktime_get_with_offset") {
    switch (Selector) {
    case 0:
      return Read(Time.RealtimeNS, "realtime_ns");
    case 1:
      return Read(Time.BoottimeNS, "boottime_ns");
    case 2:
      return Read(Time.TAINs, "tai_ns");
    default:
      return failure("invalid ktime_get_with_offset selector");
    }
  }
  if (Name == "ktime_get" || Name == "ktime_get_ns" ||
      Name == "ktime_get_mono_fast_ns" || Name == "ktime_get_ts64")
    return Read(Time.MonotonicNS, "monotonic_ns");
  if (Name == "ktime_get_real" || Name == "ktime_get_real_ns" ||
      Name == "ktime_get_real_fast_ns" || Name == "ktime_get_real_ts64")
    return Read(Time.RealtimeNS, "realtime_ns");
  if (Name == "ktime_get_boottime" || Name == "ktime_get_boottime_ns" ||
      Name == "ktime_get_boot_fast_ns" || Name == "ktime_get_boottime_ts64")
    return Read(Time.BoottimeNS, "boottime_ns");
  if (Name == "ktime_get_clocktai" || Name == "ktime_get_clocktai_ns" ||
      Name == "ktime_get_tai_fast_ns" || Name == "ktime_get_clocktai_ts64")
    return Read(Time.TAINs, "tai_ns");
  if (Name == "ktime_get_raw" || Name == "ktime_get_raw_ns" ||
      Name == "ktime_get_raw_fast_ns" || Name == "ktime_get_raw_ts64")
    return Read(Time.RawNS, "raw_ns");
  return failure("unmodeled kernel import: " + Name);
}
} // namespace

uint64_t KernelTime::minimumSleepTicks(uint32_t Msecs) const {
  // A positive timeout needs at least one tick even without CONFIG_HZ.
  return TickHz ? toTicks(Msecs, *TickHz, Millis) : uint64_t(Msecs != 0);
}

llvm::Error KernelServices::timeCall(ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name, uint64_t Argument) {
  const auto &Info = ABI.info();
  if (Name.starts_with("round_jiffies")) {
    if (!Time.TickHz || !Time.Jiffies)
      return failure(Name + " requires tick_hz and jiffies");
    // kernel/time/timer.c, round_jiffies_common on CPU 0. All operations
    // use the guest's unsigned long, including the final time_after test.
    const uint64_t Mask = Info.wordMax();
    const uint64_t Now = *Time.Jiffies & Mask;
    const uint64_t Base = Name.ends_with("_relative") ? Now : 0;
    const uint64_t Original = (Base + Argument) & Mask;
    const uint64_t Hz = *Time.TickHz;
    const uint64_t Rem = Original % Hz;
    const bool Up = Name.starts_with("round_jiffies_up") || Rem >= Hz / 4;
    const uint64_t Rounded = (Original - Rem + (Up ? Hz : 0)) & Mask;
    const bool Future = ((Now - Rounded) & Mask) > (Mask >> 1);
    return CPU.writeRegister(
        Info.Result, {((Future ? Rounded : Original) - Base) & Mask, 0});
  }
  if (Name == "ns_to_timespec64") {
    // A two-long struct returns in RAX:RDX or X0:X1. Floor division
    // normalizes negative timestamps without negating INT64_MIN.
    int64_t Sec = int64_t(Argument) / int64_t(Nanos);
    int64_t NS = int64_t(Argument) % int64_t(Nanos);
    if (NS < 0) {
      --Sec;
      NS += int64_t(Nanos);
    }
    const auto Second = Info.Architecture == GuestArchitecture::X64
                            ? CPURegister::X64DX
                            : CPURegister::AArch64X1;
    if (auto E = CPU.writeRegister(Second, {uint64_t(NS), 0}))
      return E;
    return CPU.writeRegister(Info.Result, {uint64_t(Sec), 0});
  }
  if (!Name.starts_with("ktime_get")) {
    auto Value = convert(Name, Argument, Time.TickHz);
    if (!Value)
      return Value.takeError();
    return CPU.writeRegister(Info.Result, {*Value, 0});
  }
  auto NS = sample(Time, Name, uint32_t(Argument));
  if (!NS)
    return NS.takeError();
  if (!Name.ends_with("_ts64"))
    return CPU.writeRegister(Info.Result, {*NS, 0});
  uint8_t Bytes[16];
  llvm::support::endian::write64le(Bytes, *NS / Nanos);
  llvm::support::endian::write64le(Bytes + 8, *NS % Nanos);
  return store(CPU, Argument, Bytes);
}
} // namespace neverd::emulation::linux_supervisor
