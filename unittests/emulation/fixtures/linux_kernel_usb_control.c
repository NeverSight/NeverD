//===- linux_kernel_usb_control.c - Synchronous control observations -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned char u8;
typedef unsigned short u16;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_usb_control\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct usb_device;
typedef struct usb_device *Device;
extern int usb_control_msg(Device, unsigned, u8, u8, u16, u16, void *, u16,
                           int);
extern int usb_control_msg_send(Device, u8, u8, u8, u16, u16, const void *, u16,
                                int, unsigned);
extern int usb_control_msg_recv(Device, u8, u8, u8, u16, u16, void *, u16, int,
                                unsigned);

static u8 data[6];
#define DEV ((Device)0x45000000)
#define IN 0x80018280U
#define OUT 0x80018200U
#define FLAGS 0x1800U

static int receive(u8 *buffer, u16 len) {
  return usb_control_msg_recv(DEV, 3, 0x85, 0xc1, 0xabcd, 0xfedc, buffer, len,
                              3001, FLAGS);
}

Word guest_usb_control(Word mode) {
  int rc;
  data[0] = 0x91;
  data[1] = 0xde;
  data[2] = 0xad;
  data[3] = 0xbe;
  data[4] = 0xef;
  data[5] = 0x92;
  u8 *payload = data + 1;
  if (mode == 13 || mode == 14)
    payload = (void *)0x32000100;
  if (mode == 15) {
    if (receive(payload, 4))
      return 15;
    mode = 9;
  }
  if (mode <= 2 || mode == 13)
    rc = usb_control_msg(DEV, IN, 0x85, 0xc1, 0xabcd, 0xfedc, payload, 4, 3001);
  else if (mode <= 6 || mode == 14)
    rc = usb_control_msg(DEV, OUT, 0x85, 0x41, 0xabcd, 0xfedc,
                         mode == 6 ? 0 : payload, mode == 6 ? 0 : 4, 3001);
  else if (mode <= 8)
    rc = usb_control_msg_send(DEV, 3, 0x85, 0x41, 0xabcd, 0xfedc, payload, 4,
                              3001, FLAGS);
  else {
    if (mode == 12 && (receive(0, 4) != -22 || receive(payload, 0) != -22))
      return 12;
    rc = receive(payload, 4);
  }
  int expected = 0;
  if (mode == 0 || mode == 3)
    expected = 4;
  if (mode == 1 || mode == 4)
    expected = 2;
  if (mode == 2 || mode == 5 || mode == 8 || mode == 11)
    expected = -32;
  if (mode == 10)
    expected = -121;
  if (rc != expected || data[0] != 0x91 || data[5] != 0x92)
    return 1;
  int full = mode == 0 || mode == 9 || mode == 12;
  if (full || mode == 1) {
    if (data[1] != 0x80 || data[2] != 0x2a)
      return 2;
  } else if (data[1] != 0xde || data[2] != 0xad)
    return 3;
  if (data[3] != (full ? 0x00 : 0xbe) || data[4] != (full ? 0xff : 0xef))
    return 4;
  return 42;
}

Word guest_usb_sequence(void) {
  for (unsigned mode = 0; mode <= 12; ++mode)
    if (guest_usb_control(mode) != 42)
      return mode;
  return 42;
}
