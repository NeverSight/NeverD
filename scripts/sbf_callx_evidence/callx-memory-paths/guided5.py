"""Fifth guided round: guided4's materialization roots plus one more caller
level, a wider distance horizon and doubled budgets, aimed only at sites still
open in final/ after route4. Candidates still go through the independent
checker and native route certification."""
import bisect, os, struct
from seek import *
OUT = E / 'guided5'
CERT = E / 'relocated' / 'out7'


def open_sites(n):
    return sorted(json.loads(l)['slot'] for l in open(E / 'final/confirmed.jsonl')
                  if json.loads(l)['sample'] == n and json.loads(l)['disposition'] in ('no_target_or_unreachable_evidence', 'relocated_closure_target_bound'))
# final/ already reflects route4, so certified sites are excluded.


def releases(im):
    """LDDW slot -> code slots its immediate releases (code address or vtable)."""
    N, base = len(im.ins), im.base
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            a = lo + o
            if not (base <= a < base + 8 * N):
                words.append((a, struct.unpack_from('<Q', data, o)[0]))
    words.sort()
    at = defaultdict(list)
    for i in range(len(words) - 3):
        b = words[i][0]
        if words[i + 3][0] != b + 24:
            continue
        drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
        if (drop and im.slot(drop) is None) or not align or align & (align - 1) or align > 4096 \
                or size > (1 << 32) or size % align or im.slot(words[i + 3][1]) is None:
            continue
        methods = [im.slot(drop)] if im.slot(drop) is not None else []
        j = i + 3
        while j < len(words) and words[j][0] == b + 8 * (j - i) and im.slot(words[j][1]) is not None:
            methods.append(im.slot(words[j][1])); j += 1
        for k in range(i, j):
            at[words[k][0]].append(methods)
    out = {}
    for pc in im.starts:
        if im.ins[pc][0] == 0x18:
            v = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (im.ins[pc][4] & 0xffffffff)
            t = set()
            if im.slot(v) is not None:
                t.add(im.slot(v))
            for m in at.get(v & ~7, ()):
                t.update(m)
            if t:
                out[pc] = t
    return out


def plan(n, im, goals):
    cert = json.loads((CERT / (n + '.json')).read_text())
    released = set(cert['released_slots'])
    starts = sorted({im.entry} | set(im.calls.values()) | released | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    rel = releases(im)
    by_target = defaultdict(set)
    for pc, ts in rel.items():
        for t in ts:
            by_target[t].add(pc)
    callers = defaultdict(set)
    for c, f in im.calls.items():
        callers[f].add(c)
    roots = Counter()
    for s in goals:
        f = owner(s)
        # Entered through a released address: start before its materializations.
        for m in by_target.get(f, ()):
            roots[im.block(m)] += 3
        # Entered by direct calls: start before vtable/code LDDWs in the callers.
        for c in callers.get(f, ()):
            g = owner(c)
            for pc in range(max(g, c - 64), c):
                if pc in rel:
                    roots[im.block(pc)] += 2
            roots[im.block(c)] += 1
            # One more level: callers of the caller, before their own LDDWs.
            for c2 in callers.get(g, ()):
                h = owner(c2)
                for pc in range(max(h, c2 - 64), c2):
                    if pc in rel:
                        roots[im.block(pc)] += 1
        for m in by_target.get(f, ()):
            g = owner(m)
            for c2 in callers.get(g, ()):
                roots[im.block(c2)] += 1
    return [r for r, _ in roots.most_common(600)]


def guide(n):
    out = OUT / (n + '.json')
    if out.exists():
        return
    start = time.monotonic(); im = Image(n)
    goals = open_sites(n)
    if not goals:
        return
    need = {(n, s) for s in goals}
    dist = ns.distances(im, goals, 4000)
    pick = plan(n, im, goals)
    stats, cs, used = [], [], set()
    gates = {x for x in im.entries if dist.get(x, 99999) < 600}
    ret = ns.retcost(im); leaves = cursor_leaf(im)
    for j, (xs, cap, budget) in enumerate([(pick[:40], 49600, 912000), (pick[40:160], 16640, 400000), (pick[160:600], 7200, 120000)]):
        if not xs:
            continue
        src = [(x, [None] * 10 + [('f', 0)], {}, dict(source='materialization5_' + str(j))) for x in xs]
        result = engine(need, opaque=True, limit=budget, policy=script)(im, src, cap, dist, ret, leaves, gates)
        stats.append(result['stats'])
        for c in result['candidates']:
            if c['path'] in used:
                continue
            used.add(c['path']); cs.append(c)
    obj = dict(sample=n, sha256=manifest[n]['sha256'], considered=goals, engine=sha(script.encode()),
               scheduled=pick, stats=stats, candidates=cs)
    temp = out.with_suffix('.tmp'); save(temp, obj); temp.replace(out)
    print(n, len(goals), len(pick), sum(r.get('states', 0) for r in stats), len(cs), len({c['site'] for c in cs}),
          round(time.monotonic() - start, 2), flush=True)


if __name__ == '__main__':
    OUT.mkdir(exist_ok=True)
    with ProcessPoolExecutor(int(os.environ.get('JOBS', '2'))) as pool:
        list(pool.map(guide, sys.argv[1:] or names))
