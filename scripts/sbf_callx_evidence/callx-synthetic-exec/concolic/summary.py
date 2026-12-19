"""Summarize a concolic round: hits per program and solver/replay counters."""
import collections, json, sys
from pathlib import Path
out = Path(sys.argv[1])
tot, hits = collections.Counter(), {}
for r in sorted(out.glob('*/result.json')):
    doc = json.loads(r.read_text())
    tot.update(doc['stats'])
    tot['programs'] += 1
    tot['open_sites'] += doc['open_sites']
    if doc['hits']:
        hits[r.parent.name] = sorted(map(int, doc['hits']))
print(json.dumps(dict(totals=dict(tot), hit_sites=sum(map(len, hits.values())), hits=hits), indent=None))
