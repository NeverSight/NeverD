FN journey(u64 trips, u64 rate, u64 charge) { return trips * rate + charge; }

FN pair(u64 outward, u64 inward, u64 premium) {
  u64 first = journey(outward, RATE, premium);
  u64 second = journey(inward, RATE + 2, premium);
  return first + second + premium;
}

FN row_adjust(u64 *account, u64 bonus, u64 cost) {
  u64 old = account[1];
  account[1] = old + bonus - cost;
  return old;
}

FN row_charge(u64 *account, u64 n, u64 fare) {
  u64 prev = row_adjust(account, n + RATE, fare);
  return prev - fare;
}
