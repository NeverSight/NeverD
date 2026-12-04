/* Start the program through its target glibc using the interpreter's initial stack. */
extern int main(int argc, char **argv, char **environment);
extern int __libc_start_main(int (*)(int, char **, char **), int, char **,
                             void (*)(void), void (*)(void), void (*)(void),
                             void *);

__attribute__((visibility("hidden"), noreturn))
void start_main(long *stack, void (*finalize)(void)) {
  __libc_start_main(main, (int)*stack, (char **)(stack + 1), 0, 0,
                    finalize, stack);
  __builtin_trap();
}
