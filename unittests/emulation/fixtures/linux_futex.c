//===- linux_futex.c - Independent classic and futex2 checks --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_futex.h"

static void finish(unsigned status) {
  call6(NR_EXIT, status, 0, 0, 0, 0, 0);
  __builtin_trap();
}
#define CHECK(expr, status)                                                    \
  do {                                                                         \
    if (!(expr))                                                               \
      finish(status);                                                          \
  } while (0)
static long move(U a, U op, U wake, U count, U b, U expected) {
  return call6(NR_FUTEX, a, op, wake, count, b, expected);
}

static void classic(unsigned *words) {
  U a = (U)words, b = a + 4;
  CHECK(move(a, REQUEUE, 0, 1, b, 0) == 0, 2);
  CHECK(move(a, REQUEUE, 1, 1, a, 0) == 0, 3);
  CHECK(move(a, CMP_REQUEUE, 0, 1, b, 6) == -11, 4);
  CHECK(move(a, CMP_REQUEUE, 1, 1, b, (1UL << 32) + 7) == 0, 5);
  CHECK(move(1, CMP_REQUEUE, -1UL, 1, 1, 0) == -22, 6);
  CHECK(move(0, REQUEUE, 0, -1UL, 0, 0) == -22, 7);
  CHECK(move(a, CMP_REQUEUE, 1, 1, b + 1, 6) == -22, 8);
  CHECK(move(0x1000, REQUEUE, 1, 1, 0x2000, 0) == 0, 9);
  CHECK(move(0x1000, CMP_REQUEUE, 1, 1, b, 0) == -14, 10);
  CHECK(move(a, CMP_REQUEUE | WALL, 1, 1, b, 7) == -38, 11);
  // The atomic operation uses signed 12-bit operands. Unknown comparisons
  // still store the new word, whereas an unknown operation leaves it alone.
  CHECK(move(a, WAKE_OP, 0, 0, b, 0x00fff000) == 0 && words[1] == ~0u, 12);
  CHECK(move(a, WAKE_OP, 0, 0, b, 0x12001fff) == 0 && words[1] == 0, 13);
  CHECK(move(a, WAKE_OP, 0, 0, b, 0xa301f000) == 0 && words[1] == 0x80000000u,
        14);
  CHECK(move(a, WAKE_OP, 0, 0, b, 0x44007000) == 0 && words[1] == 0x80000007u,
        15);
  CHECK(move(a, WAKE_OP, 0, 0, b, 0x35003000) == 0 && words[1] == 0x80000004u,
        16);
  CHECK(move(a, WAKE_OP, 0, 0, b, 0x4f004000) == -38 && words[1] == 0x80000000u,
        17);
  CHECK(move(a, WAKE_OP, 0, 0, b, 0x50001000) == -38 && words[1] == 0x80000000u,
        18);
  CHECK(move(a, WAKE_OP, 1, 1, 0x1000, 0) == -14, 19);
  CHECK(move(a + 1, WAKE_OP, 0, 0, b, 0) == -22 && words[1] == 0x80000000u, 20);
  CHECK(words[0] == 7, 21);
}

static void modern(unsigned *words, unsigned release) {
  U a = (U)words, b = a + 4;
  static const U past[2] = {0, 0}, invalid[2] = {0, 1000000000};
  struct waitv keys[2];
  keys[0] = (struct waitv){7, a, PRIVATE32, 0};
  keys[1] = (struct waitv){8, b, PRIVATE32, 0};
  const U v = (U)keys;
  // Missing entries return ENOSYS even with malformed inputs.
  if (release < 2) {
    CHECK(call6(WAIT2, 1, 0, 0, 0, 1, 3) == -38, 22);
    CHECK(call6(WAKE2, 1, 0, 0, 0, 0, 0) == -38, 23);
    CHECK(call6(REQUEUE2, 1, 1, 0, 0, 0, 0) == -38, 24);
    if (!release) {
      CHECK(call6(WAITV, 1, 0, 0, 1, 3, 0) == -38, 25);
      return;
    }
  }
  CHECK(call6(WAITV, v, 0, 0, 1, 0, 0) == -22, 26);
  CHECK(call6(WAITV, v, 129, 0, 0, 0, 0) == -22, 27);
  CHECK(call6(WAITV, 0, 1, 0, 0, 0, 0) == -22, 28);
  CHECK(call6(WAITV, v, 2, 1, 1, 0, 0) == -22, 29);
  CHECK(call6(WAITV, 1, 1, 0, 1, 7, 0) == -22, 30);
  CHECK(call6(WAITV, 1, 1, 0, (U)invalid, 1, 0) == -22, 31);
  CHECK(call6(WAITV, 1, 1, 0, 0, 0, 0) == -14, 32);
  CHECK(call6(WAITV, v, (1UL << 32) + 2, 0, (U)past, 1, 0) == -110, 33);
  keys[0].value = 6;
  CHECK(call6(WAITV, v, 2, 0, 0, 99, 0) == -11, 34);
  keys[1].address++;
  CHECK(call6(WAITV, v, 2, 0, (U)past, 1, 0) == -22, 35);
  keys[1].address = 0x1000;
  CHECK(call6(WAITV, v, 2, 0, (U)past, 1, 0) == -11, 36);
  keys[0].value = 7;
  CHECK(call6(WAITV, v, 2, 0, (U)past, 1, 0) == -14, 37);
  keys[1].address = b;
  keys[1].reserved = 1;
  CHECK(call6(WAITV, v, 2, 0, 1, 1, 0) == -14, 38);
  CHECK(call6(WAITV, v, 2, 0, 0, 0, 0) == -22, 39);
  keys[1].reserved = 0;
  keys[1].flags = 128;
  CHECK(call6(WAITV, v, 2, 0, 0, 0, 0) == -22, 40);
  keys[1].flags = PRIVATE32;
  keys[1].value |= 1UL << 32;
  CHECK(call6(WAITV, v, 2, 0, (U)past, 1, 0) == (release == 1 ? -110 : -22),
        41);
  if (release == 1)
    return;
  CHECK(call6(REQUEUE2, v, 0, 0, 1, 0, 0) == -22, 42);
  keys[1].value = 8;
  CHECK(call6(REQUEUE2, v, 0, 0, 1, 0, 0) == 0, 43);
  keys[0].value = 1;
  CHECK(call6(REQUEUE2, v, 0, 0, 1, 0, 0) == -11, 44);
  keys[1].flags = 2;
  CHECK(call6(REQUEUE2, v, 0, 0, 1, 0, 0) == -22, 45);
  CHECK(call6(REQUEUE2, 0, 0, 0, 0, 0, 0) == -22, 46);
  CHECK(call6(WAKE2, a, 0, 1, PRIVATE32, 0, 0) == -22, 47);
  CHECK(call6(WAKE2, 1, 1, 0, PRIVATE32, 0, 0) == -22, 48);
  CHECK(call6(WAKE2, 0x1000, 1, 1, PRIVATE32, 0, 0) == 0, 49);
  CHECK(call6(WAKE2, a, 1UL << 32, 1, PRIVATE32, 0, 0) == -22, 50);
  CHECK(call6(WAIT2, a, 7, 1, PRIVATE32, (U)past, 1) == -110, 51);
  CHECK(call6(WAIT2, a, 8, 1, PRIVATE32, 0, 42) == -11, 52);
  CHECK(call6(WAIT2, a, 7, 0, PRIVATE32, 1, 1) == -14, 53);
  CHECK(call6(WAIT2, a, 7, 0, PRIVATE32, 0, 1) == -22, 54);
  CHECK(call6(WAIT2, a, 1UL << 32, 1, PRIVATE32, 1, 1) == -22, 55);
  CHECK(call6(WAIT2, a, 7, 1, PRIVATE32, 1, 55) == -22, 56);
}
void process_main(U *stack) {
  CHECK(stack[0] == 3, 1);
  const char **args = (const char **)(stack + 1);
  unsigned words[2] = {7, 8};
  if (args[1][0] == 'g')
    classic(words);
  else if (args[1][0] == 'p')
    call6(WAKE2, (U)words, 1, 1, PRIVATE32 | 4, 0, 0);
  else
    modern(words, args[2][0] - '0');
  finish(0);
}
