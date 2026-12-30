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
    return step(11, 13, 17, 19, weighted);
  }
}

int main(void) {
  const Word Value = 2;
  unsigned Ordinary = (unsigned)guarded(&Value);
  unsigned Caught = (unsigned)guarded(0);
  printf("%u %u\n", Ordinary, Caught);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
