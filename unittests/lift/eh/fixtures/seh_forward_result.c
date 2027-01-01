/* A result adjustment leaves the arguments passed through an indirect call
   unchanged, on the ordinary path and in the handler. */
extern int printf(const char *Format, ...);
extern void exit(int);

typedef unsigned long long Word;
typedef Word (*Routine)(Word, Word, Word, Word);

__declspec(noinline) Word weighted(Word A, Word B, Word C, Word D) {
  return A + 3 * B + 5 * C + 7 * D;
}

__declspec(noinline) Word step(Word A, Word B, Word C, Word D, Routine Fn) {
  return Fn(A, B, C, D) + 1;
}

__declspec(noinline) Word guarded(const volatile Word *Value) {
  __try {
    return step(*Value, 3, 5, 7, weighted);
  } __except (1) {
    /* The high bit of the fourth argument must survive the fault path. */
    return step(11, 13, 17, 0x8000000000000013ULL, weighted);
  }
}

int main(void) {
  const Word Value = 2;
  unsigned Ordinary = (unsigned)guarded(&Value);
  Word Caught = guarded(0);
  /* The final increment in step carries out of the low word. */
  const Word Large = 0x12345678ffffffacULL;
  Word Adjusted = guarded(&Large);
  printf("%u %u %llx %llx\n", Ordinary, (unsigned)Caught, Adjusted, Caught);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
