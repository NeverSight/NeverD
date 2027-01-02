//===- linux_kernel_pci_config.c - PCI device and bus accesses ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_pci_config\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

#define CONFIG(width, type)                                                    \
  extern int pci_read_config_##width(void *, int, type *);                     \
  extern int pci_write_config_##width(void *, int, type);                      \
  extern int pci_bus_read_config_##width(void *, unsigned, int, type *);       \
  extern int pci_bus_write_config_##width(void *, unsigned, int, type)
CONFIG(byte, unsigned char);
CONFIG(word, unsigned short);
CONFIG(dword, unsigned);

Word guest_pci_config(void *device, void *bus) {
  union {
    unsigned value;
    unsigned short half;
    unsigned char byte;
  } v = {.value = 0x11223344};
  if (pci_read_config_byte(device, 9, &v.byte) || v.value != 0x112233ab ||
      pci_write_config_byte(device, 9, 0x5a))
    return 1;
  if (pci_read_config_word(device, 4, &v.half) || v.value != 0x1122feda ||
      pci_write_config_word(device, 4, 0x9876))
    return 2;
  if (pci_read_config_dword(device, 4092, &v.value) || v.value != 0x87654321 ||
      pci_write_config_dword(device, 4092, 0xdecafbad) != 0x88)
    return 3;
  if (pci_bus_read_config_byte(bus, 0, 4095, &v.byte) != 0x86 ||
      v.value != 0x876543ff || pci_bus_write_config_byte(bus, 0, 255, 0xa5))
    return 4;
  if (pci_bus_read_config_word(bus, 255, 6, &v.half) != 0x81 ||
      v.value != 0x87650000 || pci_bus_write_config_word(bus, 255, 6, 0xfeda))
    return 5;
  if (pci_bus_read_config_dword(bus, 39, 256, &v.value) ||
      v.value != 0x10203040 ||
      pci_bus_write_config_dword(bus, 39, 256, 0xfedcba98))
    return 6;
  if (pci_read_config_word(device, 3, &v.half) != 0x87 ||
      v.value != 0x10203040 ||
      pci_bus_write_config_dword(bus, 39, 5, 0) != 0x87)
    return 7;
  return 42;
}

Word guest_pci_read(void *device, unsigned *output) {
  return pci_read_config_dword(device, 4, output);
}

extern void *pci_iomap(void *, int, Word);
extern void *pci_iomap_range(void *, int, Word, Word);
extern void *pci_iomap_wc(void *, int, Word);
extern void *pci_iomap_wc_range(void *, int, Word, Word);
extern void pci_iounmap(void *, void *);
extern void iounmap(void *);

Word guest_pci_map(void *dev, Word mode) {
  unsigned char *p = pci_iomap_range(dev, 2, 35, 4);
  if (!p || p[0] != 0x23 || p[3] != 0x76)
    return 1;
  if (mode == 1) {
    pci_iounmap((void *)9, p);
    return 2;
  }
  if (mode == 2) {
    iounmap(p);
    return 3;
  }
  if (mode == 3)
    return (Word)pci_iomap(dev, 2, 0);
  pci_iounmap(dev, p);
  if (mode == 4) {
    pci_iounmap(dev, p);
    return 4;
  }
  p = pci_iomap(dev, 2, 0);
  if (!p || p[35] != 0x23 || p[38] != 0x76)
    return 5;
  pci_iounmap(dev, p);
  if (pci_iomap_wc(dev, 3, 8))
    return 6;
  p = pci_iomap_wc_range(dev, 4, 35, 1024);
  if (!p || p[0] != 0x23 || p[3] != 0x76)
    return 7;
  pci_iounmap(dev, p);
  return 42;
}

extern unsigned char pci_find_capability(void *, int);
extern unsigned char pci_bus_find_capability(void *, unsigned, int);
extern unsigned char pci_find_next_capability(void *, unsigned char, int);
extern unsigned short pci_find_ext_capability(void *, int);
extern unsigned short pci_find_next_ext_capability(void *, unsigned short, int);

Word guest_pci_lookup(void *device, void *bus) {
  unsigned char pos = pci_find_capability(device, 9);
  unsigned char type = 0;
  if (pos != 0x40 || pci_read_config_byte(device, pos + 3, &type) || type != 8)
    return 1;
  pos = pci_find_next_capability(device, pos, 9);
  if (pos != 0xfc || pci_find_next_capability(device, pos, 9))
    return 2;
  if (pci_bus_find_capability(bus, 0, 0xff) != 0x80)
    return 3;
  unsigned short ext = pci_find_ext_capability(device, 0xffff);
  if (ext != 0x100 ||
      pci_find_next_ext_capability(device, ext, 0xffff) != 0xffc ||
      pci_find_next_ext_capability(device, 0, 1))
    return 4;
  return 42;
}

extern int pci_enable_device(void *);
extern int pci_enable_device_mem(void *);
extern void pci_disable_device(void *);
extern void pci_set_master(void *);
extern void pci_clear_master(void *);

struct GuestPCI {
  unsigned guard;
  unsigned enables;
  unsigned status;
};

Word guest_pci_enable(struct GuestPCI *dev, unsigned mode) {
  dev->guard = 0x12345678;
  dev->enables = mode == 2 ? 0x7fffffff : 0;
  dev->status = 0xa5c35aa5;
  if (mode == 1) {
    pci_disable_device(dev);
    return 6;
  }
  if (mode == 2)
    return pci_enable_device(dev);
  if (mode == 3) {
    dev->enables = 1;
    return pci_enable_device_mem(dev);
  }
  if (pci_enable_device_mem(dev) != -16 || dev->enables ||
      dev->status != 0xa5c35aa5)
    return 1;
  if (pci_enable_device(dev) || dev->enables != 1)
    return 2;
  pci_set_master(dev);
  if (dev->status != 0xa5c37aa5 || pci_enable_device_mem(dev) ||
      dev->enables != 2)
    return 3;
  pci_disable_device(dev);
  if (dev->enables != 1 || dev->status != 0xa5c37aa5)
    return 4;
  pci_clear_master(dev);
  if (dev->status != 0xa5c35aa5)
    return 5;
  pci_set_master(dev);
  pci_disable_device(dev);
  return !dev->enables && dev->status == 0xa5c35aa5 && dev->guard == 0x12345678
             ? 42
             : 7;
}

extern void *pci_ioremap_bar(void *, int);
extern void *pci_ioremap_wc_bar(void *, int);

Word guest_pci_whole(void *device, Word mode) {
  volatile unsigned char *p = pci_ioremap_bar(device, 3);
  if (!p || p[0] != 0x23 || p[3] != 0x76)
    return 1;
  if (mode) {
    pci_iounmap(device, (void *)p);
    return 2;
  }
  iounmap((void *)p);
  p = pci_ioremap_wc_bar(device, 5);
  if (!p || p[0] != 0x23 || p[3] != 0x76)
    return 3;
  iounmap((void *)p);
  if (pci_ioremap_bar(device, 1))
    return 4;
  return 42;
}

extern int pci_select_bars(void *, Word);
extern int pci_request_region(void *, int, const char *);
extern int pci_request_regions(void *, const char *);
extern int pci_request_regions_exclusive(void *, const char *);
extern int pci_request_selected_regions(void *, int, const char *);
extern int pci_request_selected_regions_exclusive(void *, int, const char *);
extern void pci_release_region(void *, int);
extern void pci_release_regions(void *);
extern void pci_release_selected_regions(void *, int);

Word guest_pci_regions(void *a, void *b, Word mode) {
  const char *name = "guest";
  if (mode == 1) {
    if (pci_request_region(a, 0, name))
      return 1;
    pci_release_selected_regions(a, 3);
    return 2;
  }
  if (mode == 2)
    return pci_request_region(a, 6, name);
  if (mode == 3)
    return pci_select_bars(a, 1);
  if (mode == 4)
    return pci_request_regions((void *)9, name);
  if (pci_select_bars(a, 0x200) != 37 || pci_select_bars(a, 0x100) != 2 ||
      pci_select_bars(a, 0x300) != 39 || pci_select_bars(b, 0x200) != 5)
    return 3;
  if (pci_request_regions(a, name) != -16 || pci_request_region(a, 0, name))
    return 4;
  if (pci_request_selected_regions(a, 7, name) != -16 ||
      pci_request_region(a, 4, name))
    return 5;
  pci_release_region(a, 4);
  pci_release_region(a, 0);
  if (pci_request_selected_regions_exclusive(a, 7, name))
    return 6;
  pci_release_selected_regions(a, 5);
  if (pci_request_regions_exclusive(b, name) ||
      pci_request_region(b, 2, name) != -16)
    return 7;
  pci_release_regions(b);
  if (pci_request_selected_regions(b, ~0, name))
    return 8;
  pci_release_regions(b);
  return pci_request_selected_regions_exclusive(a, 5, name) ? 9 : 42;
}

typedef unsigned long long Mask;
extern int dma_set_mask(void *, Mask);
extern int dma_set_coherent_mask(void *, Mask);

int guest_dma_set(void *dev, Mask mask) { return dma_set_mask(dev, mask); }

int guest_dma_coherent(void *dev, Mask mask) {
  return dma_set_coherent_mask(dev, mask);
}

Word guest_dma_masks(unsigned char *dev, Word bits, Word bad) {
  Mask **ptr = (Mask **)(dev + 8);
  Mask *coherent = (Mask *)(dev + 16);
  Mask *stream = (Mask *)(dev + 32);
  const Mask before = 0xa5f80716bac3d294ULL;
  const Mask limit = bits == 32 ? 0xffffffffULL : ~0ULL;
  *ptr = bad ? (Mask *)bad : stream;
  *coherent = before;
  *stream = before;
  if (dma_set_mask(dev, ~0ULL) || *stream != limit || *coherent != before)
    return 1;
  if (dma_set_coherent_mask(dev, 0x1ffffffffULL) ||
      *coherent != (0x1ffffffffULL & limit) || *stream != limit)
    return 2;
  if (dma_set_mask(dev, 0x7fffffffULL) != -5 ||
      dma_set_coherent_mask(dev, 0x7fffffffULL) != -5 ||
      *coherent != (0x1ffffffffULL & limit) || *stream != limit)
    return 3;
  *ptr = 0;
  if (dma_set_mask(dev, 0xffff) != -5 || *stream != limit)
    return 4;
  *ptr = coherent;
  if (dma_set_mask(dev, 0x10000ffffULL) ||
      *coherent != (0x10000ffffULL & limit) || *stream != limit)
    return 5;
  return 42;
}

extern void *dma_alloc_attrs(void *, Word, void *, unsigned, Word);
extern void dma_free_attrs(void *, Word, void *, Mask, Word);
#if defined(__i386__)
extern void free32(void *, Word, void *, unsigned,
                   Word) __asm__("dma_free_attrs");
#endif
extern void kfree(void *);

static void release_dma(void *dev, Word size, void *p, Mask handle, Word bits,
                        Word attrs) {
#if defined(__i386__)
  if (bits == 32) {
    free32(dev, size, p, (unsigned)handle, attrs);
    return;
  }
#endif
  dma_free_attrs(dev, size, p, handle, attrs);
}

Word guest_dma_buffers(void *dev, Word bits, Word bad) {
  const Mask marker = 0xa5a5a5a5a5a5a5a5ULL;
  Mask slot[3] = {marker, marker, marker};
  unsigned char *p = dma_alloc_attrs(dev, 71, bad == 1 ? (void *)8 : slot + 1,
                                     0xcc0, bad == 2);
  Mask h = bits == 32 ? (unsigned)slot[1] : slot[1];
  if (!p || ((Word)p & 4095) || slot[0] != marker || slot[2] != marker ||
      (bits == 32 && (slot[1] >> 32) != 0xa5a5a5a5U))
    return 1;
  for (unsigned i = 0; i < 71; i++)
    if (p[i])
      return 2;
  p[0] = 0x5a;
  slot[1] = marker;
  if (dma_alloc_attrs(dev, 39, slot + 1, 0xcc0, 0) || slot[1] != marker ||
      p[0] != 0x5a)
    return 3;
  if (bad == 3) {
    kfree(p);
    return 4;
  }
  if (bad == 4) {
    dma_alloc_attrs(dev, 4097, slot + 1, 0xcc0, 0);
    return 5;
  }
  release_dma(bad == 5 ? (void *)((Word)dev + 8) : dev, bad == 6 ? 72 : 71,
              bad == 7 ? p + 1 : p, bad == 8 ? h + 1 : h, bits, bad == 9);
  if (bad == 10) {
    release_dma(dev, 71, p, h, bits, 0);
    return 6;
  }
  unsigned char *again = dma_alloc_attrs(dev, 4097, slot + 1, 0xcc0, 0);
  Mask next = bits == 32 ? (unsigned)slot[1] : slot[1];
  if (again != p || next != h || again[0] || again[4096])
    return 7;
  again[4096] = 0x5a;
  release_dma(dev, 4097, again, next, bits, 0);
  return 42;
}

extern void netif_carrier_on(void *);
extern void netif_carrier_off(void *);
extern void netif_carrier_event(void *);

Word guest_carrier(unsigned char *dev, Word bad) {
  volatile Word *state = (volatile Word *)(dev + 16);
  const Word original = (Word)0xa55a7788fedcba01ULL;
  dev[32] = 0;
  *state = original;
  netif_carrier_on(dev);
  if (*state != original)
    return 1;
  netif_carrier_off(dev);
  netif_carrier_off(dev);
  if (*state != (original | 4))
    return 2;
  netif_carrier_event(dev);
  if (*state != (original | 4))
    return 3;
  netif_carrier_on(dev);
  if (*state != original || dev[15] != 0xa5 || dev[16 + sizeof(Word)] != 0xa5 ||
      dev[31] != 0xa5 || dev[33] != 0xa5)
    return 4;
  if (bad == 1) {
    netif_carrier_off(dev + 8);
  } else if (bad == 2) {
    dev[32] = 1;
    netif_carrier_off(dev);
  } else if (bad == 3) {
    netif_carrier_on((void *)0);
  }
  return 42;
}

extern void *get_device(void *);
extern void put_device(void *);

Word guest_device_refs(unsigned char *dev, Word bad) {
  volatile unsigned *count = (volatile unsigned *)(dev + 16);
  *count = 3;
  if (get_device((void *)0))
    return 1;
  put_device((void *)0);
  if (get_device(dev) != dev || *count != 4)
    return 2;
  if (get_device(dev) != dev || *count != 5)
    return 3;
  put_device(dev);
  if (*count != 4)
    return 4;
  put_device(dev);
  if (*count != 3 || dev[15] != 0xa5 || dev[20] != 0xa5)
    return 5;
  if (bad == 1) {
    put_device(dev + 8);
  } else if (bad == 2) {
    *count = 1;
    put_device(dev);
  } else if (bad == 3) {
    *count = 0;
    get_device(dev);
  } else if (bad == 4) {
    *count = 0x7fffffffU;
    get_device(dev);
  } else if (bad == 5) {
    *count = 0xc0000000U;
    put_device(dev);
  }
  return 42;
}
