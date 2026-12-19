"""Fail if a slot bound misses a target that an execution or route proof showed."""
import collections, json, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sb = json.loads((M / 'relocated/out7/slot-bounds-ground-truth.json').read_text())['sites']
rows = {(r['sample'], r['slot']): r for r in map(json.loads, open(M / 'final/confirmed.jsonl'))}
stats, misses = collections.Counter(), []
for n, sites in sb.items():
    for s, info in sites.items():
        r, bound = rows[(n, int(s))], set(info['targets'])
        known = {f: r.get(f) for f in ('observed_targets', 'synthetic_targets', 'route_targets')}
        if r.get('frame_discipline_route'):
            known['frame_discipline_route'] = [r['frame_discipline_route']['target']]
        for field, targets in known.items():
            if targets:
                stats[field] += 1
                if set(targets) - bound:
                    misses.append((n, int(s), field, sorted(set(targets) - bound)))
result = dict(sites=sum(map(len, sb.values())), by_field=dict(stats), misses=misses)
(M / 'relocated/slot-bounds-ground-truth-check.json').write_text(json.dumps(result, indent=1) + '\n')
print(json.dumps(result))
sys.exit(1 if misses else 0)
