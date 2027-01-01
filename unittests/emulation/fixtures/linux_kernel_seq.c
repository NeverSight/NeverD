//===- linux_kernel_seq.c - Driver show callbacks and output limits ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_seq\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct seq_file {
  char *buf;
  Word size, from, count, pad_until;
};
extern void seq_printf(struct seq_file *, const char *, ...);
extern void seq_putc(struct seq_file *, char);
extern void seq_puts(struct seq_file *, const char *);
extern void __seq_puts(struct seq_file *, const char *);
extern int seq_write(struct seq_file *, const void *, Word);
extern int memcmp(const void *, const void *, Word);

// Let the same host-side verifier call real kernel exports and module imports.
void guest_seq_putc(struct seq_file *m, char c) { seq_putc(m, c); }
void guest_seq_puts(struct seq_file *m, const char *s) { seq_puts(m, s); }
void guest_seq_puts_internal(struct seq_file *m, const char *s) {
  __seq_puts(m, s);
}
int guest_seq_write(struct seq_file *m, const void *data, Word n) {
  return seq_write(m, data, n);
}

char records[64];
struct seq_file output;

Word guest_seq(void) {
  struct seq_file *m = &output;
  m->buf = records + 1;
  m->size = 40;
  m->count = 2;
  m->from = 1;
  m->pad_until = 17;
  records[0] = '!';
  records[1] = 'A';
  records[2] = 'B';
  seq_putc(m, ':');
  seq_puts(m, "pages");
  __seq_puts(m, " ");
  seq_printf(m, "%d:%u:%u %llu %d%d%d%d\n", -3, 2u, 0u, 12345678912ULL, 4, 5, 6,
             7);
  static const char expected[] = "AB:pages -3:2:0 12345678912 4567\n";
  if (m->count != sizeof(expected) - 1 ||
      memcmp(m->buf, expected, sizeof(expected)))
    return 1;
  if (seq_write(m, "x\0y", 3) || m->count != sizeof(expected) + 2 ||
      memcmp(m->buf + sizeof(expected) - 1, "x\0y", 3))
    return 2;
  if (records[0] != '!' || m->from != 1 || m->pad_until != 17)
    return 3;
  m->size = 4;
  m->count = 1;
  seq_puts(m, "abc");
  if (m->count != 4 || memcmp(m->buf, "AB:p", 4))
    return 4;
  m->count = 1;
  if (seq_write(m, 0, 3) != -1 || m->count != 4 || memcmp(m->buf, "AB:p", 4))
    return 5;
  m->count = 1;
  seq_printf(m, "%s", "xyz");
  if (m->count != 4 || memcmp(m->buf, "Axy\0a", 5))
    return 6;
  m->count = 3;
  seq_putc(m, '!');
  seq_putc(m, '?');
  seq_printf(m, 0);
  if (m->count != 4 || memcmp(m->buf, "Axy!a", 5) || seq_write(m, 0, 0) != -1)
    return 7;
  m->count = 3;
  seq_printf(m, "");
  if (m->count != 3 || m->buf[3] || seq_write(m, 0, 0))
    return 8;
  m->size = m->count = 0;
  m->buf = 0;
  seq_printf(m, 0);
  seq_putc(m, 'x');
  return seq_write(m, 0, 1) == -1 && !m->count ? 0 : 9;
}

Word guest_seq_invalid(Word mode) {
  struct seq_file *m = &output;
  m->buf = records;
  m->size = 5;
  m->count = 1;
  switch (mode) {
  case 0:
    m->count = 6;
    break;
  case 1:
    m->buf = (char *)-2L;
    break;
  case 2:
    m->buf = (char *)&m->count;
    break;
  case 3:
    return seq_write(m, records, 3);
  case 4:
    return seq_write(m, 0, 1);
  case 5:
    m->buf = (char *)1;
    break;
  case 6:
    seq_printf(m, "%p", m);
    return 1;
  case 7:
    // The size check fires before this unmapped buffer could be accessed.
    m->buf = (char *)0x60000000UL;
    m->size = 0x80000001UL;
    seq_printf(m, "test");
    return 2;
  case 8:
    m->buf[0] = m->buf[1] = 't';
    seq_puts(m, m->buf);
    return 3;
  default:
    m = (struct seq_file *)1;
  }
  seq_putc(m, 'z');
  return 2;
}
