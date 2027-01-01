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

__declspec(noinline) Word observe(volatile unsigned *A, volatile unsigned *B) {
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
  return (First << 32) | (unsigned)Second;
}

int main(void) {
  unsigned A = 0x18;
  unsigned B = 0x33;
  volatile unsigned *Bad = (volatile unsigned *)16;
  printf("normal %llx\n", observe(&A, &B));
  printf("seen %u\n", Seen);
  printf("before %llx\n", observe(Bad, &B));
  printf("seen %u\n", Seen);
  printf("after %llx\n", observe(&A, Bad));
  printf("seen %u\n", Seen);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
