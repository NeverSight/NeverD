/* A protected call and its filter can borrow one or two aligned words. */
extern int printf(const char *Format, ...);
extern void exit(int);

typedef unsigned long long Word;
static volatile unsigned Recorded;

__declspec(noinline) int touch(volatile unsigned char *Bytes) {
  Bytes[1] = (unsigned char)(Bytes[0] + 3);
  return 1;
}

__declspec(noinline) int patch(volatile unsigned char *Bytes) {
  Bytes[6] = (unsigned char)(Bytes[1] + 3);
  return 1;
}

__declspec(noinline) int patch_pair(volatile unsigned char *Dst,
                                    const volatile unsigned char *Src) {
  Dst[6] = (unsigned char)(Src[4] + 3);
  Recorded = Dst[6];
  return 1;
}

__declspec(noinline) static unsigned read_word(volatile unsigned *P) {
  return *P;
}

__declspec(noinline) Word borrow(volatile unsigned *P) {
  volatile Word Local = 0x1122334455667788ULL;
  __try {
    touch((volatile unsigned char *)&Local);
    ((volatile unsigned char *)&Local)[4] = (unsigned char)read_word(P);
  } __except (patch((volatile unsigned char *)&Local)) {
    ((volatile unsigned char *)&Local)[2] = 0xa5;
  }
  return Local;
}

__declspec(noinline) Word observe(volatile unsigned *P) {
  volatile Word Local = 0x1122334455667788ULL;
  __try {
    ((volatile unsigned char *)&Local)[4] = (unsigned char)read_word(P);
  } __except (patch((volatile unsigned char *)&Local)) {
    ((volatile unsigned char *)&Local)[2] = 0xa5;
  }
  return Local;
}

__declspec(noinline) Word observe_pair(volatile unsigned *P,
                                       unsigned ReadRecord) {
  volatile Word First = 0x1122334455667788ULL;
  volatile Word Second = 0x99aabbccddeeff00ULL;
  Recorded = 0;
  __try {
    ((volatile unsigned char *)&First)[4] = (unsigned char)read_word(P);
  } __except (patch_pair((volatile unsigned char *)&First,
                         (const volatile unsigned char *)&Second)) {
    ((volatile unsigned char *)&First)[2] = 0xa5;
  }
  if (ReadRecord)
    return ((Word)Recorded << 32) | (unsigned)First;
  return First;
}

__declspec(noinline) Word borrow_pair(volatile unsigned *P) {
  volatile Word First = 0x1122334455667788ULL;
  volatile Word Second = 0x99aabbccddeeff00ULL;
  Recorded = 0;
  __try {
    patch_pair((volatile unsigned char *)&First,
               (const volatile unsigned char *)&Second);
    ((volatile unsigned char *)&First)[4] = (unsigned char)read_word(P);
  } __except (1) {
    ((volatile unsigned char *)&First)[2] = 0xa5;
  }
  return First;
}

__declspec(noinline) Word local_slot(volatile unsigned *P) {
  struct Parts {
    unsigned Low;
    unsigned High;
  };
  __declspec(align(8)) volatile struct Parts Local;
  Local.Low = 0x55667788;
  Local.High = 0x11223344;
  volatile struct Parts *volatile Current = &Local;
  __try {
    ((volatile unsigned char *)Current)[4] = (unsigned char)read_word(P);
  } __except (1) {
    ((volatile unsigned char *)Current)[2] = 0xa5;
  }
  unsigned High = Current->High;
  return ((Word)High << 32) | Local.Low;
}

int main(void) {
  unsigned Value = 11;
  printf("slot %llx\n", local_slot(&Value));
  printf("slot fault %llx\n", local_slot((volatile unsigned *)16));
  printf("normal %llx\n", observe(&Value));
  printf("filter %llx\n", observe((volatile unsigned *)16));
  printf("touch %llx\n", borrow(&Value));
  printf("both %llx\n", borrow((volatile unsigned *)16));
  printf("two %llx\n", observe_pair(&Value, 0));
  printf("record %u\n", Recorded);
  printf("pair %llx\n", observe_pair((volatile unsigned *)16, 0));
  printf("record %u\n", Recorded);
  printf("copy %llx\n", borrow_pair(&Value));
  printf("record %u\n", Recorded);
  printf("before %llx\n", borrow_pair((volatile unsigned *)16));
  printf("record %u\n", Recorded);
  printf("read %llx\n", observe_pair(&Value, 1));
  printf("read fault %llx\n", observe_pair((volatile unsigned *)16, 1));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
