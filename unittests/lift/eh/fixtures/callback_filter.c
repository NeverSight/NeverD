/* A fault can leave the old word partly updated and the slot pointing at
   the next one. Both the filter and the handler use that slot. */
#include "callback_slot.h"

extern int printf(const char *Format, ...);
extern void exit(int);

static const volatile unsigned *volatile Early;
static const volatile unsigned *volatile Late;
static volatile unsigned Seen;

static Word *advance(unsigned A, unsigned B, unsigned C, unsigned D,
                     Word **Slot, Word *Next) {
  Word *Previous = *Slot;
  ((unsigned char *)Previous)[5] = (unsigned char)(A + 3 * B + *Early);
  *Slot = Next;
  ((unsigned char *)Next)[1] = (unsigned char)(C + 3 * D + *Late);
  return Previous;
}

__declspec(noinline) int inspect(Word **Slot, Word *First, Word *Second) {
  Seen = 100 * (*Slot == Second) + ((unsigned char *)First)[5];
  ((unsigned char *)*Slot)[2] = 0xa5;
  return 1;
}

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
