//===- linux_range.c - LP64 descriptor ranges and nanosecond waits --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

enum { CloseRange = 436, EpollPwait2 = 441 };
#if defined(__x86_64__)
enum { EventFD = 290, Epoll = 291, Control = 233, Fcntl = 72, Exit = 60 };
struct __attribute__((packed)) Event {
#else
enum { EventFD = 19, Epoll = 20, Control = 21, Fcntl = 25, Exit = 93 };
struct Event {
#endif
  unsigned Events;
  U Data;
};

U range_queries(U Bionic, U Old) {
  long Time[] = {0, 23};
  struct Event In, Out;
  In.Events = 1;
  In.Data = 0x1234567887654321UL;
  Out.Events = 0;
  Out.Data = 0;
  long Queue = call6(Epoll, 0, 0, 0, 0, 0, 0);
  long Counter = call6(EventFD, 1, 0, 0, 0, 0, 0);
  if (Queue < 0 || Counter <= Queue)
    return 1;
  if (checkedCall(Bionic, CloseRange, Counter, Queue, 0, 0, 0, 0) != -22)
    return 2;
  if (checkedCall(Bionic, CloseRange, Counter, ~0UL, 4, 0, 0, 0) ||
      call6(Fcntl, Queue, 1, 0, 0, 0, 0) ||
      call6(Fcntl, Counter, 1, 0, 0, 0, 0) != 1)
    return 3;
  if (call6(Control, Queue, 1, Counter, (U)&In, 0, 0))
    return 4;
  if (checkedCall(Bionic, EpollPwait2, Queue, (U)&Out, 1, (U)Time, 0, 8) !=
      (Old ? -38 : 1))
    return 5;
  if (Out.Events != (Old ? 0 : 1) || Out.Data != (Old ? 0 : In.Data))
    return 6;
  if (checkedCall(Bionic, CloseRange, Counter, ~0UL, 0, 0, 0, 0) ||
      call6(Fcntl, Counter, 1, 0, 0, 0, 0) != -9)
    return 7;
  if (checkedCall(Bionic, EpollPwait2, Queue, (U)&Out, 1, (U)Time, 0, 8) !=
          (Old ? -38 : 0) ||
      Time[0] || Time[1] != 23)
    return 8;
  if (checkedCall(Bionic, EpollPwait2, Queue, (U)&Out, 1, 1, 0, 8) !=
      (Old ? -38 : -14))
    return 9;
  return checkedCall(Bionic, CloseRange, Queue, ~0UL, 2, 0, 0, 0) ? 10 : 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  U Old = Stack[0] > 1 && *(char *)Stack[2] == 'o';
  call6(Exit, range_queries(0, Old), 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
