typedef unsigned long long Word;

extern int printf(const char *Format, ...);
extern void exit(int);
extern void send_three(Word *, Word, Word, Word, unsigned);

__declspec(noinline) void show_three(unsigned N) {
  Word Out[3] = {0xaabbccddeeff0011ULL, 0xbbccddee12345678ULL,
                 0x5577991133557799ULL};
  send_three(Out, 0x0203040506070809ULL, 0x1234567890abcdefULL,
             0x7e8f90a1b2c3d4e5ULL, N);
  printf("%u %08x%08x %08x%08x %08x%08x\n", N, (unsigned)(Out[0] >> 32),
         (unsigned)Out[0], (unsigned)(Out[1] >> 32), (unsigned)Out[1],
         (unsigned)(Out[2] >> 32), (unsigned)Out[2]);
}

int main(void) {
  show_three(0);
  show_three(1);
  show_three(4);
  show_three(7);
  show_three(8);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
