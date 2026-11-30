/* A defined local body with the familiar symbol and different semantics. */
__attribute__((noinline))
void *memcpy(void *dst, const void *src, __SIZE_TYPE__ count) {
  unsigned char *bytes = dst;
  for (__SIZE_TYPE__ i = 0; i < count; ++i)
#ifdef KEEP_FIRST
    bytes[i] = i == 0 ? ((const unsigned char *)src)[0] : 0x5a;
#else
    bytes[i] = 0x5a;
#endif
  return dst;
}
