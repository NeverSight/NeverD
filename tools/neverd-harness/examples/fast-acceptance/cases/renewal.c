FN rate(u64 months, u64 cost, u64 fee) { return months * cost + fee; }

FN partial(u64 fee, u64 monthly, u64 plan) {
  u64 initial = rate(plan + RATE, monthly, fee);
  u64 change = rate(plan | 1, monthly + fee, plan);
  return initial - change;
}

FN row_renew(u64 *books, u64 month, u64 fee) {
  u64 value = partial(fee, books[2], month);
  books[0] = value;
  books[1] = fee;
  return value + month * 3;
}
