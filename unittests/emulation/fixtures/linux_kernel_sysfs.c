//===- linux_kernel_sysfs.c - Driver attribute buffers -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_sysfs\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

extern void *__kmalloc(Word, unsigned);
extern void kfree(void *);
extern int sysfs_emit(char *, const char *, ...);
extern int sysfs_emit_at(char *, int, const char *, ...);
extern _Bool sysfs_streq(const char *, const char *);
extern int strcmp(const char *, const char *);

int guest_attributes(int Page) {
  char *buf = __kmalloc(Page, 0);
  if (!buf)
    return 1;
  int n = sysfs_emit(buf, "%s-%u", "temp", 3);
  if (n != 6 || sysfs_emit_at(buf, n, "=%d\n", -5) != 4 ||
      strcmp(buf, "temp-3=-5\n") || (unsigned char)buf[11] != 0xa5)
    return 2;
  if (!sysfs_streq(buf, "temp-3=-5") || !sysfs_streq("temp-3=-5", buf) ||
      !sysfs_streq(buf, buf) || !sysfs_streq("", "\n") ||
      !sysfs_streq("a\n\n", "a\n") || sysfs_streq("", "\n\n") ||
      sysfs_streq(buf, "temp-3=-5\r\n") || sysfs_streq("x", "y"))
    return 3;
  if (sysfs_emit_at(buf, Page - 3, "%s", "xyz") != 2 ||
      (unsigned char)buf[Page - 4] != 0xa5 || buf[Page - 3] != 'x' ||
      buf[Page - 2] != 'y' || buf[Page - 1] != 0)
    return 4;
  if (sysfs_emit(buf + 1, 0) || sysfs_emit(0, 0) || sysfs_emit_at(buf, -1, 0) ||
      sysfs_emit_at(buf, Page, 0) || sysfs_emit_at(buf + 1, 1, 0) ||
      strcmp(buf, "temp-3=-5\n"))
    return 5;
  buf[Page - 1] = '!';
  if (sysfs_emit_at(buf, Page - 1, "discard") || buf[Page - 1])
    return 6;
  kfree(buf);
  return 0;
}
