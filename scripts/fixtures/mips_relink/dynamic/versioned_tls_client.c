#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>

extern int calc(int);
extern unsigned char payload[65];
extern __thread int counter, old_counter;
__asm__(".symver old_counter,counter@MIPS_1");
extern __thread unsigned char scratch[65], old_scratch[17];
__asm__(".symver old_scratch,scratch@MIPS_1");

struct thread_check {
  void *library;
  int *main_old;
  int *main_current;
  int passed;
};

static int check_tls(void *library) {
  int *old = dlvsym(library, "counter", "MIPS_1");
  int *current = dlvsym(library, "counter", "MIPS_2");
  return old == &old_counter && current == &counter && old != current &&
         dlsym(library, "counter") == current &&
         !dlvsym(library, "counter", "MIPS_missing") &&
         *old == 11 && *current == 19;
}

static int initialize_scratch(void *library, unsigned char value) {
  unsigned char *old = dlvsym(library, "scratch", "MIPS_1");
  unsigned char *current = dlvsym(library, "scratch", "MIPS_2");
  if (!old || !current || old != old_scratch || current != scratch ||
      old == current || dlsym(library, "scratch") != current ||
      (uintptr_t)current % 64 || old[0] != 7 ||
      old[sizeof old_scratch - 1] != 11)
    return 0;
  for (unsigned i = 0; i < sizeof scratch; ++i)
    if (current[i])
      return 0;
  current[0] = value;
  current[sizeof scratch - 1] = value + 1;
  return 1;
}

static void *check_worker(void *arg) {
  struct thread_check *check = arg;
  if (check_tls(check->library) && &old_counter != check->main_old &&
      &counter != check->main_current &&
      initialize_scratch(check->library, 53)) {
    old_counter = 41;
    counter = 53;
    int *selected = dlsym(check->library, "counter");
    check->passed = selected && *selected == 53 && old_counter == 41 &&
                    scratch[0] == 53 && scratch[sizeof scratch - 1] == 54;
  }
  return 0;
}

int main(int argc, char **argv, char **environment) {
  struct thread_check check = {0};
  pthread_t worker;
  if (argc != 1 || !argv || !environment)
    return 80;
  check.library = dlopen("libdual.so.1", RTLD_LAZY | RTLD_LOCAL);
  if (!check.library || !check_tls(check.library) ||
      !initialize_scratch(check.library, 71))
    return 81;
  volatile unsigned char *data = dlvsym(check.library, "payload", "MIPS_2");
  if (!data || data != dlsym(check.library, "payload") ||
      (uintptr_t)data % 64 || data[0] != 3 || data[64] != 7)
    return 84;
  data[0] = 13;
  data[64] = 17;
  if (payload[0] != 13 || payload[64] != 17)
    return 85;
  check.main_old = &old_counter;
  check.main_current = &counter;
  old_counter = 71;
  counter = 83;
  if (pthread_create(&worker, 0, check_worker, &check) ||
      pthread_join(worker, 0) || !check.passed)
    return 82;
  if (old_counter != 71 || counter != 83 || scratch[0] != 71 ||
      scratch[sizeof scratch - 1] != 72 || dlclose(check.library))
    return 83;
  return calc(1);
}
