/* A function whose rarely run part stands apart from the rest, and one whose
   filter ends the program. */
extern int printf(const char *Format, ...);
extern int puts(const char *);
extern void exit(int);

/* The path through the code, as one number. */
#define STEP(N) (*Path = *Path * 31u + (N))

/* An access violation where Way has bit 3. */
__declspec(noinline) int work(int Way) {
  if (Way & 8)
    return *(volatile int *)(unsigned long long)(Way - 9);
  return Way + 1;
}

/* Ends the program from a filter. */
__declspec(noinline) void stop(void) {
  puts("stopped by the filter");
  exit(0);
}

int split_scopes(int Kind, const int *Value, unsigned *Path);
int checked_value(const int *Value);

#if defined(_MSC_VER) && !defined(__clang__)
int split_scopes(int Kind, const int *Value, unsigned *Path) {
  int Result = Kind;
  if (Kind & 1) {
    __try {
      __try {
        Result += work(Kind & 2 ? 9 : 2);
        STEP(1);
      } __finally {
        STEP(2 + (_abnormal_termination() != 0));
      }
    } __except (1) {
      STEP(4);
      Result += 50;
    }
  }
  __try {
    Result += *Value;
    STEP(5);
  } __except (1) {
    STEP(6);
    Result += 100;
  }
  return Result;
}

int checked_value(const int *Value) {
  __try {
    if (*Value < 0)
      __fastfail(5);
    return *Value;
  } __except (stop(), 0) {
  }
  return 0;
}
#endif

int main(void) {
  static const int Known = 7;
  for (int Kind = 0; Kind < 4; ++Kind)
    for (int Valid = 0; Valid < 2; ++Valid) {
      unsigned Path = 1;
      const int Result = split_scopes(Kind, Valid ? &Known : 0, &Path);
      printf("%d %d: %d %08x\n", Kind, Valid, Result, Path);
    }
  printf("checked %d\n", checked_value(&Known));
  checked_value(0);
  puts("not reached");
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
