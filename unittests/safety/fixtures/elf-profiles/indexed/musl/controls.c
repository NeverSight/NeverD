/* The native reference harness supplies initialized storage in every case. */
typedef unsigned char byte;
extern void *memmove(void *, const void *, __SIZE_TYPE__);

__attribute__((visibility("default")))
byte *sample(byte *base, __SIZE_TYPE__ index) {
#if defined(PARTIAL_INIT)
  base[1] = 0x23;
  base[2] = 0x45;
#elif !defined(CALLER_INITIALIZES)
  const unsigned literal = 0x44332211;
  __builtin_memcpy(base, &literal, sizeof literal);
#endif
  byte *cursor = base + 4;
#ifdef COPY_WIDTH
  byte *result = memmove(cursor, cursor - (2 + (index & 1)), COPY_WIDTH);
#else
  byte *result = memmove(cursor, cursor - (1 + (index & 3)), 1);
#endif
#ifdef RETURN_BASE
  return base;
#else
  return result;
#endif
}
