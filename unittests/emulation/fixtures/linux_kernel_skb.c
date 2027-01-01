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
extern int skb_copy_bits(const struct Packet *, int, void *, int);

int guest_packet_read(const struct Packet *pkt, int offset, void *dest, int n) {
  return skb_copy_bits(pkt, offset, dest, n);
}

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
  case 9: {
    Byte out[7] = {0x39, 0, 0, 0, 0, 0, 0xaf};
    frame[0] = 0x61;
    frame[1] = 0;
    frame[2] = 0x81;
    frame[7] = 0xd3;
    frame[9] = 0;
    frame[10] = 0xfc;
    frame[11] = 0x31;
    frame[12] = 0xe5;
    if (skb_copy_bits(&pkt, 0, out + 1, 5) || out[1] != 0x59 || out[2] ||
        out[3] != 0xfc || out[4] != 0x31 || out[5] != 0xe5)
      return 1;
    if (skb_copy_bits(&pkt, -8, out + 1, 3) || out[1] != 0x61 || out[2] ||
        out[3] != 0x81 || skb_copy_bits(&pkt, 5, (void *)0, 0) ||
        skb_copy_bits(&pkt, 4, (void *)0, 2) != -14)
      return 2;
    pkt.len += 9;
    pkt.data_len = 9;
    if (skb_copy_bits(&pkt, -1, out + 2, 3) ||
        skb_copy_bits(&pkt, 3, out, 12) != -14)
      return 3;
    if (out[0] != 0x39 || out[1] != 0x61 || out[2] != 0xd3 || out[3] != 0x59 ||
        out[4] || out[5] != 0xe5 || out[6] != 0xaf)
      return 4;
    if (pkt.len != 14 || pkt.data_len != 9 || pkt.data != frame + 8 ||
        pkt.head != frame || pkt.tail != CURSOR(13) || frame[8] != 0x59)
      return 5;
    return 42;
  }
  case 10:
    return skb_copy_bits(&pkt, -9, frame + 20, 1);
  case 11:
    pkt.len += 9;
    pkt.data_len = 9;
    return skb_copy_bits(&pkt, 4, frame + 20, 2);
  case 12:
    return skb_copy_bits(&pkt, 0, frame + 20, -1);
  case 13:
    return skb_copy_bits(&pkt, 0, frame + 9, 2);
  case 14:
    return skb_copy_bits(&pkt, 0, (void *)0, 1);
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
