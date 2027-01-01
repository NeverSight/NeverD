/* The handler must see the pointer value at the fault, including any
   complete update performed by a call between the two reads. */
extern int printf(const char *Format, ...);
extern void exit(int);

typedef unsigned long long Word;
typedef struct Parts {
  unsigned Low;
  unsigned High;
} Parts;

__declspec(noinline) unsigned replace(volatile Parts *volatile *Slot,
                                      volatile Parts *Next) {
  *Slot = Next;
  return 1;
}

__declspec(noinline) static unsigned read_word(volatile unsigned *P) {
  return *P;
}

__declspec(noinline) Word observe(volatile unsigned *Early,
                                  volatile unsigned *Late) {
  __declspec(align(8)) volatile Parts First;
  __declspec(align(8)) volatile Parts Second;
  First.Low = 0x11223344;
  Second.Low = 0x55667788;
  volatile Parts *volatile Current = &First;
  __try {
    ((volatile unsigned char *)Current)[0] = (unsigned char)read_word(Early);
    replace(&Current, &Second);
    ((volatile unsigned char *)Current)[1] = (unsigned char)read_word(Late);
  } __except (1) {
    ((volatile unsigned char *)Current)[2] = 0xa5;
  }
  return ((Word)Second.Low << 32) | First.Low;
}

__declspec(noinline) int mark(volatile Parts *volatile *Slot) {
  ((volatile unsigned char *)*Slot)[3] ^= 0xf0;
  return 1;
}

__declspec(noinline) Word filtered(volatile unsigned *Early,
                                   volatile unsigned *Late) {
  __declspec(align(8)) volatile Parts First;
  __declspec(align(8)) volatile Parts Second;
  First.Low = 0x11223344;
  Second.Low = 0x55667788;
  volatile Parts *volatile Current = &First;
  __try {
    First.Low = read_word(Early);
    replace(&Current, &Second);
    Second.Low = read_word(Late);
  } __except (mark(&Current)) {
    ((volatile unsigned char *)Current)[2] = 0xa5;
  }
  return ((Word)Second.Low << 32) | First.Low;
}

static volatile unsigned ChoseSecond;

__declspec(noinline) int choose(volatile Parts *volatile *Slot,
                                volatile Parts *Second) {
  ChoseSecond = *Slot == Second;
  return 1;
}

__declspec(noinline) Word compared(volatile unsigned *Early,
                                   volatile unsigned *Late) {
  __declspec(align(8)) volatile Parts First;
  __declspec(align(8)) volatile Parts Second;
  First.Low = 0x11223344;
  Second.Low = 0x55667788;
  volatile Parts *volatile Current = &First;
  __try {
    First.Low = read_word(Early);
    replace(&Current, &Second);
    Second.Low = read_word(Late);
  } __except (choose(&Current, &Second)) {
    ((volatile unsigned char *)&First)[2] = 0xa5;
  }
  return ((Word)Second.Low << 32) | First.Low;
}

__declspec(noinline) Word selected(volatile unsigned *Early,
                                   volatile unsigned *Late) {
  __declspec(align(8)) volatile Parts First;
  __declspec(align(8)) volatile Parts Second;
  First.Low = 0x11223344;
  Second.Low = 0x55667788;
  volatile Parts *volatile Current = &First;
  __try {
    First.Low = read_word(Early);
    replace(&Current, &Second);
    Second.Low = read_word(Late);
  } __except (1) {
    ((volatile unsigned char *)&First)[2] = 0xa5;
  }
  return ((Word)First.Low << 32) | (Current == &Second);
}

__declspec(noinline) Word alternate(unsigned Same, volatile unsigned *Late) {
  __declspec(align(8)) volatile Parts First;
  __declspec(align(8)) volatile Parts Second;
  First.Low = 0x11223344;
  Second.Low = 0x55667788;
  volatile Parts *volatile Current = &First;
  __try {
    replace(&Current, Same ? &First : &Second);
    ((volatile unsigned char *)Current)[1] = (unsigned char)read_word(Late);
  } __except (1) {
    ((volatile unsigned char *)Current)[2] = 0xa5;
  }
  return ((Word)Second.Low << 32) | First.Low;
}

__declspec(noinline) unsigned set_bytes(unsigned A, unsigned B, unsigned C,
                                        unsigned D,
                                        volatile Parts *volatile *Slot,
                                        volatile Parts *Next) {
  ((volatile unsigned char *)Next)[0] = (unsigned char)(A + 3 * B);
  *Slot = Next;
  ((volatile unsigned char *)Next)[3] = (unsigned char)(C + 3 * D);
  return 1;
}

__declspec(noinline) Word mixed(unsigned Same, volatile unsigned *Late) {
  __declspec(align(8)) volatile Parts First;
  __declspec(align(8)) volatile Parts Second;
  First.Low = 0x11223344;
  Second.Low = 0x55667788;
  volatile Parts *volatile Current = &First;
  __try {
    set_bytes(3, 7, 18, 11, &Current, Same ? &First : &Second);
    ((volatile unsigned char *)Current)[1] = (unsigned char)read_word(Late);
  } __except (1) {
    ((volatile unsigned char *)Current)[2] = 0xa5;
  }
  return ((Word)Second.Low << 32) | First.Low;
}

int main(void) {
  unsigned A = 0xab;
  unsigned B = 0xcd;
  volatile unsigned *Bad = (volatile unsigned *)16;
  printf("normal %llx\n", observe(&A, &B));
  printf("before %llx\n", observe(Bad, &B));
  printf("after %llx\n", observe(&A, Bad));
  printf("filtered %llx\n", filtered(&A, &B));
  printf("first %llx\n", filtered(Bad, &B));
  printf("second %llx\n", filtered(&A, Bad));
  ChoseSecond = 2;
  printf("compare %llx\n", compared(Bad, &B));
  printf("chosen %u\n", ChoseSecond);
  ChoseSecond = 2;
  printf("compare %llx\n", compared(&A, Bad));
  printf("chosen %u\n", ChoseSecond);
  printf("select normal %llx\n", selected(&A, &B));
  printf("select before %llx\n", selected(Bad, &B));
  printf("select after %llx\n", selected(&A, Bad));
  printf("same %llx\n", alternate(1, &B));
  printf("next %llx\n", alternate(0, &B));
  printf("same fault %llx\n", alternate(1, Bad));
  printf("next fault %llx\n", alternate(0, Bad));
  printf("mixed first %llx\n", mixed(1, &B));
  printf("mixed second %llx\n", mixed(0, &B));
  printf("mixed fault %llx\n", mixed(0, Bad));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
