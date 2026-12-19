#!/bin/sh
# Deeper mainnet pass for active programs with many dispatch-free open
# sites: more real instructions (two pages of signature history, up to 400
# transaction fetches, 150 instructions, 25 per kind), realized into seeds,
# then a short directed search per program (seed runs alone already count).
set -eu
H=$(cd "$(dirname "$0")" && pwd)
X=$(dirname "$H")
cd "$H"
[ -s deep-names.txt ] || python3 -B - > deep-names.txt <<'PY'
import json, sys
from pathlib import Path
sys.path.insert(0, '../concolic')
import steer, sbfsym
rows = []
for d in sorted(Path('m1').glob('*/done.json')):
    name = d.parent.name
    found = json.loads(d.read_text())['instructions']
    if found < 10:
        continue
    im = sbfsym.entry.Image(name)
    reach = steer.direct_reach(im)
    direct = sum(1 for s in steer.open_sites(name) if s in reach)
    if direct >= 5:
        rows.append((direct, name))
for direct, name in sorted(rows, reverse=True)[:24]:
    print(name)
PY
awk 'NR%2==0' deep-names.txt > deep0.txt
awk 'NR%2==1' deep-names.txt > deep1.txt
for i in 0 1; do
  (for n in $(cat deep$i.txt); do
     python3 -B chain.py m2 $n --want 150 --per-kind 25 --fetch 400 --pages 2 >> deep-collect$i.log 2>&1 || true
     python3 -B realize_seeds.py m2 $n
     python3 -B "$X/concolic/steer.py" $n --out "$X/concolic/c5" --budget 600 --extra --lengths --direct > "$X/concolic/c5-$n.log" 2>&1 || true
   done) &
done
wait
echo deep done
