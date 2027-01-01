//===- linux_kernel_delay.c - Observed waits in standalone modules -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_delay\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

extern volatile Word jiffies;
extern volatile unsigned long long jiffies_64;
extern long long ktime_get(void);
extern long long ktime_get_with_offset(int);
extern unsigned long long ktime_get_raw_fast_ns(void);
extern void msleep(unsigned);
extern void usleep_range(Word, Word);
extern void usleep_range_state(Word, Word, unsigned);
extern void __udelay(Word);
extern void __ndelay(Word);
extern void __const_udelay(Word);
extern Word msleep_interruptible(unsigned);

Word guest_delays(void) {
  if (jiffies != ~1UL || ktime_get() != 11)
    return 1;
  msleep(10);
  if (jiffies_64 != 1 || ktime_get() != 12000011)
    return 2;
  usleep_range(2000, 3000);
  if (jiffies != 2 || ktime_get_with_offset(0) != 16000022)
    return 3;
  usleep_range_state(50, 60, 2);
  usleep_range_state(70, 90, 0x402);
  if (ktime_get_with_offset(1) != 16120033)
    return 4;
  __udelay(3);
  __ndelay(7);
  __const_udelay(0x10c7);
  if (jiffies_64 != 2 || ktime_get_with_offset(2) != 16124051 ||
      ktime_get_raw_fast_ns() != 16124062)
    return 5;
  return 42;
}

Word guest_sleep(unsigned msecs) {
  msleep(msecs);
  return jiffies_64;
}

Word guest_range(Word min, Word max, unsigned state) {
  usleep_range_state(min, max, state);
  return ktime_get();
}

unsigned long long guest_wait_ticks(Word loops) {
  __const_udelay(loops);
  if (jiffies != (Word)jiffies_64)
    return 0;
  return jiffies_64;
}

Word guest_interruptible(void) { return msleep_interruptible(10); }

Word guest_interruptible_ms(unsigned msecs) {
  return msleep_interruptible(msecs);
}

Word guest_interruptible_series(void) {
  if (msleep_interruptible(7) != 8 || jiffies != 0 || ktime_get() != 4000003)
    return 1;
  if (msleep_interruptible(7) != 12 || jiffies != 0 || ktime_get() != 4000003)
    return 2;
  if (msleep_interruptible(12) || jiffies_64 != 4 || ktime_get() != 20000003)
    return 3;
  return 42;
}

extern long schedule_timeout(long);

Word guest_schedule(volatile unsigned *state, Word width, Word value,
                    Word timeout) {
  if (width == 4)
    *state = value;
  else if (width)
    *(volatile Word *)state = value;
  Word result = schedule_timeout(timeout);
  if (width && (width == 4 ? *state : *(volatile Word *)state))
    return ~0UL;
  return result;
}

extern long schedule_timeout_interruptible(long);
extern long schedule_timeout_uninterruptible(long);
extern long schedule_timeout_killable(long);
extern long schedule_timeout_idle(long);

Word guest_timeout(Word op, Word timeout) {
  switch (op) {
  case 0:
    return schedule_timeout_interruptible(timeout);
  case 1:
    return schedule_timeout_uninterruptible(timeout);
  case 2:
    return schedule_timeout_killable(timeout);
  default:
    return schedule_timeout_idle(timeout);
  }
}

Word guest_timeouts(void) {
  const Word forever = ~0UL >> 1;
  if (schedule_timeout_interruptible(5) != 2 || jiffies_64 != 1 ||
      ktime_get() != 12000009)
    return 1;
  if (schedule_timeout_uninterruptible(2) || jiffies != 4)
    return 2;
  if (schedule_timeout_killable(0) || jiffies != 4)
    return 3;
  if (schedule_timeout_idle(forever) != forever ||
      jiffies_64 != 0x100000006ULL || ktime_get() != 24000011)
    return 4;
  return 42;
}
