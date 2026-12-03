__attribute__((noinline, section(".text.calc"))) int calc(int value) {
  return value + DELTA;
}
