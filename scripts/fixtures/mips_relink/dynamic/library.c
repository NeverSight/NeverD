static __thread int adjustment = 2;

#ifdef WITH_IMPORTED_TLS
__thread int published;
extern __thread int other_counter;
extern __thread int other_fixed __attribute__((tls_model("initial-exec")));
#endif

#ifndef WEIGHT_DELTA
#define WEIGHT_DELTA 0
#endif

int shared_weight(int value) {
  int result = 3 * value + adjustment++ + WEIGHT_DELTA;
#ifdef WITH_IMPORTED_TLS
  result += published++ + other_counter++ + other_fixed++;
#endif
  return result;
}
