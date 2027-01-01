//===- linux_kernel_mutex.c - Single-caller module mutex observations ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_mutex\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

// The two four-byte lock fields occupy two words on i386, one on LP64.
#if defined(__i386__)
#define FIRST_LINK 2
#else
#define FIRST_LINK 1
#endif
struct mutex {
  volatile Word owner;
  volatile Word guards[FIRST_LINK + 2];
};
_Static_assert(sizeof(struct mutex) == 3 * sizeof(Word) + 8, "mutex size");
extern void __mutex_init(struct mutex *, const char *, void *);
extern void mutex_init_generic(struct mutex *);
extern void mutex_lock(struct mutex *);
extern void mutex_unlock(struct mutex *);
extern int mutex_trylock(struct mutex *);
extern int mutex_lock_interruptible(struct mutex *);
extern int mutex_lock_killable(struct mutex *);
extern _Bool mutex_is_locked(struct mutex *);
extern void mutex_destroy(struct mutex *);

struct mutex guest_shared;
static const struct mutex read_only;

Word guest_mutex_init(Word mode, Word address) {
  struct {
    volatile Word before;
    struct mutex lock;
    volatile Word oem[2];
    volatile Word after;
  } object;
  object.before = 11;
  object.oem[0] = 22;
  object.oem[1] = 33;
  object.after = 44;
  struct mutex *lock = &object.lock;
  lock->owner = ~0UL;
  for (unsigned i = 0; i < FIRST_LINK + 2; ++i)
    lock->guards[i] = ~0UL;
  if (mode == 3)
    lock = (struct mutex *)&read_only;
  if (mode == 4)
    lock = (struct mutex *)address;

  if (mode == 1)
    mutex_init_generic(lock);
  else
    __mutex_init(lock, "fixture", 0);
  if (mode == 3 || mode == 4)
    return 0;
  for (unsigned i = 0; i < FIRST_LINK; ++i)
    if (lock->guards[i])
      return 1;
  const Word head = (Word)&lock->guards[FIRST_LINK];
  if (lock->owner || lock->guards[FIRST_LINK] != head ||
      lock->guards[FIRST_LINK + 1] != head)
    return 1;
  if (mode == 2) {
    mutex_lock(lock);
    if (lock->owner != address)
      return 2;
    mutex_unlock(lock);
  }
  if (object.before != 11 || object.after != 44)
    return 3;
  if (object.oem[0] != (mode == 5 ? 0 : 22) ||
      object.oem[1] != (mode == 5 ? 0 : 33))
    return 4;
  return 42;
}

Word guest_mutex(Word task) {
  struct mutex lock;
  lock.guards[0] = 0x88888888;
  lock.guards[1] = ~0UL;
  lock.guards[2] = 0xdeadbeef;
  lock.owner = 0;
  if (mutex_is_locked(&lock))
    return 1;
  mutex_lock(&lock);
  if (lock.owner != task || !mutex_is_locked(&lock) || mutex_trylock(&lock))
    return 2;
  mutex_unlock(&lock);
  if (lock.owner || mutex_trylock(&lock) != 1 || lock.owner != task)
    return 3;
  mutex_unlock(&lock);
  if (mutex_lock_interruptible(&lock) || lock.owner != task)
    return 4;
  mutex_unlock(&lock);
  if (mutex_lock_killable(&lock) || lock.owner != task)
    return 5;
  mutex_unlock(&lock);
  if (lock.owner)
    return 6;
  const Word other = (Word)0x1234567800000100ULL;
  lock.owner = other;
  if (mutex_trylock(&lock) || lock.owner != other)
    return 7;
  lock.owner = 1;
  if (mutex_is_locked(&lock))
    return 8;
  lock.owner = task | 1;
  if (!mutex_is_locked(&lock))
    return 9;
  if (lock.guards[0] != 0x88888888 || lock.guards[1] != ~0UL ||
      lock.guards[2] != 0xdeadbeef)
    return 10;
  return 42;
}

Word guest_mutex_call(Word mode) {
  switch (mode) {
  case 0:
    mutex_lock(&guest_shared);
    break;
  case 1:
    mutex_unlock(&guest_shared);
    break;
  case 2:
    return mutex_trylock(&guest_shared);
  case 3:
    mutex_lock((struct mutex *)((Word)&guest_shared + 1));
    break;
  case 4:
    mutex_lock((struct mutex *)8);
    break;
  case 5:
    mutex_lock((struct mutex *)&read_only);
    break;
  case 6:
    mutex_destroy(&guest_shared);
    break;
  case 7:
    guest_shared.owner = 0x7001;
    mutex_unlock(&guest_shared);
    break;
  case 8:
    guest_shared.owner = 0x6000;
    mutex_unlock(&guest_shared);
    break;
  case 9:
    guest_shared.owner = 0x6000;
    mutex_lock(&guest_shared);
    break;
  case 10:
    mutex_lock(&guest_shared);
    mutex_lock(&guest_shared);
    break;
  }
  return guest_shared.owner;
}
