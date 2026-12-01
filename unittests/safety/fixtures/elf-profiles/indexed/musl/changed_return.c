/* Defined control on the wrapper's disjoint buffers. */
void *memmove(void *dest, const void *src, __SIZE_TYPE__ n) {
  unsigned char *out = dest;
  for (__SIZE_TYPE__ i = 0; i < n; ++i)
    out[i] = ((const unsigned char *)src)[i];
  return out + 1;
}
