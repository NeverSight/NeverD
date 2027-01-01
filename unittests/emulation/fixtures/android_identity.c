//===- android_identity.c - Bionic LP64 UTS identity ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long U;
extern int *__errno(void);
extern int uname(void *);
extern long syscall(long, ...);
extern int gethostname(char *, U);
extern int getdomainname(char *, U);
#if defined(__x86_64__)
enum { Uname = 63 };
#else
enum { Uname = 160 };
#endif
U observe_identity(char *out, U route) {
  *__errno() = 97;
  if (route == 1)
    return (unsigned)gethostname(out, 8);
  if (route == 2)
    return (unsigned)getdomainname(out, 8);
  if (uname(out) || syscall(Uname, out + 400) || *__errno() != 97)
    return 1;
  if (gethostname(out + 800, 8) || getdomainname(out + 808, 8) ||
      *__errno() != 97)
    return 2;
  if (gethostname((void *)1, 4) != -1 || *__errno() != 36)
    return 3;
  if (getdomainname((void *)1, 3) != -1 || *__errno() != 22)
    return 4;
  if (gethostname(out + 816, 5) || getdomainname(out + 824, 4) ||
      *__errno() != 22)
    return 5;
  if (uname((void *)1) != -1 || *__errno() != 14)
    return 6;
  return 0;
}
