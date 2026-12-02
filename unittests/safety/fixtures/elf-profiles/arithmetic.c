__attribute__((noinline)) double twice(double x) { return x + x; }

double sample(int pick, double x, double y) {
  if (pick)
    return twice(x) + y;
  return x * y;
}
