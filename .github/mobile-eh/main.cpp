#include <stdint.h>
#include <cstring>
#include <new>
#define main probe_main
#include "probe.cpp"
#undef main

extern "C" {
void unreachable_table_edge() { __fastfail(7); }
extern uintptr_t __security_cookie;
void __cdecl __security_check_cookie(uintptr_t);
uint64_t sub_1400010F0(uint32_t);
#ifdef LLVMC
alignas(16) uint8_t unk_140001000[28744];
#else
extern uintptr_t qword_140005008;
#ifdef FH4
extern int32_t dword_1400050F8;
#endif
#endif
uintptr_t sub_140001000(void *target, int value) {
  if (value==100) new(target) Cleanup(value);
  else new(target) ProbeError(value);
  return (uintptr_t)target;
}
#ifdef FH4
void sub_140001440(uintptr_t cookie) { __security_check_cookie(cookie); }
#else
void sub_140001460(uintptr_t cookie) { __security_check_cookie(cookie); }
void sub_1400010A0(Cleanup *scope) { scope->~Cleanup(); }
#endif
}
int main() {
  if (probe_main()) return 8;
#ifdef LLVMC
  memcpy(unk_140001000+0x4008,&__security_cookie,8);
#else
  qword_140005008=__security_cookie;
#endif
  int previous=0;
  for (unsigned i=0;i<128;i++) {
    CleanupCount=0;
    int want=probe_gs_buffered_catch(i);
    const long drops=CleanupCount;
    CleanupCount=0;
    auto got=sub_1400010F0(i);
    int actual=CleanupCount;
#ifdef FH4
    int total;
#ifdef LLVMC
    memcpy(&total,unk_140001000+0x40f8,4);
#else
    total=dword_1400050F8;
#endif
    actual=total-previous;
    previous=total;
#endif
    if (got!=want || actual!=drops || want!=42 || drops!=100) {
      printf("index=%u got=%llu want=%d cleanup=%d expected=%ld\n",i,got,want,actual,drops);
      return 4;
    }
  }
  puts("128 guarded catches and cleanup counts match");
}
