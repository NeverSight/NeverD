/* x87 code around a __try, in its handlers and before a jump out of it. */
extern int printf(const char *Format, ...);
extern void exit(int);

/* An access violation where Way has bit 3. */
__declspec(noinline) int work(int Way) {
  if (Way & 8)
    return *(volatile int *)(unsigned long long)(Way - 9);
  return Way + 1;
}

int x87_scopes(int Way, double *Out);

#if defined(_MSC_VER) && !defined(__clang__)
/* What seh_x87.s holds, as C: MSVC keeps no x87 code for x64. */
int x87_scopes(int Way, double *Out) {
  int Result = 100;
  *Out = 1.0L + 1.0L;
  __try {
    __try {
      if (Way == 2)
        goto Out;
      Result = work(Way);
    } __finally {
      *Out = (long double)*Out + 1.0L;
    }
  } __except (1) {
    *Out = (long double)*Out * *Out;
    Result = 200;
  }
Out:
  *Out = (long double)*Out + *Out;
  return Result;
}
#endif

int main(void) {
  for (int Way = 1; Way < 10; ++Way) {
    double Out = 0;
    const int Result = x87_scopes(Way, &Out);
    printf("%d: %d %d\n", Way, Result, (int)(Out * 8));
  }
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
