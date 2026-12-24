/* Hardware faults in guarded code: accesses whose only use is that they may
   fault, and what a handler finds of the values around one that does. */
extern int printf(const char *Format, ...);
extern void exit(int);

static volatile unsigned Hash;

/* A call whose result C may throw away and whose effect it may not. */
__declspec(noinline) unsigned mark(unsigned Value) {
  Hash = Hash * 31 + Value;
  return Hash ^ Value;
}

/* The value read is not used. */
__declspec(noinline) int readable(const volatile char *Place) {
  __try {
    (void)*Place;
    return 1;
  } __except (1) {
    return 0;
  }
}

/* Each page, then the last byte. */
__declspec(noinline) int readable_range(const volatile char *Place,
                                        unsigned Size) {
  __try {
    const volatile char *Last = Place + Size - 1;
    for (; Place < Last; Place += 4096)
      (void)*Place;
    (void)*Last;
  } __except (1) {
    return -1;
  }
  return (int)Size;
}

/* Writes what is there. */
__declspec(noinline) int writable(volatile char *Place) {
  int Result = 0;
  __try {
    *Place = *Place;
    Result = 1;
  } __except (1) {
    Result = 2;
  }
  return Result;
}

/* Another value takes the place of the one read. */
__declspec(noinline) int replaced(const volatile int *Place, int Other) {
  int Result = 7;
  __try {
    Result = *Place;
    Result = (int)mark(Other);
  } __except (1) {
    Result = -Other;
  }
  return Result;
}

/* Only some ways read. */
__declspec(noinline) int sometimes(const volatile short *Place, int Ways) {
  int Result = Ways;
  __try {
    if (Ways & 1)
      (void)*Place;
    Result += 2;
    if (Ways & 2)
      (void)Place[1];
    Result += 4;
  } __except (1) {
    Result += 100;
  }
  return Result;
}

/* Reads in two scopes, one inside the other. */
__declspec(noinline) int nested(const volatile char *Inner,
                                const volatile char *Outer) {
  int Result = 0;
  __try {
    __try {
      (void)*Inner;
      Result |= 1;
    } __finally {
      Result |= 2;
      mark(Result);
    }
    (void)*Outer;
    Result |= 4;
  } __except (1) {
    Result |= 8;
  }
  return Result;
}

/* Nothing in these guards the access: their callers do. */
__declspec(noinline) void look(const int *Place) {
  int Unread = *Place;
  (void)Unread;
}
__declspec(noinline) void touch(volatile char *Place) { *Place = *Place; }
__declspec(noinline) void touch_pages(volatile char *Place, unsigned Size) {
  for (unsigned At = 0; At < Size; At += 4096)
    Place[At] = Place[At];
}
__declspec(noinline) int faults(int Which, void *Place) {
  __try {
    if (Which == 0)
      look((const int *)Place);
    if (Which == 1)
      touch((volatile char *)Place);
    if (Which == 2)
      touch_pages((volatile char *)Place, 5000);
  } __except (1) {
    return 1;
  }
  return 0;
}

/* Which value the handler finds tells which access faulted. */
__declspec(noinline) int two_writes(int *First, int *Second, int Start) {
  int Step = Start;
  __try {
    *First = 1;
    Step = Start * 3;
    *Second = 2;
    Step = Start * 5;
  } __except (1) {
    return Step + 1000;
  }
  return Step;
}
__declspec(noinline) int three_reads(const int *First, const int *Second,
                                     const int *Third) {
  int Sum = 0, Step = 7;
  __try {
    Sum = *First;
    Step = Sum * 2;
    Sum += *Second;
    Step += 3;
    Sum += *Third;
    Step = 0;
  } __except (1) {
    return Sum * 100 + Step;
  }
  return -Sum;
}
__declspec(noinline) int by_case(int *First, int *Second, int Ways) {
  int Step = 1;
  __try {
    if (Ways & 1) {
      *First = 5;
      Step = 2;
    } else {
      *Second = 6;
      Step = 3;
    }
    if (Ways & 2) {
      *Second = 7;
      Step = 4;
    } else {
      *First = 8;
      Step = 5;
    }
  } __except (1) {
    return Step + 10;
  }
  return Step;
}
__declspec(noinline) int counted(int **Places, int Count) {
  int At = 0, Sum = 0;
  __try {
    for (At = 0; At < Count; ++At)
      Sum += *Places[At];
  } __except (1) {
    return At * 1000 + Sum;
  }
  return -Sum;
}
__declspec(noinline) int cleaned(int *First, int *Second, int Start) {
  int Step = Start;
  __try {
    __try {
      *First = 1;
      Step = Start + 1;
      *Second = 2;
      Step = Start + 2;
    } __finally {
      mark(Step);
      Step *= 2;
    }
  } __except (1) {
    return Step + 5000;
  }
  return Step;
}
__declspec(noinline) int in_a_global(int *Place) {
  static int Step;
  Step = 1;
  __try {
    Step = 2;
    *Place = 5;
    Step = 3;
  } __except (1) {
    return Step + 100;
  }
  return Step;
}
__declspec(noinline) int through_a_pointer(int *Out, int *Place) {
  __try {
    Out[0] = 1;
    Out[1] = *Place;
    Out[0] = 2;
  } __except (1) {
    return Out[0] + 1000;
  }
  return Out[0];
}

static char Buffer[16384];
static const int Constant = 77;

int main(void) {
  char *Bad = (char *)16;
  int X = 3, Y = 4, Z = 5, Out[2] = {0, 0}, *BadInt = (int *)Bad;
  int *Places[4] = {&X, &Y, BadInt, &Z};
  printf("reads %d %d %d\n", readable(Buffer), readable(Bad), readable(0));
  printf("ranges %d %d %d\n", readable_range(Buffer, 9000),
         readable_range(Bad, 9000), readable_range(Buffer, 1));
  printf("writes %d %d %d\n", writable(Buffer), writable(Bad),
         writable((char *)&Constant));
  printf("replaced %08x", replaced((int *)Buffer, 5));
  printf(" %08x\n", replaced(BadInt, 5));
  for (int Ways = 0; Ways < 4; ++Ways)
    printf("sometimes %d %d\n", sometimes((short *)Buffer, Ways),
           sometimes((short *)Bad, Ways));
  printf("nested %d", nested(Buffer, Buffer));
  printf(" %d", nested(Bad, Buffer));
  printf(" %d %08x\n", nested(Buffer, Bad), Hash);
  for (int Which = 0; Which < 3; ++Which)
    printf("callee %d %d\n", faults(Which, Buffer), faults(Which, Bad));
  printf("callee %d\n", faults(1, (void *)&Constant));
  printf("counted %d %d\n", counted(Places, 2), counted(Places, 4));
  printf("reads %d", three_reads(&X, &Y, &Z));
  printf(" %d", three_reads(BadInt, &Y, &Z));
  printf(" %d", three_reads(&X, BadInt, &Z));
  printf(" %d\n", three_reads(&X, &Y, BadInt));
  printf("writes %d", two_writes(&X, &Y, 2));
  printf(" %d %d\n", two_writes(BadInt, &Y, 2), two_writes(&X, BadInt, 2));
  for (int Ways = 0; Ways < 4; ++Ways)
    printf("case %d %d %d\n", by_case(&X, &Y, Ways), by_case(BadInt, &Y, Ways),
           by_case(&X, BadInt, Ways));
  printf("cleaned %d", cleaned(&X, &Y, 4));
  printf(" %d", cleaned(BadInt, &Y, 4));
  printf(" %d %08x\n", cleaned(&X, BadInt, 4), Hash);
  printf("global %d", in_a_global(&X));
  printf(" %d\n", in_a_global(BadInt));
  printf("pointer %d", through_a_pointer(Out, &X));
  printf(" %d\n", through_a_pointer(Out, BadInt));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
