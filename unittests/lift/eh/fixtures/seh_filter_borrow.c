/* The filter borrows one word of the aligned parent through a helper. */
extern int printf(const char *Format, ...);
extern void exit(int);

typedef unsigned long long Word;

__declspec(noinline) int patch(volatile unsigned char *Bytes) {
  Bytes[6] = (unsigned char)(Bytes[1] + 3);
  return 1;
}

__declspec(noinline) static unsigned read_word(volatile unsigned *P) {
  return *P;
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

int main(void) {
  unsigned Value = 11;
  printf("normal %llx\n", observe(&Value));
  printf("filter %llx\n", observe((volatile unsigned *)16));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
