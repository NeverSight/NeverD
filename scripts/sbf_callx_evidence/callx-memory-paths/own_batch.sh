#!/bin/sh
# Certify owner-rooted routes of programs not yet processed: gather into own-new,
# keep only new programs, certify with the merged worker (label own<N>c), split
# ordinary routes into guided<M>. Usage: own_batch.sh <N> <guided-dir>
set -eu
cd "$(dirname "$0")"
N=$1; G=$2
rm -rf own-all; python3 -B own_split.py gather own-all > /dev/null
# gather keeps only sites still bound-only in the current ledger, so a site
# certified by an earlier batch is never offered again
rm -rf own$N; mkdir -p own$N
cp own-all/*.json own$N/ 2>/dev/null || true
ls own$N | wc -l
rm -rf own${N}c-positive own${N}c-control own${N}c-repeat own${N}c-scope.json
python3 -B certify_fd.py own$N own${N}c merged-fd-worker ed6cc69582dfa08d262028f464fc0783f5abc53dda67656dac06b7be9cdae135 | tail -1 | cut -c1-120
python3 -B own_split.py split own${N}c $G own$N
