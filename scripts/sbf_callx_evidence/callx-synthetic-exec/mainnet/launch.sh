#!/bin/sh
# Collect mainnet instructions in two lanes over disjoint program lists (public RPC limits getTransaction per IP).
cd "$(dirname "$0")"
for i in 0 1; do
  nohup python3 -B chain.py m1 $(cat lane$i.txt | tr "\n" " ") > collect$i.log 2>&1 &
done
