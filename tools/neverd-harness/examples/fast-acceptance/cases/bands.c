FN limit(u64 value, u64 min, u64 max) {
  if (value < min)
    return min;
  return value > max ? max : value;
}

FN distance(u64 x, u64 y, u64 fee) {
  return (x > y ? x - y : y - x) * RATE + fee;
}

FN schedule(u64 start, u64 stop, u64 time) {
  return time < start ? start - time : (time < stop ? stop - time : 0);
}

FN window(u64 tick, u64 bins, u64 base) {
  return ((tick >> (bins & 31)) & 255) + base;
}
