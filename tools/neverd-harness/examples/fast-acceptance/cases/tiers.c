FN quota(u64 users, u64 quota, u64 extra) {
  u64 full = users * quota + extra;
  return full < extra ? extra : full;
}

FN threshold(u64 amount, u64 limit, u64 discount) {
  u64 standard = amount * RATE;
  return amount > limit ? standard - discount : standard;
}

FN units(u64 whole, u64 scale, u64 part) {
  return ((whole << (scale & 31)) + part) * RATE;
}

FN row_flag(u64 *record, u64 idx, u64 value) {
  u64 slot = idx & 7;
  u64 was = record[slot];
  record[slot] = value > was ? value : was;
  return was;
}

// A real consumer makes the stored routine's return observable in the image.
FN row_observe(u64 *s, u64 x, u64 y) { return row_flag(s, x, y) + y; }
