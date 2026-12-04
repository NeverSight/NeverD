#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>

extern int calc(int);
extern __thread int counter, old_counter;
__asm__(".symver old_counter,counter@MIPS_1");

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

static void *check_worker(void *arg) {
  struct thread_check *check = arg;
  if (check_tls(check->library) && &old_counter != check->main_old &&
      &counter != check->main_current) {
    old_counter = 41;
    counter = 53;
    int *selected = dlsym(check->library, "counter");
    check->passed = selected && *selected == 53 && old_counter == 41;
  }
  return 0;
}

int main(int argc, char **argv, char **environment) {
  struct thread_check check = {0};
  pthread_t worker;
  if (argc != 1 || !argv || !environment)
    return 80;
  check.library = dlopen("libdual.so.1", RTLD_LAZY | RTLD_LOCAL);
  if (!check.library || !check_tls(check.library))
    return 81;
  check.main_old = &old_counter;
  check.main_current = &counter;
  old_counter = 71;
  counter = 83;
  if (pthread_create(&worker, 0, check_worker, &check) ||
      pthread_join(worker, 0) || !check.passed)
    return 82;
  if (old_counter != 71 || counter != 83 || dlclose(check.library))
    return 83;
  return calc(1);
}
