#!/bin/sh
# Verify round-5 hits (replay on the unmodified runtime, worker trace check),
# re-realize them, and report which sites are still open in the ledger.
set -eu
X=$(cd "$(dirname "$0")" && pwd)
E=$X/../callx-memory-paths
A=${SBF_CORPUS_ASSETS:-$(cd "$(dirname "$0")/../../../.." && pwd)/build-sbf-corpus-planning/assets}
cd "$X"
python3 -I tools/verify.py --root "$X" --assets "$A" --final "$E/../callx-initializer-flow/final" --rounds r5 --out "$X/verify-r5" > verify-r5.log 2>&1
python3 -I tools/realize.py --root "$X" --assets "$A" --ledgers "$X/verify-r5/ledger.jsonl" --out "$X/verify-realized-r5" > realize-r5.log 2>&1
tail -2 verify-r5.log realize-r5.log
python3 - <<'PY'
import json
E='${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths'
X=E+'/../callx-synthetic-exec'
open_now={(json.loads(l)['sample'],json.loads(l)['slot']) for l in open(E+'/final/confirmed.jsonl') if json.loads(l)['disposition']=='no_target_or_unreachable_evidence'}
kept=[json.loads(l) for l in open(X+'/verify-realized-r5/ledger.jsonl')]
new={(w['program'],w['slot']) for w in kept} & open_now
print('realized r5 witnesses', len(kept), 'closing open sites', len(new), sorted(new)[:20])
PY
