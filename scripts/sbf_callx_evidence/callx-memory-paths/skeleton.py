"""Trace-skeleton routes for bound-only CALLX sites.

A still-open site whose function (or a caller of it) ran in a recorded
execution is usually one untaken branch away from it. Earlier projection
rounds started a route mid-trace and seeded it with the scratch words the
trace had observed; the formatter, writer and heap objects a formatting site
needs were mostly not among them. Here a route starts at the entry of an
ancestor frame on the trace's call stack, with every register except r10 and
all memory unknown (as the native callx-route replay does), and follows the
trace's own path from there symbolically, so the route itself recomputes the
objects it needs:

- the path is replayed exactly; a branch on unknown data takes the trace's
  direction as a route condition, a branch on known data must agree;
- a call whose target the route determines is entered, as in the trace; a
  CALLX whose target the route does not determine is passed over as a normal
  return, which forgets all scratch memory (as the native replay does);
- at the first heap allocation the route takes the allocator's "heap
  position is zero" branch, which the native replay binds to zero, so heap
  addresses are fixed by the route instead of being unknown;
- at the frontier branch (frontier.json) the route takes the untaken
  direction and searches the short remainder to the site with the repair
  engine (depth-first, z3-checked, nearer successor first).

A candidate counts only if the CALLX register holds a code address the route
determines. Candidates use the guided-round format; checking.py and
certify_memory.py decide. Usage: skeleton.py <out-dir> [programs...]"""
import bisect, collections, json, os, struct, sys, time
from pathlib import Path
import z3

HERE = Path(__file__).resolve().parent
X = HERE.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE / 'relocated'))
import repair  # noqa: E402
import steer  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402

HEAP_CURSOR = 0x300000000
FRAME = 4096
MAX_OCCURRENCES = int(os.environ.get('SK_OCC', '4'))
MAX_ROOTS = int(os.environ.get('SK_ROOTS', '6'))
MAX_PREFIX = int(os.environ.get('SK_PREFIX', '60000'))
# Escape mode: the executor keeps unexposed route frames across passed-over
# callbacks and undetermined stores, as --assume-frame-discipline does.
ESCAPE = os.environ.get('SK_ESCAPE') == '1'
if ESCAPE:
    import oracle_probe  # noqa: E402


class Skel:
    def __init__(self, name):
        self.ex = (oracle_probe.Escape if ESCAPE else repair.Exec)(name)
        self.im = self.ex.im
        self.base_step = self.ex.step
        self.ex.step = self.step          # the suffix search uses the same stepping

    def forget(self, st, r10):
        if self.ex.v3:
            st.mem.clear()
            return
        for a in [a for a in st.mem if r10 - FRAME <= a < r10]:
            del st.mem[a]

    def step(self, st, pc):
        """repair.Exec.step plus the native replay's frame forgetting."""
        im = self.im
        kind = im.op[im.ins[pc][0]][1]
        if kind == 'Exit' and st.frames:
            self.forget(st, st.regs[10])
        r = self.base_step(st, pc)
        if (kind == 'Call' and pc in im.calls) or (kind == 'CallX' and r[0] == 'callx' and r[1] is not None):
            self.forget(st, st.regs[10])
        return r

    def pass_over(self, st, pc):
        """A CALLX with an undetermined target, passed over as a normal return."""
        if ESCAPE:
            self.base_step(st, pc)            # exposes what it is handed, keeps the rest
            return
        st.path.append(pc)
        st.mem.clear()
        st.regs[0] = self.ex.fresh('ret')
        for k in range(1, 6):
            st.regs[k] = self.ex.fresh('clob')

    def heap_cursor_symbol(self, st, reg):
        v = st.regs[reg]
        cell = st.mem.get(HEAP_CURSOR)
        return isinstance(v, z3.BitVecRef) and isinstance(cell, tuple) and cell[1] == 0 and z3.eq(cell[0], v)

    def replay(self, pcs, depth, start, end, solver):
        """Follow pcs[start:end] from the entry at pcs[start]. Returns the state
        before pcs[end] executes, or (None, reason)."""
        im, ex = self.im, self.ex
        st = ex.start(pcs[start])
        bound_heap = False
        k = start
        while k < end:
            pc, nxt = pcs[k], pcs[k + 1]
            op, d, s, off, imm = im.ins[pc]
            kind = im.op[op][1]
            if kind == 'CallX':
                reg = d if ex.v3 else (imm & 0xf)
                t = st.regs[reg]
                if not isinstance(t, int) or im.slot(t) is None:
                    # pass over: continue at the row where this call returns
                    j = k + 1
                    while j < len(pcs) and not (pcs[j] == pc + 1 and depth[j] == depth[k]):
                        j += 1
                    if j >= end + 1 or j >= len(pcs):
                        return None, 'callback does not return before the frontier'
                    self.pass_over(st, pc)
                    k = j
                    continue
            r = self.step(st, pc)
            if r[0] == 'next':
                if r[1] != nxt:
                    return None, 'path differs at %d' % pc
                k += 1
                continue
            if r[0] == 'callx':
                if r[1] != nxt:
                    return None, 'dispatch differs at %d' % pc
                k += 1
                continue
            if r[0] == 'stop':
                return None, 'stop %s at %d' % (r[1], pc)
            c, taken, fall = r[1], r[2], r[3]
            if taken == fall:
                k += 1
                continue
            if not bound_heap and not isinstance(c, bool) and self.heap_cursor_symbol(st, d) \
                    and kind in ('Eq', 'Ne') and form_imm(im, pc) == 0:
                # first allocation: take "position is zero" and rejoin the trace
                zero = taken if kind == 'Eq' else fall
                bound_heap = True
                if zero != nxt:
                    solver.add(c if zero == taken else z3.Not(c))
                    st.regs[d] = 0
                    j = self.rejoin(st, zero, pcs, depth, k, end, solver)
                    if j is None:
                        return None, 'heap binding does not rejoin at %d' % pc
                    k = j
                    continue
                st.regs[d] = 0
            if isinstance(c, bool):
                if (taken if c else fall) != nxt:
                    return None, 'branch decided against the trace at %d' % pc
            else:
                solver.add(c if nxt == taken else z3.Not(c))
                if kind == 'Eq' and nxt == taken and isinstance(st.regs[d], z3.BitVecRef):
                    pass
            k += 1
        return st, None

    def rejoin(self, st, pc, pcs, depth, k, end, solver):
        """Run from pc (decided branches only) until a slot the trace reaches
        next at the same depth; return that row index."""
        upcoming = {}
        for j in range(k + 1, min(end + 1, k + 400)):
            if depth[j] == depth[k] and pcs[j] not in upcoming:
                upcoming[pcs[j]] = j
        for _ in range(200):
            if pc in upcoming:
                return upcoming[pc]
            r = self.step(st, pc)
            if r[0] in ('next', 'callx'):
                if r[1] is None:
                    return None
                pc = r[1]
                continue
            if r[0] == 'stop':
                return None
            c, taken, fall = r[1], r[2], r[3]
            if not isinstance(c, bool):
                return None
            pc = taken if c else fall
        return None


def form_imm(im, pc):
    op, d, s, off, imm = im.ins[pc]
    return imm if im.op[op][2] == 'BranchImm' else None


def call_depths(im, pcs):
    depth, dd = [0] * len(pcs), 0
    stack = []
    for i, pc in enumerate(pcs):
        depth[i] = dd
        if i + 1 < len(pcs) and pc in im.starts:
            kind = im.op[im.ins[pc][0]][1]
            if (kind == 'Call' and pc in im.calls) or (kind == 'CallX' and pcs[i + 1] != pc + 1):
                stack.append(i)
                dd += 1
            elif kind == 'Exit' and stack:
                stack.pop()
                dd -= 1
    return depth


def ancestors(im, pcs, depth, i):
    """Entry rows of the frames active at row i, innermost first."""
    out, want = [], depth[i]
    j = i
    while j >= 0 and want >= 0:
        # the frame at depth `want` was entered at the first row after the last
        # row with a smaller depth
        while j > 0 and depth[j - 1] >= want:
            j -= 1
        out.append(j)
        want -= 1
        j -= 1
    return out


def run(name, out):
    E = HERE
    rows = [json.loads(l) for l in open(E / 'final/confirmed.jsonl')]
    open_sites = {r['slot']: r for r in rows if r['sample'] == name and r['disposition'] == 'relocated_closure_target_bound'}
    if not open_sites:
        return dict(sample=name, candidates=[], stats=[], scheduled=[])
    frontier = json.load(open(E / 'relocated/out7/frontier.json'))['sites'].get(name, {})
    sk = Skel(name)
    im = sk.im
    wanted = collections.defaultdict(list)     # frontier branch pc -> [(site, toward)]
    for s in open_sites:
        for e in (frontier.get(str(s)) or {}).get('edges', []):
            if e['kind'] == 'branch':
                wanted[e['at']].append((s, e['to']))
    traces = sorted(traces_for(name, X, E))
    found, log = {}, collections.defaultdict(list)
    occ = collections.Counter()
    t_start = time.time()
    for tr in traces:
        if len(found) == len(open_sites) or time.time() - t_start > float(os.environ.get('SK_SECONDS', '1800')):
            break
        data = Path(tr).read_bytes()
        pcs = [struct.unpack_from('<Q', data, o + 88)[0] for o in range(0, len(data) - 95, 96)]
        if not pcs or any(p not in im.starts for p in pcs[:1]):
            continue
        depth = None
        for i in range(len(pcs) - 1):
            at = pcs[i]
            if at not in wanted:
                continue
            if time.time() - t_start > float(os.environ.get('SK_SECONDS', '1800')):
                break
            for s, toward in wanted[at]:
                if s in found or pcs[i + 1] == toward or occ[s] >= MAX_OCCURRENCES:
                    continue
                occ[s] += 1
                if depth is None:
                    depth = call_depths(im, pcs)
                for root_row in ancestors(im, pcs, depth, i)[:MAX_ROOTS]:
                    if i - root_row > MAX_PREFIX:
                        log[s].append(dict(root=pcs[root_row], result='prefix too long'))
                        break
                    solver = z3.SolverFor('QF_BV')
                    solver.set('timeout', 8000)
                    st, why = sk.replay(pcs, depth, root_row, i, solver)
                    if st is None:
                        log[s].append(dict(root=pcs[root_row], trace=Path(tr).name, row=i, result=why))
                        continue
                    if solver.check() == z3.unsat:
                        log[s].append(dict(root=pcs[root_row], result='prefix conditions unsatisfiable'))
                        continue
                    r = sk.step(st, at)
                    if r[0] != 'branch':
                        continue
                    c, taken, fall = r[1], r[2], r[3]
                    if isinstance(c, bool):
                        if (taken if c else fall) != toward:
                            log[s].append(dict(root=pcs[root_row], result='frontier decided by the route'))
                            continue
                    else:
                        solver.add(c if toward == taken else z3.Not(c))
                        if solver.check() == z3.unsat:
                            log[s].append(dict(root=pcs[root_row], result='frontier infeasible'))
                            continue
                    D = repair.route_distance(im, s)
                    path, steps = repair.search(sk.ex, st, toward, s, D, solver,
                                                dict(steps=60000, seconds=60, length=len(st.path) + 6000))
                    if path is None:
                        log[s].append(dict(root=pcs[root_row], result='no suffix', steps=steps))
                        continue
                    # recompute the target on a fresh replay of the full path
                    op, d, s_, off, imm = im.ins[s]
                    reg = d if sk.ex.v3 else (imm & 0xf)
                    found[s] = dict(site=s, path=path, root=path[0], source='skeleton:%s:%d' % (Path(tr).name, i),
                                    target=None)
                    log[s].append(dict(root=pcs[root_row], result='found', length=len(path)))
                    break
    # targets: replay each found path (the CALLX register at the site)
    cands = []
    for s, c in found.items():
        st = sk.ex.start(c['path'][0])
        ok = True
        for pc, nxt in zip(c['path'], c['path'][1:]):
            kind = im.op[im.ins[pc][0]][1]
            if kind == 'CallX':
                op, d, s_, off, imm = im.ins[pc]
                reg = d if sk.ex.v3 else (imm & 0xf)
                t = st.regs[reg]
                if (not isinstance(t, int) or im.slot(t) is None) and nxt == pc + 1:
                    sk.pass_over(st, pc)
                    continue
            r = sk.step(st, pc)
            if r[0] == 'stop':
                ok = False
                break
            if r[0] == 'branch' and r[2] != r[3]:
                cnd = r[1]
                if kind in ('Eq', 'Ne') and not isinstance(cnd, bool):
                    pass
        op, d, s_, off, imm = im.ins[s]
        reg = d if sk.ex.v3 else (imm & 0xf)
        t = st.regs[reg]
        if ok and isinstance(t, int) and im.slot(t) is not None:
            c['target'] = im.slot(t)
            cands.append(c)
    doc = dict(sample=name, candidates=cands, stats=[{str(k): v[:12] for k, v in log.items()}],
               scheduled=sorted(open_sites))
    (out / (name + '.json')).write_text(json.dumps(doc, indent=1) + '\n')
    return doc


if __name__ == '__main__':
    out = HERE / sys.argv[1]
    out.mkdir(exist_ok=True)
    names = sys.argv[2:]
    for n in names:
        if (out / (n + '.json')).exists():
            continue
        t0 = time.time()
        doc = run(n, out)
        print(n, len(doc['scheduled']), len(doc['candidates']), round(time.time() - t0), flush=True)
