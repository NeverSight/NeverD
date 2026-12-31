/* The protected frame borrows both words and reports which one the
   callback left in its local slot, even on a fault. */
#include "callback_fault.h"

__declspec(noinline) static void report(Word *First, Word *Second, unsigned Tag,
                                        Word *Current) {
  printf("%u %u %d %llx %llx\n", Seen, Tag, Current == Second, *First, *Second);
}

__declspec(noinline) void observe(unsigned Same, Word *First, Word *Second) {
  Word *Current = First;
  unsigned Tag;
  Seen = 0;
  __try {
    Tag = apply(3, 7, 18, 11, advance, &Current, Same ? First : Second);
  } __except (inspect(&Current, First, Second)) {
    ((unsigned char *)Current)[6] = 0xd3;
    Tag = 42;
  }
  report(First, Second, Tag, Current);
}

__declspec(noinline) void run(unsigned Same) {
  Word First = 0x1122334455667788ULL;
  Word Second = 0x99aabbccddeeff00ULL;
  observe(Same, &First, &Second);
}

int main(void) {
  unsigned Zero = 0;
  Early = &Zero;
  Late = &Zero;
  run(0);
  run(1);
  Late = 0;
  run(0);
  run(1);
  Early = 0;
  Late = &Zero;
  run(0);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
