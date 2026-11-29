#include "upgrade.h"

extern __attribute__((noreturn)) void finish(int);
static const FPWord cases[][2] = {
    {{.raw = 0}, {.raw = 0x8000000000000000ULL}},
    {{.raw = 0x7ff8000012345678ULL}, {.raw = 0xfff8000076543210ULL}},
    {{.raw = 0x7ff0000000000000ULL}, {.raw = 0xfff0000000000000ULL}},
    {{.raw = 1}, {.raw = 0x8000000000000001ULL}}};
static const struct {
  float input;
  unsigned original_index;
  unsigned replacement_index;
} controls[] = {{-1.0f, 0, 1},
                {1.0f, 1, 0},
                {2.0f, 1, 0},
                {-0.0f, 0, 1},
                {0.0f, 1, 1},
                {__builtin_nanf(""), 1, 0},
                {-__builtin_nanf(""), 0, 0}};

#ifdef USE_CLASSIC_FP_LOAD
__attribute__((noinline)) double read_fp(const volatile FPWord *value) {
  return value->number;
}
#endif

__attribute__((noreturn, section(".text.start"))) void _start(void) {
#ifdef USE_CLASSIC_FP_LOAD
  // Keep $t9 in the loaded .reginfo register mask in both links, including
  // when the replacement can perform the double load itself.
  double (*volatile invoke)(float, float, const volatile FPWord *) = calc;
#else
  double (*const invoke)(float, float, const volatile FPWord *) = calc;
#endif
  int original = 1, replacement = 1;
  for (unsigned i = 0; i != sizeof(cases) / sizeof(cases[0]); ++i) {
    for (unsigned j = 0; j != sizeof(controls) / sizeof(controls[0]); ++j) {
      FPWord observed = {.number = invoke(controls[j].input, 1.0f, cases[i])};
      original &= observed.raw == cases[i][controls[j].original_index].raw;
      replacement &=
          observed.raw == cases[i][controls[j].replacement_index].raw;
    }
  }
  finish(original ? 41 : replacement ? 73 : 184);
}
