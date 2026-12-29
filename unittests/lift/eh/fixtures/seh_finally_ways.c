/* What runs when a scope is left some other way than by an exception: routines
   a termination handler calls that the function calls again for something else,
   one body for two scopes, ways out by goto, continue, break, return and
   __leave, and handlers that ask which it was. */
extern int printf(const char *Format, ...);
extern void exit(int);
int __cdecl _abnormal_termination(void);

#define NOINLINE __declspec(noinline)
int Trace;

NOINLINE int fail(int *Place) { return *Place; }
NOINLINE int note(int Value) {
  Trace = Trace * 10 + Value;
  return Value;
}

NOINLINE int after(int *Place) {
  int Result = 1;
  __try {
    Result = fail(Place);
  } __finally {
    note(3);
  }
  note(4);
  return Result;
}
NOINLINE int twice(int *Place, int Way) {
  int Result = 1;
  __try {
    Result = fail(Place);
  } __finally {
    note(3);
  }
  if (Way)
    note(3);
  __try {
    Result += fail(Place);
  } __finally {
    note(5);
  }
  if (Way)
    note(5);
  return Result;
}
NOINLINE int before(int *Place) {
  int Result = 1;
  note(3);
  __try {
    note(3);
    Result = fail(Place);
    note(6);
  } __finally {
    note(3);
  }
  return Result + note(3);
}
/* Both handlers do the same. */
NOINLINE int same(int *Place, int Way) {
  int Result = Way;
  __try {
    Result = fail(Place);
  } __finally {
    Result += 2;
    note(Result & 7);
  }
  Result *= 3;
  __try {
    Result += fail(Place);
  } __finally {
    Result += 2;
    note(Result & 7);
  }
  return Result;
}
NOINLINE int gone(int *Place, int Way) {
  int Result = 0;
  for (int I = 0; I < 4; ++I) {
    __try {
      Result += fail(Place);
      if (I == Way) {
        Result += 100;
        goto Out;
      }
      if (Result > 40)
        continue;
      Result += 1;
    } __finally {
      note(I + 1);
    }
    Result += 2;
  }
  return Result;
Out:
  return -Result;
}
NOINLINE int asked(int *Place, int Way) {
  int Result = Way;
  __try {
    if (Way == 1)
      return note(8) + Result;
    if (Way == 2)
      goto Out;
    if (Way == 3)
      __leave;
    Result += fail(Place);
  } __finally {
    note(_abnormal_termination() ? 7 : 2);
    Result += 10;
  }
  Result += 100;
Out:
  return Result * 2;
}
NOINLINE int around(int *Place, int Way) {
  int Result = 0;
  for (int I = 0; I < 3; ++I) {
    __try {
      __try {
        if (I == Way)
          continue;
        if (I + 3 == Way)
          break;
        Result += fail(Place);
        if (I + 6 == Way)
          __leave;
        Result += 10;
      } __finally {
        note(_abnormal_termination() ? 5 : 1);
      }
      Result += 100;
    } __finally {
      note(_abnormal_termination() ? 6 : 2);
    }
  }
  return Result;
}

#define CAUGHT(CALL)                                                           \
  __try {                                                                      \
    return CALL;                                                               \
  } __except (1) {                                                             \
    return -100;                                                               \
  }
NOINLINE int caught(int Which, int *Place, int Way) {
  CAUGHT(Which == 0   ? after(Place)
         : Which == 1 ? twice(Place, Way)
         : Which == 2 ? before(Place)
         : Which == 3 ? same(Place, Way)
         : Which == 4 ? gone(Place, Way)
         : Which == 5 ? asked(Place, Way)
                      : around(Place, Way))
}

void mainCRTStartup(void) {
  int Good = 5;
  int *Bad = (int *)16;
  for (int Which = 0; Which < 7; ++Which)
    for (int Way = 0; Way < 9; ++Way) {
      Trace = 0;
      int Result = caught(Which, &Good, Way);
      printf("%d %d: %d trace %d", Which, Way, Result, Trace);
      Trace = 0;
      Result = caught(Which, Bad, Way);
      printf(", %d trace %d\n", Result, Trace);
    }
  exit(0);
}
