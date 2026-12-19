#!/bin/sh
# Trace-skeleton route search over all programs with bound-only sites, four lanes.
cd "$(dirname "$0")"
for i in 0 1 2 3; do
  SK_SECONDS=600 nohup python3 -B skeleton.py skeleton1 $(cat skel-lane$i.txt) > skeleton1-lane$i.log 2>&1 &
done
