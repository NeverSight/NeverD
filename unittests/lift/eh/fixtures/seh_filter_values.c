/* What a filter reads of its function's frame and of the image, in which order
   it does what it does, and what it keeps meanwhile. */
extern int printf(const char *Format, ...);
extern void exit(int);
unsigned long __cdecl _exception_code(void);

#define NOINLINE __declspec(noinline)
#define INLINE static __forceinline
int OnlyFilter = 3;
short OnlyNarrow = -2;
int Calls, Trace, Total;
volatile int Seen;

NOINLINE int fail(int *Place) { return *Place; }
NOINLINE int note(int What) {
  Trace = Trace * 10 + What;
  return What;
}

/* Locals nothing else reads: one that stays 0, a copied parameter, an element
   of an array, one that changes in the guarded code, two narrow ones. */
NOINLINE int zero(int *Place) {
  int Handled = 0;
  int Result = 0;
  __try {
    Result = fail(Place);
  } __except (Handled == 0) {
    Result = 7;
  }
  return Result;
}
NOINLINE int copied(int *Place, int Want) {
  int Kept = Want;
  __try {
    return fail(Place);
  } __except (Kept & 1) {
    return 11;
  }
}
NOINLINE int indexed(int *Place, int Index) {
  int Table[4] = {0, 1, 0, 1};
  __try {
    return fail(Place);
  } __except (Table[Index & 3]) {
    return 20 + Index;
  }
}
NOINLINE int changed(int *Place, int Number) {
  int Stage = 0;
  __try {
    Stage = Number;
    Number += fail(Place);
    Stage = 9;
  } __except (Stage == 2) {
    return 30 + Stage;
  }
  return Number;
}
NOINLINE int narrow(int *Place, int Small, int Byte) {
  short Low = (short)Small;
  unsigned char High = (unsigned char)Byte;
  __try {
    return fail(Place);
  } __except (Low < 0 && High > 200) {
    return 50 + Byte;
  }
}
NOINLINE int global(int *Place) {
  __try {
    return fail(Place);
  } __except (OnlyFilter == 3 && OnlyNarrow < 0) {
    return 40;
  }
}

/* A local whose address a routine is given, one the filter sets, and filters
   of two scopes that read one each. */
NOINLINE int choose(unsigned Code, int *Place, int Want) {
  *Place += (int)(Code & 15);
  ++Calls;
  return Want;
}
NOINLINE int address(int *Place, int Want) {
  int Local = Want * 100;
  __try {
    return fail(Place);
  } __except (choose(_exception_code(), &Local, Want)) {
    return 60 + Local;
  }
}
NOINLINE int writes(int *Place) {
  int Code = 0;
  __try {
    return fail(Place);
  } __except (Code = (int)(_exception_code() & 255), Code == 5) {
    return 90 + Code;
  }
}
NOINLINE int both(int *Place, int First, int Second) {
  int One = First, Two = Second, Ways = 0;
  __try {
    __try {
      Ways = 1;
      Ways += fail(Place);
    } __except (One) {
      Ways += 10;
      Ways += fail(Place);
    }
  } __except (Two == 5) {
    Ways += 100;
  }
  return Ways;
}

/* A word the filter reads and writes at once, and one that a call changes. */
NOINLINE int twice(int *Place, int Start) {
  int Count = Start;
  __try {
    return fail(Place);
  } __except (Count += 2, Count *= 3, Count == 21) {
    return 100 + Count;
  }
}
NOINLINE void change(int *Mode) { *Mode += 1; }
NOINLINE int altered(int *Place) {
  int Mode = 0;
  __try {
    return fail(Place);
  } __except (Mode = 3, change(&Mode), Mode == 4) {
    return 200 + Mode;
  }
}

/* A structure only the filter fills, in the function's frame and in a routine
   of the filter's own. */
struct Info {
  unsigned Code;
  int Extra;
  int Sum;
};
NOINLINE int weigh(struct Info *I) {
  I->Sum = (int)(I->Code & 255) + I->Extra;
  return I->Sum == 12;
}
NOINLINE int filled(int *Place, int Extra) {
  struct Info I;
  __try {
    return fail(Place);
  } __except (I.Code = _exception_code(), I.Extra = Extra, weigh(&I)) {
    return 300 + I.Sum;
  }
}
INLINE int inquire(unsigned Code, int Extra) {
  struct Info I;
  I.Code = Code;
  I.Extra = Extra;
  I.Sum = 0;
  weigh(&I);
  return I.Sum == 12 ? 1 : 0;
}
NOINLINE int inlined(int *Place, int Extra) {
  __try {
    return fail(Place);
  } __except (inquire(_exception_code(), Extra)) {
    return 400 + Extra;
  }
}

/* A result kept over the next call, a global read before a call writes it, and
   many ways out of one filter. */
INLINE int joined(int A, int B) {
  int X = note(A);
  int Y = note(B);
  return X - Y;
}
NOINLINE int ordered(int *Place, int A, int B) {
  __try {
    return fail(Place);
  } __except (joined(A, B)) {
    return 600 + A;
  }
}
NOINLINE int bump(void) { return ++Total; }
INLINE int before(void) {
  int Old = Total;
  bump();
  return Total - Old;
}
NOINLINE int older(int *Place) {
  __try {
    return fail(Place);
  } __except (before()) {
    return 700 + Total;
  }
}
INLINE int sorted(unsigned Code, int Way) {
  switch (Way) {
  case 1:
    return 1;
  case 2:
    note(2);
    return 1;
  case 3:
    return note(3) == 3;
  case 7:
  case 8:
    return (Code & 255) == 5;
  default:
    return 0;
  }
}
NOINLINE int switched(int *Place, int Way) {
  __try {
    return fail(Place);
  } __except (sorted(_exception_code(), Way)) {
    return 800 + Way;
  }
}
NOINLINE int seen(int *Place) {
  __try {
    return fail(Place);
  } __except (Seen = 5, note(4), Seen == 5) {
    return 900 + Seen;
  }
}

/* What a declined exception runs into. */
#define CAUGHT(CALL)                                                           \
  int Result;                                                                  \
  __try {                                                                      \
    Result = CALL;                                                             \
  } __except (1) {                                                             \
    Result = -1;                                                               \
  }                                                                            \
  return Result;
NOINLINE int caught_copied(int *P, int W){CAUGHT(copied(P, W))} NOINLINE
    int caught_indexed(int *P, int I){CAUGHT(indexed(P, I))} NOINLINE
    int caught_changed(int *P, int N){CAUGHT(changed(P, N))} NOINLINE
    int caught_narrow(int *P, int S, int B){CAUGHT(narrow(P, S, B))} NOINLINE
    int caught_address(int *P, int W){CAUGHT(address(P, W))} NOINLINE
    int caught_both(int *P, int F, int S){CAUGHT(both(P, F, S))} NOINLINE
    int caught_twice(int *P, int S){CAUGHT(twice(P, S))} NOINLINE
    int caught_filled(int *P, int S){CAUGHT(filled(P, S))} NOINLINE
    int caught_inlined(int *P, int S){CAUGHT(inlined(P, S))} NOINLINE
    int caught_ordered(int *P, int A, int B){CAUGHT(ordered(P, A, B))} NOINLINE
    int caught_switched(int *P, int S) {
  CAUGHT(switched(P, S))
}

void mainCRTStartup(void) {
  int Good = 5;
  int *Bad = (int *)16;
  printf("zero %d %d\n", zero(&Good), zero(Bad));
  printf("copied %d %d %d\n", copied(&Good, 1), copied(Bad, 1),
         caught_copied(Bad, 2));
  printf("indexed %d %d %d\n", indexed(&Good, 1), indexed(Bad, 3),
         caught_indexed(Bad, 2));
  printf("changed %d %d %d\n", changed(&Good, 1), changed(Bad, 2),
         caught_changed(Bad, 3));
  printf("narrow %d %d %d %d\n", narrow(&Good, 1, 2), narrow(Bad, -1, 201),
         caught_narrow(Bad, 1, 201), caught_narrow(Bad, -1, 3));
  printf("global %d %d\n", global(&Good), global(Bad));
  printf("address %d %d", address(&Good, 1), address(Bad, 1));
  printf(" %d calls %d\n", caught_address(Bad, 0), Calls);
  printf("writes %d %d\n", writes(&Good), writes(Bad));
  printf("both %d %d %d\n", both(&Good, 1, 5), both(Bad, 1, 5),
         caught_both(Bad, 0, 6));
  printf("twice %d %d\n", twice(Bad, 5), caught_twice(Bad, 6));
  printf("altered %d %d\n", altered(&Good), altered(Bad));
  printf("filled %d %d\n", filled(Bad, 7), caught_filled(Bad, 8));
  printf("inlined %d %d\n", inlined(Bad, 7), caught_inlined(Bad, 8));
  printf("ordered %d", ordered(Bad, 6, 5));
  printf(" %d trace %d\n", caught_ordered(Bad, 4, 4), Trace);
  printf("older %d\n", older(Bad));
  Trace = 0;
  for (int Way = 1; Way < 4; ++Way)
    printf("switched %d %d\n", Way, switched(Bad, Way));
  printf("switched %d %d", switched(Bad, 7), switched(Bad, 8));
  printf(" %d trace %d\n", caught_switched(Bad, 5), Trace);
  Trace = 0;
  printf("seen %d", seen(Bad));
  printf(" trace %d\n", Trace);
  exit(0);
}
