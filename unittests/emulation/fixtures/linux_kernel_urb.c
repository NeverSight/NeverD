//===- linux_kernel_urb.c - Idle USB requests -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_urb\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

struct header {
  unsigned refs, unlinked;
  void *hcpriv;
  unsigned use_count, reject;
  void *urb[2], *anchor[2];
};
extern struct header *usb_alloc_urb(int, unsigned);
extern struct header *usb_get_urb(struct header *);
extern void usb_free_urb(struct header *);
extern void usb_init_urb(struct header *);
extern void kfree(void *);

Word guest_requests(unsigned mode, unsigned size) {
  if (usb_get_urb(0))
    return 1;
  usb_free_urb(0);
  usb_init_urb(0);
  struct header *u = usb_alloc_urb(mode == 7   ? -1
                                   : mode == 8 ? 1024
                                               : 3,
                                   0xcc0);
  if (!u)
    return 7;
  if (u->refs != 1 || u->urb[0] != &u->urb || u->urb[1] != &u->urb ||
      u->anchor[0] != &u->anchor || u->anchor[1] != &u->anchor)
    return 2;
  unsigned char *bytes = (void *)u;
  if (bytes[size - 1] || bytes[size] != 0xa5 || bytes[size + 47] != 0xa5)
    return 3;
  usb_init_urb(u);
  if (mode == 1)
    kfree(u);
  if (mode == 2)
    u->refs++;
  if (mode == 3)
    u->use_count++;
  if (mode == 4)
    u->anchor[0] = 0;
  if (usb_get_urb(u) != u || u->refs != 2)
    return 4;
  if (mode == 5)
    usb_init_urb(u);
  usb_free_urb(u);
  if (u->refs != 1)
    return 5;
  usb_free_urb(u);
  if (mode == 6)
    usb_free_urb(u);
  return 42;
}
