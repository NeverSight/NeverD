//===- linux_remap.c - Private anonymous mremap across LP64 ABIs ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "linux_syscall.h"

#if defined(__x86_64__)
enum { Map = 9, Protect = 10, Unmap = 11, Remap = 25, Exit = 60 };
#else
enum { Exit = 93, Unmap = 215, Remap = 216, Map = 222, Protect = 226 };
#endif

#ifdef __ANDROID__
extern long syscall(long, ...);
extern void *mremap(void *, U, U, int, ...);
extern int *__errno(void);
extern int getpagesize(void);
#endif

static long resize(U Route, U At, U Old, U New, U Flags, U To) {
#ifdef __ANDROID__
  if (Route) {
    long R;
    if (Route == 1)
      R = syscall(Remap, At, Old, New, Flags, To);
    else if (Flags & 2)
      R = (long)mremap((void *)At, Old, New, (int)Flags, (void *)To);
    else
      R = (long)mremap((void *)At, Old, New, (int)Flags);
    return R == -1 ? -*__errno() : R;
  }
#endif
  return call6(Remap, At, Old, New, Flags, To, 0);
}

static U check_remap(U Route, U Page) {
  U A = 0x60000000, B = A + 8 * Page;
  if (call6(Map, A, Page, 3, 0x22, ~0UL, 0) != A)
    return 1;
  volatile unsigned char *Bytes = (void *)A;
  Bytes[Page - 1] = 0x35;
  if (resize(Route, A, 1, Page + 1, 0, 0) != A || Bytes[Page - 1] != 0x35 ||
      Bytes[Page] != 0)
    return 2;
  Bytes[2 * Page - 1] = 0x83;
  if (call6(Map, A + 2 * Page, Page, 0, 0x22, ~0UL, 0) != A + 2 * Page)
    return 3;
  if (resize(Route, A, 2 * Page, 3 * Page, 0, 0) != -12 ||
      resize(Route, A, 2 * Page, Page, 2, B) != -22 ||
      resize(Route, A, 2 * Page, 0, 0, 0) != -22)
    return 4;
  long Moved = resize(Route, A, 2 * Page, 3 * Page, 1, 0);
  if (Moved <= 0 || (U)Moved == A || call6(Protect, A, Page, 1, 0, 0, 0) != -12)
    return 5;
  Bytes = (void *)Moved;
  if (Bytes[Page - 1] != 0x35 || Bytes[2 * Page - 1] != 0x83 ||
      Bytes[3 * Page - 1])
    return 6;
  if (resize(Route, Moved, 3 * Page, 2 * Page, 3, B) != B)
    return 7;
  Bytes = (void *)B;
  if (Bytes[Page - 1] != 0x35 || Bytes[2 * Page - 1] != 0x83)
    return 8;
  if (resize(Route, B, 2 * Page, Page, 0, 0) != B ||
      resize(Route, B, Page, Page, 7, A) != A)
    return 9;
  if (Bytes[Page - 1] != 0 || ((volatile unsigned char *)A)[Page - 1] != 0x35)
    return 10;
#ifdef __ANDROID__
  if (Route == 2 && resize(Route, A, Page, ~0UL, 0, 0) != -12)
    return 11;
#endif
  if (call6(Unmap, A, Page, 0, 0, 0, 0) ||
      call6(Unmap, A + 2 * Page, Page, 0, 0, 0, 0) ||
      call6(Unmap, B, Page, 0, 0, 0, 0))
    return 12;
  return 0;
}

#ifdef __ANDROID__
U remap_pages(U Route) { return check_remap(Route, getpagesize()); }
#else
void process_main(U *Stack) {
  U *Aux = Stack + Stack[0] + 2;
  while (*Aux)
    ++Aux;
  for (++Aux; *Aux; Aux += 2)
    if (Aux[0] == 6)
      call6(Exit, check_remap(0, Aux[1]), 0, 0, 0, 0, 0);
  call6(Exit, 13, 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
