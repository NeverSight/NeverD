#!/bin/sh
# Screen guided21 candidates with the independent checker, then certify only
# that group with the merged worker (full route + removal control, positive and
# repeat runs must agree).
set -eu
E=$(cd "$(dirname "$0")" && pwd)
cd "$E"
test "$(shasum -a 256 final-worker | cut -c1-64)" = cdc297fe28aacf32721922b7e15e7ceafa24b0ea91df08a0b2b89f158db28161
python3 -B guided21_fixup.py > guided21-fixup.log 2>&1
NEVERD_RECEIVER_WORKER=$E/final-worker python3 -B checking.py guided21-ok guided21 > guided21-screen.log 2>&1
ONLY_EXTRA_GROUPS=1 EXTRA_GROUPS=guided21 NEVERD_RECEIVER_WORKER=$E/final-worker \
  EXPECTED_WORKER_SHA256=cdc297fe28aacf32721922b7e15e7ceafa24b0ea91df08a0b2b89f158db28161 \
  python3 -B certify_memory.py route21 > certify-route21.log 2>&1
tail -1 certify-route21.log
