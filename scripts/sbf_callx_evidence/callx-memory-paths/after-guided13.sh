#!/bin/sh
# Screen guided13 candidates with the independent checker, then certify only
# that group with the merged worker (full route + removal control, positive and
# repeat runs must agree).
set -eu
E=$(cd "$(dirname "$0")" && pwd)
cd "$E"
test "$(shasum -a 256 final-worker | cut -c1-64)" = cdc297fe28aacf32721922b7e15e7ceafa24b0ea91df08a0b2b89f158db28161
python3 -B guided13_fixup.py > guided13-fixup.log 2>&1
NEVERD_RECEIVER_WORKER=$E/final-worker python3 -B checking.py guided13-ok guided13 > guided13-screen.log 2>&1
ONLY_EXTRA_GROUPS=1 EXTRA_GROUPS=guided13 NEVERD_RECEIVER_WORKER=$E/final-worker \
  EXPECTED_WORKER_SHA256=cdc297fe28aacf32721922b7e15e7ceafa24b0ea91df08a0b2b89f158db28161 \
  python3 -B certify_memory.py route13 > certify-route13.log 2>&1
tail -1 certify-route13.log
