//===- linux_kernel_time.c - Kernel clocks and jiffies --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_time\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

typedef unsigned long long U64;
typedef long long S64;
extern volatile Word jiffies;
extern volatile U64 jiffies_64;
extern U64 get_jiffies_64(void);
extern S64 ktime_get_seconds(void);
extern S64 ktime_get_real_seconds(void);
extern S64 __ktime_get_real_seconds(void);
extern S64 ktime_get_boottime_seconds(void);
extern S64 ktime_get_clocktai_seconds(void);
struct Timespec {
  S64 Seconds;
  long Nanoseconds;
};
extern struct Timespec ns_to_timespec64(S64);
extern S64 ktime_get(void);
extern S64 ktime_get_with_offset(int);
extern U64 ktime_get_mono_fast_ns(void);
extern U64 ktime_get_real_fast_ns(void);
extern U64 ktime_get_boot_fast_ns(void);
extern U64 ktime_get_tai_fast_ns(void);
extern U64 ktime_get_raw_fast_ns(void);
extern void ktime_get_ts64(struct Timespec *);
extern void ktime_get_real_ts64(struct Timespec *);
extern void ktime_get_raw_ts64(struct Timespec *);

extern Word __msecs_to_jiffies(unsigned);
extern Word __usecs_to_jiffies(unsigned);
extern Word nsecs_to_jiffies(U64);
extern U64 nsecs_to_jiffies64(U64);
extern unsigned jiffies_to_msecs(Word);
extern unsigned jiffies_to_usecs(Word);
extern Word jiffies_to_clock_t(Word);
extern Word clock_t_to_jiffies(Word);

Word tick___msecs_to_jiffies(unsigned x) { return __msecs_to_jiffies(x); }
Word tick___usecs_to_jiffies(unsigned x) { return __usecs_to_jiffies(x); }
Word tick_nsecs_to_jiffies(U64 x) { return nsecs_to_jiffies(x); }
U64 tick_nsecs_to_jiffies64(U64 x) { return nsecs_to_jiffies64(x); }
Word tick_jiffies_to_msecs(Word x) { return jiffies_to_msecs(x); }
Word tick_jiffies_to_usecs(Word x) { return jiffies_to_usecs(x); }
Word tick_jiffies_to_clock_t(Word x) { return jiffies_to_clock_t(x); }
Word tick_clock_t_to_jiffies(Word x) { return clock_t_to_jiffies(x); }

int guest_clocks(void) {
  if (jiffies != ~1UL || jiffies_64 != ~1ULL || jiffies + 3 != 1)
    return 1;
  if (get_jiffies_64() != ~1ULL || ktime_get_seconds() ||
      ktime_get_real_seconds() != 2 || __ktime_get_real_seconds() != 2 ||
      ktime_get_boottime_seconds() || ktime_get_clocktai_seconds())
    return 10;
  if (ktime_get() != 0 || ktime_get_mono_fast_ns() != 0 ||
      ktime_get_real_fast_ns() != 2000000037 ||
      ktime_get_boot_fast_ns() != 42 || ktime_get_tai_fast_ns() != 301 ||
      ktime_get_raw_fast_ns() != 3222222222UL)
    return 2;
  if (ktime_get_with_offset(0) != 2000000037 ||
      ktime_get_with_offset(1) != 42 || ktime_get_with_offset(2) != 301)
    return 3;
  struct Timespec T;
  ktime_get_ts64(&T);
  if (T.Seconds || T.Nanoseconds)
    return 4;
  ktime_get_real_ts64(&T);
  if (T.Seconds != 2 || T.Nanoseconds != 37)
    return 5;
  ktime_get_raw_ts64(&T);
  if (T.Seconds != 3 || T.Nanoseconds != 222222222)
    return 6;
  T = ns_to_timespec64(-1000000001);
  if (T.Seconds != -2 || T.Nanoseconds != 999999999)
    return 7;
  T = ns_to_timespec64(-__LONG_LONG_MAX__ - 1);
  if (T.Seconds != -9223372037LL || T.Nanoseconds != 145224192)
    return 8;
  T = ns_to_timespec64(__LONG_LONG_MAX__);
  if (T.Seconds != 9223372036LL || T.Nanoseconds != 854775807)
    return 9;
  return 0;
}

// Use a high word in both the scalar and the seconds field. A canary
// directly after the 12-byte i386 object detects an LP64-sized store.
int guest_wide_clock(void) {
  struct {
    struct Timespec value;
    volatile Word guard;
  } output;
  output.guard = 0x5a17;
  ktime_get_ts64(&output.value);
  if (output.guard != 0x5a17 || output.value.Seconds != 9223372036LL ||
      output.value.Nanoseconds != 854775807)
    return 1;
  if (ktime_get() != __LONG_LONG_MAX__ || ktime_get_seconds() != 9223372036LL ||
      ktime_get_mono_fast_ns() != __LONG_LONG_MAX__ ||
      ktime_get_with_offset(2) != 0x123456789abcdefLL)
    return 2;
  return 0;
}

int guest_conversions(void) {
  // CONFIG_HZ_300 exercises all three rounding rules.
  if (__msecs_to_jiffies(10) != 3 || __msecs_to_jiffies(11) != 4 ||
      __msecs_to_jiffies(~0U) != (__LONG_MAX__ >> 1) - 1 ||
      __usecs_to_jiffies(3333) != 1 || __usecs_to_jiffies(3334) != 2)
    return 1;
  // At 300 Hz the i386 reciprocal is 0xd5555556 / 2^30, just
  // above 10/3. The kernel rounds three ticks up to 11 ms there.
  if (jiffies_to_msecs(1) != 4 || jiffies_to_usecs(1) != 3333 ||
      jiffies_to_msecs(3) != (sizeof(Word) == 4 ? 11 : 10) ||
      jiffies_to_usecs(3) != 10000)
    return 2;
  if (nsecs_to_jiffies(3333333) != 0 || nsecs_to_jiffies64(3333334) != 1)
    return 3;
  if (clock_t_to_jiffies(100) != 300 || jiffies_to_clock_t(300) != 99 ||
      clock_t_to_jiffies(~0UL) != ~0UL)
    return 4;
  return 0;
}

Word guest_ticks(void) { return jiffies; }
void guest_tick_write(void) { jiffies = 7; }
Word guest_offset(unsigned Selector) { return ktime_get_with_offset(Selector); }
void guest_bad_time(void) { ktime_get_ts64((struct Timespec *)&jiffies); }

// The flags moved ahead of begin before the counter switched direction.
struct LegacyRate {
  unsigned Lock, Interval, Burst, Printed, Missed;
  Word Begin, Flags;
};
struct CompactRate {
  unsigned Lock, Interval, Burst, Printed, Missed, Flags;
  Word Begin;
};
struct CreditRate {
  unsigned Lock[16], Interval, Burst, Left, Missed, Flags;
  Word Begin;
};
extern int ___ratelimit(void *, const char *);

Word guest_rate_printed(struct LegacyRate *rs) {
  rs->Interval = 10;
  rs->Burst = 2;
  rs->Printed = 2;
  rs->Begin = (Word)-7;
  if (___ratelimit(rs, 0) || rs->Missed != 1 || rs->Begin != (Word)-7)
    return 1;
  rs->Begin = (Word)-8;
  if (!___ratelimit(rs, "rate_sample") || rs->Missed || rs->Printed != 1 ||
      rs->Begin != 3)
    return 2;
  rs->Lock = 1;
  if (___ratelimit(rs, 0) || rs->Lock != 1 || rs->Printed != 1 || rs->Missed)
    return 3;
  rs->Interval = 0;
  return ___ratelimit(rs, 0) ? 42 : 4;
}

Word guest_rate_compact(struct CompactRate *rs) {
  rs->Interval = 10;
  rs->Burst = 1;
  rs->Flags = 1;
  rs->Missed = 2;
  rs->Begin = (Word)-8;
  if (!___ratelimit(rs, 0) || rs->Begin != 3 || rs->Missed != 2 ||
      rs->Printed != 1)
    return 1;
  if (___ratelimit(rs, 0) || rs->Missed != 3 || rs->Flags != 1)
    return 2;
  return 42;
}

Word guest_rate_remaining(struct CreditRate *rs) {
  rs->Lock[7] = 0x5a5a5a5a;
  rs->Interval = 10;
  rs->Burst = 2;
  if (!___ratelimit(rs, 0) || rs->Begin != 3 || rs->Flags != 2 || rs->Left != 1)
    return 1;
  rs->Lock[0] = 1;
  if (!___ratelimit(rs, 0) || rs->Left || ___ratelimit(rs, 0) ||
      rs->Missed != 1 || rs->Lock[0] != 1)
    return 2;
  rs->Lock[0] = 0;
  rs->Begin = (Word)-8;
  if (!___ratelimit(rs, "rate_sample") || rs->Left != 1 || rs->Missed)
    return 3;
  rs->Burst = 0;
  if (___ratelimit(rs, 0) || rs->Flags || rs->Missed != 1)
    return 4;
  return rs->Lock[7] == 0x5a5a5a5a ? 42 : 5;
}

Word guest_rate_bad_name(struct LegacyRate *rs) {
  rs->Interval = 10;
  rs->Burst = 2;
  rs->Printed = 2;
  rs->Missed = 1;
  rs->Begin = (Word)-8;
  return ___ratelimit(rs, (const char *)0x60001000);
}
