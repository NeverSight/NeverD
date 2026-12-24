/* Switches inside a __try. */
extern int printf(const char *Format, ...);
extern void exit(int);

/* An access violation where Way has bit 3. */
__declspec(noinline) int work(int Way) {
  if (Way & 8)
    return *(volatile int *)(unsigned long long)(Way - 9);
  return Way + 1;
}

/* Keeps the value it is given. */
__declspec(noinline) void touch(int *Value) { *Value ^= 1; }

int kept_index(int Kind, int Way);

#if defined(_MSC_VER) && !defined(__clang__)
int kept_index(int Kind, int Way) {
  int Index = Kind, Result = 0;
  if ((unsigned)Kind > 4)
    return -1;
  touch(&Index);
  touch(&Index);
  __try {
    switch (Index) {
    case 0:
      Result = work(Way);
      break;
    case 1:
      Result = work(Way + 1) * 3;
      break;
    case 2:
      Result = 40;
      break;
    case 3:
      Result = work(Way | 1) - 5;
      break;
    case 4:
      Result = Way * 7;
      break;
    }
  } __except (1) {
    Result = -2 - Index;
  }
  return Result;
}
#endif

int main(void) {
  for (int Kind = -1; Kind < 6; ++Kind)
    for (int Way = 7; Way < 10; ++Way)
      printf("%d %d: %d\n", Kind, Way, kept_index(Kind, Way));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
