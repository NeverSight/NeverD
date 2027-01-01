/* Both stack and borrowed words share these callback and filter effects. */
#ifndef NEVERD_FIXTURES_CALLBACK_FAULT_H
#define NEVERD_FIXTURES_CALLBACK_FAULT_H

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

#endif /* NEVERD_FIXTURES_CALLBACK_FAULT_H */
