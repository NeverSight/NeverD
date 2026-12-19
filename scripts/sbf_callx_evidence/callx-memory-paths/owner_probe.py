"""Owner-rooted route search experiment.

fresh_site roots a search where a possible *target* of the site is
materialized. For a site inside a Debug/Display implementation, the receiver
(the formatter's writer) is fixed where a formatter is built, and the
implementation is entered by a dispatch whose target the caller materializes.
This roots the search at every LDDW that materializes the site's own function
(its code address, or a vtable holding it) and at the entries of the
functions containing those LDDWs, then searches toward the site with the
escape executor. Usage: owner_probe.py <out.json> <programs...>"""
import collections, json, os, sys, time
from pathlib import Path
import z3

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repair  # noqa: E402
import steer  # noqa: E402
import oracle_probe  # noqa: E402


def probe(name, budget):
    rows = [json.loads(l) for l in open(HERE / 'final/confirmed.jsonl')]
    sites = sorted(r['slot'] for r in rows if r['sample'] == name and r['disposition'] == 'relocated_closure_target_bound')
    ex = oracle_probe.Escape(name)
    im = ex.im
    owner = repair.owner_index(im)
    rel = steer.releases(im)
    by_target = collections.defaultdict(set)
    for pc, ts in rel.items():
        for t in ts:
            by_target[t].add(pc)
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)
    reach_ranges = json.loads((HERE / 'relocated/out7' / (name + '.json')).read_text())['reachable_ranges']
    depth = int(os.environ.get('OWN_DEPTH', '1'))
    max_roots = int(os.environ.get('OWN_ROOTS', '8'))
    skip = set(json.loads(os.environ['OWN_SKIP']).get(name, [])) if os.environ.get('OWN_SKIP') else set()
    found, log = {}, {}
    for s in sites:
        if s in skip:
            continue
        f = owner(s)
        if os.environ.get('OWN_MODE') == 'chain':
            # Walk back over direct calls and dispatch (materializations) to any
            # depth: every materialization on the chain and every function on it
            # is a root; the search distance then orders them.
            chain_depth = int(os.environ.get('OWN_CHAIN', '6'))
            roots, seen, frontier = set(), {f}, {f}
            for level in range(chain_depth):
                nxt = set()
                for g in frontier:
                    for m in by_target.get(g, ()):
                        roots.add(im.block(m))
                        nxt.add(owner(m))
                    for c in callers.get(g, []):
                        nxt.add(owner(c))
                frontier = nxt - seen
                seen |= nxt
                roots |= frontier
            frontier = set()
        else:
            frontier, seen, roots = {f}, {f}, set()
        # Walk back over direct calls and materializations: a function is entered
        # from a direct caller or from the dispatch a materialization releases.
        for level in range(0 if os.environ.get('OWN_MODE') == 'chain' else depth):
            nxt = set()
            for g in frontier:
                for m in by_target.get(g, ()):
                    roots.add(im.block(m))
                    roots.add(owner(m))
                    nxt.add(owner(m))
                for c in callers.get(g, []):
                    if level + 1 < depth or depth == 1:
                        nxt.add(owner(c))
            if depth == 1:
                for g in {owner(c) for c in callers.get(f, [])}:
                    for m in by_target.get(g, ()):
                        roots.add(im.block(m))
                        roots.add(owner(m))
            frontier = nxt - seen
            seen |= nxt
            if level >= 1:
                roots |= frontier
        D = repair.route_distance(im, s)
        tries = []
        # Only roots the relocated closure can reach: a route from dead code
        # never runs under the closure's premises.
        roots = {r for r in roots if any(lo <= r < hi for lo, hi in reach_ranges)}
        for root in sorted(roots, key=lambda r: D.d0.get(r, 10 ** 9))[:max_roots]:
            if root not in D.d0:
                continue
            solver = z3.SolverFor('QF_BV')
            solver.set('timeout', 4000)
            st = ex.start(root)
            t0 = time.time()
            path, steps = repair.search(ex, st, root, s, D, solver, budget)
            tries.append((root, steps, path is not None, round(time.time() - t0, 1), D.d0.get(root)))
            if path is not None:
                op, d, s_, off, imm = im.ins[s]
                reg = d if ex.v3 else (imm & 0xf)
                st2 = ex.start(path[0])
                for pc in path[:-1]:
                    ex.step(st2, pc)
                t = st2.regs[reg]
                found[s] = dict(site=s, target=im.slot(t) if isinstance(t, int) else None, path=path, root=root)
                break
        log[str(s)] = tries
    return dict(sites=len(sites), found=found, log=log)


if __name__ == '__main__':
    out = Path(sys.argv[1])
    res = {}
    for n in sys.argv[2:]:
        t0 = time.time()
        r = probe(n, dict(steps=int(os.environ.get('OWN_STEPS', '30000')), seconds=float(os.environ.get('OWN_SECONDS', '20')),
                          length=60000))
        res[n] = dict(sites=r['sites'], found={str(k): dict(target=v['target'], root=v['root'], length=len(v['path']))
                                               for k, v in r['found'].items()}, seconds=round(time.time() - t0))
        print(n, r['sites'], 'found', len(r['found']), flush=True)
        out.write_text(json.dumps(res, indent=1) + '\n')
        (HERE / (out.stem + '-%s-paths.json' % n)).write_text(json.dumps(r['found']) + '\n')
        (HERE / (out.stem + '-%s-log.json' % n)).write_text(json.dumps(r['log']) + '\n')
