#!/bin/sh
# Unattended chain: guided8 (running) -> explorer round r7 + projection -> guided9.
set -u
cd "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths"
while pgrep -f "sh [r]un-guided8.sh" > /dev/null; do sleep 60; done
sh rebuild-ledger.sh > pipeline-a.log 2>&1
sh "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths/../callx-synthetic-exec/orchestrate-round.sh" r7 r6 > "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths/../callx-synthetic-exec/orchestrate-r7.log" 2>&1
sh rebuild-ledger.sh >> pipeline-a.log 2>&1
JOBS=4 python3 -B guided9.py > guided9.log 2>&1
sh after-guided9.sh > after-guided9.log 2>&1 || true
sh rebuild-ledger.sh >> pipeline-a.log 2>&1
echo pipeline-a done >> pipeline-a.log
