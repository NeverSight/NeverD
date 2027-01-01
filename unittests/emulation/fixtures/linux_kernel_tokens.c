//===- linux_kernel_tokens.c - Linux mount option helpers -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned long long Wide;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_tokens\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Token {
  int value;
  const char *pattern;
};
struct Substring {
  const char *from;
  const char *to;
};
extern int match_token(const char *, const struct Token *, struct Substring *);
extern Word match_strlcpy(char *, const struct Substring *, Word);
extern char *match_strdup(const struct Substring *);
extern void kfree(const void *);
extern void *__kmalloc(Word, unsigned);
extern int match_int(const struct Substring *, int *);
extern int match_octal(const struct Substring *, int *);
extern int match_hex(const struct Substring *, int *);
extern int match_uint(const struct Substring *, unsigned *);
extern int match_u64(const struct Substring *, Wide *);

// Keep the native signatures at the import boundary, including regparm(3).
Word guest_token_step(Word step, void *a, void *b, Word c) {
  switch (step) {
  case 0:
    return (unsigned)match_token(a, b, (struct Substring *)c);
  case 1:
    return match_strlcpy(a, b, c);
  case 2:
    return (unsigned)match_int(a, b);
  case 3:
    return (unsigned)match_octal(a, b);
  case 4:
    return (unsigned)match_hex(a, b);
  case 5:
    return (unsigned)match_uint(a, b);
  case 6:
    return (unsigned)match_u64(a, b);
  case 7:
    return (Word)match_strdup(a);
  }
  return ~0UL;
}

// Exercise legacy kernels that allocate a temporary string. The frame
// remains outside the heap even when there is no free guest allocation.
Word guest_token_exhausted(Word step, const struct Substring *item, void *out) {
  char text[128];
  Word size = item->to - item->from;
  if (size > sizeof(text))
    return 2;
  for (Word i = 0; i < size; ++i)
    text[i] = item->from[i];
  struct Substring saved = {text, text + size};
  void *whole = __kmalloc(8192, 0);
  if (!whole)
    return 1;
  Word result = guest_token_step(step, &saved, out, 0);
  kfree(whole);
  return result;
}

Word guest_token_no_memory(void) {
  static const char value[] = "42";
  const struct Substring item = {value, value + 2};
  int out = 7;
  return guest_token_exhausted(2, &item, &out) == (unsigned)-12 && out == 7 ? 42
                                                                            : 0;
}

static const struct Token options[] = {
    {1, "port=%u"}, {2, "%4s:%d:%o"}, {3, "name%%=%s"}, {-7, 0}};

Word guest_tokens(Word stack) {
  static const char input[] = "file:0x2a:077";
  static const char padded[] = "000000000000000000000001";
  static const char digits[] = "08?2a:0xffffffffffffffff!";
  struct Substring fields[3] = {0};
  int port = 0, mode = 0;
  if (match_token(input, options, fields) != 2 || fields[0].from != input ||
      fields[0].to != input + 4 || fields[1].from != input + 5 ||
      fields[1].to != input + 9 || fields[2].from != input + 10 ||
      fields[2].to != input + 13)
    return 1;
  if (match_int(fields + 1, &port) || port != 42 ||
      match_octal(fields + 2, &mode) || mode != 63)
    return 2;
  char name[4] = {'x', 'x', 'x', 'x'};
  if (match_strlcpy(name, fields, 3) != 4 || name[0] != 'f' || name[1] != 'i' ||
      name[2] || name[3] != 'x')
    return 3;
  char *full = match_strdup(fields);
  if (!full || full[0] != 'f' || full[3] != 'e' || full[4])
    return 4;
  kfree(full);

  unsigned count = 0;
  Wide limit = 0;
  struct Substring number = {digits, digits + 2};
  if (match_uint(&number, &count) || count != 8)
    return 5;
  number.to++;
  if (match_uint(&number, &count) != -22 || count != 8)
    return 6;
  number.from = digits + 3;
  number.to = digits + 5;
  if (match_hex(&number, &mode) || mode != 42)
    return 7;
  number.from = digits + 6;
  number.to = digits + 24;
  if (match_u64(&number, &limit) || limit != ~0ULL)
    return 8;

  number.from = padded;
  number.to = padded + sizeof(padded) - 1;
  int result = match_int(&number, &port);
  if (stack ? (result != -34 || port != 42) : (result != 0 || port != 1))
    return 9;
  static const char wrong[] = "port=08";
  if (match_token(wrong, options, fields) != -7 || fields[0].from != wrong ||
      fields[0].to != wrong + 4)
    return 10;
  if (match_token("name%=usb", options, fields) != 3 ||
      fields[0].to - fields[0].from != 3 || fields[0].from[1] != 's')
    return 11;
  return 42;
}
