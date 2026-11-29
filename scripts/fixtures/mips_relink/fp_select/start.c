typedef unsigned long long Bits;
typedef union {
  Bits raw;
  double number;
} Word;
extern double calc(int enabled, double on, double off);
extern int less_single(float, float, int, int);
extern int equal_globals(int, int);
extern void set_globals(double, double);
#ifdef CHECK_FP_CONDITION_MOVES
extern double select_ordered(float, float, double, double);
extern double select_unordered_or_ge(float, float, double, double);
#endif
extern __attribute__((noreturn)) void finish(int);

volatile double first_global, second_global;
static const Bits samples[][2] = {
    {0, 0x8000000000000000ULL},
    {0x7ff8000012345678ULL, 0xfff8000076543210ULL},
    {0x7ff0000000000000ULL, 0xfff0000000000000ULL},
    {0x0000000000000001ULL, 0x8000000000000001ULL}};
static const int conditions[] = {0, -1, 2};

__attribute__((noreturn, section(".text.start"))) void _start(void) {
  int direct = 1;
  int inverted = 1;
  for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
    Word a = {.raw = samples[i][0]}, b = {.raw = samples[i][1]};
#ifdef CHECK_FP_CONDITION_MOVES
    const float controls[] = {-1.0f, 1.0f, __builtin_nanf("")};
    for (unsigned j = 0; j < sizeof(controls) / sizeof(controls[0]); ++j) {
      Word ordered = {.number = select_ordered(controls[j], 1.0f, a.number, b.number)};
      Word inverse = {.number = select_unordered_or_ge(controls[j], 1.0f, a.number, b.number)};
      if (ordered.raw != (j == 0 ? a.raw : b.raw) ||
          inverse.raw != (j == 0 ? b.raw : a.raw))
        finish(185);
    }
#endif
    for (unsigned j = 0; j < sizeof(conditions) / sizeof(conditions[0]); ++j) {
      int cond = conditions[j];
      Word r = {.number = calc(cond, a.number, b.number)};
      direct &= r.raw == (cond ? a.raw : b.raw);
      inverted &= r.raw == (cond ? b.raw : a.raw);
    }
  }
  if (less_single(-1.25f, 2.5f, 53, 67) != 53 ||
      less_single(2.5f, -1.25f, 53, 67) != 67 ||
      less_single(1.0f, 1.0f, 53, 67) != 67)
    finish(181);
  set_globals(3.25, 3.25);
  if (equal_globals(3, 7) != 3)
    finish(182);
  set_globals(3.25, -3.25);
  if (equal_globals(3, 7) != 7)
    finish(183);
  finish(direct ? 41 : inverted ? 73 : 184);
}
