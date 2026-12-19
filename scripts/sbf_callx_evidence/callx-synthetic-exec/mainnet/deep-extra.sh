#!/bin/sh
# Third deep lane for the programs where mainnet seeds already reached open sites.
set -eu
H=$(cd "$(dirname "$0")" && pwd)
X=$(dirname "$H")
cd "$H"
for n in $(cat deep2.txt); do
  python3 -B chain.py m2 $n --want 150 --per-kind 25 --fetch 400 --pages 2 >> deep-collect2.log 2>&1 || true
  python3 -B realize_seeds.py m2 $n
  python3 -B "$X/concolic/steer.py" $n --out "$X/concolic/c5" --budget 900 --extra --lengths --direct > "$X/concolic/c5-$n.log" 2>&1 || true
done
echo deep extra done
