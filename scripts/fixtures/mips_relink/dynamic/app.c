#include <stdio.h>

extern int calc(int);
extern int shared_weight(int);

static FILE **volatile output_stream = &stdout;
static int (*volatile flush_stream)(FILE *) = fflush;

#ifdef WITH_IMPORTED_TLS
// glibc pthread_t is unsigned long on all three MIPS ABIs.
extern int pthread_create(unsigned long *, const void *, void *(*)(void *),
                          void *);
extern int pthread_join(unsigned long, void **);

struct ThreadCheck {
  int value, first, passed;
};

static void *check_thread(void *arg) {
  struct ThreadCheck *check = arg;
  check->passed = shared_weight(check->value) == check->first &&
                  shared_weight(check->value) == check->first + 4;
  return 0;
}
#endif

int main(int argc, char **argv, char **environment) {
  if (argc != 2 || argv[1][0] != 'M' || !environment)
    return 98;
  if (puts("MIPS dynamic runtime") < 0 || *output_stream != stdout ||
      flush_stream(stdout) != 0)
    return 99;
  int value = calc(argc);
  int first = shared_weight(value);
#ifdef WITH_IMPORTED_TLS
  if (shared_weight(value) != first + 4)
    return 97;
  unsigned long thread;
  struct ThreadCheck check = {value, first, 0};
  if (pthread_create(&thread, 0, check_thread, &check) ||
      pthread_join(thread, 0))
    return 96;
  return check.passed && shared_weight(value) == first + 8 ? first : 95;
#else
  return shared_weight(value) == first + 1 ? first : 97;
#endif
}
