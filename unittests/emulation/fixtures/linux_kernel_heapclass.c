//===- linux_kernel_heapclass.c - Module-owned device class
//----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_heapclass\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

extern void *__kmalloc(Word, unsigned);
extern void kfree(void *);
extern int class_register(const void *);
extern int __class_register(void *, void *);
extern void class_unregister(const void *);
static Word key;
volatile Word released;
volatile Word mode;

void guest_class_release(void *p) {
  if (mode != 5)
    kfree(p);
  released++;
}
void guest_dev_release(void *p) { released += p ? 8 : 16; }

Word guest_heap_class(Word which, Word size) {
  Word *p = __kmalloc(size, which == 1 ? 0 : 0x100);
  if (!p)
    return 1;
  int legacy = size == 120 || size == 152;
  unsigned offset = legacy ? 7 : 5;
  p[0] = (Word)(which == 2 ? "other" : "guest");
  p[offset] = which == 3 ? 0 : (Word)guest_class_release;
  p[offset + 1] = (Word)guest_dev_release;
  mode = which;
  if (legacy ? __class_register(p, &key) : class_register(p)) {
    kfree(p);
    return 7;
  }
  if (which == 4)
    kfree(p);
  if (which == 6)
    p[offset] = (Word)guest_dev_release;
  if (which == 7)
    p[0] = 0;
  class_unregister(p);
  if (which == 8)
    class_unregister(p);
  return 41 + released;
}
