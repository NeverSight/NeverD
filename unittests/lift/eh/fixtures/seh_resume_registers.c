/* What the code a `__finally` leaves for finds in the registers. The unwind
   that takes it there gives the result register 0 and the registers a function
   preserves what they held where control left the `__try`. */
extern int printf(const char *Format, ...);
extern void exit(int);

/* An access violation where Way has bit 3. */
__declspec(noinline) int work(int Way) {
  if (Way & 8)
    return *(volatile int *)(unsigned long long)(Way - 9);
  return Way + 1;
}

/* The `__try` goes on to the place as well, with another number kept. */
int joined(int Way);
/* Nothing but the `__finally` leads to the place. */
int alone(int Way);
/* Both ways bring the same number kept. */
int kept(int Way);
/* The place returns what it finds. */
int returned(int Way);
/* The place is the handler of a `__try` around this one too, which finds the
   code of the exception. */
int handled(int Way, int Leave);

#if defined(_MSC_VER) && !defined(__clang__)
int joined(int Way) {
  int Kept = 5, Result = 0;
  __try {
    Result = work(Way);
  } __finally {
    if (_abnormal_termination())
      goto Place;
  }
  Kept = 9;
Place:
  return Result * 100 + Kept;
}

int alone(int Way) {
  int Kept = 5, Result = 0;
  __try {
    return work(Way);
  } __finally {
    if (_abnormal_termination())
      goto Place;
  }
Place:
  return Result * 100 + 1000 + Kept;
}

int kept(int Way) {
  int Result = 0;
  __try {
    Result = work(Way);
  } __finally {
    if (_abnormal_termination())
      goto Place;
  }
Place:
  return Result * 100 + Way;
}

int returned(int Way) {
  int Result = 0;
  __try {
    Result = work(Way);
  } __finally {
    if (_abnormal_termination())
      goto Place;
  }
Place:
  return Result;
}

int handled(int Way, int Leave) {
  int Result = 0, Kept = Leave + 40;
  __try {
    __try {
      return work(Way);
    } __finally {
      if (_abnormal_termination() && Leave)
        goto Place;
    }
  } __except (1) {
    Result = _exception_code();
  }
Place:
  return (Result & 0xFF) * 100 + Kept;
}
#endif

static int guarded(int (*Function)(int), int Way) {
  __try {
    return Function(Way);
  } __except (1) {
    return -1;
  }
}

int main(void) {
  for (int Way = 1; Way < 10; Way += 8) {
    printf("joined %d: %d\n", Way, guarded(joined, Way));
    printf("alone %d: %d\n", Way, guarded(alone, Way));
    printf("kept %d: %d\n", Way, guarded(kept, Way));
    printf("returned %d: %d\n", Way, guarded(returned, Way));
    for (int Leave = 0; Leave < 2; ++Leave)
      printf("handled %d %d: %d\n", Way, Leave, handled(Way, Leave));
  }
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
