FN row_transfer(u64 *bins, u64 from, u64 amount) {
  u64 src = from & 3;
  u64 dst = (src + 1) & 3;
  bins[src] -= amount;
  bins[dst] += amount;
  return bins[src] + bins[dst];
}

FN row_reconcile(u64 *bins, u64 prior, u64 today) {
  u64 next = prior + today * RATE;
  bins[0] = next;
  bins[2] = prior;
  return bins[1] + next;
}

FN row_subtotal(u64 *bins, u64 n, u64 extra) {
  u64 sum = extra;
  for (u64 i = 0; i < (n & 7); ++i)
    sum += bins[i];
  return sum;
}

FN restock(u64 stock, u64 used, u64 requested) {
  return (stock > used ? stock - used : 0) + requested;
}
