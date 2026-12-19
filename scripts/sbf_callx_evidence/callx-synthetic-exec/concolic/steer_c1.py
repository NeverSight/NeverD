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
import argparse, collections, copy, hashlib, json, os, struct, subprocess, sys, time
from pathlib import Path
import z3

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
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


def static_distance(im, sites):
    """Backward BFS from the open sites over intra-procedural edges, direct
    calls (entry -> call site), returns (return site -> callee exits) and
    dispatch (entry with no other predecessor -> LDDWs materializing it)."""
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)
    mats = collections.defaultdict(list)
    for pc, ts in releases(im).items():
        for t in ts:
            mats[t].append(pc)
    exits_cache = {}

    def exits(f):
        r = exits_cache.get(f)
        if r is None:
            seen, todo, r = {f}, [f], []
            while todo:
                u = todo.pop()
                op = im.ins[u][0]
                if im.op[op][1] == 'Exit':
                    r.append(u)
                for v in im.after.get(u, ()):
                    if v not in seen and len(seen) < 20000:
                        seen.add(v)
                        todo.append(v)
            exits_cache[f] = r
        return r

    dist = {s: 0 for s in sites}
    todo = collections.deque(sites)
    while todo:
        u = todo.popleft()
        preds = list(im.pred.get(u, ())) + callers.get(u, [])
        p = u - 1
        if p in im.calls:                 # u is the return site of a direct call
            preds += exits(im.calls[p])
        if not im.pred.get(u) and not callers.get(u):
            preds += mats.get(u, [])
        for p in preds:
            if p not in dist:
                dist[p] = dist[u] + 1
                todo.append(p)
    return dist


def vars_of(e, memo):
    """Input variables of e. The memo keeps every expression it describes
    alive: z3 reuses the id of a freed AST, so an id alone is not a key."""
    k = e.get_id()
    hit = memo.get(k)
    if hit is not None:
        return hit[1]
    stack = [(e, False)]
    while stack:
        x, done = stack.pop()
        xid = x.get_id()
        if xid in memo:
            continue
        if done:
            if z3.is_const(x) and x.decl().kind() == z3.Z3_OP_UNINTERPRETED:
                memo[xid] = (x, frozenset([x.decl().name()]))
            else:
                acc = frozenset()
                for ch in x.children():
                    acc |= memo[ch.get_id()][1]
                memo[xid] = (x, acc)
        else:
            stack.append((x, True))
            for ch in x.children():
                if ch.get_id() not in memo:
                    stack.append((ch, False))
    return memo[k][1]


def solve(conc, idx, timeout_ms, memo):
    t, pc, cond, other = conc.branches[idx]
    goal = z3.Not(cond)
    prefix = [c for (_, _, c, _) in conc.branches[:idx]] + [c for (tt, c) in conc.pins if tt < t]
    pv = [vars_of(c, memo) for c in prefix]
    want = set(vars_of(goal, memo))
    chosen = [False] * len(prefix)
    changed = True
    while changed:
        changed = False
        for i, vs in enumerate(pv):
            if not chosen[i] and vs and not want.isdisjoint(vs):
                chosen[i] = True
                want |= vs
                changed = True
    s = z3.SolverFor('QF_BV')
    s.set('timeout', timeout_ms)
    s.add(*[c for i, c in enumerate(prefix) if chosen[i]])
    s.add(goal)
    s.add(*side_constraints(conc, want))
    r = s.check()
    if r != z3.sat:
        return str(r), None, want
    return 'sat', s.model(), want


def side_constraints(conc, names):
    """Lamports stay at most 10^15; a changed key stays distinct from every
    other account's key, so the runtime's duplicate structure is unchanged."""
    out, accts = [], conc.fixture['accounts']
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
    def __init__(self, name, out, budget, flips_per_seed, timeout_ms, max_tries, extra=False):
        self.extra = extra
        self.name, self.out, self.budget = name, out, budget
        self.flips_per_seed, self.timeout_ms, self.max_tries = flips_per_seed, timeout_ms, max_tries
        self.pid = PROGRAMS[name][2]
        self.im = sbfsym.entry.Image(name)
        self.sites = open_sites(name)
        self.dist = static_distance(self.im, self.sites)
        self.executed = set()
        self.tries = collections.Counter()
        self.hits = {}
        self.log = []
        self.seeds = []           # (priority, fixture path, regs path)
        self.stats = collections.Counter()

    def add_seed(self, fixture_path, regs_path, origin):
        pcs = executed_pcs(regs_path)
        new = pcs - self.executed
        self.executed |= pcs
        best = min((self.dist[p] for p in pcs if p in self.dist), default=10 ** 9)
        self.seeds.append(dict(fixture=str(fixture_path), regs=str(regs_path), new=len(new), best=best, origin=origin, used=False))
        return len(new), best

    def candidates(self, conc):
        """Symbolic branches whose untaken successor can still reach an open
        site: never-executed successors first, then those closer than the
        taken one, then the rest, each by distance."""
        out = []
        for idx, (t, pc, cond, other) in enumerate(conc.branches):
            d_other = self.dist.get(other)
            if d_other is None:
                continue
            taken = next((v for v in self.im.after.get(pc, ()) if v != other), None)
            d_taken = self.dist.get(taken)
            if other not in self.executed:
                cls = 0
            elif d_taken is None or d_other < d_taken:
                cls = 1
            else:
                cls = 2
            out.append((cls, d_other, t, idx, pc, other))
        out.sort()
        return out

    def run_seed(self, seed, deadline):
        fixture = json.loads(Path(seed['fixture']).read_text())
        R = sbfsym.load_trace(seed['regs'])
        try:
            conc = sbfsym.Concolic(self.name, fixture, R, self.pid, extra=self.extra).run()
        except Exception as e:  # noqa: BLE001 - record and move on
            self.stats['concolic_error'] += 1
            self.log.append(dict(event='concolic_error', seed=seed['fixture'], error=repr(e)[:300]))
            return
        memo = {}
        done = 0
        seen_keys = set()
        for pri, d_other, t, idx, pc, other in self.candidates(conc):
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
            blob = json.dumps(fx, sort_keys=True).encode()
            h = hashlib.sha256(blob).hexdigest()[:16]
            fdir = self.out / 'fixtures'
            fdir.mkdir(parents=True, exist_ok=True)
            fx['derived'] = dict(parent=seed['fixture'], step=t, pc=pc, toward=other, distance=d_other, changed=changed)
            fpath = fdir / (h + '.json')
            fpath.write_text(json.dumps(fx, indent=1))
            res = replay(self.name, fpath, self.out / 'runs' / h)
            if res is None:
                self.stats['replay_failed'] += 1
                continue
            reached = False
            for regs in res['traces']:
                pcs = executed_pcs(regs)
                reached |= other in pcs
                n_new, best = self.add_seed(fpath, regs, h)
                self.stats['new_pcs'] += n_new
            self.stats['flipped' if reached else 'not_flipped'] += 1
            for slot, target, step in res['pairs']:
                if slot in self.sites and slot not in self.hits:
                    self.hits[slot] = dict(target=target, step=step, fixture=str(fpath), seconds=round(time.time() - self.start, 1))
                    self.log.append(dict(event='hit', slot=slot, target=target, fixture=str(fpath)))
            self.log.append(dict(event='flip', seed=seed['fixture'], pc=pc, toward=other, distance=d_other,
                                 reached=reached, solve_seconds=round(time.time() - t0, 2), fixture=str(fpath)))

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
    out = []
    for d in sorted(X.glob('verify-realized*/replay/%s/*' % name)) + sorted((HERE / 'seeds' / name).glob('*')):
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
    a = ap.parse_args()
    out = Path(a.out) / a.name
    out.mkdir(parents=True, exist_ok=True)
    s = Search(a.name, out, a.budget, a.flips_per_seed, a.timeout_ms, a.max_tries, extra=a.extra)
    seeds = realized_seeds(a.name)
    res = s.run(seeds)
    res['initial_seeds'] = len(seeds)
    (out / 'result.json').write_text(json.dumps(res, indent=1) + '\n')
    with open(out / 'log.jsonl', 'w') as f:
        for e in s.log:
            f.write(json.dumps(e) + '\n')
    print(json.dumps(dict(program=a.name, hits=len(res['hits']), stats=res['stats'], seeds=res['seeds'])), flush=True)
