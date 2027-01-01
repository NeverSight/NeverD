//===- linux_kernel_calendar.c - Module calendar imports -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef long long Seconds;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_calendar\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct TM {
  int second, minute, hour, day, month;
  long year;
  int weekday, yearday;
};

struct RTC {
  int second, minute, hour, day, month, year, weekday, yearday, dst;
};

extern Seconds mktime64(unsigned, unsigned, unsigned, unsigned, unsigned,
                        unsigned);
extern void time64_to_tm(Seconds, int, struct TM *);
extern void rtc_time64_to_tm(Seconds, struct RTC *);
extern Seconds rtc_tm_to_time64(struct RTC *);
extern int rtc_valid_tm(struct RTC *);
extern int rtc_month_days(unsigned, unsigned);
extern int rtc_year_days(unsigned, unsigned, unsigned);

Seconds guest_mktime64(unsigned year, unsigned month, unsigned day,
                       unsigned hour, unsigned minute, unsigned second) {
  return mktime64(year, month, day, hour, minute, second);
}
void guest_time64_to_tm(Seconds time, int offset, struct TM *out) {
  time64_to_tm(time, offset, out);
}
void guest_rtc_time64_to_tm(Seconds time, struct RTC *out) {
  rtc_time64_to_tm(time, out);
}
Seconds guest_rtc_tm_to_time64(struct RTC *in) { return rtc_tm_to_time64(in); }
int guest_rtc_valid_tm(struct RTC *in) { return rtc_valid_tm(in); }
int guest_rtc_month_days(unsigned month, unsigned year) {
  return rtc_month_days(month, year);
}
int guest_rtc_year_days(unsigned day, unsigned month, unsigned year) {
  return rtc_year_days(day, month, year);
}

Word guest_calendar(void) {
  struct TM t;
  struct RTC rtc;
  if (mktime64(1969, 12, 31, 23, 59, 59) != -1 ||
      mktime64(2106, 2, 7, 6, 28, 16) != 4294967296LL)
    return 1;
  time64_to_tm(-1, 3600, &t);
  if (t.year != 70 || t.month || t.day != 1 || t.hour || t.minute != 59 ||
      t.second != 59 || t.weekday != 4 || t.yearday)
    return 2;
  rtc_time64_to_tm(951782400, &rtc);
  if (rtc.year != 100 || rtc.month != 1 || rtc.day != 29 || rtc.hour ||
      rtc.minute || rtc.second || rtc.weekday != 2 || rtc.yearday != 60 ||
      rtc.dst || rtc_valid_tm(&rtc) || rtc_tm_to_time64(&rtc) != 951782400)
    return 3;
  rtc.year = 200;
  if (rtc_valid_tm(&rtc) != -22 || rtc_month_days(1, 2100) != 28 ||
      rtc_year_days(1, 2, 2000) != 60)
    return 4;
  return 42;
}
