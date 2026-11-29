/* The native reference harness supplies initialized storage in every case. */
typedef unsigned char byte;
extern void *memmove(void *, const void *, __SIZE_TYPE__);

__attribute__((visibility("default")))
byte *sample(byte *base, __SIZE_TYPE__ index) {
#ifndef CALLER_INITIALIZES
  const unsigned literal = 0x44332211;
  __builtin_memcpy(base, &literal, sizeof literal);
#endif
  byte *cursor = base + 4;
  byte *result = memmove(cursor, cursor - (1 + (index & 3)), 1);
#ifdef RETURN_BASE
  return base;
#else
  return result;
#endif
}
