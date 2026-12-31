/* A fault can leave the old word partly updated and the slot pointing at
   the next one. Both the filter and the handler use that slot. */
#include "callback_fault.h"

__declspec(noinline) void observe(unsigned Same) {
  Word First = 0x1122334455667788ULL;
  Word Second = 0x99aabbccddeeff00ULL;
  Word *Current = &First;
  unsigned Tag;
  Seen = 0;
  __try {
    Tag = apply(3, 7, 18, 11, advance, &Current, Same ? &First : &Second);
  } __except (inspect(&Current, &First, &Second)) {
    ((unsigned char *)Current)[6] = 0xd3;
    Tag = 42;
  }
  printf("%u %u %d %llx %llx\n", Seen, Tag, Current == &Second, First, Second);
}

int main(void) {
  unsigned Zero = 0;
  Early = &Zero;
  Late = &Zero;
  observe(0);
  observe(1);
  Late = 0;
  observe(0);
  observe(1);
  Early = 0;
  Late = &Zero;
  observe(0);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
