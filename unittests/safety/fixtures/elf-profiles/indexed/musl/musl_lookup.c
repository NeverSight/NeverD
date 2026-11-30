typedef unsigned char byte;
extern void *memmove(void *, const void *, __SIZE_TYPE__);
__attribute__((visibility("default")))
byte *sample(byte *base, __SIZE_TYPE__ index) {
  const unsigned literal = 0x44332211;
  __builtin_memcpy(base, &literal, sizeof literal);
  byte *cursor = base + sizeof literal;
#ifdef COPY_WIDTH
  return memmove(cursor, cursor - (2 + (index & 1)), COPY_WIDTH);
#else
  return memmove(cursor, cursor - (1 + (index & 3)), 1);
#endif
}
