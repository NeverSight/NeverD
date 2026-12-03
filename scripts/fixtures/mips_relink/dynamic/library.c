static __thread int adjustment = 2;

#ifndef WEIGHT_DELTA
#define WEIGHT_DELTA 0
#endif

int shared_weight(int value) { return 3 * value + adjustment++ + WEIGHT_DELTA; }
