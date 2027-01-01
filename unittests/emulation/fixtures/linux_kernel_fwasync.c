//===- linux_kernel_fwasync.c - Firmware completion delivery -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_fwasync\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;
struct Firmware {
  Word Size;
  const unsigned char *Data;
  void *Private;
};
struct State {
  Word Done, Lock;
  void *Next, *Prev;
  Word Calls, Result;
};
typedef void (*Callback)(const struct Firmware *, void *);
extern int request_firmware_nowait(Word *, _Bool, const char *, void *,
                                   unsigned, void *, Callback);
extern void release_firmware(const struct Firmware *);
extern void complete(struct State *);
extern Word wait_for_completion_timeout(struct State *, Word);
extern void wait_for_completion(struct State *);

void fw_received(const struct Firmware *FW, void *Context) {
  struct State *S = Context;
  ++S->Calls;
  S->Result =
      !FW ? 43
      : FW->Size == 3 && !FW->Private && FW->Data[0] == 0 && FW->Data[1] == 0xff
          ? FW->Data[2]
          : 1;
  release_firmware(FW);
  complete(S);
}

int guest_fwasync(struct State *S, Word Later, Word Timeout) {
  S->Done = S->Lock = S->Calls = S->Result = 0;
  S->Next = S->Prev = &S->Next;
  int Error = request_firmware_nowait(&__this_module, 1, "radio.bin",
                                      (void *)0x5a00, 0xdc0, S, fw_received);
  if (Error)
    return Error == -12 && !S->Calls && !S->Done ? 44 : 2;
  if (S->Calls != !Later || S->Done != !Later)
    return 3;
  if (Timeout) {
    if (wait_for_completion_timeout(S, Timeout) != Timeout)
      return 4;
  } else
    wait_for_completion(S);
  if (S->Calls != 1 || S->Done)
    return 5;
  return S->Result;
}

struct State fw_done;
int guest_static_async(void) { return guest_fwasync(&fw_done, 1, 0); }

int guest_submit(struct State *S) {
  return request_firmware_nowait(&__this_module, 1, "radio.bin", (void *)0x5a00,
                                 0xdc0, S, fw_received);
}
