"""Directed concolic search toward bound-only CALLX sites.

Seeds are realized fixtures and their traces. For each seed the trace is
replayed concolically (sbfsym); every symbolic branch whose untaken successor
is statically closer to an open site is a candidate. The recorded prefix,
sliced to the variables the negated condition shares with it, is solved by
z3; the model patches only those bytes of the fixture (account data or
instruction data of accounts the fixture constructs; keys, owners, lamports,
signers and executable flags are untouched, so a realized fixture stays
realizable). The patched fixture is replayed by the unmodified LiteSVM
replayer; a run that reaches new code becomes a seed in turn.

Hits here are proposals. verify.py replays each witness again and checks the
trace with the frozen worker before anything enters the ledger."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import argparse, collections, copy, hashlib, json, os, shutil, struct, subprocess, sys, time
from pathlib import Path
import z3

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import implicit  # noqa: E402
X = HERE.parent
MP = X.parent / 'callx-memory-paths'
REPLAYER = X / 'harness/target/release/sbf-explore'
ASSETS = Path(_SBF_ASSETS)
PROGRAMS = {l.split('\t')[0]: l.rstrip('\n').split('\t') for l in open(X / 'programs.tsv')}


def open_sites(name):
    out = set()
    for line in open(MP / 'final/confirmed.jsonl'):
        r = json.loads(line)
        if r['sample'] == name and r['disposition'] == 'relocated_closure_target_bound':
            out.add(r['slot'])
    return out


def releases(im):
    """LDDW slot -> code slots its immediate releases: a code address, or the
    methods of a vtable it points into (same rule as guided4.releases)."""
    N, base = len(im.ins), im.base
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            a = lo + o
            if not (base <= a < base + 8 * N):
                words.append((a, struct.unpack_from('<Q', data, o)[0]))
    words.sort()
    at = collections.defaultdict(list)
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
            methods.append(im.slot(words[j][1]))
            j += 1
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


INF = 10 ** 9


def direct_reach(im):
    """Slots reachable from the entrypoint by control flow and direct calls."""
    seen, todo = {im.entry}, [im.entry]
    while todo:
        u = todo.pop()
        nxt = list(im.after.get(u, ()))
        if u in im.calls:
            nxt.append(im.calls[u])
        for v in nxt:
            if v not in seen:
                seen.add(v)
                todo.append(v)
    return seen


def dispatch_roots(im, sites, reach):
    """For sites only dynamic dispatch reaches: the first slots on the way
    back from them (through intra-procedural edges, direct calls and the
    LDDWs that materialize a dispatched function) that plain control flow
    and direct calls reach from the entrypoint. Executing such a slot is the
    precondition for the dispatch."""
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)
    mats = collections.defaultdict(list)
    for pc, ts in releases(im).items():
        for t in ts:
            mats[t].append(pc)
    roots, seen = set(), set(x for x in sites if x not in reach)
    todo = list(seen)
    while todo:
        u = todo.pop()
        preds = list(im.pred.get(u, ())) + callers.get(u, [])
        if not im.pred.get(u) and not callers.get(u):
            preds += mats.get(u, [])
        for p in preds:
            if p in reach:
                roots.add(p)
            elif p not in seen:
                seen.add(p)
                todo.append(p)
    return roots


def static_distance(im, sites, dispatch=True):
    """Distance to an open site without returning from the current function:
    backward BFS from the sites over intra-procedural edges, direct calls
    (callee entry -> call site) and dispatch (an entry with no other
    predecessor -> the LDDWs that materialize it). Returns are handled
    per run by Distance, with the run's own call stack."""
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)
    mats = collections.defaultdict(list)
    for pc, ts in releases(im).items():
        for t in ts:
            mats[t].append(pc)
    dist = {s: 0 for s in sites}
    todo = collections.deque(sites)
    while todo:
        u = todo.popleft()
        preds = list(im.pred.get(u, ())) + callers.get(u, [])
        if dispatch and not im.pred.get(u) and not callers.get(u):
            preds += mats.get(u, [])
        for p in preds:
            if p not in dist:
                dist[p] = dist[u] + 1
                todo.append(p)
    return dist


def exit_distance(im):
    """Intra-procedural distance to the nearest exit (a call is one step)."""
    exits = [pc for pc in im.starts if im.op[im.ins[pc][0]][1] == 'Exit']
    dist = {e: 0 for e in exits}
    todo = collections.deque(exits)
    while todo:
        u = todo.popleft()
        for p in im.pred.get(u, ()):
            if p not in dist:
                dist[p] = dist[u] + 1
                todo.append(p)
    return dist


class Distance:
    """Distance of a slot to an open site given the live call stack: either
    reach a site without returning, or run to an exit and continue from the
    caller's return site, as the run's own stack dictates."""

    def __init__(self, im, sites, dispatch=True):
        self.im = im
        self.d0 = static_distance(im, sites, dispatch)
        self.dx = exit_distance(im)
        self.memo = {}

    def ret(self, node):
        """Best continuation after returning through the frames of node."""
        if node is None:
            return INF
        k = id(node)
        hit = self.memo.get(k)
        if hit is not None and hit[0] is node:
            return hit[1]
        rs, parent = node
        v = min(self.d0.get(rs, INF), self.dx.get(rs, INF) + 1 + self.ret(parent))
        self.memo[k] = (node, v)
        return v

    def at(self, pc, node):
        return min(self.d0.get(pc, INF), self.dx.get(pc, INF) + 1 + self.ret(node))

    def trace_best(self, R):
        """Smallest distance any step of a trace reached."""
        im, d0, dx = self.im, self.d0, self.dx
        rets = [INF]
        best = INF
        for pc in R[:, 11].tolist():
            v = d0.get(pc, INF)
            w = dx.get(pc, INF) + 1 + rets[-1]
            if w < v:
                v = w
            if v < best:
                best = v
            op = im.ins[pc][0]
            kind = im.op[op][1]
            if (kind == 'Call' and pc in im.calls) or kind == 'CallX':
                rs = pc + 1
                rets.append(min(d0.get(rs, INF), dx.get(rs, INF) + 1 + rets[-1]))
            elif kind == 'Exit' and len(rets) > 1:
                rets.pop()
        return best


vars_of = sbfsym.vars_of


def solve(conc, idx, timeout_ms, memo):
    """Solve the recorded prefix with branch idx negated. Variables not in
    the slice keep their recorded values. Stages free first only the
    instruction-data bytes the goal reads, then every variable the goal
    reads, then the whole slice; the rest stay pinned to their recorded
    values, which keeps the prefix conditions on them true and makes the
    early stages close to concrete."""
    t, pc, cond, other, _ = conc.branches[idx]
    goal = z3.Not(cond)
    prefix = [c for (_, _, c, _, _) in conc.branches[:idx]] + [c for (tt, c) in conc.pins if tt < t]
    pv = [vars_of(c, memo) for c in prefix]
    goal_vars = set(vars_of(goal, memo))
    want = set(goal_vars)
    chosen = [False] * len(prefix)
    changed = True
    while changed:
        changed = False
        for i, vs in enumerate(pv):
            if not chosen[i] and vs and not want.isdisjoint(vs):
                chosen[i] = True
                want |= vs
                changed = True
    original = conc.original_values() if hasattr(conc, 'original_values') else None
    stages = []
    ix_free = {v for v in goal_vars if v.startswith('ix_') or v[0] == 'q'}
    if original is not None:
        if ix_free and ix_free != want:
            stages.append(ix_free)
        if goal_vars != want:
            stages.append(goal_vars)
    stages.append(want)
    last = 'unknown'
    for free in stages:
        s = z3.SolverFor('QF_BV')
        s.set('timeout', timeout_ms)
        names = set(free)
        side = side_constraints(conc, names)
        cs = [c for i, c in enumerate(prefix) if chosen[i]] + [goal] + side
        if free is not want:
            # Pinned variables become constants before solving.
            pairs = [(conc.vars[v], z3.BitVecVal(original[v], 8)) for v in want - names]
            cs = [z3.simplify(z3.substitute(c, *pairs)) for c in cs]
            cs = [c for c in cs if not z3.is_true(c)]
            if any(z3.is_false(c) for c in cs):
                last = 'unsat'
                continue
        s.add(*cs)
        r = s.check()
        if r == z3.sat:
            return 'sat', s.model(), names
        last = str(r)
    return last, None, want


def side_constraints(conc, names):
    """Lamports stay at most 10^15; a changed key stays distinct from every
    other account's key, so the runtime's duplicate structure is unchanged."""
    out, accts = [], conc.fixture['accounts']
    lens = {int(n[1:].split('_')[0]) for n in names if n[0] == 'n'}
    for i in lens:
        v = z3.Concat(*[conc.vars['n%d_%d' % (i, o)] for o in range(7, -1, -1)])
        out.append(z3.ULE(v, 65536))
        names.update('n%d_%d' % (i, o) for o in range(8))
    if any(n[0] == 'q' for n in names):
        v = z3.Concat(*[conc.vars['q_%d' % o] for o in range(7, -1, -1)])
        out.append(z3.ULE(v, 1024))
        names.update('q_%d' % o for o in range(8))
    lam = {int(n[1:].split('_')[0]) for n in names if n.startswith('l')}
    keys = {int(n[1:].split('_')[0]) for n in names if n.startswith('k')}
    for i in lam:
        v = z3.Concat(*[conc.vars['l%d_%d' % (i, o)] for o in range(7, -1, -1)])
        out.append(z3.ULE(v, 10 ** 15))
        names.update('l%d_%d' % (i, o) for o in range(8))
    for i in keys:
        v = z3.Concat(*[conc.vars['k%d_%d' % (i, o)] for o in range(32)])
        names.update('k%d_%d' % (i, o) for o in range(32))
        mine = sbfsym.b58(accts[i]['key'])
        for j, a in enumerate(accts):
            other = sbfsym.b58(a['key'])
            if other != mine:
                out.append(v != z3.BitVecVal(int.from_bytes(other, 'big'), 256))
    return out


def mutate(fixture, conc, model, names):
    fx = copy.deepcopy(fixture)
    ix = bytearray.fromhex(fx['data'])
    accts = [bytearray.fromhex(a['data']) for a in fx['accounts']]
    changed = 0
    fields = {}                      # (kind, account) -> bytearray
    for nm in names:
        if nm not in conc.vars:
            continue
        v = model.eval(conc.vars[nm], model_completion=True).as_long()
        if nm.startswith('ix_'):
            o = int(nm[3:])
            changed += ix[o] != v
            ix[o] = v
        elif nm[0] in 'nq':
            key = ('q', None) if nm[0] == 'q' else ('n', int(nm[1:].split('_')[0]))
            fields.setdefault(key, bytearray(8))[int(nm.split('_')[-1])] = v
        elif nm[0] == 'a':
            i, o = nm[1:].split('_')
            i, o = int(i), int(o)
            changed += accts[i][o] != v
            accts[i][o] = v
        else:
            i, o = nm[1:].split('_')
            i, o = int(i), int(o)
            a = fx['accounts'][i]
            if (nm[0], i) not in fields:
                fields[(nm[0], i)] = bytearray(sbfsym.b58(a['key']) if nm[0] == 'k' else sbfsym.b58(a['owner'])
                                               if nm[0] == 'o' else a['lamports'].to_bytes(8, 'little'))
            buf = fields[(nm[0], i)]
            changed += buf[o] != v
            buf[o] = v
    for (kind, i), buf in list(fields.items()):
        if kind not in 'nq':
            continue
        del fields[(kind, i)]
        n = int.from_bytes(buf, 'little')
        target = ix if kind == 'q' else accts[i]
        if n != len(target):
            changed += 1
            if n < len(target):
                del target[n:]
            else:
                target.extend(bytes(n - len(target)))
    fx['data'] = ix.hex()
    for i, a in enumerate(fx['accounts']):
        a['data'] = accts[i].hex()
    for (kind, i), buf in fields.items():
        a = fx['accounts'][i]
        if kind == 'l':
            a['lamports'] = int.from_bytes(buf, 'little')
        elif kind == 'o':
            a['owner'] = sbfsym.b58e(bytes(buf))
        else:
            old = a['key']
            new = sbfsym.b58e(bytes(buf))
            for b in fx['accounts']:        # every meta naming this account
                if b['key'] == old:
                    b['key'] = new
    return fx, changed


def replay(name, fixture_path, rdir):
    _, fname, pid, loader, sha = PROGRAMS[name]
    rdir.mkdir(parents=True, exist_ok=True)
    p = subprocess.run([str(REPLAYER), '--so', str(ASSETS / fname), '--program-id', pid, '--loader', loader,
                        '--out', str(rdir), '--replay', str(fixture_path)], capture_output=True, text=True, cwd=rdir,
                       timeout=120)
    if p.returncode != 0:
        return None
    try:
        doc = json.loads(p.stdout.strip().splitlines()[-1])
    except (ValueError, IndexError):
        return None
    traces = []
    for t in doc['traces']:
        regs = rdir / 'traces' / (t + '.regs')
        if regs.exists() and (rdir / 'traces' / (t + '.program_id')).read_text().strip() == pid:
            traces.append(regs)
    return dict(traces=traces, pairs=[tuple(x) for x in doc['pairs']])


def executed_pcs(regs_path):
    R = sbfsym.load_trace(regs_path)
    return set(int(x) for x in set(R[:, 11].tolist()))


class Search:
    def __init__(self, name, out, budget, flips_per_seed, timeout_ms, max_tries, extra=False, lengths=False,
                 direct=False, roots=False, privileged=False):
        self.extra, self.lengths, self.privileged = extra, lengths, privileged
        self.prune = True
        self.name, self.out, self.budget = name, out, budget
        self.flips_per_seed, self.timeout_ms, self.max_tries = flips_per_seed, timeout_ms, max_tries
        self.pid = PROGRAMS[name][2]
        self.im = sbfsym.entry.Image(name)
        self.sites = open_sites(name)
        if direct:
            # Only sites reachable without dynamic dispatch, and a distance
            # that does not count a materialization as a dispatch.
            reach = direct_reach(self.im)
            self.targets = {x for x in self.sites if x in reach}
            if roots:
                self.targets |= dispatch_roots(self.im, self.sites, reach)
        else:
            self.targets = self.sites
        self.distance = Distance(self.im, self.targets, dispatch=not direct)
        self.dist = self.distance.d0
        self.fns = implicit.Functions(self.im, ())
        self.executed = set()
        self.tries = collections.Counter()
        self.hits = {}
        self.log = []
        self.seeds = []           # (priority, fixture path, regs path)
        self.stats = collections.Counter()

    def add_seed(self, fixture_path, regs_path, origin):
        R = sbfsym.load_trace(regs_path)
        P = R[:, 11].tolist()
        pcs = set(P)
        if origin == 'seed' and pcs & self.sites:
            # A seed's own run that executes an open CALLX: the target is
            # the next step's slot.
            for t, pc in enumerate(P[:-1]):
                if pc in self.sites and pc not in self.hits and self.im.op[self.im.ins[pc][0]][1] == 'CallX':
                    self.hits[pc] = dict(target=P[t + 1], step=t, fixture=str(fixture_path), seconds=0.0, seed=True)
                    self.log.append(dict(event='hit', slot=pc, target=P[t + 1], fixture=str(fixture_path), seed=True))
        new = pcs - self.executed
        self.executed |= pcs
        best = self.distance.trace_best(R)
        self.seeds.append(dict(fixture=str(fixture_path), regs=str(regs_path), new=len(new), best=best, origin=origin, used=False))
        return len(new), best

    def turning(self, conc, R):
        """The first branch after the run's last closest approach to an open
        site where the untaken successor was strictly closer (by the run's
        own call stack), and the branch steps that decide it: the branch
        itself when symbolic, else the symbolic branches its operands'
        definitions are control dependent on."""
        im, D = self.im, self.distance
        rets, vals, retv = [INF], [], []
        for pc in R[:, 11].tolist():
            retv.append(rets[-1])
            vals.append(min(D.d0.get(pc, INF), D.dx.get(pc, INF) + 1 + rets[-1]))
            kind = im.op[im.ins[pc][0]][1]
            if (kind == 'Call' and pc in im.calls) or kind == 'CallX':
                rs = pc + 1
                rets.append(min(D.d0.get(rs, INF), D.dx.get(rs, INF) + 1 + rets[-1]))
            elif kind == 'Exit' and len(rets) > 1:
                rets.pop()
        if not vals:
            return []
        m = min(vals)
        if m >= INF:
            return []
        tmin = max(t for t, v in enumerate(vals) if v == m)
        sym = {b[0]: i for i, b in enumerate(conc.branches)}
        for t in range(tmin, len(R) - 1):
            pc = int(R[t, 11])
            op, d, s_, off, imm = im.ins[pc]
            if im.op[op][2] not in ('BranchImm', 'BranchReg'):
                continue
            nxt = int(R[t + 1, 11])
            other = pc + 1 + off if nxt == pc + 1 else pc + 1
            d_other = min(D.d0.get(other, INF), D.dx.get(other, INF) + 1 + retv[t])
            if d_other >= vals[t + 1]:
                continue
            self.turn = (t, pc, other, d_other, vals[t + 1])
            if t in sym:
                return [sym[t]]
            regs = [d] + ([s_] if im.op[op][2] == 'BranchReg' else [])
            start = implicit.frames(im, R)
            steps = implicit.decisions(im, R, t, regs, self.fns, start, set(sym))
            self.stats['implicit_turns'] += 1
            self.stats['implicit_decisions'] += len(steps)
            return [sym[j] for j in steps]
        return []

    def candidates(self, conc, R=None):
        """Flips in order: the branch where the run turned away from the
        open sites (or the symbolic branches deciding it), then branches
        whose untaken successor is closer by the run's own call stack, then
        never-executed successors, then the rest, each by distance."""
        out = []
        D = self.distance
        first = set(self.turning(conc, R)) if R is not None else set()
        for idx, (t, pc, cond, other, node) in enumerate(conc.branches):
            d_other = D.at(other, node)
            if idx in first:
                out.append((0, d_other, t, idx, pc, other))
                continue
            if d_other >= INF:
                continue
            taken = next((v for v in self.im.after.get(pc, ()) if v != other), None)
            d_taken = D.at(taken, node) if taken is not None else INF
            if d_other < d_taken:
                cls = 1
            elif other not in self.executed:
                cls = 2
            else:
                cls = 3
            out.append((cls, d_other, t, idx, pc, other))
        out.sort()
        return out

    def appended(self, fixture):
        """Fixtures with one more trailing account: a fresh address holding a
        copy of an existing constructed account's state (owner, data,
        lamports), or an empty system account. Programs read optional
        trailing accounts (host fee, referral, remaining accounts) by count."""
        out = []
        accts = fixture['accounts']
        used = {a['key'] for a in accts}
        sources = [a for a in accts if not a['known'] and not a['signer'] and not a['executable']]
        seen = set()
        for a in sources:
            sig = (a['owner'], len(a['data']))
            if sig in seen:
                continue
            seen.add(sig)
            out.append(dict(a, signer=False, writable=True))
            if len(out) >= 3:
                break
        out.append(dict(key=None, owner='11111111111111111111111111111111', lamports=10 ** 9, data='', executable=False,
                        known=False, signer=False, writable=True))
        fixtures = []
        for k, a in enumerate(out):
            key = None
            n = 0
            while key is None or key in used:
                key = sbfsym.b58e(hashlib.sha256(b'neverd concolic appended account %d %d %s' % (k, n, fixture['payer'].encode())).digest())
                n += 1
            fx = copy.deepcopy(fixture)
            fx['accounts'].append(dict(a, key=key))
            fixtures.append(fx)
        return fixtures

    def duplicated(self, fixture, limit=6):
        """Fixtures where one writable, non-signing constructed account is
        listed a second time in place of another such account. The runtime
        then hands the program two AccountInfos sharing one RefCell, so a
        program that borrows both mutably panics ("already borrowed") and
        formats the error: code that is otherwise never run."""
        accts = fixture['accounts']
        ok = [i for i, a in enumerate(accts) if a['writable'] and not a['signer'] and not a['known'] and not a['executable']
              and sum(1 for b in accts if b['key'] == a['key']) == 1]
        pairs = []
        for x in ok:
            for y in ok:
                if x < y:
                    same = accts[x]['owner'] == accts[y]['owner'] and len(accts[x]['data']) == len(accts[y]['data'])
                    pairs.append((0 if same else 1, y - x, x, y))
        out = []
        for _, _, x, y in sorted(pairs)[:limit]:
            fx = copy.deepcopy(fixture)
            fx['accounts'][y] = dict(fx['accounts'][x], signer=accts[y]['signer'], writable=True, dup_of=x)
            out.append(fx)
        return out

    def heap_loaded(self, R, t, reg):
        """Was reg, as read at step t, last defined by a load from the heap?"""
        for k in range(t - 1, max(-1, t - 64), -1):
            pc = int(R[k, 11])
            op, d, s_, off, imm = self.im.ins[pc]
            kind, form = self.im.op[op][1], self.im.op[op][2]
            if d != reg or kind in ('Store', 'Jump', 'Exit', 'Call', 'CallX') or form in ('BranchImm', 'BranchReg'):
                continue
            if kind == 'Load':
                return ((int(R[k, s_]) + off) & sbfsym.MASK) >> 32 == 3
            if kind == 'Mov' and form == 'DstSrc':
                reg = s_
                continue
            return False
        return False

    def base_accounts(self, seed):
        """Accounts of the realized root of a seed's lineage (only accounts
        appended later may be dropped again)."""
        doc = json.loads(Path(seed['fixture']).read_text())
        while doc.get('derived', {}).get('parent'):
            doc = json.loads(Path(doc['derived']['parent']).read_text())
        return doc['accounts']

    def run_seed(self, seed, deadline):
        fixture = json.loads(Path(seed['fixture']).read_text())
        R = sbfsym.load_trace(seed['regs'])
        try:
            conc = sbfsym.Concolic(self.name, fixture, R, self.pid, extra=self.extra, lengths=self.lengths,
                                   privileged=self.privileged).run()
        except Exception as e:  # noqa: BLE001 - record and move on
            self.stats['concolic_error'] += 1
            self.log.append(dict(event='concolic_error', seed=seed['fixture'], error=repr(e)[:300]))
            return
        memo = {}
        done = 0
        seen_keys = set()
        turn = getattr(self, 'turn', None)
        self.turn = None
        cands = self.candidates(conc, R)
        turn = getattr(self, 'turn', None)
        if turn and len(fixture['accounts']) < 64:
            t_turn, pc_turn = turn[0], turn[1]
            op, d, s_, off, imm = self.im.ins[pc_turn]
            vals = {int(R[t_turn, d])} | ({int(R[t_turn, s_])} if self.im.op[op][2] == 'BranchReg' else {sbfsym.sx32(imm)})
            key = ('append', pc_turn)
            n = len(fixture['accounts'])
            # The count itself, or a small count derived from it (remaining
            # accounts), compared with a small constant.
            countlike = n in vals or (all(v <= 64 for v in vals) and len(vals) == 2)
            # A RefCell borrow flag (heap) compared with a borrow threshold.
            borrowlike = bool(vals & {0x7ffffffffffffffe, 0x7fffffffffffffff, 0xffffffffffffffff}) or \
                self.heap_loaded(R, t_turn, d)
            dkey = ('duplicate', pc_turn)
            if borrowlike and self.tries[dkey] < self.max_tries and t_turn not in {b[0] for b in conc.branches}:
                self.tries[dkey] += 1
                for fx in self.duplicated(fixture):
                    self.stats['structural'] += 1
                    self.try_fixture(seed, fx, dict(parent=seed['fixture'], step=t_turn, pc=pc_turn, toward=turn[2],
                                                    distance=turn[3], changed='duplicated account'), 'dup', pc_turn, turn[2])
            if countlike and self.tries[key] < self.max_tries and t_turn not in {b[0] for b in conc.branches}:
                self.tries[key] += 1
                for fx in self.appended(fixture):
                    self.stats['structural'] += 1
                    self.try_fixture(seed, fx, dict(parent=seed['fixture'], step=t_turn, pc=pc_turn, toward=turn[2],
                                                    distance=turn[3], changed='appended account'), 'append', pc_turn, turn[2])
                last = fixture['accounts'][-1] if n else None
                if n > 1 and not last['signer'] and not last['known'] and len(self.base_accounts(seed)) < n:
                    fx = copy.deepcopy(fixture)
                    fx['accounts'].pop()
                    self.stats['structural'] += 1
                    self.try_fixture(seed, fx, dict(parent=seed['fixture'], step=t_turn, pc=pc_turn, toward=turn[2],
                                                    distance=turn[3], changed='dropped appended account'), 'drop', pc_turn, turn[2])
        for pri, d_other, t, idx, pc, other in cands:
            if time.time() > deadline or done >= self.flips_per_seed:
                break
            key = (pc, other)
            if key in seen_keys or self.tries[key] >= self.max_tries:
                continue
            seen_keys.add(key)
            self.tries[key] += 1
            t0 = time.time()
            status, model, names = solve(conc, idx, self.timeout_ms, memo)
            self.stats['solve_' + status] += 1
            if model is None:
                self.log.append(dict(event='solve_' + status, seed=seed['fixture'], pc=pc, toward=other, distance=d_other))
                continue
            fx, changed = mutate(fixture, conc, model, names)
            if not changed:
                self.stats['unchanged'] += 1
                continue
            done += 1
            self.try_fixture(seed, fx, dict(parent=seed['fixture'], step=t, pc=pc, toward=other, distance=d_other,
                                            changed=changed), 'flip', pc, other, solve_seconds=round(time.time() - t0, 2))

    def try_fixture(self, seed, fx, derived, event, pc, other, solve_seconds=None):
        blob = json.dumps(fx, sort_keys=True).encode()
        h = hashlib.sha256(blob).hexdigest()[:16]
        fdir = self.out / 'fixtures'
        fdir.mkdir(parents=True, exist_ok=True)
        fx['derived'] = derived
        fpath = fdir / (h + '.json')
        if fpath.exists():
            # The same input was already run (another seed proposed it).
            self.stats['duplicate'] += 1
            return
        fpath.write_text(json.dumps(fx, indent=1))
        res = replay(self.name, fpath, self.out / 'runs' / h)
        if res is None:
            self.stats['replay_failed'] += 1
            return
        reached, useful = False, False
        for regs in res['traces']:
            pcs = executed_pcs(regs)
            reached |= other in pcs
            n_new, best = self.add_seed(fpath, regs, h)
            self.stats['new_pcs'] += n_new
            if n_new or best < seed['best']:
                useful = True
            else:
                self.seeds.pop()          # no new slot and no closer: not a seed
        hit_here = any(slot in self.sites for slot, target, step in res['pairs'])
        if self.prune and not useful and not hit_here:
            shutil.rmtree(self.out / 'runs' / h, ignore_errors=True)
            self.stats['pruned'] += 1
        self.stats[('flipped' if reached else 'not_flipped') if event == 'flip' else event + ('_reached' if reached else '_missed')] += 1
        for slot, target, step in res['pairs']:
            if slot in self.sites and slot not in self.hits:
                self.hits[slot] = dict(target=target, step=step, fixture=str(fpath), seconds=round(time.time() - self.start, 1))
                self.log.append(dict(event='hit', slot=slot, target=target, fixture=str(fpath)))
        self.log.append(dict(event=event, seed=seed['fixture'], pc=pc, toward=other, distance=derived.get('distance'),
                             reached=reached, solve_seconds=solve_seconds, fixture=str(fpath)))

    def run(self, seeds):
        self.start = time.time()
        deadline = self.start + self.budget
        for f, r in seeds:
            self.add_seed(f, r, 'seed')
        while time.time() < deadline:
            pool = [s for s in self.seeds if not s['used']]
            if not pool:
                break
            # Prefer seeds that came closest to an open site, then new coverage.
            pool.sort(key=lambda s: (s['best'], -s['new']))
            seed = pool[0]
            seed['used'] = True
            self.run_seed(seed, deadline)
        return dict(program=self.name, open_sites=len(self.sites), hits=self.hits, stats=dict(self.stats),
                    seeds=len(self.seeds), seconds=round(time.time() - self.start, 1))


def realized_seeds(name):
    """Realized seeds and their traces. seeds-w2/<program>/<hash>/ holds derived fixtures (position
    instructions after pda_fix / pre-state, witness/tools/newseeds.py) whose `derived` chain leads to a
    realized root in witness/w2seeds; STEER_SEEDS=w2 restricts the search to them."""
    out = []
    dirs = sorted(X.glob('verify-realized*/replay/%s/*' % name)) + sorted((HERE / 'seeds' / name).glob('*')) + \
        sorted((HERE / 'seeds-mainnet' / name).glob('*'))
    if os.environ.get('STEER_SEEDS') == 'w2':
        dirs = []
    dirs += sorted((HERE / 'seeds-w2' / name).glob('*'))
    for d in dirs:
        fx = sorted((d / 'fixtures').glob('*.json'))
        if not fx:
            continue
        pid = PROGRAMS[name][2]
        for r in sorted((d / 'traces').glob('*.regs')):
            if r.with_suffix('.program_id').read_text().strip() == pid:
                out.append((fx[-1], r))
    return out


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('name')
    ap.add_argument('--out', required=True)
    ap.add_argument('--budget', type=int, default=600)
    ap.add_argument('--flips-per-seed', type=int, default=24)
    ap.add_argument('--timeout-ms', type=int, default=8000)
    ap.add_argument('--max-tries', type=int, default=3)
    ap.add_argument('--extra', action='store_true', help='also solve for keys, owners and lamports')
    ap.add_argument('--lengths', action='store_true', help='also solve for account and instruction data lengths')
    ap.add_argument('--direct', action='store_true', help='steer only toward sites reachable without dispatch')
    ap.add_argument('--roots', action='store_true', help='with --direct, also toward the slots a dispatch needs')
    ap.add_argument('--privileged', action='store_true',
                    help='also solve for signer keys; runs that change one are conditional on that signature')
    a = ap.parse_args()
    out = Path(a.out) / a.name
    out.mkdir(parents=True, exist_ok=True)
    s = Search(a.name, out, a.budget, a.flips_per_seed, a.timeout_ms, a.max_tries, extra=a.extra, lengths=a.lengths,
               direct=a.direct, roots=a.roots, privileged=a.privileged)
    seeds = realized_seeds(a.name)
    res = s.run(seeds)
    res['initial_seeds'] = len(seeds)
    res['hits'] = {str(k): v for k, v in res['hits'].items()}
    prev = out / 'result.json'
    if prev.exists():
        # A rerun no longer counts sites an earlier run reached as open;
        # keep the earlier hits so they stay verifiable.
        old = json.loads(prev.read_text())
        for slot, h in old.get('hits', {}).items():
            res['hits'].setdefault(slot, h)
        res['earlier_runs'] = old.get('earlier_runs', 0) + 1
    (out / 'result.json').write_text(json.dumps(res, indent=1) + '\n')
    with open(out / 'log.jsonl', 'a') as f:
        for e in s.log:
            f.write(json.dumps(e) + '\n')
    print(json.dumps(dict(program=a.name, hits=len(res['hits']), stats=res['stats'], seeds=res['seeds'])), flush=True)
