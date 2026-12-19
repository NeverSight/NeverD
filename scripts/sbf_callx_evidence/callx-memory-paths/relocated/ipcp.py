"""Interprocedural constant propagation with branch pruning (sound under the
relocated closure's premises).

Every function the closure does not release can only be entered by direct
calls, so its argument registers hold the join of what its reachable call
sites pass. Within a function, registers and eight-byte stack slots at fixed
frame offsets carry constants; a load from anywhere else, a store through an
unknown pointer or any call forgets the slots. A conditional branch whose two
operands are known constants has one feasible successor. The program entry
gets r1 = the input region and unknown other registers; released functions
(possible CALLX targets) get unknown arguments. Slots that no feasible path
reaches are unreachable under the closure's premises (CALLX targets are only
released code addresses), plus nothing new: every pruning step is a constant
evaluated with the SBF semantics.

Writes relocated/<out>/ipcp.json: per program, the open sites this proves
unreachable, and a falsification check against every executed slot."""
import collections, glob, json, os, struct, sys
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


def sx32(v):
    v &= 0xffffffff
    return (v - (1 << 32) if v >> 31 else v) & MASK


def alu(kind, w, a, b):
    if a is TOP or (b is TOP and kind not in ('Neg',)):
        return TOP
    m = (1 << w) - 1
    x = a & m
    y = (b & m) if b is not None else 0
    if kind == 'Add': r = (x + y) & m
    elif kind == 'Sub': r = (x - y) & m
    elif kind == 'Mul': r = (x * y) & m
    elif kind == 'UDiv': r = x // y if y else TOP
    elif kind == 'URem': r = x % y if y else TOP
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
    if r is TOP:
        return TOP
    if w == 32:
        r = sx32(r) if kind in ('Add', 'Sub', 'Mul') else r
    return r


def cond(kind, w, a, b):
    m = (1 << w) - 1
    x, y = a & m, b & m
    sx = x - (1 << w) if x >> (w - 1) else x
    sy = y - (1 << w) if y >> (w - 1) else y
    return {'Eq': x == y, 'Ne': x != y, 'UGt': x > y, 'UGe': x >= y, 'ULt': x < y, 'ULe': x <= y,
            'SGt': sx > sy, 'SGe': sx >= sy, 'SLt': sx < sy, 'SLe': sx <= sy, 'Set': (x & y) != 0}[kind]


FP = ('fp',)   # the current frame pointer (r10), as a symbolic base


def join(a, b):
    """Join of two abstract values: equal stays, anything else is TOP."""
    return a if a == b else TOP


def join_state(s, t):
    regs = [join(x, y) for x, y in zip(s[0], t[0])]
    slots = {k: v for k, v in s[1].items() if t[1].get(k, TOP) == v and v is not TOP}
    return (regs, slots)


class IPCP:
    def __init__(self, name, released):
        self.im = im = entry.Image(name)
        self.v3 = im.v == 3
        self.released = released
        self.callers = collections.defaultdict(list)
        for c, f in im.calls.items():
            self.callers[f].append(c)
        self.entry_args = {}          # function -> abstract r1..r5 (joined)
        self.returns = {}             # direct-only function -> joined return value
        self.return_users = collections.defaultdict(set)
        self.reached = set()
        self.decided = {}           # branch slot -> {(left, right, chosen successor)}
        self.reached_calls = collections.defaultdict(set)

    def fresh_entry(self, f):
        regs = [TOP] * 11
        regs[10] = FP
        if f == self.im.entry:
            regs[1] = INPUT
        return regs

    def analyze(self, f, args):
        """Abstract interpretation of function f with argument values args
        (list for r1..r5). Returns the call sites reached with their args."""
        im = self.im
        regs0 = self.fresh_entry(f)
        if f != im.entry:
            for k in range(1, 6):
                regs0[k] = args[k - 1]
        start = (regs0, {})
        state_in = {f: start}
        work = [f]
        calls = []
        exits = []
        visits = collections.Counter()
        while work:
            pc = work.pop()
            regs, slots = state_in[pc]
            regs, slots = list(regs), dict(slots)
            while True:
                if pc not in im.starts:
                    break
                self.reached.add(pc)
                op, d, s, off, imm = im.ins[pc]
                name, kind, form, w, eff = im.op[op]
                nxt = pc + (2 if op == 0x18 else 1)
                succs = None
                if op == 0x18:
                    regs[d] = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)
                elif kind == 'Load':
                    base = regs[s]
                    if base == FP:
                        regs[d] = TOP          # FP itself (offset 0) never used directly
                    elif isinstance(base, tuple) and base[0] == 'fp+':
                        regs[d] = slots.get((base[1] + off, w // 8), TOP)
                    elif isinstance(base, int):
                        ro = im.ro((base + off) & MASK, w // 8)
                        regs[d] = ro if ro is not None else TOP
                    else:
                        regs[d] = TOP
                elif kind == 'Store':
                    base = regs[d]
                    val = sx32(imm) & ((1 << w) - 1) if form == 'StoreImm' else regs[s]
                    if isinstance(val, tuple):
                        val = TOP
                    if isinstance(base, tuple) and base[0] == 'fp+':
                        a = base[1] + off
                        n = w // 8
                        for k in list(slots):
                            if k[0] < a + n and a < k[0] + k[1]:
                                del slots[k]
                        if val is not TOP:
                            slots[(a, n)] = val & ((1 << w) - 1)
                    elif base == FP:
                        slots.clear()
                    elif not isinstance(base, int) or (base + off) & MASK >> 32 == 2:
                        slots.clear()           # unknown pointer or a stack address: may hit the frame
                elif form in ('BranchImm', 'BranchReg'):
                    a = regs[d]
                    b = regs[s] if form == 'BranchReg' else sx32(imm)
                    taken, fall = pc + 1 + off, pc + 1
                    refine = {}
                    if isinstance(a, int) and isinstance(b, int):
                        succs = [taken if cond(kind, w, a, b) else fall]
                        self.decided.setdefault(pc, set()).add((a, b, succs[0]))
                    else:
                        succs = [taken, fall]
                        # On the edge where an Eq holds (taken for jeq, the
                        # fall-through for jne), a register compared with a
                        # constant holds that constant (64-bit compares only).
                        if w == 64 and kind in ('Eq', 'Ne') and a is TOP and isinstance(b, int):
                            refine[taken if kind == 'Eq' else fall] = (d, b & MASK)
                        if w == 64 and kind in ('Eq', 'Ne') and form == 'BranchReg' and b is TOP and isinstance(a, int):
                            refine[taken if kind == 'Eq' else fall] = (s, a & MASK)
                elif kind == 'Jump':
                    succs = [pc + 1 + off]
                elif kind == 'Exit':
                    r0 = regs[0] if isinstance(regs[0], int) else TOP
                    exits.append(r0)
                    succs = []
                elif kind in ('Call', 'CallX'):
                    ret = TOP
                    if kind == 'Call' and pc in im.calls:
                        callee = im.calls[pc]
                        calls.append((pc, callee, [x if isinstance(x, int) else TOP for x in regs[1:6]]))
                        if callee not in self.released and callee != im.entry:
                            ret = self.returns.get(callee, 'unknown')
                            self.return_users[callee].add(f)
                            if ret == 'unknown':
                                ret = TOP
                    slots.clear()
                    for k in range(0, 6):
                        regs[k] = TOP
                    regs[0] = ret
                    if kind == 'Call' and pc not in im.calls:
                        nm = entry.image.hosts.get(imm & 0xffffffff)
                        if nm in (b'abort', b'sol_panic_'):
                            succs = []
                else:
                    a = regs[d]
                    if kind == 'Mov':
                        b = regs[s] if form == 'DstSrc' else sx32(imm)
                        if b == FP:
                            regs[d] = ('fp+', 0) if w == 64 else TOP
                        elif isinstance(b, tuple):
                            regs[d] = b if w == 64 else TOP
                        else:
                            regs[d] = (b & 0xffffffff if w == 32 and b is not TOP else b)
                    elif kind in ('Add', 'Sub') and w == 64 and (a == FP or isinstance(a, tuple)) and form == 'DstImm':
                        base = 0 if a == FP else a[1]
                        delta = sx32(imm)
                        delta = delta - (1 << 64) if delta >> 63 else delta
                        regs[d] = ('fp+', base + (delta if kind == 'Add' else -delta))
                    elif form in ('DstSrc', 'DstImm', 'Dst', 'Endian'):
                        if isinstance(a, tuple):
                            regs[d] = TOP
                        elif kind in ('EndianLE', 'EndianBE'):
                            regs[d] = TOP if a is TOP else (a & ((1 << imm) - 1) if kind == 'EndianLE'
                                                            else int.from_bytes((a & ((1 << imm) - 1)).to_bytes(imm // 8, 'little'), 'big'))
                        else:
                            b = regs[s] if form == 'DstSrc' else (sx32(imm) if form == 'DstImm' else None)
                            if isinstance(b, tuple):
                                b = TOP
                            regs[d] = alu(kind, w, a, b) if not (form == 'DstSrc' and b is TOP) else TOP
                    else:
                        regs[d] = TOP
                if regs[10] != FP:
                    regs[10] = FP
                if succs is None:
                    succs = [nxt]
                if len(succs) == 1 and succs[0] in im.starts and succs[0] not in self._block_starts():
                    pc = succs[0]
                    continue
                for v in succs:
                    st = (regs, slots)
                    if form in ('BranchImm', 'BranchReg') and v in refine:
                        r2 = list(regs)
                        r2[refine[v][0]] = refine[v][1]
                        st = (r2, slots)
                    old = state_in.get(v)
                    if old is None:
                        state_in[v] = (list(st[0]), dict(st[1]))
                        work.append(v)
                    else:
                        new = join_state(old, st)
                        visits[v] += 1
                        if visits[v] > 6:
                            new = ([TOP if i != 10 else FP for i in range(11)], {})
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

    def _block_starts(self):
        bs = getattr(self, '_bs', None)
        if bs is None:
            bs = self._bs = set(self.im.blocks)
        return bs

    def run(self):
        im = self.im
        pending = [im.entry] + sorted(self.released)
        args = {f: [TOP] * 5 for f in self.released}
        args[im.entry] = [TOP] * 5
        done = {}
        while pending:
            f = pending.pop()
            a = args.get(f)
            if a is None:
                continue
            if done.get(f) == a:
                continue
            done[f] = list(a)
            calls = self.analyze(f, a)
            if f not in self.released and f != im.entry:
                old_ret = self.returns.get(f, 'unknown')
                new_ret = self.last_return if old_ret == 'unknown' else join(old_ret, self.last_return)
                if new_ret != old_ret:
                    self.returns[f] = new_ret
                    for u in self.return_users[f]:
                        done.pop(u, None)
                        pending.append(u)
            for pc, callee, cargs in calls:
                self.reached_calls[callee].add(pc)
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
        # Every site open before this analysis: still bound-only, or excluded
        # by an earlier run of it.
        if r['disposition'] in ('relocated_closure_target_bound', 'relocated_closure_constant_unreachable'):
            open_by[r['sample']].append(r['slot'])
    programs = {l.split('\t')[0]: l.split('\t')[2] for l in open(X / 'programs.tsv')}
    report, total = {}, collections.Counter()
    for name in sorted(open_by):
        cert = json.loads((out / (name + '.json')).read_text())
        a = IPCP(name, set(cert['released_slots']))
        reached = a.run()
        excluded = sorted(s for s in open_by[name] if s not in reached)
        why = {}
        for site in excluded:
            # Reached slots that precede the unreached region around the site,
            # with the constants that decided each such branch.
            seen, todo, edges = {site}, [site], []
            while todo and len(seen) < 20000:
                u = todo.pop()
                for p in a.im.pred.get(u, ()):
                    if p in reached:
                        edges.append(dict(branch=p, toward=u, decided=sorted([list(x) for x in a.decided.get(p, ())])))
                    elif p not in seen:
                        seen.add(p)
                        todo.append(p)
            callers = [c for c in a.callers.get(site, [])]
            why[str(site)] = dict(pruned_edges=edges[:12], unreached_region=len(seen))
        # Falsification: every slot any recorded run executed must be reached.
        executed = set()
        for path in glob.glob(str(X / 'out' / name / '*' / 'covered.bin')):
            executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
        missed = sorted(p for p in executed if p in a.im.starts and p not in reached)[:20]
        report[name] = dict(open=len(open_by[name]), excluded=excluded, why=why, executed=len(executed), executed_not_reached=missed)
        total['open'] += len(open_by[name])
        total['excluded'] += len(excluded)
        total['programs_with_violation'] += bool(missed)
        print(name, len(open_by[name]), len(excluded), 'violations', len(missed), flush=True)
    (out / 'ipcp.json').write_text(json.dumps(dict(totals=dict(total), programs=report), indent=1) + '\n')
    print(json.dumps(dict(total)))
