"""io::Error Debug without its Custom arm (premise: type safety, frame discipline, premise T).

<std::io::Error as Debug>::fmt matches the repr tag (repr & 3: 0 SimpleMessage, 1 Custom, 2 Os,
3 Simple). Only the Custom arm formats the boxed payload, through `<&Box<dyn Error> as Debug>::fmt`
and the payload's own Debug. In several programs every io::Error that can reach this function is a
constant of another kind, a static SimpleMessage (`const_io_error!`, tag 0) or a Simple kind
((kind << 32) | 3), stored just before an unwrap/expect formats it.

Per program:
  - D: the Repr Debug function (the one function that names "Custom" and "kind"); wrappers: tiny
    functions (at most 12 instructions) that call D or a wrapper with r1 unchanged (depth 0,
    <io::Error as Debug>::fmt) or with r1 = [r1] (one more level, <&io::Error as Debug>::fmt).
    Any other direct call of D or a wrapper must resolve as below.
  - releases (reclose.py's tables, premise U of vtup.py: a materialized address releases only the
    code words at or above it): an LDDW of a code address of D/a wrapper, or of a vtable base with
    no other referenced table base between it and the method word, is a materialization; a release
    through a lower table of a merged run, or any data word naming the run, refuses the program.
  - pairing: the materialized register reaches a call as argument r_j (j >= 2) with the data
    pointer in r_{j-1} (a &dyn Debug argument), or is stored to own-frame cell c with the data
    pointer stored at c - 8 (a fat pointer or a fmt::Argument). Following the data pointer as
    many levels as the wrapper dereferences (own-frame cells via specdead.spill_values, image
    words), the 8-byte io::Error word must resolve to constants whose tag is not 1 (premise T:
    a referenced io::Error is not written while referenced).
  - D's Custom-arm edges: D loads the repr from [r1 + 0] and masks it with 3; a forward pass over
    D's blocks tracks the possible tags {0, 1, 2, 3} through moves and branches against constants;
    edges only tag 1 can take are dead.
  - assume-guarantee: the pairing checks cover the materializations and calls that stay reachable
    (reclose_up.py) once those edges are dropped. The first time D could get a Custom value, it
    would come through code reachable without the Custom arm, which is checked; so it never does.
Then, as rangedead.py: no trace takes a dead edge, every executed slot stays reachable after
reclose_up.py (premise U) drops the dead edges (with rangedead/fmtguard/builderalt/utf8dead dead
edges), no excluded site has a known target.
Usage: iocustom.py <program>...  (writes out7/iocustom/<program>.json)"""
import collections, json, os, struct, sys, threading
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
import reclose  # noqa: E402
import reclose_up  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
from rangedead import known_targets  # noqa: E402

rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
ledger = collections.defaultdict(dict)
for r in rows:
    ledger[r['sample']][r['slot']] = r


def lddw(im, pc):
    return ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (im.ins[pc][4] & 0xffffffff)


def strings_by_fn(p):
    im = p.im
    out = collections.defaultdict(set)
    for pc in im.starts:
        if im.ins[pc][0] == 0x18 and pc + 2 in im.starts and im.ins[pc + 2][0] == 0xb7 and 0 < im.ins[pc + 2][4] < 16:
            v = lddw(im, pc)
            for lo, hi, imm, data in im.regions:
                if lo <= v and v + im.ins[pc + 2][4] <= lo + len(data):
                    out[p.owner(pc)].add(data[v - lo: v - lo + im.ins[pc + 2][4]])
    return out


def custom_edges(p, D):
    """Edges of D only the Custom tag (1) can take: forward pass with registers holding the repr
    word ('repr') or its tag set (frozenset of possible tags)."""
    im = p.im
    body = p.function_pcs(D)
    start = (D, frozenset())
    seen, todo, taken = set(), [start], set()
    dead_cand = set()
    while todo:
        st = todo.pop()
        if st in seen:
            continue
        seen.add(st)
        pc, regs = st
        if pc not in body:
            continue
        R = dict(regs)
        op, d, s, off, imm = im.ins[pc]
        mn, kind, form, w, eff = im.op[op]
        succ = p.succs(pc)
        if kind == 'Load' and w == 64 and off == 0 and p.reg_value(D, pc, s) == {('arg', 1, 0)}:
            R[d] = 'repr'
        elif kind == 'Mov' and form == 'DstSrc' and w == 64:
            if s in R:
                R[d] = R[s]
            else:
                R.pop(d, None)
        elif kind == 'And' and form == 'DstImm' and imm == 3 and R.get(d) == 'repr':
            R[d] = frozenset({0, 1, 2, 3})
        elif form in ('BranchImm',) and isinstance(R.get(d), frozenset):
            tags = R[d]
            b = imm & 0xffffffffffffffff if imm >= 0 else (imm + (1 << 64))
            for nxt, want in ((pc + 1 + off, True), (pc + 1, False)):
                keep = frozenset(t for t in tags if specdead_cond(kind, t, b) == want)
                if not keep:
                    continue
                R2 = dict(R)
                R2[d] = keep
                if keep == frozenset({1}):
                    dead_cand.add((pc, nxt))
                    continue
                todo.append((nxt, frozenset(R2.items())))
            continue
        elif form in ('BranchImm', 'BranchReg', 'Branch') or kind in ('Jump', 'Store', 'Exit'):
            pass
        elif kind in ('Call', 'CallX'):
            for r in range(0, 6):
                R.pop(r, None)
        else:
            R.pop(d, None)
        for nxt in succ:
            todo.append((nxt, frozenset(R.items())))
    return dead_cand


def specdead_cond(kind, a, b):
    sa = a - (1 << 64) if a >> 63 else a
    sb = b - (1 << 64) if b >> 63 else b
    return {'Eq': a == b, 'Ne': a != b, 'UGt': a > b, 'UGe': a >= b, 'ULt': a < b, 'ULe': a <= b,
            'SGt': sa > sb, 'SGe': sa >= sb, 'SLt': sa < sb, 'SLe': sa <= sb, 'Set': (a & b) != 0}[kind]


def word_at(p, f, at, x):
    """Values (('const', c) / ('fp', o)) of the 8-byte word at pointer value x, at `at`."""
    if x[0] == 'fp':
        vals = p.spill_values(f, at, x[1], 0)
        if not vals or any(v[0] not in ('const', 'fp') for v in vals):
            return None
        return set(vals)
    if x[0] == 'const':
        w = p.im.ro(x[1], 8)
        return None if w is None else {('const', w)}
    return None


def io_word(p, f, at, ptr, depth=0):
    """Constants the io::Error word holds at `at`, behind `depth` more pointer levels; None if
    unknown."""
    if not ptr:
        return None
    cur = set(ptr)
    for _ in range(depth + 1):
        nxt = set()
        for x in cur:
            w = word_at(p, f, at, x)
            if w is None:
                return None
            nxt |= w
        cur = nxt
    if any(v[0] != 'const' for v in cur):
        return None
    return {v[1] for v in cur}


def pairing(p, m):
    """(function, point, data-pointer values) the materialized register at m is paired with."""
    im = p.im
    f = p.owner(m)
    reg = im.ins[m][1]
    body = p.function_pcs(f)
    pc = m + 2
    for _ in range(60):
        if pc not in body:
            return None
        op, d, s, off, imm = im.ins[pc]
        mn, kind, form, w, eff = im.op[op]
        if kind in ('Call', 'CallX'):
            for j in range(2, 6):
                if p.reg_value(f, pc, j) == {('const', lddw(im, m))}:
                    return f, pc, p.reg_value(f, pc, j - 1)
            return None
        if kind == 'Store' and form == 'StoreReg' and s == reg and w == 64:
            base = p.reg_value(f, pc, d)
            if base is None or len(base) != 1 or next(iter(base))[0] != 'fp':
                return None
            cell = next(iter(base))[1] + off
            vals = p.spill_values(f, pc, cell - 8, 0)
            if not vals or len(vals) != 1:
                return None
            v = next(iter(vals))
            return f, pc, {('fp', v[1])} if v[0] == 'fp' else ({v} if v[0] == 'const' else None)
        if d == reg and kind not in ('Store',) and form not in ('BranchImm', 'BranchReg', 'Branch'):
            return None
        nxt = p.succs(pc)
        if len(nxt) != 1:
            return None
        pc = nxt[0]
    return None


def analyse(name):
    p = specdead.Prover(name)
    im = p.im
    strs = strings_by_fn(p)
    Ds = [f for f, ss in strs.items() if b'Custom' in ss and b'kind' in ss]
    if len(Ds) != 1:
        return dict(skipped='io::Error Debug function not unique: %s' % Ds)
    D = Ds[0]
    callers = collections.defaultdict(set)
    for c, t in im.calls.items():
        callers[t].add(c)
    # wrapper levels: depth = pointer levels between a wrapper's r1 and the io::Error
    depth = {D: 0}
    changed = True
    while changed:
        changed = False
        for t in list(depth):
            for c in callers.get(t, ()):
                g = p.owner(c)
                if g in depth or len(p.function_pcs(g)) > 12:
                    continue
                v = p.reg_value(g, c, 1)
                if v == {('arg', 1, 0)}:
                    depth[g] = depth[t]
                    changed = True
                elif v and len(v) == 1 and next(iter(v))[0] == 'ld' and next(iter(v))[1:3] == (1, 0):
                    depth[g] = depth[t] + 1
                    changed = True
    fns = set(depth)
    # data words naming code: a function named outside vtables, or a table named from data
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range(0, len(data) - 7):
            a = lo + o
            if not (im.base <= a < im.base + 8 * len(im.ins)):
                words.append(struct.unpack_from('<Q', data, o)[0])
    wordset = set(words)
    if any(f in p.loose_data for f in fns):
        return dict(skipped='a wrapper or D is named by a data word outside vtables')
    # method words of D/wrappers inside vtable runs
    slot_addr = {}
    for b in p.vt_base_list:
        k = 3
        while k < 256:
            w = im.ro(b + 8 * k, 8)
            if w is None or im.slot(w) is None:
                break
            if im.slot(w) in fns:
                slot_addr.setdefault(im.slot(w), set()).add(b + 8 * k)
            k += 1
    bases = sorted(set(p.vt_base_list))
    import bisect

    def own_base(a):
        """The highest vtable base at or below a - 24 (the table the word at a belongs to)."""
        i = bisect.bisect_right(bases, a - 24) - 1
        return bases[i] if i >= 0 else None
    for f, addrs in slot_addr.items():
        for a in addrs:
            ob = own_base(a)
            # a data word naming the table between its base and the method word (premise U)
            if any(ob <= (x & ~7) <= a for x in wordset if ob - 8 <= x <= a + 8):
                return dict(skipped='the vtable holding %d is named by a data word' % f)
    mats = []
    for pc in im.starts:
        if im.ins[pc][0] != 0x18 or not p.reachable(pc):
            continue
        v = lddw(im, pc)
        if im.slot(v) in fns:
            mats.append((pc, im.slot(v)))
            continue
        for f, addrs in slot_addr.items():
            for a in addrs:
                ob = own_base(a)
                if ob <= (v & ~7) <= a:
                    if v != ob:
                        return dict(skipped='an interior address %#x of the table holding %d at %d' % (v, f, pc))
                    mats.append((pc, f))
    dead = custom_edges(p, D)
    if not dead:
        return dict(skipped='no Custom-only edge found in D=%d' % D)
    other = set()
    for d_ in ('rangedead', 'fmtguard', 'builderalt', 'utf8dead'):
        fp = M / 'relocated/out7' / d_ / (name + '.json')
        if fp.exists():
            j = json.loads(fp.read_text())
            if not j.get('skipped'):
                other |= set(map(tuple, j.get('dead_edges', [])))
    # assume-guarantee: only what stays reachable without the Custom arm can hand D its first
    # Custom value, so only those materializations and calls are checked
    R1 = reclose_up.closure(name, frozenset(other | dead))
    mats = [(m, f) for m, f in mats if m in R1]
    checks = []
    for m, f in mats:
        pr = pairing(p, m)
        if pr is None:
            return dict(skipped='materialization %d: pairing not found' % m)
        g, at, ptr = pr
        vals = io_word(p, g, at, ptr, depth[f])
        if vals is None:
            return dict(skipped='materialization %d (depth %d): io::Error word unknown (%s)' % (m, depth[f], ptr))
        if any((v & 3) == 1 for v in vals):
            return dict(skipped='materialization %d: a Custom io::Error' % m)
        checks.append((m, at, depth[f], sorted(hex(v) for v in vals)))
    for t in fns:
        for c in callers.get(t, ()):
            g = p.owner(c)
            if g in fns or not p.reachable(c) or c not in R1:
                continue
            vals = io_word(p, g, c, p.reg_value(g, c, 1), depth[t])
            if vals is None or any((v & 3) == 1 for v in vals):
                return dict(skipped='direct call %d of %d: io::Error word %s' % (c, t, vals))
            checks.append((c, c, depth[t], sorted(hex(v) for v in vals)))
    executed_edges, executed_slots = set(), set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(88, len(data) - 7, 96):
            pc = struct.unpack_from('<Q', data, o)[0]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
    bad = sorted(e for e in dead if e in executed_edges)
    if bad:
        return dict(skipped='a trace takes an edge judged dead', edges=bad)
    # premise U (vtup.py): a materialized address releases only the code words at or above it
    R0 = reclose_up.closure(name, frozenset(other))
    exec_missing = sorted(q for q in executed_slots if q in im.starts and q not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'io_custom_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(D=D, wrappers={str(k): v for k, v in depth.items() if k != D}, materializations=checks,
                dead_edges=sorted(dead), other_dead_edges=len(other), excluded=excluded, bound=len(bound))


def main():
    outd = M / 'relocated/out7/iocustom'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = analyse(n)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d dead edges; %d checks' % (
            len(r['excluded']), r['bound'], len(r['dead_edges']), len(r['materializations'])), flush=True)


if __name__ == '__main__':
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
