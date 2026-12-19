"""io::Error drops whose error is a constant kind: the Custom branch never runs.

Dropping an io::Error tests its repr's tag (repr & 3: 0 SimpleMessage, 1 Custom, 2 Os, 3 Simple) and
only for Custom (1) drops the boxed payload through its vtable (the CALLX). In several programs the
error dropped at such a site was built a few instructions earlier by a small helper that allocates
an object and stores its argument at a field, `helper(kind)` with a constant argument such as 3: the
field read as the repr then holds that constant, whose tag is not 1.

Per program:
  - helpers: functions of at most 24 instructions that call an allocator, store their entry r1 (or a
    register copied from it) at [r0 + K] after the call, never store anything else at [r0 + K], do
    not pass r0 to another call, and return r0 (the summary: field K of the returned fresh object =
    the argument);
  - in each function holding an open site, a flow-sensitive propagation over registers and 8-byte
    frame slots (values: constants, r10 + c, helper objects with known fields), where a helper call
    returns ('obj', {K: r1}), a load [obj + K] gives the recorded field, a store into an object
    forgets that field, and any other call that gets an object pointer forgets the object;
  - every conditional jump whose operands the propagation knows is decided: its other edge is dead.
Premise R (Rust memory safety): only code holding a pointer to the fresh object can write it.
Then, as rangedead.py: no trace takes a dead edge, every executed slot stays reachable after
reclose.py drops the dead edges, no excluded site has a known target.

Usage: iokind.py <program>...  (writes out7/iokind/<program>.json)"""
import bisect, collections, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M))
sys.path.insert(0, str(M / 'relocated'))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)

WIDTH = {0x7b: 8, 0x63: 4, 0x6b: 2, 0x73: 1, 0x7a: 8, 0x62: 4, 0x6a: 2, 0x72: 1,
         0x79: 8, 0x61: 4, 0x69: 2, 0x71: 1}
MASK = (1 << 64) - 1


def lddw_value(im, pc):
    return im.ins[pc][4] & 0xffffffff | ((im.ins[pc + 1][4] & 0xffffffff) << 32)


def nxt(im, pc):
    return pc + (2 if im.ins[pc][0] == 0x18 else 1)


def helper_summary(im, f, end, allocators):
    """{K: 'arg'} if f is an allocate-and-store-argument helper, else None."""
    if end - f > 24:
        return None
    argregs = {1}
    alloc_at = None
    fields = {}
    for p in range(f, end):
        if p not in im.starts:
            continue
        op, d, s, off, imm = im.ins[p]
        kind = im.op[op][1]
        if op == 0x85:
            if p in im.calls and im.calls[p] in allocators and alloc_at is None:
                alloc_at = p
                argregs -= {1, 2, 3, 4, 5}
                continue
            if alloc_at is not None and p in im.calls and im.op[im.ins[p][0]][1] == 'Call':
                # the allocation-failure path calls a never-returning handler: allowed when it
                # does not get r0
                continue
            if alloc_at is None:
                # a direct call before the allocation cannot touch the object (it does not exist
                # yet); it clobbers r1-r5 only (r6-r9 are callee-saved)
                if p not in im.calls:
                    return None
                argregs -= {1, 2, 3, 4, 5}
                continue
        elif op == 0x8d:
            return None
        elif op == 0xbf and s in argregs and d != 0:
            argregs.add(d)
        elif kind == 'Store' and d == 0 and alloc_at is not None and p > alloc_at:
            if op == 0x7b and s in argregs:
                if off in fields:
                    return None
                fields[off] = 'arg'
            else:
                if off in fields:
                    return None
                fields[off] = 'other'
        elif kind not in ('Store',) and d in argregs and op != 0xbf:
            argregs.discard(d)
        if alloc_at is not None and p > alloc_at and d == 0 and kind not in ('Store',) \
                and im.op[op][2] not in ('BranchImm', 'BranchReg', 'Branch') and op not in (0x85, 0x8d, 0x95):
            return None                  # r0 (the object) is redefined before the exit
    keep = {k: v for k, v in fields.items() if v == 'arg'}
    return keep or None


def signed(v):
    return v - (1 << 64) if v >> 63 else v


def decide(im, pc, regs):
    """(kept successor, dropped successor) when the branch at pc has known operands, else None."""
    op, d, s, off, imm = im.ins[pc]
    kind = im.op[op]
    if kind[2] not in ('BranchImm', 'BranchReg') or kind[1] == 'Jump':
        return None
    x = regs[d]
    y = ('k', imm & MASK) if kind[2] == 'BranchImm' else regs[s]
    if not (x and y and x[0] == 'k' and y[0] == 'k'):
        return None
    a, b = x[1], y[1]
    taken = {'Eq': a == b, 'Ne': a != b, 'UGt': a > b, 'UGe': a >= b, 'ULt': a < b, 'ULe': a <= b,
             'SGt': signed(a) > signed(b), 'SGe': signed(a) >= signed(b), 'SLt': signed(a) < signed(b),
             'SLe': signed(a) <= signed(b), 'Set': bool(a & b)}.get(kind[1])
    if taken is None:
        return None
    tgt, fall = pc + 1 + off, pc + 1
    if tgt == fall:
        return None
    return (tgt, fall) if taken else (fall, tgt)


def analyse(name, ledger):
    im = entry.Image(name)
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    end_of = lambda g: min((s for s in starts if s > g), default=len(im.ins))
    # allocators: functions called with (size, align) constants whose result is tested against 0 at
    # many call sites; take the most common callee of `mov r1, n; mov r2, a; call f; jne r0, 0` shapes
    cnt = collections.Counter()
    for c, f in im.calls.items():
        if c >= 2 and im.ins[c - 1][0] == 0xb7 and im.ins[c - 1][1] == 2 and im.ins[c - 2][0] == 0xb7 and im.ins[c - 2][1] == 1:
            q = c + 1
            if q < len(im.ins) and im.ins[q][0] in (0x55, 0x15) and im.ins[q][1] == 0 and im.ins[q][4] == 0:
                cnt[f] += 1
    allocators = {f for f, n in cnt.items() if n >= 8}
    helpers = {}
    for f in set(im.calls.values()):
        sm = helper_summary(im, f, end_of(f), allocators)
        if sm:
            helpers[f] = sm
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'io_kind_unreachable'))
    fns = sorted({owner(s) for s in bound})
    dead, decided = set(), []
    for f in fns:
        end = end_of(f)
        before = {}
        work = [(f, tuple([None] * 11), frozenset())]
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
            op, d, s, off, imm = im.ins[pc]
            kind = im.op[op]
            if kind[1] == 'Exit':
                continue
            regs = list(regs_t)
            fr = dict(frame)
            if op == 0x18:
                regs[d] = ('k', lddw_value(im, pc))
            elif op == 0xb7:
                regs[d] = ('k', imm & MASK)
            elif op == 0xbf:
                regs[d] = ('fp', 0) if s == 10 else regs[s]
            elif op == 0x07:
                v = regs[d]
                regs[d] = ('k', (v[1] + imm) & MASK) if v and v[0] == 'k' else (('fp', v[1] + imm) if v and v[0] == 'fp' else None)
            elif op == 0x57:                       # and64 imm
                v = regs[d]
                regs[d] = ('k', v[1] & (imm & MASK)) if v and v[0] == 'k' else None
            elif op in (0x85, 0x8d):
                callee = im.calls.get(pc) if op == 0x85 else None
                objs = [regs[r] for r in range(1, 6) if regs[r] and regs[r][0] == 'obj']
                if callee in helpers:
                    a1 = regs[1]
                    fields = {k: a1 for k in helpers[callee]}
                    res = ('obj', pc, tuple(sorted(fields.items())))
                else:
                    res = None
                lows = [regs[r][1] for r in range(1, 6) if regs[r] and regs[r][0] == 'fp']
                if lows:
                    lo = min(lows)
                    fr = {a: v for a, v in fr.items() if a + 8 <= lo}
                for r in range(0, 6):
                    regs[r] = None
                regs[0] = res
                if objs:
                    bad = set(objs)
                    regs = [None if v in bad else v for v in regs]
                    fr = {a: v for a, v in fr.items() if v not in bad}
            elif kind[1] == 'Store':
                b = ('fp', 0) if d == 10 else regs[d]
                if b and b[0] == 'fp':
                    a, w = b[1] + off, WIDTH.get(op, 8)
                    fr = {x: v for x, v in fr.items() if x + 8 <= a or a + w <= x}
                    if w == 8:
                        v = ('fp', 0) if (op & 0x07 == 0x03 and s == 10) else (regs[s] if op & 0x07 == 0x03 else ('k', imm & MASK))
                        if v is not None:
                            fr[a] = v
                elif b and b[0] == 'obj':
                    # a store into the object: forget that object everywhere
                    regs = [None if v == b else v for v in regs]
                    fr = {x: v for x, v in fr.items() if v != b}
            elif kind[1] == 'Load':
                b = ('fp', 0) if s == 10 else regs[s]
                v = None
                if b and b[0] == 'fp' and WIDTH.get(op) == 8:
                    v = fr.get(b[1] + off)
                elif b and b[0] == 'obj' and WIDTH.get(op) == 8:
                    v = dict(b[2]).get(off)
                if d < 10:
                    regs[d] = v
            elif kind[2] in ('BranchImm', 'BranchReg'):
                pass
            elif kind[1] not in ('Jump',):
                if d < 10:
                    regs[d] = None
            succ = list(im.after[pc])
            dec = decide(im, pc, regs)
            if dec is not None:
                succ = [dec[0]]
            nstate = (tuple(regs), frozenset(fr.items()))
            for n in succ:
                work.append((n, nstate[0], nstate[1]))
        # dead edges from the fixpoint states: a branch decided in the final state of its pc
        for pc, (regs_t, frame) in before.items():
            dec = decide(im, pc, list(regs_t))
            if dec is not None:
                dead.add((pc, dec[1]))
                decided.append((f, pc, dec))
    if not dead:
        return dict(skipped='no decided branch', helpers={str(k): v for k, v in helpers.items()})
    from ipcp_ms import traces_for
    import reclose
    from rangedead import known_targets
    executed_edges, executed_slots = set(), set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            pc = struct.unpack_from('<Q', data, o + 88)[0]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
    bad = sorted(e for e in dead if e in executed_edges)
    if bad:
        return dict(skipped='a trace takes an edge judged dead', edges=bad[:10])
    rd = M / 'relocated/out7/rangedead' / (name + '.json')
    rdead = set()
    if rd.exists():
        rj = json.loads(rd.read_text())
        if not rj.get('skipped'):
            rdead = set(map(tuple, rj['dead_edges']))
    R0 = reclose.closure(name, frozenset(rdead))
    R1 = reclose.closure(name, frozenset(rdead | dead))
    exec_missing = sorted(p for p in executed_slots if p in im.starts and p not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(premise='R: only code holding a pointer to a fresh heap object writes it (Rust memory safety)',
                helpers={str(k): v for k, v in helpers.items()}, dead_edges=sorted(dead), decided=decided[:200],
                excluded=excluded, bound=len(bound))


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/iokind'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = analyse(n, ledger)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d dead edges' % (len(r['excluded']), r['bound'], len(r['dead_edges'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
