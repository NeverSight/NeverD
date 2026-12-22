FN row_reading(u64 *log, u64 position, u64 increment) {
  u64 latest = (position + 1) & 3;
  u64 value = log[position & 3] + increment;
  log[latest] = value;
  return value + RATE;
}

FN row_balance(u64 *log, u64 incoming, u64 outgoing) {
  u64 change = incoming - outgoing;
  log[0] += change;
  log[1] = change;
  return log[0];
}

FN period(u64 start, u64 end, u64 grace) {
  u64 length = end - start;
  if (length < grace)
    return 0;
  return (length - grace) * RATE;
}

FN turnaround(u64 elapsed, u64 limit, u64 bonus) {
  return (elapsed > limit ? limit : elapsed) + bonus;
}

// A real consumer makes the stored routine's return observable in the image.
FN row_observe(u64 *s, u64 x, u64 y) { return row_balance(s, x, y) + y; }
