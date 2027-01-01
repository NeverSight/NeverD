//===- linux_kernel_skb.c - Guest packet buffer cursors ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned char Byte;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_packet\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

// Only the fields used by the guest are declared.
struct Packet {
#if defined(__i386__)
  Byte prefix[84];
#else
  Byte prefix[112];
#endif
  unsigned len, data_len;
  Byte middle[68];
#if defined(__i386__)
  Byte *tail, *end;
#else
  unsigned tail, end;
#endif
  Byte *head, *data;
  Byte suffix[16];
};
#if defined(__i386__)
_Static_assert(sizeof(struct Packet) == 192, "packet size");
_Static_assert(__builtin_offsetof(struct Packet, tail) == 160, "tail offset");
_Static_assert(__builtin_offsetof(struct Packet, data) == 172, "data offset");
#define CURSOR(n) (frame + (n))
#else
_Static_assert(sizeof(struct Packet) == 232, "packet size");
_Static_assert(__builtin_offsetof(struct Packet, tail) == 188, "tail offset");
_Static_assert(__builtin_offsetof(struct Packet, data) == 208, "data offset");
#define CURSOR(n) (n)
#endif

extern Byte *skb_put(struct Packet *, unsigned);
extern Byte *skb_push(struct Packet *, unsigned);
extern Byte *skb_pull(struct Packet *, unsigned);
extern void skb_trim(struct Packet *, unsigned);

Word guest_packet(Word mode) {
  struct Packet pkt;
  Byte frame[48];
  pkt.prefix[0] = 0x87;
  pkt.suffix[15] = 0x21;
  pkt.head = frame;
  pkt.data = frame + 8;
  pkt.len = 5;
  pkt.data_len = 0;
  pkt.tail = CURSOR(13);
  pkt.end = CURSOR(sizeof(frame));
  frame[8] = 0x59;
  switch (mode) {
  case 1:
    return (Word)skb_put(&pkt, 36);
  case 2:
    return (Word)skb_push(&pkt, 9);
  case 3:
    pkt.len += 9;
    pkt.data_len = 9;
    return (Word)skb_pull(&pkt, 6);
  case 4:
    ++pkt.tail;
    return (Word)skb_put(&pkt, 0);
  case 5:
    pkt.len += 9;
    pkt.data_len = 9;
    skb_trim(&pkt, 4);
    return 0;
  case 6:
    pkt.len = ~0u;
    pkt.data_len = ~0u - 5;
    return (Word)skb_push(&pkt, 1);
  case 7:
    return (Word)skb_put((struct Packet *)1, 1);
  case 8:
    pkt.data_len = 6;
    return (Word)skb_pull(&pkt, 1);
  }
  Byte *at = skb_put(&pkt, 7);
  if (at != frame + 13 || pkt.len != 12 || pkt.tail != CURSOR(20))
    return 1;
  *at = 0xa5;
  at = skb_push(&pkt, 8);
  if (at != frame || pkt.len != 20 || pkt.data != frame)
    return 2;
  if (skb_pull(&pkt, 21) || pkt.data != frame || pkt.len != 20)
    return 3;
  if (skb_pull(&pkt, 2) != frame + 2 || pkt.len != 18)
    return 4;
  skb_trim(&pkt, 6);
  skb_trim(&pkt, 22);
  if (pkt.len != 6 || pkt.tail != CURSOR(8) || pkt.data != frame + 2)
    return 5;
  // The linear prefix can move while fragment bytes stay untouched.
  pkt.data_len = 9;
  pkt.len += 9;
  if (skb_push(&pkt, 2) != frame || skb_pull(&pkt, 8) != frame + 8 ||
      pkt.len != 9 || pkt.data_len != 9 || pkt.tail != CURSOR(8))
    return 6;
  if (pkt.prefix[0] != 0x87 || pkt.suffix[15] != 0x21 || frame[8] != 0x59 ||
      frame[13] != 0xa5)
    return 7;
  return 42;
}

Word guest_packet_cursor(struct Packet *pkt, unsigned op, unsigned n) {
  if (op == 0)
    return (Word)skb_put(pkt, n);
  if (op == 1)
    return (Word)skb_push(pkt, n);
  if (op == 2)
    return (Word)skb_pull(pkt, n);
  skb_trim(pkt, n);
  return 0;
}
