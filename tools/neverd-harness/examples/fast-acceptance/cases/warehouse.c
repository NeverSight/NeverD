FN row_restock(u64 *s, u64 units, u64 returns) {
  u64 prior = s[0];
  s[1] = prior + units * RATE + returns;
  return prior + s[1];
}

FN row_reserve(u64 *s, u64 wanted, u64 floor) {
  u64 free = s[2] > floor ? s[2] - floor : 0;
  u64 n = wanted < free ? wanted : free;
  s[2] -= n;
  s[3] += n;
  return n;
}

FN row_record(u64 *s, u64 index, u64 delta) {
  u64 *cell = s + (index & 7);
  u64 old = *cell;
  *cell += delta + RATE;
  return old;
}

FN cartons(u64 units, u64 crates, u64 lost) {
  u64 total = units * crates;
  return total > lost ? total - lost : 0;
}

// A real consumer makes the stored routine's return observable in the image.
FN row_observe(u64 *s, u64 x, u64 y) {
  u64 reserved = row_reserve(s, x, y);
  return reserved + row_record(s, x, y) + y;
}
