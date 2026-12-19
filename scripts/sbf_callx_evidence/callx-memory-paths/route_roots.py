"""Root reachability of every certified route under the relocated closure.

A route proves "if execution follows these slots, the CALLX goes to T". If its
first slot is outside the closure's reachable set, then under the closure's
premises no execution follows it, and its target says nothing about the site.
Lists, per route label (and for the frame-discipline labels), how many
certified routes start in closure-reachable code. Writes route-roots.json."""
import glob, json, collections
from pathlib import Path
HERE = Path(__file__).resolve().parent
ranges = {}


def reachable(n, pc):
    if n not in ranges:
        ranges[n] = json.load(open(HERE / 'relocated/out7' / (n + '.json')))['reachable_ranges']
    return any(a <= pc < b for a, b in ranges[n])


ledger = json.load(open(HERE / 'ledger-latest.json'))
labels = list(ledger['route_labels'])
out, unreach = {}, collections.defaultdict(list)
for lab in labels:
    tot = bad = 0
    for f in glob.glob(str(HERE / (lab + '-proofs') / '*.json')):
        d = json.load(open(f))
        n = d['sample']
        for h in d.get('hits', []):
            c = h['candidate']
            tot += 1
            if not reachable(n, c['path'][0]):
                bad += 1
                unreach[lab].append([n, c['site'], c['path'][0]])
    out[lab] = dict(routes=tot, unreachable_root=bad)
rows = [json.loads(l) for l in open(HERE / 'final/confirmed.jsonl')]
tot = bad = 0
for r in rows:
    if r['disposition'] == 'frame_discipline_route_target':
        tot += 1
        if not reachable(r['sample'], r['frame_discipline_route']['root']):
            bad += 1
            unreach['frame_discipline'].append([r['sample'], r['slot'], r['frame_discipline_route']['root']])
out['frame_discipline'] = dict(routes=tot, unreachable_root=bad)
(HERE / 'route-roots.json').write_text(json.dumps(dict(summary=out, unreachable=unreach), indent=1) + '\n')
print(json.dumps(out))
