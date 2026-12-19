"""For open sites whose function some run entered: at which branch inside the
function did the run leave every path to the site, and was that branch's
condition a function of the input (symbolic in the concolic replay)?"""
import collections, json, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402

MP = steer.MP
census = json.loads((MP / 'relocated/out7/census-open.json').read_text())['sites']
rounds = [Path(p) for p in sys.argv[1:]]
tally, examples = collections.Counter(), []
for name in sorted(census):
    entered = {int(s): v['owner'] for s, v in census[name].items() if v['kind'] == 'function_entered'}
    if not entered:
        continue
    im = sbfsym.entry.Image(name)
    pid = steer.PROGRAMS[name][2]
    # Intra-procedural reachability to each site (no calls followed).
    def reaches(site):
        seen, todo = {site}, [site]
        while todo:
            u = todo.pop()
            for p in im.pred.get(u, ()):
                if p not in seen:
                    seen.add(p)
                    todo.append(p)
        return seen
    can = {s: reaches(s) for s in entered}
    owners = collections.defaultdict(list)
    for s, f in entered.items():
        owners[f].append(s)
    runs = [(f, r) for f, r in steer.realized_seeds(name)]
    for rd in rounds:
        for r in sorted((rd / name / 'runs').glob('*/traces/*.regs')):
            fx = rd / name / 'fixtures' / (r.parent.parent.name + '.json')
            runs.append((fx, r))
    found = {}
    for fx, r in runs:
        if r.with_suffix('.program_id').read_text().strip() != pid:
            continue
        R = sbfsym.load_trace(r)
        P = R[:, 11].tolist()
        pos = {}
        for t, pc in enumerate(P):
            if pc in owners and pc not in pos:
                pos[pc] = t
        for f, t0 in pos.items():
            for s in owners[f]:
                if s in found:
                    continue
                # Walk this invocation; the divergence is the last branch
                # executed inside the function from which the site was
                # still reachable before the run left that region.
                last = None
                depth = 0
                for t in range(t0, min(len(P) - 1, t0 + 200000)):
                    pc = P[t]
                    op = im.ins[pc][0]
                    kind, form = im.op[op][1], im.op[op][2]
                    if depth == 0 and form in ('BranchImm', 'BranchReg') and pc in can[s]:
                        nxt = P[t + 1]
                        if nxt not in can[s]:
                            last = (t, pc, nxt)
                            break
                    if (kind == 'Call' and pc in im.calls) or kind == 'CallX':
                        depth += 1
                    elif kind == 'Exit':
                        if depth == 0:
                            break
                        depth -= 1
                if last:
                    found[s] = (fx, r, last)
    for s, (fx, r, (t, pc, nxt)) in found.items():
        conc = sbfsym.Concolic(name, json.loads(Path(fx).read_text()), sbfsym.load_trace(r), pid, extra=True, limit=t + 2).run()
        symbolic = any(b[0] == t for b in conc.branches)
        tally['symbolic' if symbolic else 'concrete'] += 1
        if len(examples) < 400:
            examples.append(dict(program=name, site=s, branch=pc, step=t, symbolic=symbolic, trace=str(r)))
    tally['no_divergence_found'] += len(entered) - len(found)
print(json.dumps(dict(tally)))
(HERE / 'entered.json').write_text(json.dumps(dict(tally=dict(tally), examples=examples), indent=1) + '\n')
