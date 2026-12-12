#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "neverd_eh_msvc.h"
static unsigned count;
static int step;
static uintptr_t image = 0x29950008;
static void cleanup(uintptr_t, uintptr_t) { puts("cleanup"); fflush(stdout); ++count; }
static uintptr_t caught(uintptr_t, uintptr_t frame) {
  printf("caught %d\n", *(int*)(frame + 8)); fflush(stdout);
  return 99;
}
struct DuringUnwind {
  ~DuringUnwind() {
    if (step==5) image += 8;
  }
};
static void thunk(void *ctx) {
  DuringUnwind d;
  if (step == 0) return;
  if (step == 2) ((uintptr_t*)ctx)[3] ^= 1;
  if (step == 3) image += 8;
  if (step == 4) throw 3.5;
  throw 42;
}
int main(int argc, char **argv) {
  step = argc > 1 ? atoi(argv[1]) : 1;
  const neverd_eh_msvc_unwind states[]={{-1,0,0,0},{0,1,(void(*)())cleanup,0},{-1,0,0,0}};
  const neverd_eh_msvc_handler handlers[]={{0,".H",8,caught,{0,0},0}};
  const neverd_eh_msvc_try tries[]={{0,1,2,handlers,1}};
  const neverd_eh_msvc_function f={states,3,tries,1};
  uintptr_t frame[8]={}, next=0;
  if (step==6) image |= (uintptr_t)1<<57;
  frame[3]=image ^ (uintptr_t)&frame[2];
  int rc=0;
  try {
#if defined(_M_X64)
    rc=neverd_eh_msvc_invoke_gs(thunk, frame, &f, 1, -1, frame, &next,&image,24,16);
#else
    rc=neverd_eh_msvc_invoke(thunk, frame, &f, 1, -1, frame, &next);
#endif
  } catch(double d) {
    puts("outer");
    return step==4 && d==3.5 && count==1 ? 0 : 7;
  }
  printf("result %d %llu %u\n",rc,(unsigned long long)next,count);
  if (!step) return rc==0 && next==0 && count==0 ? 0:6;
  return rc==1 && next==99 && count==1 && *(int*)&frame[1]==42 ? 0:5;
}
