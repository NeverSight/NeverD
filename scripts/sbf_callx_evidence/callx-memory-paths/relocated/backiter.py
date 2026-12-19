"""phoenix: the back inner iterator of its FlatMap order-book walks is never set.

Twelve monomorphized order-book walks (one per market size, reached through the dispatch table in
f55676) each build a `FlatMap` on their own stack: an 80-byte struct holding the outer slice
iterator and closure (bytes 0..32), `frontiter: Option<Box<dyn Iterator>>` (32..56) and
`backiter` (56..80). They drive it only with the forward `next()` (four monomorphized copies,
f1299, f1427, f1555, f1683) and copy it with memcpy; nothing calls `next_back`, the only code that
would store a Some into `backiter`. So `backiter` stays None, and the CALLX that use it never run:
`backiter.next()` and its drop in each `next()` copy, the `size_hint` call and the drop on it in
each walk.

The check is a flow-sensitive constant propagation over registers and 8-byte frame slots of each
function (values: r10 + c, argument + c, constants, unknown):
  next() copies: every store through the struct pointer (second argument) at offset 56 stores 0;
    the function writes through its arguments only inside the struct (80 bytes) and the 24-byte
    result; it never stores a pointer to them in memory.
  walks: a call is modelled by what it can write: a next() copy clears or keeps the struct's
    backiter cell (it stores only 0 there) and makes the rest of the struct and its result
    unknown; the 80-byte memcpy copies the slots; any other call makes unknown every frame slot in
    [p, p + extent) for each frame pointer p it gets, where extent is computed from that callee's
    own stores and calls (mod_extent; unbounded means the rest of the frame).
  Every guard (a `jeq rX, 0` right after loading a backiter cell) must load a cell the propagation
  knows is 0; its fall-through is a dead edge. Every next() call must pass a struct whose backiter
  cell is known 0.
Premise R (Rust memory safety): a function writes a caller's local only through a reference to it
that it was given, inside the referenced object; a store through an address not derived from the
frame or the arguments does not write a local.
Then, as rangedead.py: no trace takes a dead edge and every traced guard load reads 0, every
executed slot stays reachable after reclose.py drops the dead edges, no excluded site has a known
target.

Usage: backiter.py  (writes out7/backiter/phoenix.json)"""
import collections, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M))
sys.path.insert(0, str(M / 'relocated'))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)

NAME = 'phoenix'
INNER = [1299, 1427, 1555, 1683]
OUTER = [105749, 106039, 106329, 106619, 106909, 107199, 107489, 107779, 108069, 108359, 108649, 108939]
MEMCPY = 147289
BACKITER = 56          # offset of the backiter Box pointer in the 80-byte FlatMap
SIZE = 80
RESULT = 24            # Option<item> written by next() through its first argument
WIDTH = {0x7b: 8, 0x63: 4, 0x6b: 2, 0x73: 1, 0x7a: 8, 0x62: 4, 0x6a: 2, 0x72: 1,
         0x79: 8, 0x61: 4, 0x69: 2, 0x71: 1}
UNBOUNDED = 1 << 20

im = None
starts = None


def end_of(g):
    i = starts.index(g) if g in starts else None
    return starts[i + 1] if i is not None and i + 1 < len(starts) else len(im.ins)


def step(pc, regs, fr, model_call):
    op, d, s, off, imm = im.ins[pc]
    kind = im.op[op]
    regs = list(regs)
    if op == 0xb7:                                      # mov64 dst, imm
        regs[d] = ('k', imm)
    elif op == 0xbf:                                    # mov64 dst, src
        regs[d] = ('fp', 0) if s == 10 else regs[s]
    elif op == 0x07:                                    # add64 dst, imm
        v = regs[d]
        regs[d] = (v[0], v[1] + imm) if v and v[0] in ('fp', 'k') else \
            ((v[0], v[1], v[2] + imm) if v and v[0] == 'arg' else None)
    elif op in (0x85, 0x8d):
        fr = model_call(pc, regs, fr)
        for r in range(0, 6):
            regs[r] = None
    elif kind[1] == 'Store':
        b = ('fp', 0) if d == 10 else regs[d]
        if b and b[0] == 'fp':
            a, w = b[1] + off, WIDTH.get(op, 8)
            fr = {x: v for x, v in fr.items() if x + 8 <= a or a + w <= x}
            if w == 8:
                v = regs[s] if op & 0x07 == 0x03 else ('k', imm)
                if s == 10 and op & 0x07 == 0x03:
                    v = ('fp', 0)
                if v is not None:
                    fr[a] = v
    elif kind[1] == 'Load':
        b = ('fp', 0) if s == 10 else regs[s]
        v = None
        if b and b[0] == 'fp' and WIDTH.get(op) == 8:
            v = fr.get(b[1] + off)
        if d < 10:
            regs[d] = v
    elif kind[1] != 'Exit' and kind[2] not in ('BranchImm', 'BranchReg', 'Branch') and kind[1] != 'Jump':
        if d < 10:
            regs[d] = None
    return regs, fr


def propagate(f, entry_regs, model_call):
    """State (registers, frame slots) before each reachable pc of f."""
    end = end_of(f)
    before = {}
    work = [(f, tuple(entry_regs), frozenset())]
    while work:
        pc, regs_t, frame = work.pop()
        if pc not in im.starts or not (f <= pc < end):
            continue
        old = before.get(pc)
        if old is not None:
            regs_t = tuple(a if a == b else None for a, b in zip(old[0], regs_t))
            frame = old[1] & frame
            if (regs_t, frame) == old:
                continue
        before[pc] = (regs_t, frame)
        if im.op[im.ins[pc][0]][1] == 'Exit':
            continue
        regs, fr = step(pc, regs_t, dict(frame), model_call)
        nxt = (tuple(regs), frozenset(fr.items()))
        for n in im.after[pc]:
            work.append((n, nxt[0], nxt[1]))
    return before


_extent = {}


def mod_extent(g, reg, depth=0):
    """Bytes above its value that g may write through argument register `reg` (UNBOUNDED when not
    bounded: a CALLX gets the pointer, it is stored in memory, or recursion)."""
    key = (g, reg)
    if key in _extent:
        return _extent[key]
    if depth > 12 or g is None:
        return UNBOUNDED
    _extent[key] = UNBOUNDED                         # cycle guard
    regs0 = [None] * 11
    regs0[reg] = ('arg', reg, 0)
    ext = 0

    def model(pc, regs, fr):
        return {}
    before = propagate(g, regs0, model)
    for pc, (regs, frame) in before.items():
        op, d, s, off, imm = im.ins[pc]
        kind = im.op[op]
        if kind[1] == 'Store':
            b = regs[d] if d != 10 else None
            if b and b[0] == 'arg':
                ext = max(ext, b[2] + off + WIDTH.get(op, 8))
                if b[2] + off < 0:
                    ext = UNBOUNDED
            if op & 0x07 == 0x03 and regs[s] and regs[s][0] == 'arg':
                ext = UNBOUNDED                      # the pointer escapes into memory
        if op in (0x85, 0x8d):
            for r in range(1, 6):
                v = regs[r]
                if v and v[0] == 'arg':
                    if op == 0x8d or pc not in im.calls:
                        ext = UNBOUNDED
                    else:
                        sub = mod_extent(im.calls[pc], r, depth + 1)
                        ext = UNBOUNDED if sub >= UNBOUNDED or v[2] < 0 else max(ext, v[2] + sub)
        if ext >= UNBOUNDED:
            break
    _extent[key] = min(ext, UNBOUNDED)
    return _extent[key]


def analyse(ledger):
    global im, starts
    im = entry.Image(NAME)
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()) | set(INNER) | set(OUTER))
    dead, problems, facts = set(), [], {}
    # next() copies
    for f in INNER:
        regs0 = [None] * 11
        regs0[1] = ('arg', 1, 0)
        regs0[2] = ('arg', 2, 0)
        before = propagate(f, regs0, lambda pc, regs, fr: fr)
        guards = []
        for pc, (regs, frame) in sorted(before.items()):
            op, d, s, off, imm = im.ins[pc]
            kind = im.op[op]
            if kind[1] == 'Store':
                b = regs[d] if d != 10 else None
                if b and b[0] == 'arg':
                    lo, hi = b[2] + off, b[2] + off + WIDTH.get(op, 8)
                    lim = SIZE if b[1] == 2 else RESULT
                    if lo < 0 or hi > lim:
                        problems.append(('next() writes outside its argument object', f, pc))
                    if b[1] == 2 and lo < BACKITER + 8 and BACKITER < hi:
                        val = regs[s] if op & 0x07 == 0x03 else ('k', imm)
                        if val != ('k', 0) or lo != BACKITER or hi != BACKITER + 8:
                            problems.append(('next() stores a non-zero value into backiter', f, pc, val))
                if op & 0x07 == 0x03 and regs[s] and regs[s][0] in ('arg', 'fp') and not (b is None and d == 10):
                    if not (d == 10 or (b and b[0] == 'fp')):
                        problems.append(('next() stores a pointer to its arguments or frame in memory', f, pc))
            if op in (0x85, 0x8d):
                for r in range(1, 6):
                    v = regs[r]
                    if v and v[0] == 'arg':
                        problems.append(('next() passes an argument pointer to a call', f, pc, r))
            if kind[1] == 'Load':
                b = regs[s] if s != 10 else None
                if b and b[0] == 'arg' and b[1] == 2 and b[2] + off == BACKITER:
                    q = pc + 1
                    o2, d2, s2, off2, imm2 = im.ins[q]
                    if o2 == 0x15 and d2 == d and imm2 == 0:
                        guards.append((pc, q))
                        dead.add((q, q + 1))
                    else:
                        problems.append(('next() loads backiter without a null test', f, pc))
        facts[str(f)] = dict(kind='next', guards=guards)

    # walks
    for f in OUTER:
        calls_seen = []

        def model(pc, regs, fr):
            callee = im.calls.get(pc) if im.ins[pc][0] == 0x85 else None
            fps = [(r, regs[r][1]) for r in range(1, 6) if regs[r] and regs[r][0] == 'fp']
            if callee in INNER and regs[2] and regs[2][0] == 'fp':
                B = regs[2][1]
                keep = fr.get(B + BACKITER)
                out = regs[1][1] if regs[1] and regs[1][0] == 'fp' else None
                nf = {}
                for a, v in fr.items():
                    if B <= a < B + SIZE and a != B + BACKITER:
                        continue
                    if out is not None and out - 8 < a < out + RESULT:
                        continue
                    nf[a] = v
                if keep == ('k', 0):
                    nf[B + BACKITER] = keep           # next() stores only 0 there
                others = [p for r, p in fps if r not in (1, 2)]
                for p in others:
                    nf = {a: v for a, v in nf.items() if a + 8 <= p}
                return nf
            if callee == MEMCPY and regs[3] == ('k', SIZE) and regs[1] and regs[2] and regs[1][0] == 'fp' and regs[2][0] == 'fp':
                D, S = regs[1][1], regs[2][1]
                nf = {a: v for a, v in fr.items() if not (D - 8 < a < D + SIZE)}
                for a, v in fr.items():
                    if S <= a and a + 8 <= S + SIZE:
                        nf[D + (a - S)] = v
                return nf
            nf = dict(fr)
            for r, p in fps:
                ext = UNBOUNDED if callee is None else mod_extent(callee, r)
                nf = {a: v for a, v in nf.items() if a + 8 <= p or a >= p + ext}
            return nf

        regs0 = [None] * 11
        before = propagate(f, regs0, model)
        guards, inner_calls = [], []
        for pc, (regs, frame) in sorted(before.items()):
            op, d, s, off, imm = im.ins[pc]
            fr = dict(frame)
            if im.calls.get(pc) in INNER and op == 0x85:
                B = regs[2][1] if regs[2] and regs[2][0] == 'fp' else None
                ok = B is not None and fr.get(B + BACKITER) == ('k', 0)
                inner_calls.append((pc, B, ok))
                if not ok:
                    problems.append(('next() called on a struct whose backiter is not known None', f, pc, B))
            if im.op[op][1] == 'Load' and s == 10:
                q = pc + 1
                o2, d2, s2, off2, imm2 = im.ins[q]
                if o2 == 0x15 and d2 == d and imm2 == 0 and any(off == B + BACKITER for _, B, _ in inner_calls or []):
                    pass
        # guards: loads of a backiter cell of a struct passed to next() followed by jeq 0
        bases = {B for _, B, _ in inner_calls if B is not None}
        for pc, (regs, frame) in sorted(before.items()):
            op, d, s, off, imm = im.ins[pc]
            if im.op[op][1] == 'Load' and s == 10 and any(off == B + BACKITER for B in bases):
                q = pc + 1
                o2, d2, s2, off2, imm2 = im.ins[q]
                if o2 == 0x15 and d2 == d and imm2 == 0:
                    if dict(frame).get(off) == ('k', 0):
                        guards.append((pc, q))
                        dead.add((q, q + 1))
                    else:
                        problems.append(('walk guard loads a backiter cell not known None', f, pc, off))
        facts[str(f)] = dict(kind='walk', struct_bases=sorted(bases), next_calls=inner_calls, guards=guards)
    if problems:
        return dict(skipped='invariant not established', problems=problems[:40], facts=facts)

    from ipcp_ms import traces_for
    import reclose
    from rangedead import known_targets
    guard_loads = {}
    for info in facts.values():
        for ld, q in info['guards']:
            guard_loads[ld] = im.ins[ld][1]
    executed_edges, executed_slots, nonzero, loads_seen = set(), set(), [], 0
    for tr in traces_for(NAME, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            row = struct.unpack_from('<12Q', data, o)
            pc = row[11]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
                if prev in guard_loads:
                    loads_seen += 1
                    if row[guard_loads[prev]] != 0:       # registers before the next row: the loaded value
                        nonzero.append((tr, prev))
            prev = pc
    bad = sorted(e for e in dead if e in executed_edges)
    if bad or nonzero:
        return dict(skipped='a trace contradicts the invariant', edges=bad[:20], nonzero=nonzero[:20], facts=facts)
    rd = M / 'relocated/out7/rangedead' / (NAME + '.json')
    rdead = set()
    if rd.exists():
        rj = json.loads(rd.read_text())
        if not rj.get('skipped'):
            rdead = set(map(tuple, rj['dead_edges']))
    R0 = reclose.closure(NAME, frozenset(rdead))
    R1 = reclose.closure(NAME, frozenset(rdead | dead))
    exec_missing = sorted(p for p in executed_slots if p in im.starts and p not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    bound = sorted(s for s, r in ledger[NAME].items() if r['disposition'] in ('relocated_closure_target_bound', 'local_invariant_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[NAME][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(premise='R: a function writes a caller\'s local only through a reference to it that it was given, '
                        'inside the referenced object (Rust memory safety)',
                facts=facts, dead_edges=sorted(dead), guard_loads_traced=loads_seen,
                extents={'%d:%d' % k: v for k, v in sorted(_extent.items())},
                excluded=excluded, bound=len(bound), reached_before=len(R0), reached_after=len(R1))


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/backiter'
    outd.mkdir(exist_ok=True)
    r = analyse(ledger)
    (outd / (NAME + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
    print(NAME, r.get('skipped') or 'excluded %d of %d bound-only; %d dead edges; %d traced guard loads' % (
        len(r['excluded']), r['bound'], len(r['dead_edges']), r['guard_loads_traced']))
    if r.get('skipped'):
        print(json.dumps(r.get('problems') or r.get('edges') or r.get('nonzero') or r.get('slots') or r.get('sites'), default=str)[:3000])


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
