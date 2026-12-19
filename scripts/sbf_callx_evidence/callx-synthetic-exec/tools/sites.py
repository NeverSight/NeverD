"""Locate remaining CALLX sites in the static call graph of one program."""
import bisect, csv, json, sys
from collections import defaultdict, deque

static_dir, final_dir, name = sys.argv[1:4]
covered_path = sys.argv[4] if len(sys.argv) > 4 else None
st = json.load(open(static_dir + '/static.json'))
fpcs = sorted(pc for pc, _ in st['functions'])
fname = {pc: n for pc, n in st['functions']}
def owner(pc):
    i = bisect.bisect_right(fpcs, pc) - 1
    return fpcs[i] if i >= 0 else None
callees = defaultdict(set); callers = defaultdict(set)
for site, tgt in st['calls']:
    if isinstance(tgt, int):
        f = owner(site); callees[f].add(tgt); callers[tgt].add(f)
entry = owner(st['entrypoint'])
reach = {entry}; q = deque([entry])
while q:
    f = q.popleft()
    for g in callees[f]:
        if g not in reach:
            reach.add(g); q.append(g)
covered = None
if covered_path:
    covered = open(covered_path, 'rb').read()
rem = [int(r['slot']) for r in csv.DictReader(open(final_dir + '/remaining.csv')) if r['sample'] == name]
allsites = {int(r['callx_slot']): r['status'] for r in csv.DictReader(open(final_dir + '/all-sites.csv')) if r['program'] == name}
by_fn = defaultdict(list)
for s in rem:
    by_fn[owner(s)].append(s)
print('entry', entry, 'functions', len(fpcs), 'direct-reachable', len(reach))
for f in sorted(by_fn):
    cov = covered is not None and f < len(covered) and covered[f]
    print(f"fn {f:6d} sites={sorted(by_fn[f])} direct_reach={f in reach} callers={sorted(callers[f])[:8]} executed={cov}")
