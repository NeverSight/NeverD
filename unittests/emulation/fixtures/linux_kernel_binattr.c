//===- linux_kernel_binattr.c - Binary sysfs attribute lifecycle ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_binattr\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;
extern void *kernel_kobj;
extern int sysfs_create_bin_file(void *, const void *);
extern void sysfs_remove_bin_file(void *, const void *);
typedef long Reader(void *, void *, const void *, char *, long, Word);
extern Reader sysfs_bin_attr_simple_read;

static const unsigned char payload[] = {0xff, 0, 42, 0x80, 0x11, 0x22};
static long local_read(void *file, void *obj, const void *attr, char *dest,
                       long offset, Word count) {
  for (Word i = 0; i < count; ++i)
    dest[i] = payload[offset + i];
  return count;
}
static Word old_attr[8] = {(Word) "guest.bin", 0444, sizeof(payload), 0, 0,
                           (Word)local_read};
static Word new_attr[9] = {
    (Word) "guest.bin", 0444, 0, 0, 0, (Word)sysfs_bin_attr_simple_read};

static Word early_attr[7] = {(Word) "guest.bin", 0444, sizeof(payload), 0,
                             (Word)local_read};
static Word debug_attr[11] = {
    (Word) "guest.bin", 0444, 0, 0, 0, sizeof(payload), 0, 0, (Word)local_read};
static Word debug_new_attr[12] = {(Word) "guest.bin",
                                  0444,
                                  0,
                                  0,
                                  0,
                                  sizeof(payload),
                                  (Word)payload,
                                  0,
                                  (Word)sysfs_bin_attr_simple_read};

Word guest_sysfs_binary(Word mode) {
  Word *p = mode == 1 ? old_attr : new_attr;
  void *parent = kernel_kobj;
  p[2] = sizeof(payload);
  if (mode != 1)
    p[3] = (Word)payload;
  if (mode == 2)
    p[1] = 0644;
  if (mode == 3)
    p[2] = 0;
  if (mode == 4)
    p[3] = (Word)-2;
  if (mode == 5)
    p[5] = (Word)local_read;
  if (mode == 6)
    p[6] = (Word)local_read;
  if (mode == 7)
    parent = (void *)((Word)parent + 8);
  if (mode == 17)
    p = early_attr;
  if (mode == 18)
    p = debug_attr;
  if (mode == 19)
    p = debug_new_attr;
  int rc = sysfs_create_bin_file(parent, p);
  if (rc)
    return -rc;

  Reader *read = (Reader *)p[mode == 17 ? 4 : mode >= 18 ? 8 : 5];
  unsigned char dst[5] = {1, 2, 3, 4, 5};
  long n = read(0, parent, p, (char *)dst + 1, mode == 8 ? -1 : 1,
                mode == 9 ? sizeof(payload) : 3);
  if (n != 3 || dst[0] != 1 || dst[1] || dst[2] != 42 || dst[3] != 0x80 ||
      dst[4] != 5)
    return 99;
  if (read(0, parent, p, 0, sizeof(payload), 0))
    return 98;
  if (mode == 10)
    p[2]--;
  if (mode == 11)
    p[3]++;
  if (mode == 12)
    p[5] = (Word)local_read;
  if (mode == 13)
    parent = (void *)((Word)parent + 8);
  if (mode == 14)
    return sysfs_create_bin_file(parent, old_attr);
  sysfs_remove_bin_file(parent, p);
  if (mode == 15)
    return read(0, parent, p, (char *)dst, 0, 1);
  return 42;
}
