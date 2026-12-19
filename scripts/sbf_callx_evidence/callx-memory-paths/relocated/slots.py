"""Write <out>/callx-slots.json: every ledger CALLX slot, by program."""
import collections, json, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
inv = collections.defaultdict(list)
for line in open(M / 'final/confirmed.jsonl'):
    r = json.loads(line)
    inv[r['sample']].append(r['slot'])
(out / 'callx-slots.json').write_text(json.dumps({k: sorted(v) for k, v in sorted(inv.items())}))
print(sum(map(len, inv.values())))
