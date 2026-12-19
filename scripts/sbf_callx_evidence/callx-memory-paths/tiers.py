"""Evidence tiers of the current ledger and the concolic witness breakdown
(numbers for REPORT.md)."""
import collections, json
from pathlib import Path
E = Path(__file__).resolve().parent
rows = [json.loads(l) for l in open(E / 'final/confirmed.jsonl')]
disp = collections.Counter(r['disposition'] for r in rows)
print(dict(disp))
conc = collections.defaultdict(set)
origin = collections.Counter()
for r in rows:
    for w in r.get('synthetic_execution', []):
        if 'concolic' in w.get('ledger', ''):
            conc[(r['sample'], r['slot'])].add(w['ledger'].split('/')[-2])
            origin[w.get('seed_origin', {}).get('kind', '?')] += 0
for k in conc:
    r = next(x for x in rows if (x['sample'], x['slot']) == k)
    w = next(w for w in r['synthetic_execution'] if 'concolic' in w.get('ledger', ''))
    origin[w.get('seed_origin', {}).get('kind', '?')] += 1
print('concolic witnessed sites', len(conc), dict(origin))
print(sorted(conc))
