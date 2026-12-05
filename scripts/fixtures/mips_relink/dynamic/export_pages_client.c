#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <unistd.h>

_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2, "the signal handler reads a pointer");
static _Atomic(const volatile void *) write_address;

static void check_fault(int signo, siginfo_t *info, void *context) {
  const volatile void *address = atomic_load_explicit(&write_address, memory_order_relaxed);
  if (signo == SIGSEGV && info->si_code == SEGV_ACCERR && address &&
      info->si_addr == address)
    _exit(81);
  _exit(82);
}

int main(int argc, char **argv, char **environment) {
  if (argc == 1) {
    printf("%lu\n", getauxval(AT_PAGESZ));
    return 0;
  }
  if (argc != 4 || (strcmp(argv[2], "first") && strcmp(argv[2], "last")))
    return 83;
  char *end;
  unsigned long page = strtoul(argv[3], &end, 10);
  if (!page || *end || page != getauxval(AT_PAGESZ))
    return 88;
  void *library = dlopen(argv[1], RTLD_LAZY | RTLD_LOCAL);
  if (!library)
    return 84;
  volatile unsigned char *data = dlvsym(library, "payload", "MIPS_1");
  int (*calc)(int) = dlsym(library, "calc");
  if (!data || data != dlsym(library, "payload") || !calc ||
      data[0] != 3 || data[64] != 7)
    return 85;

  struct sigaction action = {0};
  action.sa_sigaction = check_fault;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGSEGV, &action, 0))
    return 86;
  volatile unsigned char *byte = data + (strcmp(argv[2], "first") ? 64 : 0);
  atomic_store_explicit(&write_address, byte, memory_order_relaxed);
  *byte = 29;
  atomic_store_explicit(&write_address, 0, memory_order_relaxed);
  return *byte == 29 ? calc(1) : 87;
}
