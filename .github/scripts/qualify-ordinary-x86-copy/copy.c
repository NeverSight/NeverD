/* Fixed, ordinary data-buffer copies in a 32-bit Linux process. */
#define _GNU_SOURCE
#include <asm/ldt.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static _Alignas(4096) unsigned char space[65536];

/* SS retains the process stack while DS and ES point to our own data array. */
#define COPY(OP)                                                             \
  __asm__ volatile("pushl %%ds\n\tpushl %%es\n\t"                            \
                   "movw %%ax, %%ds\n\tmovw %%ax, %%es\n\t"                  \
                   OP "\n\tcld\n\tpopl %%es\n\tpopl %%ds"                    \
                   : "+S"(src), "+D"(dst), "+c"(cx)                          \
                   : "a"(selector) : "cc", "memory")
#define DIRECTION(PREFIX, OP) do {                                           \
  if (back) { COPY("std\n\t" PREFIX "rep " OP); }                            \
  else { COPY("cld\n\t" PREFIX "rep " OP); }                                 \
} while (0)
#define WIDTH(PREFIX) do {                                                   \
  if (width==1) { DIRECTION(PREFIX,"movsb"); }                               \
  else if (width==2) { DIRECTION(PREFIX,"movsw"); }                          \
  else { DIRECTION(PREFIX,"movsl"); }                                        \
} while (0)

static int run(unsigned selector, unsigned address, unsigned width,
               int gap, unsigned back, unsigned count, unsigned align, unsigned split) {
  const unsigned high = address==16 ? 0xabcd0000u : 0;
  const unsigned first=0xc080u+align;
  unsigned src=high+first, dst=high+first+gap;
  for (unsigned i=0;i<256;++i) space[0xc000+i]=(unsigned char)(37*i+11);
  for (unsigned j=0;j<(split?count:1);++j) {
    unsigned cx=high+(split?1:count);
    if (address==16) { WIDTH("addr16 "); }
    else { WIDTH(""); }
    if (cx!=high) return 1;
  }
  const int increment=(back?-1:1)*(int)(width*count);
  if (src!=high+first+increment || dst!=high+first+gap+increment) return 2;
  printf("%u %u %d %u %u %u %u ",address,width,gap,back,count,align,split);
  for (unsigned i=0;i<256;++i) printf("%02x",space[0xc000+i]);
  putchar('\n');
  return 0;
}
int main(void) {
  struct user_desc seg={0};
  seg.entry_number=(unsigned)-1;
  seg.base_addr=(unsigned)(uintptr_t)space;
  seg.limit=sizeof(space)-1;
  seg.seg_32bit=1;
  seg.useable=1;
  if (syscall(SYS_set_thread_area,&seg)<0) { perror("set_thread_area"); return 3; }
  unsigned selector=(seg.entry_number<<3)|3;
  const int gaps[]={-4,-1,0,1,4};
  const unsigned counts[]={1,7,8,9}, alignments[]={0,1,4};
  for (unsigned address=16;address<=32;address*=2)
    for (unsigned width=1;width<=4;width*=2)
      for (unsigned d=0;d<sizeof(gaps)/sizeof(gaps[0]);++d)
        for (unsigned back=0;back<2;++back)
          for (unsigned j=0;j<sizeof(counts)/sizeof(counts[0]);++j)
            for (unsigned a=0;a<sizeof(alignments)/sizeof(alignments[0]);++a)
              for (unsigned split=0;split<2;++split)
                if (run(selector,address,width,gaps[d],back,counts[j],alignments[a],split)) return 4;
  return ferror(stdout)!=0;
}
