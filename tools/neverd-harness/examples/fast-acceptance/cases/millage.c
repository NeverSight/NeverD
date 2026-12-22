FN increments(u64 initial, u64 n, u64 step) {
  u64 value = initial;
  for (u64 i = 0; i < (n & 7); ++i)
    value = value * RATE + step;
  return value;
}

FN total(u64 weight, u64 n, u64 limit) {
  u64 subtotal = weight * (n & 1023);
  return subtotal > limit ? limit : subtotal;
}

FN range(u64 a, u64 b, u64 bias) { return (a < b ? b - a : a - b) + bias; }

FN row_note(u64 *out, u64 n, u64 item) {
  u64 charge = item * RATE;
  out[(n + 3) & 7] = charge;
  return charge + n;
}
