//===- android_futex.c - Cooperative private Linux futex callers ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_futex.h"
extern int *__errno(void);
extern long syscall(long, ...);
extern int pthread_create(U *, const void *, void *(*)(void *), void *);
extern int pthread_join(U, void **);
extern int nanosleep(const void *, void *);
extern int clock_gettime(int, void *);

static long raw(unsigned *addr, U op, U val, const U *limit, U mask) {
  return call6(NR_FUTEX, (U)addr, op, val, (U)limit, 0, mask);
}

struct Args {
  unsigned *word;
  U *out;
  U mode;
};
static void *wait_for_word(void *p) {
  struct Args *a = p;
  U timeout[2] = {100, 55};
  *__errno() = 77;
  if (a->mode == 1)
    a->out[0] = syscall(NR_FUTEX, a->word, WAIT_BITS, 7, timeout, 0UL, 1UL);
  else if (a->mode == 2)
    a->out[0] = raw(a->word, WAIT_BITS, 7, timeout, 2);
  else {
    U relative[2] = {0, 19};
    a->out[0] = syscall(NR_FUTEX, a->word, WAIT, 7, relative, 0UL, 0UL);
  }
  a->out[1] = *__errno();
  a->out[2] = *a->word;
  return p;
}

U futex_workers(U *out) {
  unsigned word[2] = {7, 7};
  struct Args a = {word, out, 1}, b = {word, out + 3, 2};
  U first, second;
  void *result = 0;
  if (pthread_create(&first, 0, wait_for_word, &a) ||
      pthread_create(&second, 0, wait_for_word, &b))
    return 1;
  U pause[2] = {0, 1};
  if (nanosleep(pause, 0))
    return 2;
  word[0] = 17;
  if (raw(word + 1, WAKE, 2, 0, 0) || raw(word, WAKE_BITS, 2, 0, 4))
    return 3;
  if (syscall(NR_FUTEX, word, WAKE_BITS, 0, 0UL, 0UL, 2UL) != 1 ||
      raw(word, WAKE_BITS, 1, 0, 2))
    return 4;
  if (pthread_join(second, &result) || result != &b || out[2])
    return 5;
  word[0] = 23;
  if (raw(word, WAKE, 1, 0, 0) != 1 || raw(word, WAKE, 1, 0, 0))
    return 6;
  if (pthread_join(first, &result) || result != &a)
    return 7;
  return 0;
}

U futex_timers(U *out) {
  unsigned word = 7;
  struct Args a = {&word, out, 3};
  U id;
  if (pthread_create(&id, 0, wait_for_word, &a) || pthread_join(id, 0))
    return 1;
  U now[2] = {0, 0}, absolute[2] = {100, 32}, realtime[2] = {500, 41};
  if (clock_gettime(1, out + 3) || raw(&word, WAIT, 7, now, 0) != -110 ||
      raw(&word, WAIT, 8, now, 0) != -11)
    return 2;
  if (raw(&word, WAIT_BITS, 7, absolute, 1) != -110 ||
      raw(&word, WAIT_BITS, 7, absolute, 1) != -110 ||
      clock_gettime(1, out + 5))
    return 3;
  if (raw(&word, WAIT_BITS | WALL, 7, realtime, 1) != -110 ||
      raw(&word, WAKE, 1, 0, 0) || clock_gettime(0, out + 7))
    return 4;
  return 0;
}

struct VectorArgs {
  struct waitv keys[2];
  U *out;
  unsigned *words;
  U mode;
};

static void *vector_wait(void *p) {
  struct VectorArgs *v = p;
  U end[2] = {100, 1000};
  *__errno() = 77;
  if (v->mode == 2)
    v->out[0] = syscall(WAIT2, v->words, 7UL, 4UL, (U)PRIVATE32, end, 1UL);
  else
    v->out[0] = syscall(WAITV, v->keys, 2UL, 0UL, end, 1UL);
  v->out[1] = *__errno();
  return p;
}

U move_waiter(U *out, U mode) {
  unsigned words[3] = {7, 8, 9};
  struct VectorArgs v;
  v.keys[0] = (struct waitv){7, (U)words, PRIVATE32, 0};
  v.keys[1] = (struct waitv){8, (U)(words + 1), PRIVATE32, 0};
  v.out = out;
  v.words = words;
  v.mode = mode;
  U id, pause[2] = {0, 1};
  if (pthread_create(&id, 0, vector_wait, &v) || nanosleep(pause, 0))
    return 1;
  unsigned *from = words + (mode == 2 ? 0 : 1);
  unsigned *to = words + 2;
  // Alter the original wait array after it was copied. The pending wait
  // must still use its original keys and original index after requeue.
  v.keys[0].address = (U)from;
  v.keys[0].value = *from;
  v.keys[1].address = (U)to;
  v.keys[1].value = *to;
  if (call6(NR_FUTEX, (U)from, CMP_REQUEUE, 0, 1, (U)to, 6) != -11)
    return 2;
  if (mode == 0) {
    if (syscall(NR_FUTEX, from, (U)REQUEUE, 0UL, 1UL, to, 0UL) != 1)
      return 3;
  } else {
    if (call6(WAKE2, (U)from, 7, 0, PRIVATE32, 0, 0) ||
        syscall(REQUEUE2, v.keys, 0UL, 0UL, 1UL) != 1)
      return 4;
  }
  if (raw(from, WAKE, 2, 0, 0))
    return 5;
  if (mode == 2 && raw(to, WAKE_BITS, 1, 0, 2))
    return 6;
  if (mode && syscall(WAKE2, to, 4UL, 1UL, (U)PRIVATE32) != 1)
    return 7;
  if (!mode && raw(to, WAKE, 1, 0, 0) != 1)
    return 8;
  void *result = 0;
  if (pthread_join(id, &result) || result != &v || raw(words, WAKE, 2, 0, 0) ||
      raw(to, WAKE, 2, 0, 0))
    return 9;
  return 0;
}

U atomic_wake(U *out) {
  unsigned words[3] = {7, 7, 0};
  struct Args a = {words, out, 1}, b = {words + 1, out + 3, 2};
  U first, second, pause[2] = {0, 1};
  if (pthread_create(&first, 0, wait_for_word, &a) ||
      pthread_create(&second, 0, wait_for_word, &b) || nanosleep(pause, 0))
    return 1;
  // Add one, compare the old word against six. The second queue stays
  // asleep. Now subtract one and compare against eight to wake both.
  if (call6(NR_FUTEX, (U)(words + 2), WAKE_OP, 1, 1, (U)(words + 1),
            0x10001006) ||
      words[1] != 8)
    return 2;
  if (syscall(NR_FUTEX, words, (U)WAKE_OP, 1UL, 1UL, words + 1, 0x10fff008UL) !=
          2 ||
      words[1] != 7)
    return 3;
  if (pthread_join(first, 0) || pthread_join(second, 0))
    return 4;
  return 0;
}

U futex_availability(U *out) {
  unsigned word = 7;
  struct waitv key = {6, (U)&word, PRIVATE32, 0};
  *__errno() = 77;
  out[0] = syscall(WAITV, &key, 1UL, 0UL, 0UL, 1UL);
  out[1] = *__errno();
  out[2] = call6(WAITV, (U)&key, 1, 0, 0, 1, 0);
  out[3] = syscall(WAIT2, &word, 6UL, 1UL, (U)PRIVATE32, 0UL, 1UL);
  out[4] = *__errno();
  out[5] = call6(WAIT2, (U)&word, 6, 1, PRIVATE32, 0, 1);
  return 0;
}
