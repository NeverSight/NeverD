/* Termination handlers that leave their __try for several places. */
extern int printf(const char *Format, ...);
extern void exit(int);

/* The path through the code, as one number. */
#define STEP(N) (*Path = *Path * 31u + (N))

/* An access violation where Way has bit 3. */
__declspec(noinline) int work(int Way) {
  if (Way & 8)
    return *(volatile int *)(unsigned long long)(Way - 9);
  return Way + 1;
}

/* One handler goes on inside the __try around its own and at two places
   outside it, whose handler runs first. */
int leave_enclosing(int Mode, int Way, unsigned *Path);
/* A handler with a __try/__finally of its own: both leave for places of the
   function. */
int leave_nested(int Mode, int Way, int Inner, unsigned *Path);

#if defined(_MSC_VER) && !defined(__clang__)
int leave_enclosing(int Mode, int Way, unsigned *Path) {
  int Result = 1;
  __try {
    __try {
      STEP(1);
      if (Mode == 1)
        goto Out;
      if (Mode == 2)
        Result += work(9);
      STEP(2);
    } __finally {
      STEP(3 + (_abnormal_termination() != 0));
      if (Way == 1)
        goto First;
      if (Way == 2)
        goto Inside;
      if (Way == 3)
        goto Second;
      STEP(5);
    }
    STEP(6);
  Inside:
    STEP(7);
  } __finally {
    STEP(8 + (_abnormal_termination() != 0));
  }
  STEP(10);
  return Result;
First:
  STEP(11);
  return Result + 1000;
Second:
  STEP(12);
  return Result + 2000;
Out:
  STEP(13);
  return Result + 3000;
}

int leave_nested(int Mode, int Way, int Inner, unsigned *Path) {
  int Result = 1;
  __try {
    STEP(20);
    if (Mode == 1)
      goto Out;
    if (Mode == 2)
      Result += work(9);
    STEP(21);
  } __finally {
    STEP(22 + (_abnormal_termination() != 0));
    __try {
      STEP(24);
      if (Way == 1)
        goto First;
      if (Way == 2)
        goto Second;
      STEP(25);
    } __finally {
      STEP(26 + (_abnormal_termination() != 0));
      if (Inner == 1)
        goto First;
      if (Inner == 2)
        goto Third;
      STEP(28);
    }
    if (Way == 3)
      goto Third;
    STEP(29);
  }
  STEP(30);
  return Result;
First:
  STEP(31);
  return Result + 1000;
Second:
  STEP(32);
  return Result + 2000;
Third:
  STEP(33);
  return Result + 4000;
Out:
  STEP(34);
  return Result + 3000;
}
#endif

static int guarded(int Nested, int Mode, int Way, int Inner, unsigned *Path) {
  __try {
    return Nested ? leave_nested(Mode, Way, Inner, Path)
                  : leave_enclosing(Mode, Way, Path);
  } __except (_exception_code() == 0xC0000005 ? 1 : 0) {
    STEP(40);
    return -1;
  }
}

int main(void) {
  for (int Mode = 0; Mode < 3; ++Mode)
    for (int Way = 0; Way < 4; ++Way)
      for (int Inner = 0; Inner < 4; ++Inner) {
        unsigned Path = 1;
        const int Result =
            guarded(Inner != 3, Mode, Way, Inner == 3 ? 0 : Inner, &Path);
        printf("%d %d %d: %d %08x\n", Mode, Way, Inner, Result, Path);
      }
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
