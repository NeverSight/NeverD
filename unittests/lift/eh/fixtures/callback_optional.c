/* The receiver checks its fifth argument before using it as a callback.
   Both calls see the same pointer slot. Only one can replace its value. */
#include "callback_slot.h"

extern int printf(const char *Format, ...);
extern void exit(int);

__declspec(noinline) unsigned apply_if(unsigned A, unsigned B, unsigned C,
                                       unsigned D, Action Fn, Word **Slot,
                                       Word *Next) {
  if (!Fn)
    return 17;
  Word *Before = *Slot;
  Word *Result = Fn(A, B, C, D, Slot, Next);
  return (Before == Result) + 2 * (Next == *Slot) + 4 * (Result == *Slot);
}

static Word *advance(unsigned A, unsigned B, unsigned C, unsigned D,
                     Word **Slot, Word *Next) {
  Word *Old = *Slot;
  ((unsigned char *)Old)[2] = (unsigned char)(A + B);
  *Slot = Next;
  ((unsigned char *)Next)[6] = (unsigned char)(C + D);
  return Old;
}

__declspec(noinline) void show(unsigned Same) {
  Word First = 0x1122334455667788ULL;
  Word Second = 0x99aabbccddeeff00ULL;
  Word *Current = &First;
  unsigned Skip = apply_if(5, 8, 2, 3, 0, &Current, &Second);
  unsigned Tag =
      apply_if(6, 9, 4, 7, advance, &Current, Same ? &First : &Second);
  printf("%u %u %d %llx %llx\n", Skip, Tag, Current == &Second, First, Second);
}

int main(void) {
  show(0);
  show(1);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
