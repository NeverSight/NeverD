#include <stdio.h>
extern int observe(void), calc(int);
#if DATA
int shared_bias[2] = {87, 11};
#endif
#if FUNCTION
int shared_apply(int x) { return x + 17; }
#endif
int main(int argc, char **argv, char **env) {
  if (argc != 1 || !argv || !env) return 100;
  int value = observe();
  printf("%d\n", value);
  return calc(value);
}
