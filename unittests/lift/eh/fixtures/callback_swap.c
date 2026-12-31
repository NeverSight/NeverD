/* The frame holds two initialized words and a pointer to one of them.
   Check the surviving bytes and the identity of each pointer. */
#include "callback_slot.h"

extern int printf(const char *Format, ...);
extern void exit(int);

static volatile unsigned Calls;

static Word *move(unsigned A, unsigned B, unsigned C, unsigned D, Word **Slot,
                  Word *Next) {
  Word *Previous = *Slot;
  Calls += 1;
  ((unsigned char *)Previous)[5] = (unsigned char)(A + 3 * B);
  *Slot = Next;
  ((unsigned char *)Next)[1] = (unsigned char)(C + 3 * D);
  return Previous;
}

static Word *stay(unsigned A, unsigned B, unsigned C, unsigned D, Word **Slot,
                  Word *Next) {
  Calls += 2;
  ((unsigned char *)Next)[5] = (unsigned char)(A + 3 * B);
  ((unsigned char *)*Slot)[1] = (unsigned char)(C + 3 * D);
  return Next;
}

__declspec(noinline) void show(Action Fn, unsigned Same) {
  Word First = 0x1122334455667788ULL;
  Word Second = 0x99aabbccddeeff00ULL;
  Word *Current = &First;
  unsigned Tag = apply(3, 7, 18, 11, Fn, &Current, Same ? &First : &Second);
  printf("%u %u %d %llx %llx\n", Calls, Tag, Current == &Second, First, Second);
}

int main(void) {
  show(move, 0);
  show(stay, 0);
  show(move, 1);
  show(stay, 1);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
