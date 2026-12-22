FN line_total(u64 count, u64 unit, u64 rebate) {
  return count * unit + RATE - rebate;
}

FN row_count(u64 *stock, u64 n, u64 rebate) {
  u64 total = stock[0];
  u64 unit = stock[1];
  for (u64 i = 0; i < (n & 7); ++i) {
    total += line_total(stock[2 + i], unit, rebate);
  }
  stock[10] = total;
  return total + rebate;
}

FN row_review(u64 *stock, u64 n, u64 rebate) {
  u64 total = row_count(stock, n, rebate);
  return total + stock[0] + n;
}
