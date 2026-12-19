#!/bin/sh
set -eu
cd "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths"
JOBS=4 python3 -B guided7.py > guided7.log 2>&1
sh after-guided7.sh > after-guided7.log 2>&1 || true
python3 -I build_ledger.py --labels route route3 route4 route5 route6 route7 --runs "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths/../callx-synthetic-exec/verify-realized/ledger.jsonl" "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths/../callx-synthetic-exec/verify-realized-r5/ledger.jsonl" "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths/../callx-synthetic-exec/verify-realized-r6/ledger.jsonl" --relocated relocated/out7 --projected "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths/../callx-synthetic-exec/projection5/certified.json" "${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths/../callx-synthetic-exec/projection6/certified.json" > ledger-g7.json
python3 -c "import json; d=json.load(open('ledger-g7.json')); print('still_open', d['still_open'], 'with_evidence', d['with_evidence'], d['route_labels'])"
