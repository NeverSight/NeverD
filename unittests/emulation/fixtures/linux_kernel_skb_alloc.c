//===- linux_kernel_skb_alloc.c - Guest socket buffer lifetime ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned char Byte;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_skb_alloc\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Packet {
  Word next, prev;
  // The receiver layout has a device pointer and no conntrack field.
  union {
    struct {
      Word socket, refdst, destructor, nfct;
    };
    struct {
      Word device, socket, refdst, destructor;
    } rx;
  };
  unsigned len, data_len;
  Byte cloned, extensions;
  unsigned short transport, mac;
  unsigned tail, end;
  Byte *head, *data;
  unsigned truesize, users;
};
struct Shared {
  Word fragments;
  unsigned refs;
  Byte padding[16];
};

#if __SIZEOF_POINTER__ == 4
_Static_assert(sizeof(struct Packet) == 64, "i386 header");
#define CURSOR(p, n) ((Word)(p)->head + (n))
#define HEAD_OFFSET 64
#else
_Static_assert(sizeof(struct Packet) == 96, "lp64 header");
#define CURSOR(p, n) (n)
#define HEAD_OFFSET 128
#endif

extern struct Packet *__alloc_skb(unsigned, unsigned, int, int);
extern void consume_skb(struct Packet *);
extern void kfree_skb(struct Packet *);
extern void kfree_skb_reason(struct Packet *, unsigned);
extern void sk_skb_reason_drop(void *, struct Packet *, unsigned);
extern void kfree(void *);
extern Byte *skb_put(struct Packet *, unsigned);
extern Byte *skb_pull(struct Packet *, unsigned);
extern void skb_trim(struct Packet *, unsigned);

Word guest_skb_cycle(unsigned mode) {
  struct Packet *p = __alloc_skb(mode == 1 ? 41 : (mode == 2 ? 4096 : 42), 0,
                                 mode == 3, mode == 4 ? 0 : -1);
  if (!p) {
    consume_skb(p);
    kfree_skb(p);
    return 99;
  }
  if (p->head != (Byte *)p + HEAD_OFFSET || p->head != p->data ||
      p->tail != CURSOR(p, 0) || p->end != CURSOR(p, 128) || p->len ||
      p->data_len || p->next || p->prev || p->socket || p->refdst ||
      p->destructor || p->nfct || p->cloned || p->extensions ||
      p->transport != 65535 || p->mac != 65535 || p->users != 1 ||
      p->truesize != HEAD_OFFSET + 128 + 64)
    return 11;
  struct Shared *sh = (struct Shared *)(p->head + 128);
  if (sh->refs != 1 || sh->fragments || sh->padding[15] || p->data[127] != 165)
    return 12;
  if (skb_put(p, 42) != p->head || skb_pull(p, 2) != p->head + 2)
    return 13;
  skb_trim(p, 10);
  if (p->len != 10 || p->tail != CURSOR(p, 12))
    return 14;
  switch (mode) {
  case 5:
    p->next = (Word)p;
    break;
  case 6:
    p->users++;
    break;
  case 7:
    p->destructor = 1;
    break;
  case 8:
    p->nfct = 1;
    break;
  case 9:
    p->extensions = 1;
    break;
  case 10:
    p->cloned = 1;
    break;
  case 11:
    sh->refs++;
    break;
  case 12:
    sh->fragments = 1;
    break;
  case 13:
    p->data_len = 1;
    break;
  case 14:
    p->head++;
    break;
  case 15:
    kfree(p);
    break;
  case 16:
    consume_skb(p);
    break;
  case 17:
    sk_skb_reason_drop(p, p, 1);
    break;
  case 18:
    p->refdst = 1;
    break;
  case 19:
    p->socket = 1;
    break;
  }
  consume_skb(p);
  p = __alloc_skb(42, 0, 0, -1);
  if (!p || p->len || p->data != p->head)
    return 15;
  kfree_skb(p);
  kfree_skb_reason(__alloc_skb(42, 0, 0, -1), 1);
  sk_skb_reason_drop((void *)0, __alloc_skb(42, 0, 0, -1), 1);
  return 42;
}

extern struct Packet *__netdev_alloc_skb(void *, unsigned, unsigned);

Word guest_netdev_cycle(unsigned mode) {
  for (Word i = 0; i != 2; ++i) {
    const Word device = i ? 0 : 0x62000010;
    const unsigned n = mode == 1 ? 7 : (mode == 3 ? 4096 : 42 + i);
    struct Packet *p = __netdev_alloc_skb((void *)device, n, 0);
    if (!p)
      return 99;
    if (p->head != (Byte *)p + HEAD_OFFSET || p->data != p->head + 64 ||
        p->tail != CURSOR(p, 64) || p->end != CURSOR(p, 256) ||
        p->rx.device != device || p->rx.socket || p->rx.refdst ||
        p->rx.destructor || p->len || p->data_len || p->users != 1 ||
        p->cloned != (i ? 32 : 0))
      return 11;
    if (skb_put(p, n) != p->head + 64 || p->len != n ||
        p->tail != CURSOR(p, 64 + n))
      return 12;
    if (mode == 2 && i)
      p->cloned = 0;
    consume_skb(p);
  }
  return 42;
}

extern void __dev_kfree_skb_any(struct Packet *, unsigned);
extern void dev_kfree_skb_any_reason(struct Packet *, unsigned);
extern void __dev_kfree_skb_irq(struct Packet *, unsigned);
extern void dev_kfree_skb_irq_reason(struct Packet *, unsigned);

// A separate layout with a full 48-byte control buffer. The pending
// packets still belong to the simulated per-CPU completion list.
struct Queued {
  Word next, prev, device, socket;
  unsigned control[12];
  Word refdst, destructor;
  unsigned length, nonlinear;
  Byte cloned, extensions;
  unsigned short transport, mac;
  unsigned tail, end;
  Byte *head, *data;
  unsigned truesize, users;
};
_Static_assert(sizeof(struct Queued) == (sizeof(Word) == 4 ? 112 : 144),
               "unexpected completion header");

static void irq_enable(void) {
#if defined(__aarch64__)
  __asm__ volatile("msr daifclr, #2" ::: "memory");
#else
  __asm__ volatile("sti" ::: "memory");
#endif
}

static void irq_disable(void) {
#if defined(__aarch64__)
  __asm__ volatile("msr daifset, #2" ::: "memory");
#else
  __asm__ volatile("cli" ::: "memory");
#endif
}

Word guest_packet_release(unsigned mode) {
  irq_enable();
  __dev_kfree_skb_any(__alloc_skb(42, 0, 0, -1), 0);
  dev_kfree_skb_any_reason(__alloc_skb(42, 0, 0, -1), 1);
  if (mode == 1)
    return 42;
  __dev_kfree_skb_irq((void *)0, 0);
  Word previous = 0;
  for (unsigned i = 0; i < (mode == 4 ? 9 : 4); ++i) {
    struct Packet *p = __alloc_skb(42, 0, 0, -1);
    if (!p)
      return 99;
    volatile struct Queued *q = (volatile struct Queued *)p;
    if (mode == 2)
      q->users = 2;
    if (i == 0)
      __dev_kfree_skb_irq(p, 0);
    else if (i == 1)
      dev_kfree_skb_irq_reason(p, 1);
    else {
      irq_disable();
      if (i == 2)
        __dev_kfree_skb_any(p, 1);
      else
        dev_kfree_skb_any_reason(p, i);
      irq_enable();
    }
    if (q->users || q->control[0] != (i == 2 ? 1 : i) || q->next != previous ||
        q->prev)
      return 12;
    previous = (Word)p;
    if (mode == 3) {
      q->users = 1;
      consume_skb(p);
    }
  }
  return 42;
}

struct PacketList {
  Word next, prev;
  unsigned length, lock;
};
struct PacketList packet_list;

extern void skb_queue_tail(struct PacketList *, struct Packet *);
extern void skb_queue_purge(struct PacketList *);
extern void skb_queue_purge_reason(struct PacketList *, unsigned);

Word guest_packet_purge(unsigned mode) {
  struct PacketList *q = &packet_list;
  q->next = q->prev = (Word)q;
  q->length = q->lock = 0;
  skb_queue_purge(q);
  if (mode == 7)
    return 42;
  struct Packet other;
  other.next = other.prev = 0;
  for (unsigned i = 0; i < 4; ++i) {
    struct Packet *a = __alloc_skb(42, 0, 0, -1);
    struct Packet *b = __netdev_alloc_skb((void *)0, 43, 0);
    struct Packet *c = __alloc_skb(42, 0, 0, -1);
    if (!a || !b || !c)
      return 99;
    if (mode == 5) {
      q = (struct PacketList *)a->data;
      q->next = q->prev = (Word)q;
      q->length = q->lock = 0;
    }
    skb_queue_tail(q, a);
    skb_queue_tail(q, mode == 6 ? &other : b);
    skb_queue_tail(q, c);
    if (mode == 1)
      b->users = 2;
    if (mode == 2)
      b->prev = (Word)c;
    if (mode == 3)
      q->length = 2;
    if (mode == 4)
      c->data_len = 8;
    if (i & 1)
      skb_queue_purge(q);
    else
      skb_queue_purge_reason(q, 2);
    if (q->length || q->lock || q->next != (Word)q || q->prev != (Word)q)
      return 12;
  }
  skb_queue_purge_reason(q, 2);
  return 42;
}
