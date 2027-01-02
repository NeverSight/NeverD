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
