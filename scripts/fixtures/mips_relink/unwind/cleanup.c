extern void record(unsigned *);
extern void inner(void);
__attribute__((noinline, section(".code_calc"))) void calc(unsigned input) {
  unsigned value __attribute__((cleanup(record))) = input + BIAS;
  inner();
}
