//===- ud0_output_probe.c - Observe a compiled UD0 at a page boundary -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux x64 companion to verify_ud0_output.py. Place the complete test
/// function so its UD0 starts at the requested offset before a page boundary.
//===----------------------------------------------------------------------===//

#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

static sigjmp_buf resume;
static volatile sig_atomic_t signal_number, signal_code, vector, error_code;
static volatile uintptr_t rip, fault_address;

static void on_fault(int number, siginfo_t *info, void *context) {
  const greg_t *regs = ((ucontext_t *)context)->uc_mcontext.gregs;
  signal_number = number;
  signal_code = info->si_code;
  vector = regs[REG_TRAPNO];
  error_code = regs[REG_ERR];
  rip = regs[REG_RIP];
  fault_address = (uintptr_t)info->si_addr;
  siglongjmp(resume, 1);
}

int main(int argc, char **argv) {
  if (argc != 5)
    return 2;
  const long page = sysconf(_SC_PAGESIZE);
  const unsigned long offset = strtoul(argv[2], NULL, 10);
  const unsigned long before = strtoul(argv[3], NULL, 10);
  const int guard = atoi(argv[4]);
  if (page <= 0 || offset >= (unsigned long)page ||
      before > (unsigned long)page - offset)
    return 2;
  FILE *file = fopen(argv[1], "rb");
  if (!file || fseek(file, 0, SEEK_END))
    return 2;
  const long size = ftell(file);
  if (size <= (long)offset || size > page || fseek(file, 0, SEEK_SET))
    return 2;
  uint8_t *memory = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (memory == MAP_FAILED)
    return 2;
  uint8_t *start = memory + page - before - offset;
  if (fread(start, 1, size, file) != (size_t)size || fclose(file))
    return 2;
  if (mprotect(memory, page, PROT_READ | PROT_EXEC) ||
      mprotect(memory + page, page, guard ? PROT_NONE : PROT_READ | PROT_EXEC))
    return 2;

  struct sigaction sa = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO};
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGILL, &sa, NULL) || sigaction(SIGSEGV, &sa, NULL))
    return 2;
  if (sigsetjmp(resume, 1) == 0) {
    ((void (*)(void))start)();
    return 1;
  }

  const uintptr_t instruction = (uintptr_t)start + offset;
  if (rip != instruction) {
    fprintf(stderr, "fault RIP is %+ld bytes from UD0 (vector=%d error=%#x)\n",
            (long)((intptr_t)rip - (intptr_t)instruction), vector, error_code);
    return 1;
  }
  if (vector == 6 && signal_number == SIGILL && !error_code &&
      fault_address == instruction) {
    printf("UD %d %d %d 0\n", signal_code, vector, error_code);
  } else if (vector == 13 && signal_number == SIGSEGV &&
             signal_code == SI_KERNEL && !error_code && !fault_address) {
    printf("GP %d %d %d 0\n", signal_code, vector, error_code);
  } else if (guard && vector == 14 && signal_number == SIGSEGV &&
             (error_code & 16) && fault_address == (uintptr_t)(memory + page)) {
    printf("PF %d %d %d %lu\n", signal_code, vector, error_code, before);
  } else {
    fprintf(stderr, "unexpected fault signal=%d vector=%d error=%#x\n",
            signal_number, vector, error_code);
    return 1;
  }
  return 0;
}
