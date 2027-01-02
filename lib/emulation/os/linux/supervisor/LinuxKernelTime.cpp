//===- LinuxKernelTime.cpp - Module clocks and conversions ----------------===//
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
#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <chrono>
#include <numeric>

namespace neverd::emulation::linux_supervisor {
namespace {
constexpr uint64_t Nanos = 1000000000, Micros = 1000000, Millis = 1000;
constexpr uint64_t UserHz = 100;

// kernel/time/timeconst.bc picks the first shift whose rounded-up
// multiplier sets bit 31. Scale can be either the numerator or denominator.
struct TimeRatio {
  uint64_t Multiplier, Power;
};
TimeRatio fixedRatio(uint64_t Numerator, uint64_t Denominator) {
  uint64_t Power = 1;
  while (Power * Numerator <= uint64_t(INT32_MAX) * Denominator)
    Power *= 2;
  return {(Power * Numerator + Denominator - 1) / Denominator, Power};
}

uint32_t fromTicks(uint64_t Ticks, uint64_t Hz, uint64_t Scale, uint64_t Mask) {
  if (Mask == UINT32_MAX && Scale % Hz != 0) {
    // i386 uses unsigned long for an integral division and the generated
    // reciprocal for fractional rates. Only milliseconds round upwards.
    if (Hz % Scale == 0) {
      const auto Ratio = Hz / Scale;
      return uint32_t(Ticks + Ratio - 1) / Ratio;
    }
    const auto [Multiplier, Power] = fixedRatio(Scale, Hz);
    const auto Bias = Scale == Millis ? Power - 1 : 0;
    return uint32_t((Ticks * Multiplier + Bias) / Power);
  }
  const auto Common = std::gcd(Scale, Hz);
  const auto Divisor = Hz / Common;
  const auto Bias = Scale == Millis ? Divisor - 1 : 0;
  return uint32_t((Ticks * (Scale / Common) + Bias) / Divisor);
}

uint64_t toTicks(uint32_t Value, uint64_t Hz, uint64_t Scale, uint64_t Mask) {
  const uint64_t MaxOffset = (Mask >> 2) - 1;
  if (Scale == Millis && Value > INT32_MAX)
    return MaxOffset;
  if ((Scale == Micros || Hz > Scale) &&
      Value > fromTicks(MaxOffset, Hz, Scale, Mask))
    return MaxOffset;
  if (Scale % Hz == 0)
    return ((Value + Scale / Hz - 1) & Mask) / (Scale / Hz);
  if (Hz % Scale == 0)
    return Value * (Hz / Scale);

  // The adjustment uses the reduced denominator. Exact rational division
  // can disagree near the unsigned upper limit.
  const auto [Multiplier, Power] = fixedRatio(Hz, Scale);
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

uint64_t clockToTicks(uint64_t Value, uint64_t Hz, uint64_t Mask) {
  if (Hz % UserHz == 0) {
    const auto Ratio = Hz / UserHz;
    return Value >= Mask / Ratio ? Mask : Value * Ratio;
  }
  const auto Limit = (Mask / Hz * UserHz) & Mask;
  return Value >= Limit ? Mask : Value * Hz / UserHz;
}

llvm::Expected<uint64_t> convert(llvm::StringRef Name, uint64_t Value,
                                 std::optional<uint64_t> Hz, uint64_t Mask) {
  if (!Hz)
    return failure(Name + " requires a tick_hz observation");
  if (Name == "__msecs_to_jiffies" || Name == "__usecs_to_jiffies")
    return toTicks(uint32_t(Value), *Hz,
                   Name == "__msecs_to_jiffies" ? Millis : Micros, Mask);
  if (Name == "jiffies_to_msecs" || Name == "jiffies_to_usecs")
    return fromTicks(Value, *Hz, Name == "jiffies_to_msecs" ? Millis : Micros,
                     Mask);
  if (Name == "nsecs_to_jiffies" || Name == "nsecs_to_jiffies64")
    return nanosToTicks(Value, *Hz);
  if (Name == "jiffies_to_clock_t")
    return ticksToClock(Value, *Hz);
  if (Name == "clock_t_to_jiffies")
    return clockToTicks(Value, *Hz, Mask);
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
      Name == "ktime_get_seconds" || Name == "ktime_get_mono_fast_ns" ||
      Name == "ktime_get_ts64")
    return Read(Time.MonotonicNS, "monotonic_ns");
  if (Name == "ktime_get_real" || Name == "ktime_get_real_ns" ||
      Name == "ktime_get_real_seconds" || Name == "__ktime_get_real_seconds" ||
      Name == "ktime_get_real_fast_ns" || Name == "ktime_get_real_ts64")
    return Read(Time.RealtimeNS, "realtime_ns");
  if (Name == "ktime_get_boottime" || Name == "ktime_get_boottime_ns" ||
      Name == "ktime_get_boottime_seconds" ||
      Name == "ktime_get_boot_fast_ns" || Name == "ktime_get_boottime_ts64")
    return Read(Time.BoottimeNS, "boottime_ns");
  if (Name == "ktime_get_clocktai" || Name == "ktime_get_clocktai_ns" ||
      Name == "ktime_get_clocktai_seconds" || Name == "ktime_get_tai_fast_ns" ||
      Name == "ktime_get_clocktai_ts64")
    return Read(Time.TAINs, "tai_ns");
  if (Name == "ktime_get_raw" || Name == "ktime_get_raw_ns" ||
      Name == "ktime_get_raw_fast_ns" || Name == "ktime_get_raw_ts64")
    return Read(Time.RawNS, "raw_ns");
  return failure("unmodeled kernel import: " + Name);
}

// Calendar fields in the module ABI are unsigned ints for mktime64 and
// signed ints in rtc_time. Keep the original 32-bit intermediate widths
// in kernel/time/time.c, including normalization of a leap second.
uint64_t calendarSeconds(uint32_t Year, uint32_t Month, uint32_t Day,
                         uint32_t Hour, uint32_t Minute, uint32_t Second) {
  Month -= 2;
  if (int32_t(Month) <= 0) {
    Month += 12;
    --Year;
  }
  const uint32_t Extra =
      Year / 4 - Year / 100 + Year / 400 + (367 * Month) / 12 + Day;
  const int64_t Days = int64_t(Extra) + Year * 365 - 719499;
  return uint64_t(((Days * 24 + Hour) * 60 + Minute) * 60 + Second);
}

// Zero-based month, including the sentinel for the end of December.
uint32_t beforeMonth(uint32_t Month, uint32_t Year) {
  constexpr uint16_t Starts[] = {0,   31,  59,  90,  120, 151, 181,
                                 212, 243, 273, 304, 334, 365};
  const bool Leap = Year % 4 == 0 && (Year % 100 != 0 || Year % 400 == 0);
  return Starts[Month] + uint32_t(Month > 1 && Leap);
}

uint32_t monthDays(uint32_t Month, uint32_t Year) {
  return beforeMonth(Month + 1, Year) - beforeMonth(Month, Year);
}

llvm::Error storeCalendar(KernelServices &Services, ExecutionBackend &CPU,
                          bool I386, bool RTC, int64_t Seconds, int32_t Offset,
                          uint64_t Address) {
  constexpr int64_t Day = 86400;
  // Split before adding the offset, so even INT64_MIN/MAX are defined.
  // time64_to_tm uses long for both temporaries. The RTC day is an int.
  int64_t Days = Seconds / Day;
  int64_t Within = Seconds % Day + Offset;
  if (I386)
    Within = int32_t(Within);
  Days += Within / Day;
  Within %= Day;
  if (Within < 0) {
    Within += Day;
    --Days;
  }
  const bool Narrow = RTC || I386;
  if (Narrow)
    Days = int32_t(Days);
  const int64_t Week = Narrow ? int32_t(Days + 4) : Days + 4;
  const auto Weekday = uint32_t((Week % 7 + 7) % 7);

  // The 6.12.y RTC path in drivers/rtc/lib.c keeps 4 * (days + 719468) + 3
  // in u32. The weekday above still refers to the original day count.
  if (RTC)
    Days = int64_t(uint32_t(Days + 719468) & 0x3fffffffU) - 719468;
  // Keep std::chrono's year in range by removing entire Gregorian cycles.
  constexpr int64_t Cycle = 146097;
  const std::chrono::year_month_day Date{
      std::chrono::sys_days{std::chrono::days{Days % Cycle}}};
  const int64_t Year = int(Date.year()) + 400 * (Days / Cycle);
  const uint32_t Month = unsigned(Date.month()) - 1;
  const uint32_t DateDay = unsigned(Date.day());
  const uint32_t YearDay = beforeMonth(Month, unsigned(int(Date.year()))) +
                           DateDay - (RTC ? 0u : 1u);

  using namespace llvm::support::endian;
  uint8_t Output[40] = {};
  write32le(Output, uint32_t(Within % 60));
  write32le(Output + 4, uint32_t(Within / 60 % 60));
  write32le(Output + 8, uint32_t(Within / 3600));
  write32le(Output + 12, DateDay);
  write32le(Output + 16, Month);
  if (Narrow) {
    write32le(Output + 20, uint32_t(Year - 1900));
    write32le(Output + 24, Weekday);
    write32le(Output + 28, YearDay);
    // rtc_time adds tm_isdst = 0 after the eight common fields.
    return Services.store(CPU, Address,
                          llvm::ArrayRef(Output).take_front(RTC ? 36 : 32));
  }
  // LP64 struct tm has a long year and four bytes of padding before it.
  // Leave that padding alone and commit both writes together.
  if (Address > UINT64_MAX - 39)
    return failure("kernel calendar destination overflow");
  write64le(Output + 24, uint64_t(Year - 1900));
  write32le(Output + 32, Weekday);
  write32le(Output + 36, YearDay);
  return Services.storePatches(
      CPU, {{Address, llvm::ArrayRef(Output).take_front(20)},
            {Address + 24, llvm::ArrayRef(Output).drop_front(24)}});
}
// The position of flags changed before the switch from counting printed
// messages to atomic credits. A debug spinlock can also shift all counters.
llvm::Expected<uint64_t> rateLimit(KernelServices &S, ExecutionBackend &CPU,
                                   const IntegerABIInfo &Info, uint64_t Address,
                                   uint64_t Function) {
  using namespace llvm::support::endian;
  using namespace limits::emulation;
  if (!S.RateLimit || !S.Time.Jiffies)
    return failure("___ratelimit requires ratelimit_layout and jiffies");
  const auto &[Lock, First, Left] = *S.RateLimit;
  const unsigned W = Info.WordSize;
  const unsigned BeginAt = llvm::alignTo(Lock + (First ? 20 : 16), W);
  const unsigned FlagsAt = First ? Lock + 16 : BeginAt + W;
  const unsigned Size = First ? BeginAt + W : FlagsAt + W;
  if (!Address || Address % W || Address > Info.wordMax() - (Size - 1))
    return failure("invalid ratelimit_state address");
  uint8_t Bytes[RateLimitABI::MaxLockSize + 32];
  if (auto E = readKernelBytes(CPU, Address,
                               llvm::MutableArrayRef(Bytes).take_front(Size),
                               S.Transferred, "ratelimit_state"))
    return std::move(E);

  const bool Busy = read32le(Bytes) != 0;
  const uint32_t Interval = read32le(Bytes + Lock),
                 Burst = read32le(Bytes + Lock + 4);
  uint32_t Count = read32le(Bytes + Lock + 8),
           Missed = read32le(Bytes + Lock + 12);
  uint32_t Flags = read32le(Bytes + FlagsAt);
  uint64_t Begin =
      W == 8 ? read64le(Bytes + BeginAt) : read32le(Bytes + BeginAt);
  if (Interval > INT32_MAX || Burst > INT32_MAX || Count > INT32_MAX ||
      Missed > INT32_MAX || Flags & ~(Left ? 3u : 1u) ||
      (!First && W == 8 && read32le(Bytes + FlagsAt + 4)))
    return failure("unsupported ratelimit_state counters or flags");
  constexpr uint32_t OnRelease = 1, Initialized = 2;
  const auto Now = *S.Time.Jiffies & Info.wordMax();
  std::optional<KernelServices::LogRecord> Warning;
  bool Allow = false;
  if (!Interval || (Left && !Burst)) {
    Allow = !Interval;
    if (Left && !Busy && (Interval || Burst))
      Flags &= ~Initialized;
  } else if (Busy) {
    // A failed trylock cannot renew the window. Only the atomic layout
    // can consume credits or charge a miss on this path.
    if (!Left)
      return 0;
    if ((Flags & Initialized) && Count) {
      --Count;
      Allow = true;
    }
  } else {
    if (Left && !(Flags & Initialized)) {
      Begin = Now;
      Count = Burst;
      Flags |= Initialized;
    } else if (!Left && !Begin) {
      Begin = Now;
    }
    // time_is_before_jiffies() is strict and wraps at unsigned long.
    if ((Begin + Interval - Now) & (Info.wordMax() / 2 + 1)) {
      Begin = Now;
      Count = Left ? Burst : 0;
      if (Missed && !(Flags & OnRelease)) {
        if (S.Log.size() >= kLinuxKernelMaxLogRecords)
          return failure("kernel log record budget exhausted");
        auto Name = S.string(CPU, Function, kLinuxKernelMaxLogBytes);
        if (!Name)
          return Name.takeError();
        auto &R = Warning.emplace();
        R.Text =
            *Name + ": " + std::to_string(Missed) + " callbacks suppressed";
        if (R.Text.size() + 1 > kLinuxKernelMaxLogBytes)
          return failure("kernel log record budget exhausted");
        R.Level = 4;
        R.Newline = true;
        Missed = 0;
      }
    }
    Allow = Left ? Count != 0 : Count < Burst;
    if (Allow)
      Count = Left ? Count - 1 : Count + 1;
  }
  if (!Allow) {
    if (Missed == INT32_MAX)
      return failure("ratelimit_state missed count overflow");
    ++Missed;
  }

  // Publish the changed words together, leaving lock and padding intact.
  llvm::SmallVector<BackingPatch, 5> Updates;
  auto Put = [&](unsigned At, uint32_t Value) {
    if (read32le(Bytes + At) != Value) {
      write32le(Bytes + At, Value);
      Updates.push_back({Address + At, llvm::ArrayRef(Bytes + At, 4)});
    }
  };
  Put(Lock + 8, Count);
  Put(Lock + 12, Missed);
  Put(FlagsAt, Flags);
  Put(BeginAt, uint32_t(Begin));
  if (W == 8)
    Put(BeginAt + 4, uint32_t(Begin >> 32));
  if (auto E = S.storePatches(CPU, Updates))
    return std::move(E);
  if (Warning)
    S.Log.push_back(std::move(*Warning));
  return Allow;
}

} // namespace

uint64_t KernelTime::minimumSleepTicks(uint32_t Msecs, uint64_t WordMax) const {
  // A positive timeout needs at least one tick even without CONFIG_HZ.
  return TickHz ? toTicks(Msecs, *TickHz, Millis, WordMax)
                : uint64_t(Msecs != 0);
}

llvm::Expected<uint64_t> KernelTime::sleepMilliseconds(uint64_t Ticks,
                                                       uint64_t WordMax) const {
  return convert("jiffies_to_msecs", Ticks, TickHz, WordMax);
}

llvm::Error KernelServices::timeCall(ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name,
                                     const uint64_t (&Args)[3]) {
  const auto &Info = ABI.info();
  const bool I386 = Info.Architecture == GuestArchitecture::X86;
  if (Name == "___ratelimit") {
    auto Value = rateLimit(*this, CPU, Info, Args[0], Args[1]);
    if (!Value)
      return Value.takeError();
    return CPU.writeRegister(Info.Result, {*Value, 0});
  }
  uint64_t Argument = Args[0];
  auto Return64 = [&](uint64_t Value) -> llvm::Error {
    if (I386)
      if (auto E = CPU.writeRegister(CPURegister::X86EDX, {Value >> 32, 0}))
        return E;
    return CPU.writeRegister(Info.Result, {Value & Info.wordMax(), 0});
  };
  auto StoreTimespec = [&](uint64_t Seconds, uint64_t Fraction) {
    uint8_t Bytes[16];
    llvm::support::endian::write64le(Bytes, Seconds);
    llvm::support::endian::write64le(Bytes + 8, Fraction);
    return store(CPU, Args[0],
                 llvm::ArrayRef(Bytes).take_front(8 + Info.WordSize));
  };
  if (Name == "mktime64") {
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    uint32_t Clock[3];
    for (unsigned I = 0; I < 3; ++I) {
      auto Part = ABI.readArgument(CPU, (*SP)[0], 3 + I);
      if (!Part)
        return Part.takeError();
      Clock[I] = uint32_t(*Part);
    }
    return Return64(calendarSeconds(uint32_t(Args[0]), uint32_t(Args[1]),
                                    uint32_t(Args[2]), Clock[0], Clock[1],
                                    Clock[2]));
  }
  if (Name == "time64_to_tm" || Name == "rtc_time64_to_tm") {
    const bool RTC = Name == "rtc_time64_to_tm";
    if (I386)
      Argument |= Args[1] << 32;
    const int32_t Offset = RTC ? 0 : int32_t(Args[I386 ? 2 : 1]);
    uint64_t Address = Args[I386 || !RTC ? 2 : 1];
    if (I386 && !RTC) {
      // regparm(3) exhausts EAX, EDX and ECX before the output pointer.
      auto SP = CPU.readRegister(Info.StackPointer);
      if (!SP)
        return SP.takeError();
      auto Dest = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!Dest)
        return Dest.takeError();
      Address = *Dest;
    }
    return storeCalendar(*this, CPU, I386, RTC, int64_t(Argument), Offset,
                         Address);
  }
  if (Name == "rtc_month_days" || Name == "rtc_year_days") {
    const bool Count = Name == "rtc_month_days";
    const uint32_t Month = uint32_t(Args[Count ? 0 : 1]);
    if (Month > 12 || (Count && Month == 12))
      return failure("invalid RTC month index");
    const uint32_t Value =
        Count ? monthDays(Month, uint32_t(Args[1]))
              : beforeMonth(Month, uint32_t(Args[2])) + uint32_t(Args[0]) - 1;
    return CPU.writeRegister(Info.Result, {Value, 0});
  }
  if (Name == "rtc_tm_to_time64" || Name == "rtc_valid_tm") {
    // Neither function consults weekday, day of year or daylight saving.
    if (Args[0] > Info.wordMax() - 23)
      return failure("kernel RTC input overflow");
    uint32_t Fields[6];
    for (unsigned I = 0; I < 6; ++I) {
      auto Part = readKernelWord<uint32_t>(CPU, Args[0] + 4 * I, Transferred,
                                           "rtc_time");
      if (!Part)
        return Part.takeError();
      Fields[I] = *Part;
    }
    const auto &[Second, Minute, Hour, Day, Month, Year] = Fields;
    if (Name == "rtc_tm_to_time64")
      return Return64(
          calendarSeconds(Year + 1900, Month + 1, Day, Hour, Minute, Second));
    const bool Valid = Year >= 70 && Year <= INT32_MAX - 1900 && Month < 12 &&
                       Day >= 1 && Day <= monthDays(Month, Year + 1900) &&
                       Hour < 24 && Minute < 60 && Second < 60;
    return CPU.writeRegister(Info.Result, {Valid ? 0u : uint32_t(-22), 0});
  }
  if (Name == "get_jiffies_64") {
    if (!Time.Jiffies)
      return failure("get_jiffies_64 requires jiffies");
    return Return64(*Time.Jiffies);
  }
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
    // i386 regparm(3) passes the hidden result pointer in EAX, then
    // the low and high words of ns in EDX and ECX. LP64 returns in
    // RAX:RDX or X0:X1. Avoid negating INT64_MIN in the normalization.
    if (I386)
      Argument = Args[1] | (Args[2] << 32);
    int64_t Sec = int64_t(Argument) / int64_t(Nanos);
    int64_t NS = int64_t(Argument) % int64_t(Nanos);
    if (NS < 0) {
      --Sec;
      NS += int64_t(Nanos);
    }
    if (I386) {
      if (auto E = StoreTimespec(Sec, NS))
        return E;
      return CPU.writeRegister(Info.Result, {Args[0], 0});
    }
    const auto Second = Info.Architecture == GuestArchitecture::X64
                            ? CPURegister::X64DX
                            : CPURegister::AArch64X1;
    if (auto E = CPU.writeRegister(Second, {uint64_t(NS), 0}))
      return E;
    return CPU.writeRegister(Info.Result, {uint64_t(Sec), 0});
  }
  if (!Name.starts_with("ktime_get") && Name != "__ktime_get_real_seconds") {
    if (I386 && (Name == "nsecs_to_jiffies" || Name == "nsecs_to_jiffies64"))
      Argument |= Args[1] << 32;
    auto Value = convert(Name, Argument, Time.TickHz, Info.wordMax());
    if (!Value)
      return Value.takeError();
    if (Name == "nsecs_to_jiffies64")
      return Return64(*Value);
    return CPU.writeRegister(Info.Result, {*Value & Info.wordMax(), 0});
  }
  auto NS = sample(Time, Name, uint32_t(Argument));
  if (!NS)
    return NS.takeError();
  if (Name.ends_with("_ts64"))
    return StoreTimespec(*NS / Nanos, *NS % Nanos);
  return Return64(Name.ends_with("_seconds") ? *NS / Nanos : *NS);
}
} // namespace neverd::emulation::linux_supervisor
