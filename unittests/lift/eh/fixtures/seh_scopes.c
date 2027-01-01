/* Scopes of every kind: a constant filter, filters that ask for the code and
   the record of the exception, a termination handler within a scope, scopes
   within scopes and in a loop, values set in a handler, an exception raised by
   a filter and one raised by a termination handler that another one runs. */
extern int printf(const char *Format, ...);
extern void exit(int);
unsigned long __cdecl _exception_code(void);
void *__cdecl _exception_info(void);
int __cdecl _abnormal_termination(void);

struct Record {
  unsigned long Code, Flags;
  struct Record *Next;
  void *Address;
  unsigned long Count;
  unsigned long long Information[1];
};
struct Pointers {
  struct Record *Record;
  void *Context;
};
int Trace;
unsigned Tally;

__declspec(noinline) int fail(int *Place) { return *Place; }
__declspec(noinline) int divide(int A, int B) { return A / B; }
__declspec(noinline) int step(unsigned Factor, int Answer) {
  Tally *= Factor;
  return Answer;
}

__declspec(noinline) int constant(int *Place) {
  int Result = 1;
  __try {
    Result = fail(Place);
  } __except (1) {
    Result = 42;
  }
  return Result;
}
__declspec(noinline) int coded(int A, int B) {
  int Result = 1;
  __try {
    Result = divide(A, B);
  } __except (_exception_code() == 0xC0000094 ? 1 : 0) {
    Result = -7;
  }
  return Result + 1;
}
__declspec(noinline) int choose(unsigned long Code, struct Pointers *Pointers,
                                int *Seen) {
  *Seen = (int)Pointers->Record->Count;
  return Code == 0xC0000005 && Pointers->Record->Code == Code;
}
__declspec(noinline) int informed(int *Place, int Key) {
  int Seen = 0, Result = 0;
  __try {
    Result = fail(Place) + Key;
  } __except (choose(_exception_code(), _exception_info(), &Seen)) {
    Result = Seen * 100 + Key;
  }
  return Result;
}
__declspec(noinline) int cleaned(int *Place, int Key) {
  int Result = Key;
  __try {
    __try {
      Result += fail(Place);
    } __finally {
      Trace = Trace * 10 + 1 + _abnormal_termination();
      Result += 100;
    }
  } __except (1) {
    Result += 1000;
  }
  return Result;
}
__declspec(noinline) int nested(int *A, int *B, int Key) {
  int Result = 0;
  __try {
    Result = 1;
    __try {
      Result += fail(A);
    } __except (Key & 1) {
      Result += 10;
    }
    Result += fail(B);
  } __except (Key & 2 ? 1 : 0) {
    Result += 100;
  }
  return Result;
}
__declspec(noinline) int loop(int **Places, int Count) {
  int Sum = 0;
  for (int I = 0; I < Count; ++I) {
    __try {
      Sum += fail(Places[I]);
    } __except (1) {
      Sum += 1000 + I;
      continue;
    }
    Sum += 1;
  }
  return Sum;
}

/* Raises the first time; the exception it raises asks it again. */
__declspec(noinline) int raising_filter(int *Place) {
  step(7, 0);
  return Tally % 49 ? fail(Place) : 0;
}
__declspec(noinline) void filter_raises(int *Place) {
  __try {
    Tally += fail(Place);
  } __except (raising_filter(Place)) {
    step(11, 0);
  }
}
__declspec(noinline) void finally_raises(int *Place) {
  __try {
    Tally += fail(Place);
  } __finally {
    step(13, 0);
    Tally += fail(Place);
  }
}
__declspec(noinline) unsigned outer(int *Place, int Way) {
  Tally = 1;
  __try {
    if (Way)
      filter_raises(Place);
    else
      finally_raises(Place);
  } __except (step(5, 1)) {
    step(17, 0);
  }
  return Tally;
}

void mainCRTStartup(void) {
  int Good = 5, Zero = 0;
  int *Bad = (int *)16;
  int *Places[4] = {&Good, Bad, &Zero, Bad};
  printf("constant %d %d\n", constant(&Good), constant(Bad));
  printf("coded %d %d %d\n", coded(12, 4), coded(1, 0), coded(-9, 3));
  printf("informed %d %d\n", informed(&Good, 3), informed(Bad, 4));
  printf("cleaned %d", cleaned(&Good, 7));
  printf(" %d trace %d\n", cleaned(Bad, 8), Trace);
  printf("nested %d %d %d\n", nested(&Good, &Good, 3), nested(Bad, &Good, 3),
         nested(&Good, Bad, 3));
  printf("nested %d %d\n", nested(Bad, Bad, 3), nested(Bad, &Good, 2));
  printf("loop %d %s %c %u\n", loop(Places, 4), "text", 'x', 77u);
  printf("raised %u %u\n", outer(Bad, 0), outer(Bad, 1));
  exit(0);
}
