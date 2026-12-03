extern int puts(const char *);
extern int calc(int);
extern int shared_weight(int);

static int application(int argc, char **argv, char **environment) {
  if (argc != 2 || argv[1][0] != 'M' || !environment)
    return 98;
  if (puts("MIPS dynamic runtime") < 0)
    return 99;
  int value = calc(argc);
  int first = shared_weight(value);
  return shared_weight(value) == first + 1 ? first : 97;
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
