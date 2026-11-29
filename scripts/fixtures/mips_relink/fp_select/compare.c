extern volatile double first_global, second_global;

__attribute__((noinline)) int less_single(float a, float b, int yes, int no) {
  return a < b ? yes : no;
}

__attribute__((noinline)) int equal_globals(int yes, int no) {
  return first_global == second_global ? yes : no;
}

__attribute__((noinline)) void set_globals(double a, double b) {
  first_global = a;
  second_global = b;
}

#ifdef CHECK_FP_CONDITION_MOVES
__attribute__((noinline)) double
select_ordered(float a, float b, double yes, double no) {
  return a < b ? yes : no;
}

__attribute__((noinline)) double
select_unordered_or_ge(float a, float b, double yes, double no) {
  return !(a < b) ? yes : no;
}
#endif
