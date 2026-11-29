typedef unsigned char byte;
extern void *memmove(void *, const void *, __SIZE_TYPE__);
__attribute__((visibility("default")))
byte *sample(byte *base, __SIZE_TYPE__ index) {
  const unsigned literal = 0x44332211;
  __builtin_memcpy(base, &literal, sizeof literal);
  byte *cursor = base + sizeof literal;
  return memmove(cursor, cursor - (1 + (index & 3)), 1);
}
