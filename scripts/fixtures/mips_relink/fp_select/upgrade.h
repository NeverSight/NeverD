#ifndef NEVERD_TEST_MIPS_RELINK_FP_SELECT_UPGRADE_H
#define NEVERD_TEST_MIPS_RELINK_FP_SELECT_UPGRADE_H

typedef union {
  double number;
  unsigned long long raw;
} FPWord;

double calc(float a, float b, const volatile FPWord *values);

#endif
