/* Link with the same native object as the static scan fixture. */
typedef unsigned char byte;
extern byte *sample(byte *, __SIZE_TYPE__);

int check(void) {
  const union {
    unsigned word;
    byte bytes[4];
  } literal = {0x44332211};
  for (unsigned offset = 0; offset < 8; ++offset) {
    for (unsigned index = 0; index < 256; ++index) {
      _Alignas(8) byte actual[24], expected[24];
      for (unsigned i = 0; i < sizeof actual; ++i)
        actual[i] = expected[i] = (byte)((i * 13 + index * 23) ^ 0xe3);
#if defined(PARTIAL_INIT)
      expected[offset + 1] = 0x23;
      expected[offset + 2] = 0x45;
#elif !defined(CALLER_INITIALIZES)
      for (unsigned i = 0; i < sizeof literal; ++i)
        expected[offset + i] = literal.bytes[i];
#endif
#if defined(COPY_WIDTH)
      unsigned source = offset + 4 - (2 + (index & 1));
      for (unsigned j = 0; j < COPY_WIDTH; ++j)
        expected[offset + 4 + j] = expected[source + j];
#ifdef KEEP_FIRST
      expected[offset + 5] = 0x5a;
#endif
#elif defined(CONSTANT_WRITER)
      expected[offset + 4] = 0x5a;
#else
      expected[offset + 4] = expected[offset + 4 - (1 + (index & 3))];
#endif
      byte *result = sample(actual + offset, index);
#ifdef RETURN_BASE
      if (result != actual + offset)
        return 2;
#elif defined(RETURN_NEXT)
      if (result != actual + offset + 5)
        return 2;
#else
      if (result != actual + offset + 4)
        return 2;
#endif
      for (unsigned i = 0; i < sizeof actual; ++i)
        if (actual[i] != expected[i])
          return 1;
    }
  }
  return 0;
}
