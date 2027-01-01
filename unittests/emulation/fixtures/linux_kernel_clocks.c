//===- linux_kernel_clocks.c - Clock consumer observations --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_clocks\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Device;
struct Clock;
extern struct Clock *devm_clk_get_optional(struct Device *, const char *);
extern struct Clock *
devm_clk_get_optional_enabled_with_rate(struct Device *, const char *, Word);
extern void devm_clk_put(struct Device *, struct Clock *);
extern struct Clock *clk_get(struct Device *, const char *);
extern void clk_put(struct Clock *);
extern int clk_prepare(struct Clock *);
extern int clk_enable(struct Clock *);
extern void clk_disable(struct Clock *);
extern void clk_unprepare(struct Clock *);
extern int clk_set_rate(struct Clock *, Word);
extern long clk_round_rate(struct Clock *, Word);
extern Word clk_get_rate(struct Clock *);
extern _Bool clk_is_match(const struct Clock *, const struct Clock *);

Word guest_clocks(struct Device *Dev) {
  struct Clock *C = devm_clk_get_optional(Dev, "bus");
  if ((Word)C >= (Word)-4095)
    return (Word)C == (Word)-517 ? 43 : 1;
  if (!C)
    return clk_get_rate(C) == 0 ? 44 : 2;
  long Rate = clk_round_rate(C, 24000001);
  if (Rate < 0) {
    devm_clk_put(Dev, C);
    return Rate == -22 ? 45 : 3;
  }
  if (clk_set_rate(C, Rate) || clk_get_rate(C) != 24000000 || clk_prepare(C))
    return 4;
  int Error = clk_enable(C);
  if (!Error)
    clk_disable(C);
  clk_unprepare(C);
  devm_clk_put(Dev, C);
  return Error == -5 ? 46 : Error ? 5 : 42;
}

Word guest_clock_pair(struct Device *Dev, struct Clock *Parent, Word Rate) {
  struct Clock *A = devm_clk_get_optional_enabled_with_rate(Dev, "ref", Rate);
  struct Clock *B = clk_get(Dev, 0);
  if (!clk_is_match(A, Parent) || clk_is_match(A, B))
    return 1;
  clk_put(B);
  devm_clk_put(Dev, A);
  return 42;
}

Word guest_clock_read(struct Clock *C) { return clk_get_rate(C); }
