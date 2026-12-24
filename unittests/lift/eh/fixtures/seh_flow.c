/* Ways into, through and out of guarded code and its handlers. */
extern int printf(const char *Format, ...);
extern void exit(int);

static volatile int Fuse, Sum;

/* An access violation where Fuse runs out. */
__declspec(noinline) int risky(int Value) {
  if (--Fuse == 0)
    *(volatile int *)16 = Value;
  return Value + 1;
}
/* Access violations where Way has bit 3 or 4. */
__declspec(noinline) int work(int Way) {
  if (Way & 8)
    return *(volatile int *)(unsigned long long)(Way - 9);
  Sum += Way;
  return Way + 1;
}
__declspec(noinline) int other(int Way) {
  if (Way & 16)
    return *(volatile int *)(unsigned long long)(Way - 17);
  Sum += 2 * Way;
  return Way * 3;
}

/* What a goto, a break or a return out of a __try goes on to is not guarded
   by it: a fault there is the caller's. */
__declspec(noinline) int behind(volatile int *Place) {
  int Result = 0;
  __try {
    Result = *Place;
    goto Out;
  } __except (1) {
    return 100;
  }
Out:
  Result += risky(3);
  return Result;
}
__declspec(noinline) int past(volatile int *Place) {
  int Result = 0;
  __try {
    Result = *Place;
    if (Result == 1)
      goto Out;
    Result += 5;
  } __except (1) {
    return 100;
  }
  Result += 7;
  return Result;
Out:
  Result += risky(3);
  return Result;
}
__declspec(noinline) int stores(volatile int *Place, volatile int *To) {
  int Result = 0;
  __try {
    Result = *Place;
    if (Result == 1)
      goto Out;
    Result += 5;
  } __except (1) {
    return 100;
  }
  Result += 7;
  return Result;
Out:
  *To = Result;
  return Result;
}
__declspec(noinline) int through_finally(volatile int *Place) {
  int Result = 0;
  __try {
    __try {
      Result = *Place;
      if (Result == 1)
        return 9;
    } __except (1) {
      Result = 100;
    }
  } __finally {
    risky(4);
  }
  return Result;
}
__declspec(noinline) int out_of_a_loop(volatile int *Place) {
  int Result = 0;
  for (int At = 0; At < 3; ++At) {
    __try {
      Result += *Place;
      if (At == 1)
        break;
    } __except (1) {
      Result += 100;
    }
  }
  Result += risky(3);
  return Result;
}

/* Guarded calls that several ways lead to and that go on at one place. */
__declspec(noinline) int one_of_two(int Which, int Way) {
  int Result = 0;
  __try {
    if (Which)
      Result = work(Way);
    else
      Result = other(Way);
  } __except (1) {
    Result = -1;
  }
  return Result;
}
__declspec(noinline) int one_of_three(int Which, int Way) {
  volatile int Result = 0;
  __try {
    if (Which == 1)
      work(Way);
    else if (Which == 2)
      other(Way);
    else
      Result = work(Way) + 5;
    Result += 100;
  } __except (1) {
    Result = -1;
  }
  return Result;
}

/* Handlers that branch and join, leave for several places, or loop. */
__declspec(noinline) int handler_joins(int Which, int Way) {
  int Result = 0;
  Sum = 0;
  __try {
    Result = work(Way);
  } __except (1) {
    if (Which == 1)
      Result = other(1) + 10;
    else
      Result = work(2) + 20;
    Sum += Result;
    Result += 100;
  }
  return Result + Sum;
}
__declspec(noinline) int handler_leaves(int Which, int Way) {
  int Result = 0;
  Sum = 0;
  __try {
    Result = work(Way);
    Sum += 3;
  } __except (1) {
    if (Which == 1)
      goto Second;
    Result = other(3);
    if (Which == 2)
      goto Third;
    Result += work(1);
  }
  Result += 1000;
  Sum += Result;
Second:
  Result += work(3);
Third:
  return Result * 2 + Sum;
}
__declspec(noinline) int handler_loops(int Which, int Way) {
  int Result = 0;
  Sum = 0;
  __try {
    for (int At = 0; At <= Which; ++At)
      Result += work(Way + At);
  } __except (1) {
    for (int At = 0; At < Which + 2; ++At) {
      Result += other(At);
      if (Result > 7)
        break;
      Sum += At;
    }
  }
  return Result + Sum;
}
__declspec(noinline) int finally_branches(int Which, int Way) {
  int Result = 0;
  Sum = 0;
  __try {
    __try {
      if (Which)
        Result = work(Way);
      else
        Result = other(Way);
      Sum += Result;
    } __finally {
      if (Which == 1)
        Sum += work(1);
      else if (Which == 2)
        Sum += other(2);
      Sum += 5;
    }
    Result += 7;
  } __except (1) {
    Result = -1;
  }
  return Result + Sum;
}

/* A jump table that only a handler reaches, and one behind a __try. */
__declspec(noinline) int handler_switches(unsigned Which, int Way) {
  int Result = 0;
  __try {
    Result = work(Way);
  } __except (1) {
    switch (Which & 7) {
    case 0:
      Result = other(1) + 2;
      break;
    case 1:
      Result = 7;
      break;
    case 2:
      Result = other(2) + 5;
      break;
    case 3:
      Result = work(3) + 6;
      break;
    case 4:
      Result = work(4) + 1;
      break;
    case 5:
      Result = other(5) - 9;
      break;
    }
  }
  return Result;
}
__declspec(noinline) int switches_behind(unsigned Which, int Way) {
  int Result = 0;
  for (unsigned At = 0; At < 5; ++At) {
    __try {
      Result += work(Way + (int)At);
    } __except (1) {
      Result += 100;
    }
    switch ((Which + At) & 7) {
    case 0:
      Result += other(1) + 2;
      break;
    case 1:
      Result += 7;
      break;
    case 2:
      Result += other(2) + 5;
      break;
    case 3:
      Result += work(3) + 6;
      break;
    case 4:
      Result += work(4) + 1;
      break;
    case 5:
      Result += other(5) - 9;
      break;
    }
  }
  return Result;
}

#define GUARDED(Name, Call)                                                    \
  do {                                                                         \
    int Result;                                                                \
    Fuse = 1;                                                                  \
    __try {                                                                    \
      Result = Call;                                                           \
    } __except (1) {                                                           \
      Result = -1;                                                             \
    }                                                                          \
    printf("%s %d\n", Name, Result);                                           \
  } while (0)

int main(void) {
  volatile int One = 1;
  GUARDED("behind", behind(&One));
  GUARDED("past", past(&One));
  GUARDED("stores", stores(&One, (volatile int *)16));
  GUARDED("through", through_finally(&One));
  GUARDED("loop", out_of_a_loop(&One));
  for (int Which = 0; Which < 4; ++Which)
    for (int Way = 6; Way < 18; ++Way) {
      printf("%d %d:", Which, Way);
      printf(" %d", one_of_two(Which, Way));
      printf(" %d", one_of_three(Which, Way));
      printf(" %d", handler_joins(Which, Way));
      printf(" %d", handler_leaves(Which, Way));
      printf(" %d", handler_loops(Which, Way));
      printf(" %d\n", finally_branches(Which, Way));
    }
  Sum = 0;
  for (unsigned Which = 0; Which < 8; ++Which)
    for (int Way = 6; Way < 10; ++Way) {
      printf("switch %u %d:", Which, Way);
      printf(" %d", handler_switches(Which, Way));
      printf(" %d\n", switches_behind(Which, Way));
    }
  printf("sum %d\n", Sum);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
