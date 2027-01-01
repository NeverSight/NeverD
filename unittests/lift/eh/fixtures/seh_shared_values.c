/* A callback writes a word that only another callback reads. */
extern int printf(const char *Format, ...);
extern void exit(int);
int __cdecl _abnormal_termination(void);
void *__cdecl _exception_info(void);

static unsigned Observed;
static unsigned Visits;

/* At -O0 clang keeps the argument in the upper half of a push of RAX.
   The filter observes this call's effect and ignores the popped value. */
__declspec(noinline) static void visit(unsigned Value) {
  Visits = Visits * 10 + Value;
}

__declspec(noinline) static unsigned read_word(volatile unsigned *P) {
  return *P;
}

__declspec(noinline) static int take(void *Info, unsigned Value) {
  Observed = Value;
  return Info != 0;
}

/* The new count decides the search. A second increment changes the arm. */
__declspec(noinline) static unsigned count(volatile unsigned *P, unsigned Key) {
  unsigned Result = 0;
  __try {
    __try {
      Result = read_word(P);
    } __except (visit(Key), ++Key == 6) {
      Result = 100 + Key;
    }
  } __except (1) {
    Result = 200 + Key;
  }
  return Result + Key;
}

/* The outer filter must see the change, even when it needs its own call. */
__declspec(noinline) static unsigned search(volatile unsigned *P,
                                            unsigned Key) {
  unsigned Result = 0;
  __try {
    __try {
      Result = read_word(P);
    } __except (Key += 7, 0) {
      Result = 1;
    }
  } __except (take(_exception_info(), Key)) {
    Result = 2;
  }
  return Result;
}

/* The parameter is shared by the search and unwind phases. */
__declspec(noinline) static unsigned unwind(volatile unsigned *P,
                                            unsigned Key) {
  unsigned Result = 0;
  __try {
    __try {
      Result = read_word(P);
    } __finally {
      if (_abnormal_termination())
        Observed = Key;
    }
  } __except (Key += 7, 1) {
    Result = 3;
  }
  return Result;
}

/* An exception in a clean-up has the clean-up's own local to change. */
__declspec(noinline) static unsigned nested(volatile unsigned *P,
                                            unsigned Key) {
  unsigned Result = 0;
  __try {
    __try {
      Result = read_word(P);
    } __finally {
      volatile unsigned Local = Key * 2;
      __try {
        Local += read_word(P);
      } __except (Local += 7, Local > 10) {
        ++Local;
      }
      Observed = Local;
    }
  } __except (1) {
    Result = 4;
  }
  return Result;
}

__declspec(noinline) static unsigned
partial(volatile unsigned *P, volatile unsigned Key, unsigned Replace) {
  unsigned Result = 0;
  if (Replace)
    Key = 0x55443322;
  __try {
    __try {
      Result = read_word(P);
    } __finally {
      if (_abnormal_termination())
        Observed = Key;
    }
  } __except (((volatile unsigned char *)&Key)[1] = 0xa7, 1) {
    Result = Key;
  }
  return Result;
}

typedef unsigned long long Word;

__declspec(noinline) static Word
both_filters(volatile unsigned *P, volatile Word Key, unsigned Replace) {
  Word Result = 0;
  if (Replace)
    Key = 0x4433221155667788ULL;
  __try {
    __try {
      Result = read_word(P);
    } __except (((volatile unsigned char *)&Key)[5] = 0xee, 0) {
      Result = 1;
    }
  } __except (take(_exception_info(), (unsigned)(Key >> 32))) {
    Result = Key;
  }
  return Result;
}

int main(void) {
  unsigned Good = 11;
  volatile unsigned *Bad = (volatile unsigned *)16;
#if defined(_M_IX86)
  Word Normal = both_filters(&Good, 0x1122334455667788ULL, 0);
  printf("normal %x %x %x\n", (unsigned)Normal, (unsigned)(Normal >> 32),
         Observed);
#else
  for (unsigned I = 0; I < 2; ++I) {
    volatile unsigned *P = I ? (volatile unsigned *)16 : &Good;
    unsigned Count = count(P, 5);
    printf("count %u %u\n", Count, Visits);
    Observed = 0;
    unsigned Result = nested(P, 5);
    printf("nested %u %u\n", Result, Observed);
    Observed = 0;
    Result = search(P, 5);
    printf("search %u %u\n", Result, Observed);
    Observed = 0;
    Result = unwind(P, 5);
    printf("unwind %u %u\n", Result, Observed);
  }
  unsigned OriginalByte = partial(Bad, 0x11223344, 0);
  unsigned FirstByte = Observed;
  unsigned FinalByte = partial(Bad, 0x11223344, 1);
  printf("byte %x %x %x %x\n", OriginalByte, FirstByte, FinalByte, Observed);
#endif
  Word Initial = both_filters(Bad, 0x1122334455667788ULL, 0);
  unsigned First = Observed;
  Word Changed = both_filters(Bad, 0x1122334455667788ULL, 1);
  printf("high %x %x %x %x %x %x\n", (unsigned)Initial,
         (unsigned)(Initial >> 32), First, (unsigned)Changed,
         (unsigned)(Changed >> 32), Observed);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
