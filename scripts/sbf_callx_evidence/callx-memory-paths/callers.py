"""Walk callers of a function upward: direct callers, and materializations of
its address (LDDW/data words via steer.releases). Usage: callers.py <prog> <fn> [depth]"""
import sys, collections, json
sys.argv, args = ['x'], sys.argv[1:]
import oracle_probe, repair, steer  # noqa: E402
name, fn = args[0], int(args[1]); depth = int(args[2]) if len(args) > 2 else 3
im = oracle_probe.Escape(name).im
owner = repair.owner_index(im)
rel = steer.releases(im)
by_target = collections.defaultdict(set)
for pc, ts in rel.items():
    for t in ts:
        by_target[t].add(pc)
callers = collections.defaultdict(list)
for c, f in im.calls.items():
    callers[f].append(c)
reach = json.load(open('relocated/out7/%s.json' % name))['reachable_ranges']
R = lambda p: any(lo <= p < hi for lo, hi in reach)
def show(f, d, seen):
    ind = '  ' * d
    dc = callers.get(f, [])
    mat = sorted(by_target.get(f, ()))
    print('%sf%d direct=%d mat=%s%s' % (ind, f, len(dc), [(m, owner(m)) for m in mat][:6], '' if R(f) else ' UNREACH'))
    if d >= depth:
        return
    nxt = [('call', c) for c in sorted(set(owner(c) for c in dc))] + [('mat', c) for c in sorted(set(owner(m) for m in mat))]
    for kind, c in nxt:
        if c in seen:
            print('%s  %s f%d (seen)' % (ind, kind, c)); continue
        seen.add(c)
        print('%s  via %s:' % (ind, kind)); show(c, d + 1, seen)
show(fn, 0, {fn})
