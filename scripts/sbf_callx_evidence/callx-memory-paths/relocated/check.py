"""Cross-check relocated-closure exclusions against every ledger observation."""
import collections, json, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1])
rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
by = collections.defaultdict(dict)
for r in rows:
    by[r['sample']][r['slot']] = r
proofs = {p.stem: json.loads(p.read_text()) for p in out.glob('*.json') if p.stem not in ('runs', 'trace-check', 'certify', 'callx-slots')}
tot = collections.Counter()
contra = []
released_miss = collections.Counter()
per = []
for name, sites in sorted(by.items()):
    p = proofs[name]
    un = set(p.get('unreachable_slots', []))
    rel = set(p['released_slots'])
    c = collections.Counter()
    for slot, r in sites.items():
        d = r['disposition']
        if slot in un:
            c['unreachable'] += 1
            c['unreachable_' + d] += 1
            if r.get('observed_targets') or r.get('synthetic_targets'):
                contra.append((name, slot, 'observed site excluded'))
        else:
            for key in ('observed_targets', 'synthetic_targets', 'route_targets'):
                for t in r.get(key) or []:
                    if t not in rel:
                        released_miss[key] += 1
                        if key != 'route_targets':
                            contra.append((name, slot, key + ' target %s not released' % t))
    tot.update(c)
    per.append((name, p['closed'], len(sites), c['unreachable'], c['unreachable_no_target_or_unreachable_evidence'],
                p['vtables'], p['loose_code_words'], p['panic_only_materializations'], len(p['panic_sinks']), len(rel)))
print('closed', sum(p['closed'] for p in proofs.values()), '/', len(proofs))
print(dict(tot))
print('released misses', dict(released_miss))
print('contradictions', len(contra), contra[:10])
for x in per:
    if x[3]:
        print(*x)
