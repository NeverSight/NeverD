extern int puts(const char *);
extern int calc(int);
extern int shared_weight(int);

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

static int application(int argc, char **argv, char **environment) {
  if (argc != 2 || argv[1][0] != 'M' || !environment)
    return 98;
  if (puts("MIPS dynamic runtime") < 0)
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

extern int __libc_start_main(int (*)(int, char **, char **), int, char **,
                             void (*)(void), void (*)(void), void (*)(void),
                             void *);

__attribute__((visibility("hidden"), noreturn))
void start_main(long *stack, void (*finalize)(void)) {
  __libc_start_main(application, (int)*stack, (char **)(stack + 1), 0, 0,
                    finalize, stack);
  __builtin_trap();
}
