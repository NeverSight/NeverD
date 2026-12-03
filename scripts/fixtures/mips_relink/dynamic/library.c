static __thread int adjustment = 2;

int shared_weight(int value) { return 3 * value + adjustment++; }
