//===- linux_kernel_skb_queue.c - Guest packet queues ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_packet_queue\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Links {
  struct Links *next, *prev;
};
struct Queue {
  struct Links links;
  unsigned qlen, lock;
};
struct Packet {
  struct Links links;
  Word cookie;
};
_Static_assert(sizeof(struct Queue) == 2 * sizeof(Word) + 8, "queue header");
_Static_assert(__builtin_offsetof(struct Queue, lock) == 2 * sizeof(Word) + 4,
               "qspinlock");

extern void skb_queue_head(struct Queue *, struct Links *);
extern void skb_queue_tail(struct Queue *, struct Links *);
extern struct Links *skb_dequeue(struct Queue *);
extern struct Links *skb_dequeue_tail(struct Queue *);
extern void skb_unlink(struct Links *, struct Queue *);

const struct Links guest_readonly_links = {0, 0};

Word guest_packet_queue(struct Queue *q, struct Links *pkt, unsigned op) {
  if (op == 0)
    skb_queue_head(q, pkt);
  else if (op == 1)
    skb_queue_tail(q, pkt);
  else if (op == 2)
    return (Word)skb_dequeue(q);
  else if (op == 3)
    return (Word)skb_dequeue_tail(q);
  else
    skb_unlink(pkt, q);
  return 0;
}

static Word interrupt_mask(void) {
  Word value;
#if defined(__x86_64__)
  __asm__ volatile("pushfq; popq %0" : "=r"(value) : : "memory");
  return value & (1UL << 9);
#elif defined(__i386__)
  __asm__ volatile("pushfl; popl %0" : "=r"(value) : : "memory");
  return value & (1UL << 9);
#elif defined(__aarch64__)
  __asm__ volatile("mrs %0, daif" : "=r"(value) : : "memory");
  return value;
#else
#error Unsupported kernel fixture architecture
#endif
}

Word guest_queue_round_trip(void) {
  struct Queue q = {{&q.links, &q.links}, 0, 0};
  struct Packet a = {{0, 0}, 31}, b = {{0, 0}, 33}, c = {{0, 0}, 35};
  Word mask = interrupt_mask();
  if (skb_dequeue(&q) || skb_dequeue_tail(&q))
    return 1;
  skb_queue_tail(&q, &a.links);
  skb_queue_head(&q, &b.links);
  skb_queue_tail(&q, &c.links);
  if (q.qlen != 3 || q.links.next != &b.links || q.links.prev != &c.links ||
      a.links.next != &c.links || a.links.prev != &b.links || q.lock)
    return 2;
  skb_unlink(&a.links, &q);
  if (q.qlen != 2 || a.links.next || a.links.prev || b.links.next != &c.links ||
      c.links.prev != &b.links)
    return 3;
  if (skb_dequeue_tail(&q) != &c.links || q.qlen != 1 ||
      skb_dequeue(&q) != &b.links || q.qlen || b.links.next || b.links.prev ||
      c.links.next || c.links.prev)
    return 4;
  skb_queue_head(&q, &a.links);
  if (skb_dequeue_tail(&q) != &a.links || q.qlen || q.lock ||
      q.links.next != &q.links || q.links.prev != &q.links ||
      mask != interrupt_mask())
    return 5;
  return a.cookie == 31 && b.cookie == 33 && c.cookie == 35 ? 42 : 6;
}
