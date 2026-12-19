#!/bin/sh
# Screen guided3 candidates, then certify only that group with the final worker.
set -eu
E=$(cd "$(dirname "$0")" && pwd)
cd "$E"
NEVERD_RECEIVER_WORKER=$E/route-worker python3 -B checking.py guided3-ok guided3 > guided3-screen.log 2>&1
ONLY_EXTRA_GROUPS=1 EXTRA_GROUPS=guided3 NEVERD_RECEIVER_WORKER=$E/route-worker \
  EXPECTED_WORKER_SHA256=f2260a389b7c107faa80260f359050b25bf831326397ff005f5efbb94c9eb395 \
  python3 -B certify_memory.py route3 > certify-route3.log 2>&1
tail -1 certify-route3.log
