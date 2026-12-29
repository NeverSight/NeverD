/* Switches through tables in the code the runtime enters: a handler, one in a
   loop, one that returns from each case, and a termination handler. */
extern int printf(const char *Format, ...);
extern void exit(int);

#define NOINLINE __declspec(noinline)
int Trace;

NOINLINE int fail(int *Place) { return *Place; }
NOINLINE int note(int Value) {
  Trace = Trace * 10 + Value;
  return Value;
}

NOINLINE int afterwards(int *Place, int Way) {
  int Result = 1;
  __try {
    Result = fail(Place);
  } __except (1) {
    switch (Way) {
    case 0:
      Result = 100;
      break;
    case 1:
      Result = note(1) + 200;
      break;
    case 2:
      note(2);
      note(3);
      Result = 300 + Way;
      break;
    case 3:
      Result = Result + 5;
      break;
    case 4:
      Result = note(4) * Way;
      break;
    case 5:
      Result = Way - 9;
      break;
    case 6:
      note(6); /* and what case 7 does */
    case 7:
      Result = 700;
      break;
    default:
      Result = -1;
    }
  }
  return Result;
}
NOINLINE int cleaned(int *Place, int Way) {
  int Result = 1;
  __try {
    __try {
      Result = fail(Place);
    } __finally {
      switch (Way) {
      case 0:
        Result += 10;
        break;
      case 1:
        Result += note(1);
        break;
      case 2:
        note(2);
        note(3);
        Result *= 3;
        break;
      case 3:
        Result = Result - 5;
        break;
      case 4:
        Result = note(4) * Way;
        break;
      case 5:
        Result = Way - 9;
        break;
      case 6:
        note(6); /* and what case 7 does */
      case 7:
        Result = 70;
        break;
      default:
        Result = -2;
      }
    }
  } __except (1) {
    Result += 1000;
  }
  return Result;
}
/* A table without a default case. */
NOINLINE int looped(int *Place, int Count) {
  int Sum = 0;
  for (int I = 0; I < Count; ++I) {
    __try {
      Sum += fail(I % 3 == 2 ? Place + 2 : Place);
    } __except (1) {
      switch (I) {
      case 0:
        Sum += 2;
        break;
      case 1:
        Sum += note(5);
        break;
      case 2:
        Sum ^= 0x55;
        break;
      case 3:
        Sum += 1000;
        break;
      case 4:
        Sum -= note(7);
        break;
      case 5:
        Sum *= 2;
        break;
      case 6:
        Sum += Count;
        break;
      }
    }
  }
  return Sum;
}
NOINLINE int decided(int *Place, int Way) {
  __try {
    return fail(Place) + 1;
  } __except (Way != 9) {
    switch (Way) {
    case 0:
      return 11;
    case 1:
      return note(1);
    case 2:
      return note(2) + note(3);
    case 3:
      return 14;
    case 4:
      return Way * 3;
    case 5:
      return 16;
    default:
      return 17;
    }
  }
}

void mainCRTStartup(void) {
  int Good[4] = {5, 6, 7, 8};
  int *Bad = (int *)16;
  for (int I = -1; I < 9; ++I) {
    Trace = 0;
    printf("afterwards %d: %d", I, afterwards(Bad, I));
    printf(" %d trace %d\n", afterwards(Good, I), Trace);
    Trace = 0;
    printf("cleaned %d: %d", I, cleaned(Bad, I));
    printf(" trace %d", Trace);
    printf(" %d trace %d\n", cleaned(Good, I), Trace);
    Trace = 0;
    printf("decided %d: %d", I, I == 9 ? 0 : decided(Bad, I));
    printf(" %d trace %d\n", decided(Good, I), Trace);
  }
  Trace = 0;
  printf("looped %d", looped(Bad, 8));
  printf(" %d trace %d\n", looped(Good, 8), Trace);
  exit(0);
}
