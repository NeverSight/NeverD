#ifndef NEVERD_TEST_MIPS_RELINK_FP_SELECT_UPGRADE_H
#define NEVERD_TEST_MIPS_RELINK_FP_SELECT_UPGRADE_H

typedef union {
  double number;
  unsigned long long raw;
} FPWord;

double calc(float a, float b, const volatile FPWord *values);
#ifdef USE_CLASSIC_FP_LOAD
double read_fp(const volatile FPWord *value);
#endif

#endif
