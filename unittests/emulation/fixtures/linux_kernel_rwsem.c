//===- linux_kernel_rwsem.c - Standalone rwsem operations ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_rwsem\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct RWLock {
  Word count, owner;
  unsigned int osq_tail, wait_lock;
  Word next, prev;
  unsigned char android[24];
};
static Word key;
extern void __init_rwsem(void *lock, const char *name, void *class_key);

Word guest_rwsem_probe(void *lock) {
  __init_rwsem(lock, "guest", &key);
  return 42;
}

Word guest_rwsem_init(Word clear_android) {
  struct {
    Word first;
    struct RWLock lock;
    Word last;
  } value;
  volatile unsigned char *bytes = (volatile unsigned char *)&value;
  for (Word i = 0; i < sizeof(value); ++i)
    bytes[i] = 0xa5;
  guest_rwsem_probe(&value.lock);
  struct RWLock *p = &value.lock;
  if (p->count || p->owner || p->osq_tail || p->wait_lock ||
      p->next != (Word)&p->next || p->prev != p->next)
    return 1;
  for (Word i = 0; i < sizeof(p->android); ++i)
    if (p->android[i] != (clear_android ? 0 : 0xa5))
      return 2;
  for (Word i = 0; i < sizeof(Word); ++i)
    if (bytes[i] != 0xa5 || bytes[sizeof(value) - 1 - i] != 0xa5)
      return 3;
  return 42;
}

extern void down_read(void *);
extern void down_write(void *);
extern int down_read_trylock(void *);
extern int down_write_trylock(void *);
extern int down_read_interruptible(void *);
extern int down_read_killable(void *);
extern int down_write_killable(void *);
extern void downgrade_write(void *);
extern void up_read(void *);
extern void up_write(void *);

Word guest_rwsem_cycle(Word task, Word clear) {
  struct RWLock lock;
  guest_rwsem_probe(&lock);
  if (down_write_trylock(&lock) != 1 || lock.count != 1 || lock.owner != task ||
      down_read_trylock(&lock) || down_write_trylock(&lock))
    return 1;
  downgrade_write(&lock);
  if (lock.count != 0x100 || lock.owner != (task | 1) ||
      down_read_trylock(&lock) != 1 || lock.count != 0x200 ||
      down_write_trylock(&lock))
    return 2;
  up_read(&lock);
  const Word released = clear ? 1 : (task | 1);
  if (lock.count != 0x100 || lock.owner != released)
    return 3;
  up_read(&lock);
  if (lock.count || lock.owner != released)
    return 4;
  down_write(&lock);
  up_write(&lock);
  if (lock.count || lock.owner)
    return 5;
  down_read(&lock);
  up_read(&lock);
  if (down_read_killable(&lock))
    return 6;
  up_read(&lock);
  if (down_write_killable(&lock))
    return 7;
  up_write(&lock);
  if (down_read_interruptible(&lock))
    return 8;
  up_read(&lock);
  if (lock.count || lock.owner != released || lock.osq_tail || lock.wait_lock ||
      lock.next != (Word)&lock.next || lock.prev != lock.next)
    return 9;
  return 42;
}

Word guest_rwsem_step(Word op, void *p) {
  switch (op) {
  case 0:
    return guest_rwsem_probe(p);
  case 1:
    down_read(p);
    break;
  case 2:
    down_write(p);
    break;
  case 3:
    return down_read_trylock(p);
  case 4:
    return down_write_trylock(p);
  case 5:
    return down_read_interruptible(p);
  case 6:
    return down_read_killable(p);
  case 7:
    return down_write_killable(p);
  case 8:
    downgrade_write(p);
    break;
  case 9:
    up_read(p);
    break;
  case 10:
    up_write(p);
    break;
  default:
    return 0;
  }
  return 42;
}
