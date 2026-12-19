#!/bin/sh
# One explorer round R (resuming P) with realizable inputs and the near-open
# priority, then verification, corpus replay near open sites, projection search
# in four groups and native certification. Usage: orchestrate-round.sh R P
set -eu
R=$1; P=$2
X=$(cd "$(dirname "$0")" && pwd)
E=$X/../callx-memory-paths
A=${SBF_CORPUS_ASSETS:-$(cd "$(dirname "$0")/../../../.." && pwd)/build-sbf-corpus-planning/assets}
cd "$X"
mkdir -p projection-$R/keep
python3 -I tools/keep_pcs.py "$E" "$X/projection-$R/keep" > projection-$R/keep.log 2>&1
python3 -I tools/batch.py --root "$X" --assets "$A" --round $R --resume-round $P --seconds 300 --jobs 4 \
  --exe explore4/target/release/sbf-explore4 --open-only "$E/final/remaining.csv" \
  --extra "--anchor-solve 300 --realize-resume 1 --keep-pcs $X/projection-$R/keep/{name}.bin" > $R.log 2>&1
python3 -I tools/verify.py --root "$X" --assets "$A" --final "$E/../callx-initializer-flow/final" --rounds $R --out "$X/verify-$R" > verify-$R.log 2>&1 || true
python3 -I tools/realize.py --root "$X" --assets "$A" --ledgers "$X/verify-$R/ledger.jsonl" --out "$X/verify-realized-$R" > realize-$R.log 2>&1 || true
sed -e "s/'r5'/'$R'/g" -e "s/projection5/projection-$R/g" projection5/replay.py > projection-$R/replay.py
sed -e "s/projection5/projection-$R/g" projection5/run.py > projection-$R/run.py
sed -e "s/projection5/projection-$R/g" projection5/certify.py > projection-$R/certify.py
python3 -I projection-$R/replay.py > projection-$R/replay.log 2>&1
ls projection-$R/traces | sort > projection-$R/names.txt
python3 - "$R" <<'PY'
import sys
R = sys.argv[1]
names = open(f'projection-{R}/names.txt').read().split()
for i in range(4):
    open(f'projection-{R}/part{i}.txt', 'w').write('\n'.join(names[i::4]) + '\n')
PY
for i in 0 1 2 3; do python3 -I projection-$R/run.py "$E" "$X" $(cat projection-$R/part$i.txt) > projection-$R/part$i.log 2>&1 & done
wait
hits=$(python3 -c "
import json,glob
print(' '.join(json.load(open(f))['sample'] for f in glob.glob('projection-$R/search/*.json') if json.load(open(f))['hits']))")
if [ -n "$hits" ]; then python3 -I projection-$R/certify.py "$E" "$X" $hits > projection-$R/certify.log 2>&1; fi
# Keep only traces that certified projections reference.
python3 - "$R" <<'PY'
import json, sys
from pathlib import Path
R = sys.argv[1]
X = Path('.').resolve()
keep = set()
f = X / f'projection-{R}' / 'certified.json'
if f.exists():
    keep = {str(Path(c['trace']).with_suffix('')) for c in json.load(open(f))['checks']}
for regs in (X / f'projection-{R}' / 'traces').glob('*/traces/*.regs'):
    stem = str(regs.with_suffix(''))
    if stem not in keep:
        for suf in ('.regs', '.insns', '.program_id', '.exec.sha256'):
            Path(stem + suf).unlink(missing_ok=True)
PY
echo "round $R done"
