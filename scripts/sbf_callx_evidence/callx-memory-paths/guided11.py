"""Eleventh guided round (guided7 with affine shadows and origin facts in the engine): roots at the LDDWs that materialize a vtable with a
method at the offset each open site loads its target from (the possible
receivers), ranked by distance to the sites, plus their direct callers.
Candidates go through the independent checker and native route
certification."""
import bisect, os, struct
from seek_s import *
OUT = E / 'guided11'
CERT = E / 'relocated' / 'out7'


def open_sites(n):
    return sorted(json.loads(l)['slot'] for l in open(E / 'final/confirmed.jsonl')
                  if json.loads(l)['sample'] == n and json.loads(l)['disposition'] in ('no_target_or_unreachable_evidence', 'relocated_closure_target_bound'))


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


def vtable_lddws(im):
    """LDDW slot -> number of method words of the vtable it points at."""
    N, base = len(im.ins), im.base
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            a = lo + o
            if not (base <= a < base + 8 * N):
                words.append((a, struct.unpack_from('<Q', data, o)[0]))
    words.sort()
    tables = {}
    for i in range(len(words) - 3):
        b = words[i][0]
        if words[i + 3][0] != b + 24:
            continue
        drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
        if (drop and im.slot(drop) is None) or not align or align & (align - 1) or align > 4096 \
                or size > (1 << 32) or size % align or im.slot(words[i + 3][1]) is None:
            continue
        j = i + 3
        while j < len(words) and words[j][0] == b + 8 * (j - i) and im.slot(words[j][1]) is not None:
            j += 1
        tables[b] = j - i - 3
    out = {}
    for pc in im.starts:
        if im.ins[pc][0] == 0x18:
            v = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (im.ins[pc][4] & 0xffffffff)
            if v in tables:
                out[pc] = tables[v]
    return out


def plan(n, im, goals):
    rows = {json.loads(l)['slot']: json.loads(l) for l in open(E / 'final/confirmed.jsonl') if json.loads(l)['sample'] == n}
    offsets = set()
    for s in goals:
        a = rows[s].get('origin_audit') or {}
        if a.get('load') is not None:
            offsets.add(im.ins[a['load']][3])
    vt = vtable_lddws(im)
    dist = ns.distances(im, goals, 4000)
    callers = defaultdict(set)
    for c, f in im.calls.items():
        callers[f].add(c)
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()))
    import bisect as _b
    roots = {}
    for pc, methods in vt.items():
        if not any(off >= 24 and (off - 24) // 8 < methods for off in offsets):
            continue
        b = im.block(pc)
        d = min(dist.get(x, 99999) for x in (pc, b, pc + 2))
        roots[b] = min(roots.get(b, 99999), d)
        g = starts[_b.bisect_right(starts, pc) - 1]
        for c in callers.get(g, ()):
            cb = im.block(c)
            roots[cb] = min(roots.get(cb, 99999), dist.get(c, 99999) + 1)
    return [r for r, d in sorted(roots.items(), key=lambda t: (t[1], t[0])) if d < 99999][:400]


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
    for j, (xs, cap, budget) in enumerate([(pick[:40], 24800, 456000), (pick[40:160], 8320, 200000), (pick[160:400], 3600, 60000)]):
        if not xs:
            continue
        src = [(x, [None] * 10 + [('f', 0)], {}, dict(source='receiver11_' + str(j))) for x in xs]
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
