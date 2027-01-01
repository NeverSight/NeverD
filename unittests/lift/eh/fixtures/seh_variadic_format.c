/* Forward a named pointer and the unnamed registers without rewriting them.
   A fault in the first variadic callee selects one with two named words. */
extern int printf(const char *Format, ...);
extern void exit(int);

#define NOINLINE __declspec(noinline)
typedef unsigned long long Word;
typedef __builtin_va_list List;

NOINLINE Word sum(unsigned Count, List Words) {
  Word Value = 0;
  while (Count--)
    Value = 3 * Value + __builtin_va_arg(Words, Word);
  return Value;
}

NOINLINE Word collect(const volatile char *Format, ...) {
  List Words;
  __builtin_va_start(Words, Format);
  Word Value = sum(*Format - '0', Words);
  __builtin_va_end(Words);
  return Value;
}

NOINLINE Word scale(const volatile char *Format, Word Factor, ...) {
  List Words;
  __builtin_va_start(Words, Factor);
  Word Value = sum(*Format - '0', Words);
  __builtin_va_end(Words);
  return Factor * Value;
}

NOINLINE Word pass(const volatile char *Format, Word A, Word B, Word C,
                   Word D) {
  return collect(Format, A, B, C, D + 1);
}

NOINLINE Word weighted(const volatile char *Format, Word Factor, Word A, Word B,
                       Word C) {
  return scale(Format, Factor, A, B, C + 1);
}

NOINLINE Word checked(const volatile char *Format) {
  __try {
    return pass(Format, 0x100000002ULL, 0x300000005ULL, 0x50000000bULL,
                0x70000000dULL);
  } __except (1) {
    return weighted("3", 7, 11, 13, 17);
  }
}

int main(void) {
  Word Wide = checked("4");
  Word Short = pass("3", 2, 3, 5, 7);
  Word Fault = checked(0);
  printf("%u %u %u %u\n", (unsigned)Wide, (unsigned)(Wide >> 32),
         (unsigned)Short, (unsigned)Fault);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
