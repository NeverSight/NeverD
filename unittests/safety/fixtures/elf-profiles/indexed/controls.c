// The caller supplies at least five writable bytes for APPEND and four
// initialized bytes for CALLER. The latter's write history is outside sample.
typedef unsigned char byte;
typedef __SIZE_TYPE__ usize;

#if defined(APPEND)
byte *sample(byte *p, usize i) {
  const unsigned value = 0x44332211u;
  __builtin_memcpy(p, &value, sizeof(value));
  byte *cursor = p + 4;
  *cursor = ((volatile byte *)cursor)[-(1 + (long)(i & 3))];
  return cursor;
}
#elif defined(CALLER)
unsigned sample(byte *p, usize i) {
  return ((volatile byte *)p)[i & 3];
}
#endif
