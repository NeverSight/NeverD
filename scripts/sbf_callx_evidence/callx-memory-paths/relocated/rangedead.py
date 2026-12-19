"""Dead branch edges from an intra-procedural range analysis.

For every function entry (call targets, released code addresses and owner
starts, as specdead.py uses them), a forward dataflow over the function's own
instructions tracks, per register r0-r9, a set of at most MAXI disjoint u64
intervals. The entry state is unknown for every register (any caller, any
dispatch). Both edges of a comparison against a constant refine the compared
register; an edge whose refined set is empty is infeasible. Arithmetic is
modelled exactly where cheap (constants, add/sub with wraparound, monotone
shifts and division, masks, remainders); 32-bit operations keep a result only
when both operands and the result lie in [0, 2^31), where sign and zero
extension agree; loads give the range of their width; calls leave r0-r5
unknown and r6-r9 unchanged (callee-saved). Loops are widened to unknown after
a few visits. An edge counts as dead only when it is infeasible in every
analysed function whose body contains its source.

The dead edges feed reclose.py, which recomputes the relocated closure
without them; the sites it no longer reaches are excluded. Checks: no trace
takes a dead edge, every executed slot stays reachable, no site with a known
target is excluded.
Usage: rangedead.py <program>...  (writes out7/rangedead/<program>.json)"""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry  # noqa: E402

MAX = (1 << 64) - 1
FULL = ((0, MAX),)
MAXI = 8
WIDEN = 6


def norm(iv):
    iv = sorted(iv)
    out = []
    for lo, hi in iv:
        if out and lo <= out[-1][1] + 1:
            out[-1] = (out[-1][0], max(out[-1][1], hi))
        else:
            out.append((lo, hi))
    while len(out) > MAXI:                      # merge the closest gap
        gaps = [(out[i + 1][0] - out[i][1], i) for i in range(len(out) - 1)]
        g, i = min(gaps)
        out[i:i + 2] = [(out[i][0], out[i + 1][1])]
    return tuple(out)


def union(a, b):
    return norm(list(a) + list(b))


def meet(a, lo, hi):
    out = []
    for x, y in a:
        l, h = max(x, lo), min(y, hi)
        if l <= h:
            out.append((l, h))
    return tuple(out)


def minus(a, c):
    out = []
    for x, y in a:
        if x <= c <= y:
            if x < c:
                out.append((x, c - 1))
            if c < y:
                out.append((c + 1, y))
        else:
            out.append((x, y))
    return tuple(out)


def signed(lo, hi):
    """u64 intervals of the values whose signed reading lies in [lo, hi]."""
    if lo > hi:
        return ()
    if lo >= 0:
        return ((lo, hi),)
    if hi < 0:
        return ((lo + (1 << 64), hi + (1 << 64)),)
    return norm([(lo + (1 << 64), MAX), (0, hi)])


def meet_set(a, b):
    out = []
    for lo, hi in b:
        out += meet(a, lo, hi)
    return norm(out) if out else ()


def add_const(a, c):
    c &= MAX
    out = []
    for lo, hi in a:
        if hi - lo == MAX:
            return FULL
        l, h = (lo + c) & MAX, (hi + c) & MAX
        if l <= h:
            out.append((l, h))
        else:
            out += [(l, MAX), (0, h)]
    return norm(out)


def single(a):
    return a[0][0] if len(a) == 1 and a[0][0] == a[0][1] else None


def lo_hi(a):
    return a[0][0], a[-1][1]


def alu(kind, w, a, b):
    """Result set of `a kind b` (b a set) at width w."""
    sa, sb = single(a), single(b)
    if w == 32:
        if lo_hi(b)[1] >= 1 << 31 or (kind != 'Mov' and lo_hi(a)[1] >= 1 << 31):
            return FULL
        r = alu(kind, 64, a, b)
        return r if r and lo_hi(r)[1] < 1 << 31 else FULL
    if kind == 'Mov':
        return b
    if sa is not None and sb is not None:
        x, y = sa, sb
        try:
            v = {'Add': x + y, 'Sub': x - y, 'Mul': x * y, 'And': x & y, 'Or': x | y, 'Xor': x ^ y,
                 'LSh': x << (y & 63), 'RSh': x >> (y & 63),
                 'UDiv': x // y if y else 0, 'URem': x % y if y else x}.get(kind)
        except Exception:
            v = None
        if kind == 'ARSh':
            xs = x - (1 << 64) if x >> 63 else x
            v = xs >> (y & 63)
        if v is not None:
            return ((v & MAX, v & MAX),)
        return FULL
    if sb is not None:
        y = sb
        lo, hi = lo_hi(a)
        if kind == 'Add':
            return add_const(a, y)
        if kind == 'Sub':
            return add_const(a, -y)
        if kind == 'And':
            return ((0, min(y, hi)),)                 # x & m <= min(x, m)
        if kind == 'RSh':
            y &= 63
            return norm([(l >> y, h >> y) for l, h in a])
        if kind == 'LSh':
            y &= 63
            return norm([(l << y, h << y) for l, h in a]) if (hi << y) <= MAX else FULL
        if kind == 'UDiv' and y:
            return norm([(l // y, h // y) for l, h in a])
        if kind == 'URem' and y:
            return ((0, min(y - 1, hi)),)
        if kind == 'Mul' and y and hi * y <= MAX:
            return norm([(l * y, h * y) for l, h in a])
        return FULL
    if kind == 'And':
        return ((0, min(lo_hi(a)[1], lo_hi(b)[1])),)
    return FULL


def refine(kind, a, c, taken):
    """Set of a on the taken / fall-through edge of `a kind c` (c a u64 constant)."""
    s = c - (1 << 64) if c >> 63 else c
    if kind == 'Eq':
        return meet(a, c, c) if taken else minus(a, c)
    if kind == 'Ne':
        return minus(a, c) if taken else meet(a, c, c)
    if kind == 'UGt':
        return meet(a, c + 1, MAX) if taken else meet(a, 0, c)
    if kind == 'UGe':
        return meet(a, c, MAX) if taken else (meet(a, 0, c - 1) if c else ())
    if kind == 'ULt':
        return (meet(a, 0, c - 1) if c else ()) if taken else meet(a, c, MAX)
    if kind == 'ULe':
        return meet(a, 0, c) if taken else meet(a, c + 1, MAX)
    lo_s, hi_s = -(1 << 63), (1 << 63) - 1
    if kind == 'SGt':
        return meet_set(a, signed(s + 1, hi_s)) if taken else meet_set(a, signed(lo_s, s))
    if kind == 'SGe':
        return meet_set(a, signed(s, hi_s)) if taken else meet_set(a, signed(lo_s, s - 1))
    if kind == 'SLt':
        return meet_set(a, signed(lo_s, s - 1)) if taken else meet_set(a, signed(s, hi_s))
    if kind == 'SLe':
        return meet_set(a, signed(lo_s, s)) if taken else meet_set(a, signed(s + 1, hi_s))
    if kind == 'Set':
        v = single(a)
        if v is not None:
            return a if ((v & c) != 0) == taken else ()
        if lo_hi(a)[1] < (c & -c):              # every value is below c's lowest bit
            return () if taken else a
        return a
    return a


MIRROR = {'Eq': 'Eq', 'Ne': 'Ne', 'UGt': 'ULt', 'UGe': 'ULe', 'ULt': 'UGt', 'ULe': 'UGe',
          'SGt': 'SLt', 'SGe': 'SLe', 'SLt': 'SGt', 'SLe': 'SGe'}


class Ranges:
    def __init__(self, name):
        self.name = name
        self.im = im = entry.Image(name)
        import specdead
        self.p = specdead.Prover.__new__(specdead.Prover)
        p = self.p
        p.name, p.im, p.memo = name, im, {}
        import bisect, repair
        cert = json.loads((M / 'relocated/out7' / (name + '.json')).read_text())
        own0 = repair.owner_index(im)
        ents = sorted(set(im.calls.values()) | set(cert['released_slots']) | {im.entry} |
                      {own0(pc) for pc in im.starts})
        p.entries = set(ents)
        p.sinks = p.never_returning()
        self.entries = ents
        self.reach = cert['reachable_ranges']
        self.pc_sets = {}

    def analyse(self, f):
        """{edge: feasible?} for the branch edges of f's body, from f's entry."""
        im, p = self.im, self.p
        body = p.function_pcs(f)
        state = {f: (tuple([FULL] * 10), frozenset())}
        visits = collections.Counter()
        work = [f]
        live_edges = set()
        branch_edges = set()
        while work:
            pc = work.pop()
            st, rel = list(state[pc][0]), set(state[pc][1])
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            outs = []                                   # (successor, state)
            if kind == 'Exit':
                pass
            elif form in ('BranchImm', 'BranchReg'):
                t, fl = pc + 1 + off, pc + 1
                branch_edges.add((pc, t))
                branch_edges.add((pc, fl))
                c = None
                if form == 'BranchImm':
                    c = imm & MAX if imm >= 0 else (imm + (1 << 64)) & MAX
                    reg, k = d, kind
                elif s < 10 and single(st[s]) is not None:
                    c, reg, k = single(st[s]), d, kind
                elif d < 10 and single(st[d]) is not None and kind in MIRROR:
                    c, reg, k = single(st[d]), s, MIRROR[kind]
                if c is not None and w == 64 and reg < 10:
                    for succ, taken in ((t, True), (fl, False)):
                        r = refine(k, st[reg], c, taken)
                        if not r:
                            continue
                        st2 = list(st)
                        st2[reg] = r
                        ok = True
                        # registers tied to reg by rx == ry + off follow the refinement
                        for (x, y, o) in rel:
                            if y == reg:
                                st2[x] = meet_set(st2[x], add_const(r, o))
                                ok = ok and bool(st2[x])
                            elif x == reg:
                                st2[y] = meet_set(st2[y], add_const(r, -o))
                                ok = ok and bool(st2[y])
                        if ok:
                            outs.append((succ, st2, rel))
                else:
                    outs = [(t, st, rel), (fl, st, rel)]
            else:
                defined = set()
                if kind in ('Call', 'CallX'):
                    for r in range(6):
                        st[r] = FULL
                    defined = set(range(6))
                elif op == 0x18:
                    v = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)
                    st[d] = ((v, v),)
                    defined = {d}
                elif kind == 'Load':
                    if d < 10:
                        st[d] = ((0, (1 << w) - 1),) if w < 64 else FULL
                        defined = {d}
                elif kind in ('Store', 'Jump'):
                    pass
                elif kind in ('Mov', 'Add', 'Sub', 'Mul', 'And', 'Or', 'Xor', 'LSh', 'RSh', 'ARSh', 'UDiv', 'URem'):
                    if d < 10:
                        newrel = None
                        if form == 'DstImm':
                            v = imm & MAX if imm >= 0 else (imm + (1 << 64)) & MAX
                            if w == 32 and imm < 0:
                                st[d] = FULL
                            else:
                                st[d] = alu(kind, w, st[d], ((v, v),))
                            if w == 64 and kind in ('Add', 'Sub'):
                                delta = v if kind == 'Add' else (-v) & MAX
                                for (x, y, o) in rel:
                                    if x == d:
                                        newrel = (d, y, (o + delta) & MAX)
                        elif form == 'DstSrc':
                            b = st[s] if s < 10 else FULL
                            st[d] = alu(kind, w, st[d], b)
                            if kind == 'Mov' and w == 64 and s < 10 and s != d:
                                newrel = (d, s, 0)
                        else:
                            st[d] = FULL
                        defined = {d}
                        rel = {r_ for r_ in rel if d not in (r_[0], r_[1])}
                        if newrel is not None:
                            rel.add(newrel)
                else:
                    if d < 10:
                        st[d] = FULL
                        defined = {d}
                alu_kinds = ('Mov', 'Add', 'Sub', 'Mul', 'And', 'Or', 'Xor', 'LSh', 'RSh', 'ARSh', 'UDiv', 'URem')
                if defined and not (kind in alu_kinds and d < 10):
                    # (the ALU case above already dropped and re-derived d's relations)
                    rel = {r_ for r_ in rel if not (set(r_[:2]) & defined)}
                outs = [(q, st, rel) for q in p.succs(pc)]
            for q, st2, rel2 in outs:
                if q not in body:
                    continue
                if (pc, q) in branch_edges:
                    live_edges.add((pc, q))
                st2, rel2 = tuple(st2), frozenset(rel2)
                if q in state:
                    old, orel = state[q]
                    new = tuple(union(a, b) for a, b in zip(old, st2))
                    nrel = orel & rel2
                    if new == old and nrel == orel:
                        continue
                    visits[q] += 1
                    if visits[q] > WIDEN:
                        new = tuple(FULL if a != b else a for a, b in zip(old, new))
                    state[q] = (new, nrel)
                else:
                    state[q] = (st2, rel2)
                work.append(q)
        reached = set(state)
        for q, (sets, _) in state.items():
            old = self.pc_sets.get(q)
            self.pc_sets[q] = sets if old is None else tuple(union(a, b) for a, b in zip(old, sets))
        return {e: (e in live_edges) for e in branch_edges if e[0] in reached}, reached

    def dead_edges(self):
        feasible = collections.defaultdict(bool)
        seen_src = set()
        for f in self.entries:
            if not any(lo <= f < hi for lo, hi in self.reach):
                continue
            res, reached = self.analyse(f)
            for e, ok in res.items():
                feasible[e] = feasible[e] or ok
            seen_src |= reached
        return sorted(e for e, ok in feasible.items() if not ok)


def known_targets(r):
    out = set()
    for k in ('observed_targets', 'synthetic_targets', 'route_targets'):
        out |= set(r.get(k) or [])
    if isinstance(r.get('new_static_target'), int):
        out.add(r['new_static_target'])
    for c in r.get('coverage_routes') or []:
        if isinstance(c, dict) and isinstance(c.get('target'), int):
            out.add(c['target'])
    fd = r.get('frame_discipline_route')
    if isinstance(fd, dict) and fd.get('target') is not None:
        out.add(fd['target'])
    return out


def run(name, ledger):
    from ipcp_ms import traces_for
    import reclose
    R = Ranges(name)
    dead = R.dead_edges()
    executed_edges, executed_slots = set(), set()
    rows = values = 0
    outside = []
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            row = struct.unpack_from('<12Q', data, o)
            pc = row[11]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
            sets = R.pc_sets.get(pc)
            if sets is None:
                continue
            rows += 1
            for r in range(10):
                values += 1
                v = row[r]
                if not any(lo <= v <= hi for lo, hi in sets[r]):
                    outside.append((pc, r, v))
    if outside:
        return dict(skipped='a traced register value lies outside its range', values=outside[:20],
                    count=len(outside), dead=len(dead))
    bad = sorted(e for e in dead if e in executed_edges)
    if bad:
        return dict(skipped='a trace takes an edge judged dead', edges=bad[:20], dead=len(dead))
    Rr = reclose.closure(name, frozenset(map(tuple, dead)))
    exec_missing = sorted(p for p in executed_slots if p in R.im.starts and p not in Rr)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    bound = sorted(s for s, r in ledger[name].items() if r['disposition'] == 'relocated_closure_target_bound')
    excluded = [s for s in bound if s not in Rr]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(dead_edges=dead, excluded=excluded, bound=len(bound), checked_rows=rows, checked_values=values)


def main():
    rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
    ledger = collections.defaultdict(dict)
    for r in rows:
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/rangedead'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = run(n, ledger)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d dead edges' % (
            len(r['excluded']), r['bound'], len(r['dead_edges'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
