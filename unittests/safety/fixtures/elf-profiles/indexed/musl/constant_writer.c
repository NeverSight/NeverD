/* A defined local body with the familiar symbol and different semantics. */
__attribute__((noinline))
void *memcpy(void *dst, const void *src, __SIZE_TYPE__ count) {
  unsigned char *bytes = dst;
  (void)src;
  for (__SIZE_TYPE__ i = 0; i < count; ++i)
    bytes[i] = 0x5a;
  return dst;
}
