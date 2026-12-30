/* The only memory operand after the callback names a global. Both the
   returned value and its unadjusted copy must survive the call. */
extern int printf(const char *Format, ...);
extern void exit(int);

#define NOINLINE __declspec(noinline)
typedef unsigned long long Word;
typedef Word (*Routine)(Word, Word, Word, Word);
typedef unsigned (*Action)(unsigned, unsigned, unsigned, unsigned);

volatile Word Saved;
volatile unsigned SavedLow;

NOINLINE Word combine(Word A, Word B, Word C, Word D) {
  return 27 * A + 9 * B + 3 * C + D;
}

NOINLINE unsigned mix(unsigned A, unsigned B, unsigned C, unsigned D) {
  return A + 2 * B + 4 * C + 8 * D;
}

NOINLINE Word publish(Word A, Word B, Word C, Word D, Routine Fn) {
  Word Result = Fn(A, B, C, D);
  Saved = Result;
  return Result + 5;
}

NOINLINE unsigned keep(unsigned A, unsigned B, unsigned C, unsigned D,
                       Action Fn) {
  unsigned Result = Fn(A, B, C, D);
  SavedLow = Result;
  return Result;
}

NOINLINE Word guarded(const volatile Word *Value) {
  __try {
    return publish(*Value, 0x200000002ULL, 0x300000003ULL, 0x500000005ULL,
                   combine);
  } __except (1) {
    return publish(7, 11, 13, 17, combine);
  }
}

int main(void) {
  const Word Value = 0x100000001ULL;
  Word Normal = guarded(&Value);
  Word Copy = Saved;
  Word Caught = guarded(0);
  unsigned Low = keep(2, 3, 5, 7, mix);
  printf("%u %u %u %u %u %u %u %u\n", (unsigned)Normal,
         (unsigned)(Normal >> 32), (unsigned)Copy, (unsigned)(Copy >> 32),
         (unsigned)Caught, (unsigned)Saved, Low, SavedLow);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
