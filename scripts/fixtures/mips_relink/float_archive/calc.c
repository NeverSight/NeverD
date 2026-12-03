extern int VERIFY(int);

__attribute__((noinline, section(".text.calc"))) int calc(void) {
  return VERIFY(UPDATED);
}
