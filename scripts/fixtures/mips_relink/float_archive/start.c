extern int calc(void);
extern __attribute__((noreturn)) void finish(int);

volatile int pick_second;

__attribute__((noreturn, section(".text.start"))) void _start(void) {
  finish(calc());
}
