FN ticket(u64 price, u64 quantity, u64 fee) {
  return price * quantity + fee + RATE;
}

FN refund(u64 price, u64 seats, u64 reserve) {
  u64 paid = ticket(price, seats, reserve);
  return paid - reserve;
}

FN invoice(u64 price, u64 count, u64 extra) {
  u64 current = refund(price, count + 1, extra);
  u64 addons = ticket(price + RATE, extra, count);
  return current + addons;
}

FN row_receipt(u64 *ledger, u64 count, u64 tip) {
  u64 total = invoice(ledger[2], count, tip);
  ledger[0] = total;
  return total + tip;
}
