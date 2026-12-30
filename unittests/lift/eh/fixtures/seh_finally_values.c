/* Variables a termination handler changes, which the code behind it reads in
   the register the handler left them in: on some ways only, in a loop, by
   address, and with one handler within another. */
extern int printf(const char *Format, ...);
extern void exit(int);

#define NOINLINE __declspec(noinline)
int Trace;

NOINLINE int fail(int *Place) { return *Place; }
NOINLINE int note(int Value) {
  Trace = Trace * 10 + Value;
  return Value;
}
NOINLINE void bump(int *Place) { *Place += 1; }

/* The variable is dead once the exception leaves the function. */
NOINLINE int leaving(int *Place, int Way) {
  int Result = 1;
  __try {
    Result = fail(Place);
  } __finally {
    if (Way > 2)
      Result += 3;
    else
      Result = note(Way) * 2;
  }
  return Result;
}
/* Two variables, a loop and a call in the handler. */
NOINLINE int paired(int *Place, int Way) {
  int Result = 1, Second = Way;
  __try {
    Result = fail(Place);
    Second = Result + 1;
  } __finally {
    for (int I = 0; I < Way; ++I) {
      Second += Result * I;
      if (I == 3)
        Second = note(Second & 7);
    }
    Result -= Second;
  }
  return Result * 100 + Second;
}
NOINLINE int sometimes(int *Place, int Way) {
  int Result = Way;
  __try {
    __try {
      Result = fail(Place) * 2;
    } __finally {
      if (Way & 1)
        Result = Result * 3 + 1;
      note(Way & 7);
    }
  } __except (1) {
    Result += 1000;
  }
  return Result;
}
NOINLINE int shared(int *Place, int Way) {
  int Result = Way;
  __try {
    __try {
      Result = fail(Place);
    } __finally {
      Result += 2;
      bump(&Result);
      if (Way)
        Result *= 2;
    }
  } __except (1) {
    Result += 1000;
  }
  return Result;
}
NOINLINE int within(int *Place, int Way) {
  int Result = Way;
  __try {
    __try {
      __try {
        Result += fail(Place);
      } __finally {
        if (Way > 1)
          Result = Result * 2;
      }
      Result += 7;
    } __finally {
      if (Way > 2)
        Result = note(Result & 7) + 1;
      Result += Way;
    }
  } __except (1) {
    Result += 1000;
  }
  return Result;
}
NOINLINE int looped(int *Place, int Count) {
  int Sum = 0, Last = 3;
  for (int I = 0; I < Count; ++I) {
    __try {
      __try {
        Sum += fail(I == 2 ? (int *)16 : Place);
      } __finally {
        Last = Last * 2 + I;
        if (I & 1)
          Sum += Last;
      }
      Sum ^= Last;
    } __except (1) {
      Sum += 500;
    }
  }
  return Sum * 10 + Last;
}

#define CAUGHT(CALL)                                                           \
  __try {                                                                      \
    return CALL;                                                               \
  } __except (1) {                                                             \
    return -100;                                                               \
  }
NOINLINE int caught_leaving(int *P, int W){CAUGHT(leaving(P, W))} NOINLINE
    int caught_paired(int *P, int W) {
  CAUGHT(paired(P, W))
}

void mainCRTStartup(void) {
  int Good = 5;
  int *Bad = (int *)16;
  for (int W = 0; W < 6; ++W) {
    Trace = 0;
    printf("leaving %d: %d", W, leaving(&Good, W));
    printf(" %d trace %d\n", caught_leaving(Bad, W), Trace);
    Trace = 0;
    printf("paired %d: %d", W, paired(&Good, W));
    printf(" %d trace %d\n", caught_paired(Bad, W), Trace);
    Trace = 0;
    printf("sometimes %d: %d", W, sometimes(&Good, W));
    printf(" %d trace %d\n", sometimes(Bad, W), Trace);
    printf("shared %d: %d %d\n", W, shared(&Good, W), shared(Bad, W));
    Trace = 0;
    printf("within %d: %d", W, within(&Good, W));
    printf(" %d trace %d\n", within(Bad, W), Trace);
    printf("looped %d: %d\n", W, looped(&Good, W));
  }
  exit(0);
}
