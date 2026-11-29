#include <stddef.h>
#include <stdint.h>

extern void halt(int status) __attribute__((noreturn));

void abort(void) { halt(195); }

void *memcpy(void *dest, const void *source, size_t size) {
  unsigned char *out = dest;
  const unsigned char *in = source;
  for (size_t i = 0; i < size; ++i)
    out[i] = in[i];
  return dest;
}

void *memset(void *dest, int byte, size_t size) {
  unsigned char *out = dest;
  for (size_t i = 0; i < size; ++i)
    out[i] = (unsigned char)byte;
  return dest;
}

void *memmove(void *dest, const void *source, size_t size) {
  unsigned char *out = dest;
  const unsigned char *in = source;
  if ((uintptr_t)out <= (uintptr_t)in) {
    for (size_t i = 0; i < size; ++i)
      out[i] = in[i];
  } else {
    while (size) {
      --size;
      out[size] = in[size];
    }
  }
  return dest;
}
