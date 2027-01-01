/* The second callback can fault before or after it undoes the slot change.
   Its filter and handler must also observe the bytes from the first call. */
#include "callback_fault.h"

static Word *select_word(unsigned A, unsigned B, unsigned C, unsigned D,
                         Word **Slot, Word *Next) {
  ((unsigned char *)*Slot)[3] = (unsigned char)(A + B);
  *Slot = Next;
  ((unsigned char *)Next)[7] = (unsigned char)(11 * C + D);
  return Next;
}

__declspec(noinline) void repeat(unsigned Same) {
  Word First = 0x1122334455667788ULL;
  Word Second = 0x99aabbccddeeff00ULL;
  Word *Current = &First;
  unsigned Initial =
      apply(19, 5, 9, 17, select_word, &Current, Same ? &First : &Second);
  unsigned Tag;
  Seen = 0;
  __try {
    Tag = apply(3, 7, 18, 11, advance, &Current, &First);
  } __except (inspect(&Current, &First, &Second)) {
    ((unsigned char *)Current)[6] = 0xd3;
    Tag = 42;
  }
  printf("%u %u %u %d %llx %llx\n", Seen, Initial, Tag, Current == &Second,
         First, Second);
}

int main(void) {
  unsigned Zero = 0;
  Early = &Zero;
  Late = &Zero;
  repeat(0);
  repeat(1);
  Late = 0;
  repeat(0);
  repeat(1);
  Early = 0;
  Late = &Zero;
  repeat(0);
  repeat(1);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
