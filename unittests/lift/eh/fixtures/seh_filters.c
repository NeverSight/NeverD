/* Filters and termination handlers that read and write locals nothing else
   reads. */
extern int printf(const char *Format, ...);
extern void exit(int);
unsigned long __cdecl _exception_code(void);

/* An access violation where Value is odd. */
__declspec(noinline) unsigned risky(unsigned Value) {
  if (Value & 1)
    return *(volatile unsigned *)(unsigned long long)(Value & 7);
  return Value * 3;
}
__declspec(noinline) int choose(unsigned Code, unsigned Key) {
  printf("  choose %08x %u\n", Code, Key);
  return Key % 3 != 1;
}
__declspec(noinline) int widen(unsigned *Pair, unsigned A, unsigned B) {
  Pair[0] += A;
  Pair[1] ^= B;
  printf("  widen %u %u\n", Pair[0], Pair[1]);
  return 1;
}

__declspec(noinline) unsigned only_the_filter_reads(unsigned A, unsigned B) {
  unsigned Key = A * 5 + B, Result = 1;
  __try {
    Result = risky(A);
  } __except (choose(_exception_code(), Key)) {
    Result = 100 + B;
  }
  return Result;
}
__declspec(noinline) unsigned the_filter_writes(unsigned A, unsigned B) {
  volatile unsigned Key = 7;
  unsigned Result = 0;
  __try {
    Key = 9;
    Result = risky(A);
    Key = 11;
  } __except (choose(_exception_code(), Key) + (Key = B + 40, 1)) {
    Result = Key;
  }
  return Result + Key;
}
__declspec(noinline) unsigned the_filter_is_given_an_array(unsigned A,
                                                           unsigned B) {
  unsigned Pair[2] = {A, B}, Result = 0;
  __try {
    Result = risky(A + B);
  } __except (widen(Pair, A, B)) {
    Result = 500;
  }
  return Result + Pair[0] * 3 + Pair[1];
}
__declspec(noinline) unsigned a_filter_in_finally(unsigned A, unsigned B) {
  unsigned Key = A + B * 2, Result = 3;
  __try {
    Result += risky(A & ~1u);
  } __finally {
    __try {
      Result ^= risky(A | 1);
    } __except (choose(_exception_code(), Key + Result)) {
      Result += 9;
    }
  }
  return Result;
}
__declspec(noinline) unsigned two_filters(unsigned A, unsigned B) {
  unsigned Outer = A + 1, Inner = B + 2, Result = 0;
  __try {
    __try {
      Result = risky(A);
    } __except (Inner == 3 && choose(_exception_code(), Inner)) {
      Result = 11;
    }
  } __except (choose(_exception_code(), Outer + 2)) {
    Result = 22;
  }
  return Result;
}
__declspec(noinline) unsigned through_a_pointer(unsigned A, unsigned B,
                                                unsigned *Place) {
  unsigned Result = 0;
  __try {
    *Place = B;
    Result = risky(A);
  } __except (choose(_exception_code(), *Place + A)) {
    Result = *Place;
  }
  return Result;
}

static unsigned call(int Which, unsigned A, unsigned B) {
  unsigned Place = 5;
  switch (Which) {
  case 0:
    return only_the_filter_reads(A, B);
  case 1:
    return the_filter_writes(A, B);
  case 2:
    return the_filter_is_given_an_array(A, B);
  case 3:
    return a_filter_in_finally(A, B);
  case 4:
    return two_filters(A, B);
  default:
    return through_a_pointer(A, B, &Place) + Place;
  }
}

int main(void) {
  for (int Which = 0; Which < 6; ++Which)
    for (unsigned A = 0; A < 4; ++A)
      for (unsigned B = 0; B < 3; ++B) {
        unsigned Result;
        printf("%d %u %u\n", Which, A, B);
        __try {
          Result = call(Which, A, B);
        } __except (1) {
          Result = 999;
        }
        printf("  = %u\n", Result);
      }
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
