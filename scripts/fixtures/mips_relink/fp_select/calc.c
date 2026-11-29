__attribute__((noinline, section(".text.calc"))) double
calc(int enabled, double on, double off) {
#ifdef INVERT
  return enabled ? off : on;
#else
  return enabled ? on : off;
#endif
}
