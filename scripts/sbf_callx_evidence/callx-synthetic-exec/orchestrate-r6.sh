#!/bin/sh
# After round 6: verify direct hits, replay the corpus near open sites, run the
# projection search in four groups, certify natively, and rebuild the ledger.
set -eu
X=$(cd "$(dirname "$0")" && pwd)
E=$X/../callx-memory-paths
while pgrep -f "[t]ools/batch.py.*--round r6" > /dev/null; do sleep 30; done
cd "$X"
sh after-r6.sh > after-r6.log 2>&1 || true
python3 -I projection6/replay.py > projection6/replay.log 2>&1
ls projection6/traces | sort > projection6/names.txt
python3 - <<'PY'
names = open('projection6/names.txt').read().split()
for i in range(4):
    open(f'projection6/part{i}.txt', 'w').write('\n'.join(names[i::4]) + '\n')
PY
for i in 0 1 2 3; do python3 -I projection6/run.py "$E" "$X" $(cat projection6/part$i.txt) > projection6/part$i.log 2>&1 & done
wait
hits=$(python3 -c "
import json,glob
print(' '.join(json.load(open(f))['sample'] for f in glob.glob('projection6/search/*.json') if json.load(open(f))['hits']))")
if [ -n "$hits" ]; then python3 -I projection6/certify.py "$E" "$X" $hits > projection6/certify.log 2>&1; fi
cd "$E"
runs="$X/verify-realized/ledger.jsonl $X/verify-realized-r5/ledger.jsonl"
[ -f "$X/verify-realized-r6/ledger.jsonl" ] && runs="$runs $X/verify-realized-r6/ledger.jsonl"
proj="$X/projection5/certified.json"
[ -f "$X/projection6/certified.json" ] && proj="$proj $X/projection6/certified.json"
python3 -I build_ledger.py --labels route route3 route4 route5 --runs $runs --relocated relocated/out7 --projected $proj > ledger-r6.json
python3 -c "import json; d=json.load(open('ledger-r6.json')); print('still_open', d['still_open'], 'with_evidence', d['with_evidence'], 'new_projected', d['new_projected'], 'new_synthetic', d['new_synthetic'])"
