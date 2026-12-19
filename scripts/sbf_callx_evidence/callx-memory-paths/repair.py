"""Route repair: feasibility-aware symbolic search for CALLX routes.

Earlier route searches proposed root-to-site paths whose CALLX target the
path itself determines, but most of them failed the independent checker:
their branch decisions contradict each other. This module re-executes such a
candidate symbolically from its root (every register except r10 and all
memory unknown, as in the native callx-route replay), finds the first branch
whose recorded direction makes the path condition unsatisfiable, and from
the state just before it searches for a feasible continuation to the site:
depth-first, nearer successor first (stack-aware distance), with an
incremental z3 check at every branch on unknown data. A continuation counts
only when the CALLX target register at the site holds a value the path
determines (no unknown input). Stores through unknown pointers forget all
tracked memory, like the native replay. Results are candidates in the
guided-round format; checking.py and certify_memory.py decide."""
import collections, json, os, sys, time
from pathlib import Path
import z3

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'callx-synthetic-exec' / 'concolic'))
import sbfsym  # noqa: E402
import steer  # noqa: E402

MASK = (1 << 64) - 1
hosts = sbfsym.hosts


def sx32(v):
    return sbfsym.sx32(v)


HEAP_FRESH = os.environ.get('HEAP_FRESH') == '1'
SLICED = os.environ.get('SLICED_SOLVER') == '1'


class SlicedSolver:
    """Path-condition solver for the route searches: one incremental z3 solver
    plus a cached model. A model of the path condition stays a model after a pop,
    and after adding a constraint it satisfies; a query whose new constraints the
    cached model satisfies is satisfiable without calling the solver. Otherwise
    the solver decides it and, when satisfiable, supplies the next model. Answers
    equal the plain solver's (an unknown answer counts as satisfiable, as before)."""

    def __init__(self, timeout=4000):
        self.s = z3.SolverFor('QF_BV')
        self.s.set('timeout', timeout)
        self.items, self.marks, self.checked = [], [], 0
        self.model = None
        self.queries = self.solved = 0

    def set(self, *a, **k):
        self.s.set(*a, **k)

    def push(self):
        self.s.push()
        self.marks.append(len(self.items))

    def pop(self):
        self.s.pop()
        n = self.marks.pop()
        del self.items[n:]
        self.checked = min(self.checked, n)

    def add(self, *cs):
        for c in cs:
            self.s.add(c)
            self.items.append(c)

    def check(self):
        self.queries += 1
        new = self.items[self.checked:]
        if not new:
            return z3.sat
        if self.model is not None and all(z3.is_true(self.model.eval(c, model_completion=True)) for c in new):
            self.checked = len(self.items)
            return z3.sat
        self.solved += 1
        r = self.s.check()
        if r == z3.sat:
            self.model = self.s.model()
        if r != z3.unsat:
            self.checked = len(self.items)
        return r


def new_solver(timeout=4000):
    if SLICED:
        return SlicedSolver(timeout)
    s = z3.SolverFor('QF_BV')
    s.set('timeout', timeout)
    return s


class State:
    __slots__ = ('regs', 'mem', 'frames', 'stack', 'path', 'fresh')

    def __init__(self, regs, mem, frames, stack, path, fresh):
        self.regs, self.mem, self.frames, self.stack, self.path, self.fresh = regs, mem, frames, stack, path, fresh

    def copy(self):
        return State(list(self.regs), dict(self.mem), [list(f) for f in self.frames], self.stack, list(self.path), self.fresh)


class Exec:
    """Symbolic SBF execution over a fixed image. A value is an int (fixed by
    the path) or a 64-bit z3 term over unknown initial state."""

    def __init__(self, name):
        self.im = im = sbfsym.entry.Image(name)
        self.v3 = im.v == 3
        self.step_frame = 0x1000 if self.v3 else 0x2000
        self.counter = 0

    def fresh(self, tag):
        self.counter += 1
        return z3.BitVec('%s_%d' % (tag, self.counter), 64)

    def start(self, root):
        regs = [None] * 11
        for k in range(10):
            regs[k] = self.fresh('r%d' % k)
        regs[10] = 0x200100000
        mem = {}
        if HEAP_FRESH:
            # The route takes the allocator's "cursor is zero" edge: the native
            # replay binds the unknown cursor word to 0 on that equality edge,
            # so later heap addresses are fixed by the route.
            for i in range(8):
                mem[0x300000000 + i] = 0
        return State(regs, mem, [], None, [], 0)

    # memory: address -> (value, width) entries are kept per byte as ints or
    # (term, byte index) pairs
    def read(self, st, addr, n):
        im = self.im
        if isinstance(addr, int):
            ro = im.ro(addr, n)
            if ro is not None:
                return ro
            parts = [st.mem.get(addr + i) for i in range(n)]
            if all(isinstance(p, int) for p in parts):
                return sum(p << (8 * i) for i, p in enumerate(parts))
            if all(p is None for p in parts):
                v = self.fresh('m')
                for i in range(n):
                    st.mem[addr + i] = (v, i)
                return v if n == 8 else z3.Extract(8 * n - 1, 0, v)
            bs = []
            for i in range(n - 1, -1, -1):
                p = parts[i]
                if p is None:
                    v = self.fresh('m')
                    st.mem[addr + i] = (v, 0)
                    bs.append(z3.Extract(7, 0, v))
                elif isinstance(p, int):
                    bs.append(z3.BitVecVal(p, 8))
                else:
                    bs.append(z3.Extract(8 * p[1] + 7, 8 * p[1], p[0]))
            return bs[0] if n == 1 else z3.Concat(*bs)
        v = self.fresh('u')
        return v if n == 8 else z3.Extract(8 * n - 1, 0, v)

    def write(self, st, addr, value, n):
        if not isinstance(addr, int):
            st.mem.clear()            # an unknown pointer may write anywhere
            return
        if isinstance(value, int):
            for i in range(n):
                st.mem[addr + i] = (value >> (8 * i)) & 0xff
        else:
            v = value if value.size() == 64 else z3.ZeroExt(64 - value.size(), value)
            for i in range(n):
                st.mem[addr + i] = (v, i)

    @staticmethod
    def zext(x, n):
        return x if not isinstance(x, z3.BitVecRef) or x.size() == 64 else z3.ZeroExt(64 - x.size(), x)

    def alu(self, kind, form, w, a, b, imm_ext):
        """Result of an ALU instruction; ints when both operands are ints."""
        if kind == 'Mov':
            if isinstance(b, int):
                return b & ((1 << w) - 1) if w == 32 else b
            return b if w == 64 else z3.ZeroExt(32, z3.Extract(31, 0, b))
        if isinstance(a, int) and (b is None or isinstance(b, int)):
            m = (1 << w) - 1
            x, y = a & m, (b & m) if b is not None else 0
            if kind == 'Add': r = (x + y) & m
            elif kind == 'Sub': r = (x - y) & m
            elif kind == 'Mul': r = (x * y) & m
            elif kind == 'UDiv': r = x // y if y else None
            elif kind == 'URem': r = x % y if y else None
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
                return None
            if r is None:
                return None
            if w == 32:
                r = sx32(r) if kind in ('Add', 'Sub', 'Mul') else r
            return r
        A = a if not isinstance(a, int) else z3.BitVecVal(a, 64)
        B = None if b is None else (b if not isinstance(b, int) else z3.BitVecVal(b & MASK, 64))
        if w == 32:
            A = z3.Extract(31, 0, A)
            B = z3.Extract(31, 0, B) if B is not None else None
        mk = w - 1
        if kind == 'Add': x = A + B
        elif kind == 'Sub': x = A - B
        elif kind == 'Mul': x = A * B
        elif kind == 'UDiv': x = z3.UDiv(A, B)
        elif kind == 'URem': x = z3.URem(A, B)
        elif kind == 'Or': x = A | B
        elif kind == 'And': x = A & B
        elif kind == 'Xor': x = A ^ B
        elif kind == 'LSh': x = A << (B & mk)
        elif kind == 'RSh': x = z3.LShR(A, B & mk)
        elif kind == 'ARSh': x = A >> (B & mk)
        elif kind == 'Neg': x = -A
        else:
            return None
        if w == 32:
            x = z3.SignExt(32, x) if kind in ('Add', 'Sub', 'Mul') else z3.ZeroExt(32, x)
        return x

    def condition(self, kind, w, a, b):
        if isinstance(a, int) and isinstance(b, int):
            m = (1 << w) - 1
            x, y = a & m, b & m
            sx = x - (1 << w) if x >> (w - 1) else x
            sy = y - (1 << w) if y >> (w - 1) else y
            return {'Eq': x == y, 'Ne': x != y, 'UGt': x > y, 'UGe': x >= y, 'ULt': x < y, 'ULe': x <= y,
                    'SGt': sx > sy, 'SGe': sx >= sy, 'SLt': sx < sy, 'SLe': sx <= sy, 'Set': (x & y) != 0}[kind]
        A = a if not isinstance(a, int) else z3.BitVecVal(a, 64)
        B = b if not isinstance(b, int) else z3.BitVecVal(b & MASK, 64)
        if w == 32:
            A, B = z3.Extract(31, 0, A), z3.Extract(31, 0, B)
        return {'Eq': lambda: A == B, 'Ne': lambda: A != B, 'UGt': lambda: z3.UGT(A, B), 'UGe': lambda: z3.UGE(A, B),
                'ULt': lambda: z3.ULT(A, B), 'ULe': lambda: z3.ULE(A, B), 'SGt': lambda: A > B, 'SGe': lambda: A >= B,
                'SLt': lambda: A < B, 'SLe': lambda: A <= B, 'Set': lambda: (A & B) != 0}[kind]()

    def step(self, st, pc):
        """Execute pc. Returns ('next', pc'), ('branch', cond, taken_pc, other_pc),
        ('callx', target or None) or ('stop', reason)."""
        im = self.im
        op, d, s, off, imm = im.ins[pc]
        name, kind, form, w, eff = im.op[op]
        regs = st.regs
        st.path.append(pc)
        nxt = pc + (2 if op == 0x18 else 1)
        if op == 0x18:
            regs[d] = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)
            return ('next', nxt)
        if kind == 'Load':
            n = w // 8
            base = regs[s]
            addr = (base + off) & MASK if isinstance(base, int) else None
            v = self.read(st, addr, n)
            regs[d] = self.zext(v, n) if not isinstance(v, int) else v
            return ('next', nxt)
        if kind == 'Store':
            n = w // 8
            base = regs[d]
            addr = (base + off) & MASK if isinstance(base, int) else None
            if form == 'StoreImm':
                val = sx32(imm) & ((1 << w) - 1)
            else:
                val = regs[s]
                if isinstance(val, int):
                    val &= (1 << w) - 1
            self.write(st, addr, val, n)
            return ('next', nxt)
        if form in ('BranchImm', 'BranchReg'):
            a = regs[d]
            b = regs[s] if form == 'BranchReg' else sx32(imm)
            c = self.condition(kind, w, a, b)
            return ('branch', c, pc + 1 + off, pc + 1)
        if kind == 'Jump':
            return ('next', pc + 1 + off)
        if kind == 'Call':
            if pc in im.calls:
                st.frames.append(regs[6:10] + [regs[10]])
                st.stack = (pc + 1, st.stack)
                regs[10] = regs[10] + self.step_frame
                return ('next', im.calls[pc])
            nm = hosts.get(imm & 0xffffffff)
            if nm in ('abort', 'sol_panic_'):
                return ('stop', 'abort')
            if nm in ('sol_memcpy_', 'sol_memmove_', 'sol_memset_'):
                n = regs[3]
                if not isinstance(n, int) or n > 1 << 16:
                    st.mem.clear()
                elif nm == 'sol_memset_':
                    c = regs[2]
                    for i in range(n):
                        self.write(st, (regs[1] + i) & MASK if isinstance(regs[1], int) else None,
                                   c & 0xff if isinstance(c, int) else z3.Extract(7, 0, c), 1)
                else:
                    src = regs[2]
                    if isinstance(src, int) and isinstance(regs[1], int):
                        parts = [st.mem.get(src + i) if im.ro(src + i, 1) is None else im.ro(src + i, 1) for i in range(n)]
                        for i, p in enumerate(parts):
                            if p is None:
                                st.mem.pop(regs[1] + i, None)
                            else:
                                st.mem[regs[1] + i] = p
                    else:
                        st.mem.clear()
            elif nm not in ('sol_log_', 'sol_log_64_', 'sol_log_compute_units_', 'sol_log_pubkey', 'sol_log_data'):
                st.mem.clear()          # outputs we do not model
            regs[0] = self.fresh('ret')
            for k in range(1, 6):
                regs[k] = self.fresh('clob')
            return ('next', nxt)
        if kind == 'CallX':
            reg = d if self.v3 else (imm & 0xf)
            t = regs[reg]
            if not isinstance(t, int) or im.slot(t) is None:
                return ('callx', None)
            st.frames.append(regs[6:10] + [regs[10]])
            st.stack = (pc + 1, st.stack)
            regs[10] = regs[10] + self.step_frame
            return ('callx', im.slot(t))
        if kind == 'Exit':
            if not st.frames:
                return ('stop', 'root returned')
            saved = st.frames.pop()
            regs[6:10] = saved[:4]
            regs[10] = saved[4]
            ret_to = st.stack[0]
            st.stack = st.stack[1]
            for k in range(1, 6):
                regs[k] = self.fresh('clob')
            return ('next', ret_to)
        # ALU
        a = regs[d]
        if form == 'DstSrc':
            b = regs[s]
        elif form == 'DstImm':
            b = sx32(imm)
        else:
            b = None
        if kind in ('EndianLE', 'EndianBE'):
            width = imm
            if isinstance(a, int):
                x = a & ((1 << width) - 1)
                if kind == 'EndianBE':
                    x = int.from_bytes(x.to_bytes(width // 8, 'little'), 'big')
                regs[d] = x
            else:
                x = z3.Extract(width - 1, 0, a)
                if kind == 'EndianBE' and width > 8:
                    x = z3.Concat(*[z3.Extract(8 * i + 7, 8 * i, x) for i in range(width // 8)])
                regs[d] = z3.ZeroExt(64 - width, x) if width < 64 else x
            return ('next', nxt)
        r = self.alu(kind, form, w, a, b, None)
        if r is None:
            return ('stop', 'fault or unsupported')
        regs[d] = r
        return ('next', nxt)


def replay_prefix(ex, cand, solver):
    """Follow a candidate path; return (state, index, reason) for the first
    step that cannot follow it: a branch whose recorded direction is
    infeasible, a CALLX with an undetermined target, or a stop. The state is
    the one before that step (branches, undetermined CALLX and stops do not
    change registers or memory), and the solver holds the feasible prefix."""
    path = cand['path']
    st = ex.start(path[0])
    for i, pc in enumerate(path):
        r = ex.step(st, pc)
        nxt = path[i + 1] if i + 1 < len(path) else None
        if r[0] == 'branch':
            c, taken_pc, fall = r[1], r[2], r[3]
            if nxt is None:
                return st, None, 'ended at branch'
            want = nxt == taken_pc
            if isinstance(c, bool):
                if c != want:
                    st.path.pop()
                    return st, i, 'concrete contradiction'
                continue
            solver.push()
            solver.add(c if want else z3.Not(c))
            if solver.check() == z3.unsat:
                solver.pop()
                st.path.pop()
                return st, i, 'unsat'
        elif r[0] == 'callx' and r[1] is None and nxt is not None:
            st.path.pop()
            return st, i, 'unknown callx target'
        elif r[0] == 'stop':
            st.path.pop()
            return st, i, r[1]
    return st, None, 'feasible'


def search(ex, st, start_pc, site, D, solver, budget):
    """Depth-first search from (st, start_pc) toward site, nearer successor
    first, with an incremental feasibility check at every branch on unknown
    data. Returns (path, steps): a path reaching the site with a determined
    CALLX target, or None."""
    sys.setrecursionlimit(100000)
    t0 = time.time()
    count = [0]

    def out_of_budget(st):
        return count[0] > budget['steps'] or time.time() - t0 > budget['seconds'] or len(st.path) > budget['length']

    def go(st, pc):
        pushes = 0
        try:
            while True:
                count[0] += 1
                if out_of_budget(st):
                    return None
                if pc == site:
                    im = ex.im
                    op, d, s_, off, imm = im.ins[pc]
                    reg = d if ex.v3 else (imm & 0xf)
                    t = st.regs[reg]
                    if isinstance(t, int) and im.slot(t) is not None:
                        return st.path + [pc]
                    return None
                r = ex.step(st, pc)
                if r[0] == 'next':
                    pc = r[1]
                    continue
                if r[0] == 'callx':
                    if r[1] is None:
                        return None
                    pc = r[1]
                    continue
                if r[0] == 'stop':
                    return None
                c, taken_pc, fall = r[1], r[2], r[3]
                if isinstance(c, bool):
                    pc = taken_pc if c else fall
                    continue
                order = sorted([(taken_pc, c), (fall, z3.Not(c))], key=lambda x: D.at(x[0], st.stack))
                feas = []
                for p2, cc in order:
                    if D.at(p2, st.stack) >= steer.INF:
                        continue
                    solver.push()
                    solver.add(cc)
                    ok = solver.check() != z3.unsat
                    solver.pop()
                    if ok:
                        feas.append((p2, cc))
                if not feas:
                    return None
                if len(feas) == 1:
                    solver.push()
                    solver.add(feas[0][1])
                    pushes += 1
                    pc = feas[0][0]
                    continue
                alt = st.copy()
                solver.push()
                solver.add(feas[0][1])
                res = go(st, feas[0][0])
                solver.pop()
                if res is not None or out_of_budget(alt):
                    return res
                solver.push()
                solver.add(feas[1][1])
                res = go(alt, feas[1][0])
                solver.pop()
                return res
        finally:
            for _ in range(pushes):
                solver.pop()

    return go(st, start_pc), count[0]


def route_distance(im, site):
    """Distance to the site for route search: intra-procedural edges, direct
    calls, and for an entry no instruction falls or calls into, every CALLX
    site and every LDDW that materializes it (a route enters it by dispatch)."""
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)
    mats = collections.defaultdict(list)
    for pc, ts in steer.releases(im).items():
        for t in ts:
            mats[t].append(pc)
    callx = [pc for pc in im.starts if im.op[im.ins[pc][0]][1] == 'CallX']
    d0 = {site: 0}
    todo = collections.deque([site])
    while todo:
        u = todo.popleft()
        preds = list(im.pred.get(u, ())) + callers.get(u, [])
        if not im.pred.get(u) and not callers.get(u):
            preds += mats.get(u, []) + callx
        for p in preds:
            if p not in d0:
                d0[p] = d0[u] + 1
                todo.append(p)
    D = steer.Distance.__new__(steer.Distance)
    D.im, D.d0, D.dx, D.memo = im, d0, steer.exit_distance(im), {}
    return D


def branch_points(ex, cand):
    """Replay a candidate and record, at every branch on unknown data, the
    state before it and the path condition so far; also where the candidate
    first becomes impossible."""
    path = cand['path']
    st = ex.start(path[0])
    conds, points = [], []
    solver = z3.SolverFor('QF_BV')
    solver.set('timeout', 4000)
    for i, pc in enumerate(path):
        before = None
        op = ex.im.ins[pc][0]
        if ex.im.op[op][2] in ('BranchImm', 'BranchReg'):
            before = st.copy()
        r = ex.step(st, pc)
        nxt = path[i + 1] if i + 1 < len(path) else None
        if r[0] == 'branch':
            c, taken_pc, fall = r[1], r[2], r[3]
            if nxt is None:
                return points, None, 'ended at branch'
            want = nxt == taken_pc
            if isinstance(c, bool):
                if c != want:
                    return points, (i, before, list(conds)), 'concrete contradiction'
                continue
            points.append((i, before, list(conds)))
            cc = c if want else z3.Not(c)
            solver.push()
            solver.add(cc)
            if solver.check() == z3.unsat:
                return points[:-1], (i, before, list(conds)), 'unsat'
            conds.append(cc)
        elif r[0] == 'callx' and r[1] is None and nxt is not None:
            st.path.pop()
            return points, (i, st, list(conds)), 'unknown callx target'
        elif r[0] == 'stop':
            st.path.pop()
            return points, (i, st, list(conds)), r[1]
    return points, None, 'feasible'


def repair_site(ex, site, cands, budget, limit=16, backoff=4, site_seconds=300):
    """Try rejected candidates of one site, shortest first: search from the
    point where each first becomes impossible, then from up to `backoff`
    earlier branch points on unknown data. Returns the first route found."""
    D = route_distance(ex.im, site)
    tries = []
    t_site = time.time()
    for cand in sorted(cands, key=lambda c: len(c['path']))[:limit]:
        if time.time() - t_site > site_seconds:
            break
        points, div, why = branch_points(ex, cand)
        if div is None:
            tries.append(dict(root=cand['path'][0], outcome=why))
            continue
        starts = [div] + list(reversed(points))[:backoff]
        for k, (i, st, conds) in enumerate(starts):
            if time.time() - t_site > site_seconds:
                break
            solver = z3.SolverFor('QF_BV')
            solver.set('timeout', 4000)
            for c in conds:
                solver.add(c)
            path, steps = search(ex, st.copy(), cand['path'][i], site, D, solver, budget)
            tries.append(dict(root=cand['path'][0], start=i, backoff=k, reason=why, steps=steps, found=path is not None))
            if path is not None:
                im = ex.im
                op, d, s_, off, imm = im.ins[site]
                reg = d if ex.v3 else (imm & 0xf)
                st2 = ex.start(path[0])
                for pc in path[:-1]:
                    ex.step(st2, pc)
                return dict(site=site, target=im.slot(st2.regs[reg]), path=path, root=path[0],
                            source='repair:' + cand.get('source', '')), tries
    return None, tries


def owner_index(im):
    import bisect
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()) |
                    {pc for pc in im.starts if not im.pred.get(pc)})
    return lambda pc: starts[bisect.bisect_right(starts, pc) - 1]


def fresh_site(ex, site, bound, budget, roots_per_site=4, max_distance=1500):
    """Search from the LDDWs that materialize a possible target of the site
    (a code address or a vtable holding one), nearest first."""
    im = ex.im
    D = route_distance(im, site)
    rel = steer.releases(im)
    mats = [pc for pc, ts in rel.items() if ts & bound]
    # The function that materializes a fat pointer often returns it to its
    # caller, which dispatches: root also at the block of each call into it,
    # one and two callers up, so the out-pointer setup is on the route.
    owners = owner_index(im)
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)
    cand = set(mats)
    frontier = {owners(pc) for pc in mats}
    for _ in range(2):
        nxt = set()
        for f in frontier:
            for c in callers.get(f, []):
                cand.add(im.block(c))
                nxt.add(owners(c))
        frontier = nxt
    roots = sorted((D.d0[pc], pc) for pc in cand if pc in D.d0 and D.d0[pc] <= max_distance)
    tries = []
    for dist, root in roots[:roots_per_site]:
        solver = z3.SolverFor('QF_BV')
        solver.set('timeout', 4000)
        st = ex.start(root)
        path, steps = search(ex, st, root, site, D, solver, budget)
        tries.append(dict(root=root, distance=dist, steps=steps, found=path is not None))
        if path is not None:
            op, d, s_, off, imm = im.ins[site]
            reg = d if ex.v3 else (imm & 0xf)
            st2 = ex.start(path[0])
            for pc in path[:-1]:
                ex.step(st2, pc)
            return dict(site=site, target=im.slot(st2.regs[reg]), path=path, root=root, source='fresh'), tries
    return None, tries


if __name__ == '__main__' and sys.argv[1] == '--fresh':
    E = HERE
    out = E / sys.argv[2]
    names = sys.argv[3:]
    out.mkdir(exist_ok=True)
    rows = [json.loads(l) for l in open(E / 'final/confirmed.jsonl')]
    by = collections.defaultdict(list)
    for r in rows:
        if r['disposition'] == 'relocated_closure_target_bound':
            by[r['sample']].append(r)
    budget = dict(steps=15000, seconds=15, length=20000)
    for n in sorted(by):
        if names and n not in names:
            continue
        dest = out / (n + '.json')
        if dest.exists():
            continue
        ex = Exec(n)
        cert = json.loads((E / 'relocated/out7' / (n + '.json')).read_text())
        released = set(cert['released_slots'])
        cands_out, log = [], {}
        for r in sorted(by[n], key=lambda r: r['slot']):
            b = r['relocated_target_bound']
            bound = set(b['targets']) if b.get('bound') == 'vtable_slot' else released
            t0 = time.time()
            got, tries = fresh_site(ex, r['slot'], bound, budget)
            log[str(r['slot'])] = dict(tries=tries, seconds=round(time.time() - t0, 1), found=got is not None)
            if got:
                cands_out.append(got)
        dest.write_text(json.dumps(dict(sample=n, candidates=cands_out, stats=[log], scheduled=sorted(r['slot'] for r in by[n])), indent=1) + '\n')
        print(n, len(by[n]), len(cands_out), flush=True)
    sys.exit(0)


if __name__ == '__main__':
    import glob
    E = HERE
    out = E / sys.argv[1]
    names = sys.argv[2:]
    out.mkdir(exist_ok=True)
    rows = {(json.loads(l)['sample'], json.loads(l)['slot']): json.loads(l)['disposition'] for l in open(E / 'final/confirmed.jsonl')}
    groups = ['guided', 'guided2', 'guided3', 'guided4', 'guided5', 'guided6', 'guided7', 'guided8', 'guided9',
              'guided10', 'guided11', 'guided12', 'guided13', 'numeric', 'revisit']
    by = collections.defaultdict(lambda: collections.defaultdict(list))
    for g in groups:
        for f in glob.glob(str(E / g / '*.json')):
            try:
                d = json.load(open(f))
            except ValueError:
                continue
            n = d.get('sample') or Path(f).stem
            for c in d.get('candidates', []):
                if rows.get((n, c['site'])) == 'relocated_closure_target_bound':
                    by[n][c['site']].append(c)
    budget = dict(steps=40000, seconds=60, length=20000)
    for n in sorted(by):
        if names and n not in names:
            continue
        ex = Exec(n)
        cands_out, log = [], {}
        for site, cands in sorted(by[n].items()):
            t0 = time.time()
            got, tries = repair_site(ex, site, cands, budget)
            log[str(site)] = dict(tries=tries, seconds=round(time.time() - t0, 1), found=got is not None)
            if got:
                cands_out.append(got)
        (out / (n + '.json')).write_text(json.dumps(dict(sample=n, candidates=cands_out, stats=[log], scheduled=sorted(by[n])), indent=1) + '\n')
        print(n, len(by[n]), len(cands_out), flush=True)
