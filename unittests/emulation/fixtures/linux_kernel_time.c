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

extern volatile Word jiffies;
extern volatile Word jiffies_64;
struct Timespec {
  long Seconds, Nanoseconds;
};
extern struct Timespec ns_to_timespec64(long);
extern long ktime_get(void);
extern long ktime_get_with_offset(int);
extern Word ktime_get_mono_fast_ns(void);
extern Word ktime_get_real_fast_ns(void);
extern Word ktime_get_boot_fast_ns(void);
extern Word ktime_get_tai_fast_ns(void);
extern Word ktime_get_raw_fast_ns(void);
extern void ktime_get_ts64(struct Timespec *);
extern void ktime_get_real_ts64(struct Timespec *);
extern void ktime_get_raw_ts64(struct Timespec *);

#define wrapper(Name, Result, Argument)                                        \
  extern Result Name(Argument);                                                \
  Word tick_##Name(Argument X) { return Name(X); }
wrapper(__msecs_to_jiffies, Word, unsigned)
    wrapper(__usecs_to_jiffies, Word, unsigned)
        wrapper(nsecs_to_jiffies, Word, Word)
            wrapper(nsecs_to_jiffies64, Word, Word)
                wrapper(jiffies_to_msecs, unsigned, Word)
                    wrapper(jiffies_to_usecs, unsigned, Word)
                        wrapper(jiffies_to_clock_t, Word, Word)
                            wrapper(clock_t_to_jiffies, Word, Word)

                                int guest_clocks(void) {
  if (jiffies != ~1UL || jiffies_64 != ~1UL || jiffies + 3 != 1)
    return 1;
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
  T = ns_to_timespec64(-__LONG_MAX__ - 1);
  if (T.Seconds != -9223372037L || T.Nanoseconds != 145224192)
    return 8;
  T = ns_to_timespec64(__LONG_MAX__);
  if (T.Seconds != 9223372036L || T.Nanoseconds != 854775807)
    return 9;
  return 0;
}

int guest_conversions(void) {
  // CONFIG_HZ_300 exercises all three rounding rules.
  if (__msecs_to_jiffies(10) != 3 || __msecs_to_jiffies(11) != 4 ||
      __msecs_to_jiffies(~0U) != (__LONG_MAX__ >> 1) - 1 ||
      __usecs_to_jiffies(3333) != 1 || __usecs_to_jiffies(3334) != 2)
    return 1;
  if (jiffies_to_msecs(1) != 4 || jiffies_to_usecs(1) != 3333 ||
      jiffies_to_msecs(3) != 10 || jiffies_to_usecs(3) != 10000)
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
