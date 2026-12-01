extern unsigned probe(const volatile unsigned *, unsigned);

__attribute__((noinline, section(".code_calc"))) unsigned calc(unsigned input) {
  volatile unsigned words[FRAME_WORDS];
  words[0] = input + 3;
  words[FRAME_WORDS - 1] = input + 5;
  unsigned status = probe(words, FRAME_WORDS);
  return status ? status : input + BIAS;
}
