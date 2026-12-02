extern volatile int pick_second;

__attribute__((noinline)) double SELECT(double first, double second) {
  return pick_second ? second : first;
}
