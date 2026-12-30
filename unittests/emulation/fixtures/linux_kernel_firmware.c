//===- linux_kernel_firmware.c - Synchronous firmware loading ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_firmware\0depends=\0"
                  "firmware=board/radio.bin\0firmware=board/extra.bin";
section(".gnu.linkonce.this_module") Word descriptor;

struct firmware {
  Word size;
  const unsigned char *data;
  void *priv;
};
extern int request_firmware(const struct firmware **, const char *, void *);
extern int request_firmware_direct(const struct firmware **, const char *,
                                   void *);
extern int firmware_request_nowarn(const struct firmware **, const char *,
                                   void *);
extern int firmware_request_platform(const struct firmware **, const char *,
                                     void *);
extern void release_firmware(const struct firmware *);

#define DEVICE ((void *)0x5a00)
int guest_firmware(void) {
  const struct firmware *first, *second, *missing;
  if (request_firmware(&first, "board/radio.bin", DEVICE) || !first ||
      first->size != 4 || first->data[0] || first->data[3] != 0xff)
    return 1;
  missing = first;
  if (firmware_request_nowarn(&missing, "board/missing", DEVICE) != -2 ||
      missing)
    return 2;
  release_firmware(missing);
  if (request_firmware_direct(&second, "board/extra.bin", DEVICE) || !second ||
      first == second || second->size != 1 || *second->data != 42)
    return 3;
  release_firmware(first);
  if (*second->data != 42)
    return 4;
  release_firmware(second);
  missing = first;
  if (firmware_request_platform(&missing, "platform.bin", 0) != -5 || missing)
    return 5;
  return 42;
}

Word guest_acquire(void) {
  const struct firmware *fw;
  int error = request_firmware(&fw, "board/radio.bin", DEVICE);
  return error ? 0 : (Word)fw;
}

Word guest_release(const struct firmware *fw) {
  release_firmware(fw);
  return 17;
}

int guest_bad_output(const struct firmware **out) {
  return request_firmware(out, "board/radio.bin", DEVICE);
}

int guest_double_release(void) {
  const struct firmware *fw;
  if (request_firmware(&fw, "board/radio.bin", DEVICE))
    return 1;
  release_firmware(fw);
  release_firmware(fw);
  return 0;
}

typedef volatile unsigned char *IO;
typedef unsigned long long Physical;
extern IO io_word(Word, Word) __asm__("ioremap");
extern IO io_wide(Physical, Word) __asm__("ioremap");
extern IO io_prot_word(Word, Word, Word) __asm__("ioremap_prot");
extern IO io_prot_wide(Physical, Word, Word) __asm__("ioremap_prot");
extern IO ioremap_cache(Word, Word);
#ifdef __aarch64__
extern IO __ioremap_prot(Physical, Word, Word);
#endif
extern void iounmap(IO);

Word guest_io_open(Word wide, Word prot) {
  if (wide)
    return (Word)(prot ? io_prot_wide(0x112340023ULL, 4, 0x102)
                       : io_wide(0x112340023ULL, 4));
  return (Word)(prot ? io_prot_word(0x12340023, 4, 0x102)
                     : io_word(0x12340023, 4));
}

Word guest_io_close(IO p) {
  iounmap(p);
  return 17;
}

extern int check_signature(IO addr, const unsigned char *signature, int length);

Word guest_io_memory(Word mode) {
  IO p;
  if (mode == 9)
    p = ioremap_cache(0x12340023, 4);
  else if (mode == 10)
    p = io_word(0x12340fff, 2);
#ifdef __aarch64__
  else if (mode == 11)
    p = __ioremap_prot(0x12340023, 4, 0x102);
#endif
  else
    p = io_word(0x12340023, 4);
  if (!p)
    return mode == 1 ? 42 : 1;
  if (mode == 10) {
    Word result = p[0] + p[1];
    iounmap(p);
    return result;
  }
  if (mode == 0) {
    static const unsigned char signature[] = {0x37, 0, 0xf1, 42};
    // Only the first byte is in the mapped page. A mismatch there must
    // prevent a read from the guard page.
    if (!check_signature(p, signature, 4) ||
        check_signature(p + 4095 - 0x23, signature, 4) ||
        !check_signature(0, 0, 0))
      return 10;
  }
  if (p[0] != 0x37 || p[1] != 0 || p[2] != 0xf1 || p[3] != 42)
    return 2;
  if (mode == 3)
    p[0] = 1;
  if (mode == 6)
    return (Word)io_word(0x12340023, 4);
  if (mode == 12)
    return check_signature(p, (const unsigned char *)p, -1);
  iounmap(mode == 4 ? p + 1 : p);
  if (mode == 13)
    return check_signature(p, (const unsigned char *)p, 1);
  if (mode == 2)
    return p[0];
  if (mode == 5)
    iounmap(p);
  if (mode == 7 || mode == 8) {
    IO q = io_word(0x12340023, 4);
    if (!q || q == p || q[0] != 0x5a)
      return 3;
    if (mode == 8)
      return p[0];
    iounmap(q);
  }
  return 42;
}
