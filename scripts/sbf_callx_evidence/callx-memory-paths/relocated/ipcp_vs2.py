"""Interprocedural value-set propagation with branch pruning (sound under the
relocated closure's premises), looking through pointer arguments into the
caller's frame.

A pointer argument that every reachable call site points into its own frame
gives the callee a view of the slots behind it (the join over call sites of
the caller's slot values at the call); stores through that pointer update the
view and any call or unknown store forgets it.

A value is a set of at most K constants, the frame pointer plus a fixed
offset, or unknown. Functions the relocated closure does not release are
entered only by direct calls, so their argument registers hold the union of
what reachable call sites pass; a direct-only function's return value is the
union over its exits. Within a function, registers and stack slots at fixed
frame offsets (keyed by offset and width) carry values; a store through an
unknown pointer or into the stack region by absolute address, and every
call, forgets the slots. A conditional branch is pruned when every pair of
operand values decides it the same way; on each edge, a register compared
with a single constant keeps only the members consistent with that edge.
Loads from the immutable image are exact.

Writes relocated/<out>/ipcp.json (same format as before): per program the
open sites no feasible path reaches, the deciding branches with the value
sets that decided them, and a falsification check against every executed
slot. Sites open before this analysis include those an earlier run excluded."""
import collections, glob, json, os, sys
from pathlib import Path

E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E))
cwd = os.getcwd()
os.chdir(E)
import entry  # noqa: E402
os.chdir(cwd)
MASK = (1 << 64) - 1
INPUT = 0x400000000
TOP = None
NOARG = object()        # the missing second operand of a unary operation (not TOP)
K = int(os.environ.get("VSP_K", "8"))
WIDEN = 8


def sx32(v):
    v &= 0xffffffff
    return (v - (1 << 32) if v >> 31 else v) & MASK


def alu1(kind, w, x, y):
    m = (1 << w) - 1
    x &= m
    y = (y & m) if y is not None else 0
    if kind == 'Add': r = (x + y) & m
    elif kind == 'Sub': r = (x - y) & m
    elif kind == 'Mul': r = (x * y) & m
    elif kind == 'UDiv':
        if not y:
            return TOP
        r = x // y
    elif kind == 'URem':
        if not y:
            return TOP
        r = x % y
    elif kind == 'Or': r = x | y
    elif kind == 'And': r = x & y
    elif kind == 'Xor': r = x ^ y
    elif kind == 'LSh': r = (x << (y & (w - 1))) & m
    elif kind == 'RSh': r = x >> (y & (w - 1))
    elif kind == 'ARSh':
        sx = x - (1 << w) if x >> (w - 1) else x
        r = (sx >> (y & (w - 1))) & m
    elif kind == 'Neg': r = (-x) & m
    else:
        return TOP
    if w == 32:
        r = sx32(r) if kind in ('Add', 'Sub', 'Mul') else r
    return r


def cond1(kind, w, a, b):
    m = (1 << w) - 1
    x, y = a & m, b & m
    sx = x - (1 << w) if x >> (w - 1) else x
    sy = y - (1 << w) if y >> (w - 1) else y
    return {'Eq': x == y, 'Ne': x != y, 'UGt': x > y, 'UGe': x >= y, 'ULt': x < y, 'ULe': x <= y,
            'SGt': sx > sy, 'SGe': sx >= sy, 'SLt': sx < sy, 'SLe': sx <= sy, 'Set': (x & y) != 0}[kind]


def S(x):
    return isinstance(x, frozenset)


def fs(it):
    out = frozenset(v & MASK for v in it)
    return out if len(out) <= K else TOP


def lift(kind, w, a, b):
    if not S(a) or (b is not NOARG and not S(b)):
        return TOP
    out = set()
    for x in a:
        for y in ([None] if b is NOARG else b):
            r = alu1(kind, w, x, y)
            if r is TOP:
                return TOP
            out.add(r)
            if len(out) > K:
                return TOP
    return frozenset(out)


def join(a, b):
    if a == b:
        return a
    if S(a) and S(b):
        u = a | b
        return u if len(u) <= K else TOP
    if isinstance(a, tuple) and isinstance(b, tuple) and a[0] == 'ptr' and b[0] == 'ptr':
        return ('ptr', join_maps(dict(a[1]), dict(b[1])))
    return TOP


def join_maps(m, n):
    out = {}
    for k, v in m.items():
        if k in n:
            j = join(v, n[k])
            if j is not TOP:
                out[k] = j
    return tuple(sorted(out.items()))


def join_state(s, t):
    regs = [join(x, y) for x, y in zip(s[0], t[0])]
    slots = dict(join_maps(s[1], t[1]))
    views = {k: dict(join_maps(s[2].get(k, {}), t[2].get(k, {}))) for k in set(s[2]) & set(t[2])}
    return (regs, slots, views)


class VSP:
    def __init__(self, name, released):
        self.im = im = entry.Image(name)
        self.v3 = im.v == 3
        self.released = released
        self.callers = collections.defaultdict(list)
        for c, f in im.calls.items():
            self.callers[f].append(c)
        self.reached = set()
        self.decided = {}
        self.returns = {}
        self.return_users = collections.defaultdict(set)
        self.blocks = set(im.blocks)

    def read_image(self, addrs, n):
        out = set()
        for a in addrs:
            v = self.im.ro(a & MASK, n)
            if v is None:
                return TOP
            out.add(v)
        return frozenset(out) if len(out) <= K else TOP

    def analyze(self, f, args):
        im = self.im
        regs0 = [TOP] * 11
        regs0[10] = ('fp+', 0)
        views0 = {}
        if f == im.entry:
            regs0[1] = frozenset([INPUT])
        else:
            for k in range(1, 6):
                a = args[k - 1]
                if isinstance(a, tuple) and a[0] == 'ptr':
                    regs0[k] = ('arg', k, 0)
                    views0[k] = dict(a[1])
                else:
                    regs0[k] = a
        state_in = {f: (regs0, {}, views0)}
        work = [f]
        calls, exits = [], []
        visits = collections.Counter()
        while work:
            pc = work.pop()
            regs, slots, views = state_in[pc]
            regs, slots, views = list(regs), dict(slots), {k: dict(v) for k, v in views.items()}
            while True:
                if pc not in im.starts:
                    break
                self.reached.add(pc)
                op, d, s, off, imm = im.ins[pc]
                name, kind, form, w, eff = im.op[op]
                nxt = pc + (2 if op == 0x18 else 1)
                succs, refine = None, {}
                if op == 0x18:
                    regs[d] = frozenset([((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)])
                elif kind == 'Load':
                    base, n = regs[s], w // 8
                    if isinstance(base, tuple) and base[0] == 'fp+':
                        regs[d] = slots.get((base[1] + off, n), TOP)
                    elif isinstance(base, tuple) and base[0] == 'arg':
                        regs[d] = views.get(base[1], {}).get((base[2] + off, n), TOP)
                    elif S(base):
                        regs[d] = self.read_image([b + off for b in base], n)
                    else:
                        regs[d] = TOP
                elif kind == 'Store':
                    base, n = regs[d], w // 8
                    val = frozenset([sx32(imm) & ((1 << w) - 1)]) if form == 'StoreImm' else regs[s]
                    if isinstance(val, tuple):
                        val = TOP
                    elif S(val):
                        val = frozenset(v & ((1 << w) - 1) for v in val)
                    if isinstance(base, tuple) and base[0] in ('fp+', 'arg'):
                        tbl = slots if base[0] == 'fp+' else views.setdefault(base[1], {})
                        a = (base[1] if base[0] == 'fp+' else base[2]) + off
                        for k in list(tbl):
                            if k[0] < a + n and a < k[0] + k[1]:
                                del tbl[k]
                        if val is not TOP:
                            tbl[(a, n)] = val
                        if base[0] == 'arg':
                            # Two pointer arguments may point into overlapping
                            # parts of the same caller frame.
                            for k in list(views):
                                if k != base[1]:
                                    del views[k]
                    elif not S(base) or any(((b + off) & MASK) >> 32 == 2 for b in base):
                        slots.clear()       # unknown pointer or a stack address
                        views.clear()
                elif form in ('BranchImm', 'BranchReg'):
                    a = regs[d]
                    b = regs[s] if form == 'BranchReg' else frozenset([sx32(imm)])
                    taken, fall = pc + 1 + off, pc + 1
                    if S(a) and S(b) and len(a) * len(b) <= 64:
                        outs = {cond1(kind, w, x, y) for x in a for y in b}
                        if outs == {True}:
                            succs = [taken]
                        elif outs == {False}:
                            succs = [fall]
                        else:
                            succs = [taken, fall]
                        if len(succs) == 1:
                            self.decided.setdefault(pc, set()).add((tuple(sorted(a)), tuple(sorted(b)), succs[0]))
                        if len(b) == 1 and len(succs) == 2:
                            (y,) = tuple(b)
                            refine[taken] = (d, fs(x for x in a if cond1(kind, w, x, y)))
                            refine[fall] = (d, fs(x for x in a if not cond1(kind, w, x, y)))
                    else:
                        succs = [taken, fall]
                        if w == 64 and kind in ('Eq', 'Ne') and a is TOP and S(b) and len(b) == 1:
                            refine[taken if kind == 'Eq' else fall] = (d, b)
                elif kind == 'Jump':
                    succs = [pc + 1 + off]
                elif kind == 'Exit':
                    exits.append(regs[0] if S(regs[0]) else TOP)
                    succs = []
                elif kind in ('Call', 'CallX'):
                    ret = TOP
                    if kind == 'Call' and pc in im.calls:
                        callee = im.calls[pc]
                        passed = []
                        for x in regs[1:6]:
                            if S(x):
                                passed.append(x)
                            elif isinstance(x, tuple) and x[0] == 'fp+':
                                passed.append(('ptr', tuple(sorted(((o - x[1], n), v) for (o, n), v in slots.items()
                                                                   if 0 <= o - x[1] < 4096))))
                            elif isinstance(x, tuple) and x[0] == 'arg':
                                passed.append(('ptr', tuple(sorted(((o - x[2], n), v) for (o, n), v in views.get(x[1], {}).items()
                                                                   if 0 <= o - x[2] < 4096))))
                            else:
                                passed.append(TOP)
                        calls.append((pc, callee, passed))
                        if callee not in self.released and callee != im.entry:
                            r = self.returns.get(callee, 'unknown')
                            self.return_users[callee].add(f)
                            ret = TOP if r == 'unknown' else r
                    elif kind == 'Call':
                        nm = entry.image.hosts.get(imm & 0xffffffff)
                        if nm in (b'abort', b'sol_panic_'):
                            succs = []
                    slots.clear()
                    views.clear()
                    for k in range(0, 6):
                        regs[k] = TOP
                    regs[0] = ret
                else:
                    a = regs[d]
                    if kind == 'Mov':
                        b = regs[s] if form == 'DstSrc' else frozenset([sx32(imm)])
                        if isinstance(b, tuple):
                            regs[d] = b if w == 64 else TOP
                        elif S(b):
                            regs[d] = b if w == 64 else fs(x & 0xffffffff for x in b)
                        else:
                            regs[d] = TOP
                    elif kind in ('Add', 'Sub') and w == 64 and isinstance(a, tuple) and form == 'DstImm':
                        delta = sx32(imm)
                        delta = delta - (1 << 64) if delta >> 63 else delta
                        delta = delta if kind == 'Add' else -delta
                        regs[d] = ('fp+', a[1] + delta) if a[0] == 'fp+' else ('arg', a[1], a[2] + delta)
                    elif kind in ('EndianLE', 'EndianBE'):
                        if S(a):
                            m = (1 << imm) - 1
                            regs[d] = fs((x & m) if kind == 'EndianLE' else
                                         int.from_bytes((x & m).to_bytes(imm // 8, 'little'), 'big') for x in a)
                        else:
                            regs[d] = TOP
                    elif form in ('DstSrc', 'DstImm', 'Dst'):
                        b = regs[s] if form == 'DstSrc' else (frozenset([sx32(imm)]) if form == 'DstImm' else NOARG)
                        if isinstance(a, tuple) or isinstance(b, tuple):
                            regs[d] = TOP
                        else:
                            regs[d] = lift(kind, w, a, b)
                    else:
                        regs[d] = TOP
                regs[10] = ('fp+', 0)
                if succs is None:
                    succs = [nxt]
                if len(succs) == 1 and succs[0] in im.starts and succs[0] not in self.blocks:
                    pc = succs[0]
                    continue
                for v in succs:
                    r2 = regs
                    if v in refine:
                        r2 = list(regs)
                        reg, val = refine[v]
                        if val is not TOP and not val:
                            continue            # no value takes this edge
                        r2[reg] = val
                    old = state_in.get(v)
                    if old is None:
                        state_in[v] = (list(r2), dict(slots), {k: dict(x) for k, x in views.items()})
                        work.append(v)
                    else:
                        new = join_state(old, (r2, slots, views))
                        visits[v] += 1
                        if visits[v] > WIDEN:
                            new = ([TOP] * 10 + [('fp+', 0)], {}, {})
                        if new != old:
                            state_in[v] = new
                            work.append(v)
                break
        ret = TOP
        if exits:
            ret = exits[0]
            for x in exits[1:]:
                ret = join(ret, x)
        self.last_return = ret
        return calls

    def run(self):
        im = self.im
        pending = [im.entry] + sorted(self.released)
        args = {f: [TOP] * 5 for f in self.released}
        args[im.entry] = [TOP] * 5
        done = {}
        while pending:
            f = pending.pop()
            a = args.get(f)
            if a is None or done.get(f) == a:
                continue
            done[f] = list(a)
            calls = self.analyze(f, a)
            if f not in self.released and f != im.entry:
                old = self.returns.get(f, 'unknown')
                new = self.last_return if old == 'unknown' else join(old, self.last_return)
                if new != old:
                    self.returns[f] = new
                    for u in self.return_users[f]:
                        done.pop(u, None)
                        pending.append(u)
            for pc, callee, cargs in calls:
                if callee in self.released or callee == im.entry:
                    continue
                old = args.get(callee)
                new = cargs if old is None else [join(x, y) for x, y in zip(old, cargs)]
                if new != old:
                    args[callee] = new
                    pending.append(callee)
        return self.reached


if __name__ == '__main__':
    out = Path(sys.argv[1]).resolve()
    X = E.parent / 'callx-synthetic-exec'
    rows = [json.loads(l) for l in open(E / 'final/confirmed.jsonl')]
    open_by = collections.defaultdict(list)
    for r in rows:
        if r['disposition'] in ('relocated_closure_target_bound', 'relocated_closure_constant_unreachable'):
            open_by[r['sample']].append(r['slot'])
    report, total = {}, collections.Counter()
    for name in sorted(open_by):
        cert = json.loads((out / (name + '.json')).read_text())
        a = VSP(name, set(cert['released_slots']))
        reached = a.run()
        excluded = sorted(s for s in open_by[name] if s not in reached)
        why = {}
        for site in excluded:
            seen, todo, edges = {site}, [site], []
            while todo and len(seen) < 20000:
                u = todo.pop()
                for p in a.im.pred.get(u, ()):
                    if p in reached:
                        edges.append(dict(branch=p, toward=u, decided=sorted([list(map(list, x[:2])) + [x[2]]
                                                                             for x in a.decided.get(p, ())])))
                    elif p not in seen:
                        seen.add(p)
                        todo.append(p)
            why[str(site)] = dict(pruned_edges=edges[:12], unreached_region=len(seen))
        executed = set()
        for path in glob.glob(str(X / 'out' / name / '*' / 'covered.bin')):
            executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
        missed = sorted(p for p in executed if p in a.im.starts and p not in reached)[:20]
        report[name] = dict(open=len(open_by[name]), excluded=excluded, why=why, executed=len(executed),
                            executed_not_reached=missed)
        total['open'] += len(open_by[name])
        total['excluded'] += len(excluded)
        total['programs_with_violation'] += bool(missed)
        print(name, len(open_by[name]), len(excluded), 'violations', len(missed), flush=True)
    dest = out / (sys.argv[2] if len(sys.argv) > 2 else 'ipcp.json')
    dest.write_text(json.dumps(dict(totals=dict(total), domain='value sets of at most %d constants' % K,
                                    programs=report), indent=1) + '\n')
    print(json.dumps(dict(total)))
