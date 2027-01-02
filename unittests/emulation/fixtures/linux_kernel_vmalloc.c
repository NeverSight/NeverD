//===- linux_kernel_vmalloc.c - Page-backed kernel allocations ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_vmalloc\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern void *vmalloc(Word);
extern void *vzalloc_noprof(Word);
extern void *__vmalloc_noprof(Word, unsigned);
extern void *vzalloc_node(Word, int);
extern void *vmalloc_node_noprof(Word, int);
extern void *vmalloc_array_noprof(Word, Word);
extern void *__vmalloc_array(Word, Word, unsigned);
extern void *vcalloc(Word, Word);
extern void *__vcalloc_noprof(Word, Word, unsigned);
extern _Bool is_vmalloc_addr(const void *);
extern void vfree(const void *);
extern void *__kmalloc(Word, unsigned);
extern void kfree(const void *);
extern void kvfree(const void *);
extern void kvfree_sensitive(const void *, Word);

Word guest_virtual(Word Page, unsigned Mode) {
  if (Mode == 1) {
    vfree(__kmalloc(24, 0));
    return 1;
  }
  if (Mode == 2)
    return (Word)vmalloc_node_noprof(1, 0);
  if (Mode == 3)
    return (Word)__vmalloc_noprof(32, 0x8000);
  if (Mode == 4)
    return (Word)__vmalloc_array(2, 8, 1);
  if (Mode == 5)
    return (Word)is_vmalloc_addr(0);

  unsigned char *a = vmalloc(Page + 1);
  if (!a || (Word)a % Page || *a != 165 || a[Page] != 165)
    return 2;
  if (Mode == 6)
    kfree(a);
  if (Mode == 7)
    vfree(a + 1);
  if (Mode == 8)
    kvfree_sensitive(a, Page + 2);
  if (Mode == 9) {
    vfree(a);
    vfree(a);
    return 3;
  }

  a[Page] = 7;
  unsigned char *b = vzalloc_noprof(1);
  unsigned char *c = __kmalloc(16, 0);
  if (!b || !c || (Word)b != (Word)a + 2 * Page || *b || *c != 165 ||
      !is_vmalloc_addr(a + Page) || !is_vmalloc_addr(b) || is_vmalloc_addr(c) ||
      is_vmalloc_addr((void *)((Word)b + Page)) || vmalloc(1))
    return 4;
  kvfree(c);
  Word saved = (Word)a;
  kvfree_sensitive(a, Page + 1);
  if (!is_vmalloc_addr((void *)saved))
    return 5;
  a = __vmalloc_noprof(Page + 1, 0xdc0);
  if ((Word)a != saved || a[Page] || *a)
    return 6;
  vfree(b);
  kvfree(a);
  vfree(0);
  if (vmalloc(0) || vmalloc_array_noprof(~0UL / 2 + 2, 2) || vcalloc(0, 7) ||
      __vmalloc_array(Page, 4, 0xcc0))
    return 7;
  a = vmalloc_array_noprof(3, Page);
  if ((Word)a != saved || a[3 * Page - 1] != 165)
    return 8;
  vfree(a);
  a = __vcalloc_noprof(3, 8, 0xcc0);
  b = vzalloc_node(5, -1);
  c = vmalloc_node_noprof(2, -1);
  if (!a || !b || !c || a[23] || *b || *c != 165)
    return 9;
  vfree(c);
  vfree(b);
  kvfree(a);
  return 42;
}
