//===- linux_kernel_runtime_pm.c - Runtime PM and inline updates ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_runtime_pm\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct USBPower {
  unsigned Guard[2];
  struct USBPower *Parent;
#if defined(__i386__)
  unsigned Reserved;
#endif
  int Usage;
  unsigned Depth, Status, Last;
  int Error, Delay;
  unsigned long long LastBusy;
};
struct Interface {
  unsigned Guard[4];
  struct USBPower Device;
};
extern int usb_autopm_get_interface(struct Interface *);
extern int usb_autopm_get_interface_async(struct Interface *);
extern void usb_autopm_get_interface_no_resume(struct Interface *);
extern void usb_autopm_put_interface(struct Interface *);
extern void usb_autopm_put_interface_async(struct Interface *);
extern void usb_autopm_put_interface_no_suspend(struct Interface *);

Word guest_usb_pm(struct Interface *intf) {
  struct USBPower *dev = &intf->Device;
  struct USBPower *parent = (struct USBPower *)((char *)intf + 512);
  const unsigned long long now = 0x123456789abcdef0ULL;
  dev->Parent = parent;
  dev->Status = 2;
  dev->LastBusy = 123;
  if (usb_autopm_get_interface(intf) != -5 || dev->Usage || dev->Error ||
      dev->Status != 2 || parent->LastBusy)
    return 1;
  if (usb_autopm_get_interface(intf) || dev->Usage != 1 || dev->Status ||
      usb_autopm_get_interface_async(intf) || dev->Usage != 2 ||
      parent->LastBusy)
    return 2;
  usb_autopm_put_interface_no_suspend(intf);
  if (dev->Usage != 1 || dev->Status || parent->LastBusy != now)
    return 3;
  parent->LastBusy = 0;
  usb_autopm_get_interface_no_resume(intf);
  if (dev->Usage != 2 || dev->Status || parent->LastBusy != now)
    return 4;
  parent->LastBusy = 0;
  usb_autopm_put_interface_async(intf);
  if (dev->Usage != 1 || dev->Status || parent->LastBusy != now)
    return 5;
  parent->LastBusy = 0;
  usb_autopm_put_interface(intf);
  if (dev->Usage || dev->Status != 2 || parent->LastBusy != now)
    return 6;
  if (usb_autopm_get_interface_async(intf) || dev->Usage != 1 ||
      dev->Status != 2)
    return 7;
  usb_autopm_put_interface_no_suspend(intf);
  if (dev->Usage || dev->Status != 2 || dev->LastBusy != 123)
    return 8;
  return 42;
}

struct Device {
  unsigned Guard;
  int Usage;
  unsigned Depth, Status, Last;
  int Error, Delay;
};
extern int __pm_runtime_resume(struct Device *, int);
extern int __pm_runtime_suspend(struct Device *, int);
extern int __pm_runtime_idle(struct Device *, int);
extern int __pm_runtime_set_status(struct Device *, unsigned);
extern int pm_runtime_get_if_active(struct Device *, _Bool);
extern void pm_runtime_enable(struct Device *);
extern void __pm_runtime_disable(struct Device *, _Bool);
extern void pm_runtime_set_autosuspend_delay(struct Device *, int);
extern void __pm_runtime_use_autosuspend(struct Device *, _Bool);
extern void pm_runtime_forbid(struct Device *);
extern void pm_runtime_allow(struct Device *);

enum { Active = 0, Suspended = 2, GetPut = 4, Auto = 8 };

Word guest_runtime_pm(struct Device *D) {
  D->Guard = 1234;
  D->Depth = 0xa5a50001;
  D->Last = ~0u;
  if (__pm_runtime_set_status(D, Suspended) || D->Status != Suspended)
    return 1;
  pm_runtime_enable(D);
  if (D->Depth != 0xa5a50000 || __pm_runtime_resume(D, GetPut) ||
      D->Usage != 1 || D->Status != Active)
    return 2;
  ++D->Usage;
  if (__pm_runtime_idle(D, GetPut) || D->Usage != 1 ||
      __pm_runtime_suspend(D, Auto | GetPut) || D->Usage || D->Status != Active)
    return 3;
  if (pm_runtime_get_if_active(D, 0) || pm_runtime_get_if_active(D, 1) != 1 ||
      D->Usage != 1)
    return 4;
  --D->Usage;
  if (__pm_runtime_suspend(D, 0) || D->Status != Suspended ||
      __pm_runtime_resume(D, GetPut) != -5 || D->Usage != 1 ||
      D->Status != Suspended || D->Error != -5)
    return 5;
  --D->Usage;
  if (__pm_runtime_set_status(D, Active) || D->Error || D->Status != Active)
    return 6;
  __pm_runtime_disable(D, 1);
  return D->Depth == 0xa5a50001 && D->Last == Active && D->Guard == 1234 &&
                 D->Usage == 0
             ? 42
             : 7;
}

Word guest_pm_resume(struct Device *D, Word Status, Word Usage, Word Depth) {
  D->Status = Status;
  D->Usage = Usage;
  D->Last = ~0u;
  D->Depth = Depth;
  int Result = __pm_runtime_resume(D, GetPut);
  if (Result < 0)
    --D->Usage;
  return (unsigned)Result;
}

Word guest_autosuspend(struct Device *D) {
  D->Guard = 1234;
  D->Depth = 0xa5a50080;
  D->Status = Suspended;
  pm_runtime_set_autosuspend_delay(D, -1);
  if (D->Usage || D->Delay != -1 || D->Status != Suspended)
    return 1;
  __pm_runtime_use_autosuspend(D, 1);
  if (D->Usage != 1 || D->Depth != 0xa5a50880 || D->Status != Active)
    return 2;
  pm_runtime_set_autosuspend_delay(D, -7);
  pm_runtime_forbid(D);
  pm_runtime_forbid(D);
  if (D->Usage != 2 || D->Depth != 0xa5a50800 || D->Delay != -7)
    return 3;
  pm_runtime_allow(D);
  pm_runtime_allow(D);
  if (D->Usage != 1 || D->Depth != 0xa5a50880)
    return 4;
  pm_runtime_set_autosuspend_delay(D, 25);
  if (D->Usage || D->Status != Active || D->Delay != 25)
    return 5;
  __pm_runtime_use_autosuspend(D, 0);
  if (D->Usage || D->Status != Suspended || D->Depth != 0xa5a50080)
    return 6;
  pm_runtime_forbid(D);
  pm_runtime_allow(D);
  return D->Guard == 1234 && D->Status == Active && !D->Usage &&
                 D->Depth == 0xa5a50080
             ? 42
             : 7;
}

Word guest_autosuspend_step(struct Device *D, Word Which, Word Argument) {
  if (Which == 0)
    pm_runtime_set_autosuspend_delay(D, (int)Argument);
  else if (Which == 1)
    __pm_runtime_use_autosuspend(D, Argument);
  else if (Which == 2)
    pm_runtime_allow(D);
  else
    pm_runtime_forbid(D);
  return D->Usage;
}
