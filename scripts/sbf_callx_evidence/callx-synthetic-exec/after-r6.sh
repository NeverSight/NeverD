#!/bin/sh
# Verify round-5 hits (replay on the unmodified runtime, worker trace check),
# re-realize them, and report which sites are still open in the ledger.
set -eu
X=$(cd "$(dirname "$0")" && pwd)
E=$X/../callx-memory-paths
A=${SBF_CORPUS_ASSETS:-$(cd "$(dirname "$0")/../../../.." && pwd)/build-sbf-corpus-planning/assets}
cd "$X"
python3 -I tools/verify.py --root "$X" --assets "$A" --final "$E/../callx-initializer-flow/final" --rounds r6 --out "$X/verify-r6" > verify-r6.log 2>&1
python3 -I tools/realize.py --root "$X" --assets "$A" --ledgers "$X/verify-r6/ledger.jsonl" --out "$X/verify-realized-r6" > realize-r6.log 2>&1
tail -2 verify-r6.log realize-r6.log
python3 - <<'PY'
import json
E='${SBF_CALLX_EVIDENCE:-$(cd "$(dirname "$0")/.." && pwd)}/callx-memory-paths'
X=E+'/../callx-synthetic-exec'
open_now={(json.loads(l)['sample'],json.loads(l)['slot']) for l in open(E+'/final/confirmed.jsonl') if json.loads(l)['disposition']=='no_target_or_unreachable_evidence'}
kept=[json.loads(l) for l in open(X+'/verify-realized-r6/ledger.jsonl')]
new={(w['program'],w['slot']) for w in kept} & open_now
print('realized r6 witnesses', len(kept), 'closing open sites', len(new), sorted(new)[:20])
PY
