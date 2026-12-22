FN volume(u64 packs, u64 size, u64 extra) { return packs * size + extra; }

FN combine(u64 packs, u64 days, u64 extra) {
  return volume(packs, days + RATE, extra) + days * 3;
}

FN row_store(u64 *stock, u64 packs, u64 extra) {
  u64 old = stock[0];
  u64 sum = old + packs * 7 + extra;
  stock[1] = sum;
  return old + sum;
}

FN row_ship(u64 *stock, u64 amount, u64 more) {
  u64 result = row_store(stock, amount, more);
  return result + amount * RATE;
}
