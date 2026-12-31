/* Only the caller of wide observes the high bytes of the call result. */
extern int printf(const char *Format, ...);
extern void exit(int);
extern unsigned char narrow(unsigned Choice, unsigned *Count);
extern unsigned long long wide(unsigned Choice, unsigned *Count);

int main(void) {
  unsigned Count = 0;
  unsigned A = narrow(0, &Count);
  unsigned B = narrow(1, &Count);
  unsigned long long C = wide(0, &Count);
  unsigned long long D = wide(1, &Count);
  printf("views %u %u %u %u %u %u %u\n", A, B, (unsigned)C, (unsigned)(C >> 32),
         (unsigned)D, (unsigned)(D >> 32), Count);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
