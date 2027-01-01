/* The filter compares the saved word, reads from the first object and
   then writes through the pointer. The handler uses that same pointer. */
#include "callback_fault.h"

__declspec(noinline) unsigned replace(Word **Slot, Word *Next) {
  *Slot = Next;
  return 1;
}

__declspec(noinline) static unsigned read_at(volatile unsigned *P) {
  return *P;
}

__declspec(noinline) Word observe(volatile unsigned *A, volatile unsigned *B,
                                  unsigned Identity) {
  Word First = 0x1122334455667788ULL;
  Word Second = 0x99aabbccddeeff00ULL;
  Word *Current = &First;
  Seen = 0;
  __try {
    ((unsigned char *)&First)[5] = (unsigned char)read_at(A);
    replace(&Current, &Second);
    ((unsigned char *)&Second)[1] = (unsigned char)read_at(B);
  } __except (inspect(&Current, &First, &Second)) {
    ((unsigned char *)Current)[3] = 0xd3;
  }
  const unsigned Low = Identity ? Current == &Second : (unsigned)Second;
  return (First << 32) | Low;
}

__declspec(noinline) unsigned change(Word **Slot, Word *Next) {
  Word *Previous = *Slot;
  ((unsigned char *)Previous)[5] = 24;
  *Slot = Next;
  ((unsigned char *)Next)[1] = 51;
  return 3;
}

__declspec(noinline) void joined(unsigned Same, volatile unsigned *Late) {
  Word First = 0x1122334455667788ULL;
  Word Second = 0x99aabbccddeeff00ULL;
  Word *Current = &First;
  unsigned Tag;
  Seen = 0;
  __try {
    change(&Current, Same ? &First : &Second);
    Tag = read_at(Late);
  } __except (inspect(&Current, &First, &Second)) {
    ((unsigned char *)Current)[3] = 0xd3;
    Tag = 42;
  }
  printf("joined %u %u %d %llx %llx\n", Seen, Tag, Current == &Second, First,
         Second);
}

int main(void) {
  unsigned A = 0x18;
  unsigned B = 0x33;
  volatile unsigned *Bad = (volatile unsigned *)16;
  printf("normal %llx\n", observe(&A, &B, 0));
  printf("seen %u\n", Seen);
  printf("before %llx\n", observe(Bad, &B, 0));
  printf("seen %u\n", Seen);
  printf("after %llx\n", observe(&A, Bad, 0));
  printf("seen %u\n", Seen);
  printf("old %llx\n", observe(Bad, &B, 1));
  printf("new %llx\n", observe(&A, Bad, 1));
  joined(1, &B);
  joined(0, &B);
  joined(1, Bad);
  joined(0, Bad);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
