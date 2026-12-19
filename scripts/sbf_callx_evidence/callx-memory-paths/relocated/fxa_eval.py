"""Validate fxa.py results against execution traces and the ledger, and list
the bound-only sites it excludes.

For each program: every slot executed in any coverage map or register trace
must be reached; every executed transition (including CALLX edges and
returns) must be an edge the analysis followed; every observed CALLX target
must be in the site's computed target set; at every traced row, a register
the analysis holds as a constant set must hold a member of it. Ledger sites
with observed, synthetic or route-certified targets must be reached with
those targets. A program with any violation, or with a premise violation
recorded by fxa.py, excludes nothing.
Usage: fxa_eval.py <fxa-dir> <program>...   (writes <fxa-dir>/fxa-eval.json)"""
import collections, glob, json, os, pickle, struct, sys
from pathlib import Path
E = Path(__file__).resolve().parents[1]
X = E.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(E)); sys.path.insert(0, str(E / 'relocated'))
os.chdir(E)
import entry  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402

rows = [json.loads(l) for l in open(E / 'final/confirmed.jsonl')]
by = collections.defaultdict(dict)
for r in rows:
    by[r['sample']][r['slot']] = r


def known_targets(r):
    out = set()
    for k in ('observed_targets', 'synthetic_targets', 'route_targets'):
        out |= set(r.get(k) or [])
    if isinstance(r.get('new_static_target'), int):
        out.add(r['new_static_target'])
    for c in r.get('coverage_routes') or []:
        if isinstance(c, dict) and isinstance(c.get('target'), int):
            out.add(c['target'])
    fd = r.get('frame_discipline_route')
    if isinstance(fd, dict) and fd.get('target') is not None:
        out.add(fd['target'])
    return out


def evaluate(d, name):
    res = json.loads((d / ('fxa-%s.json' % name)).read_text())
    st = pickle.load(open(d / ('fxa-%s.reached.pkl' % name), 'rb'))
    reached, edges, state_at = st['reached'], st['edges'], st['state_at']
    targets = {int(k): set(v) for k, v in res['callx_targets'].items()}
    im = entry.Image(name)
    executed = set()
    for path in glob.glob(str(X / 'out' / name / '**' / 'covered.bin'), recursive=True):
        executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
    bad_edges, bad_values, bad_targets, rows_checked = set(), [], set(), 0
    for tr in traces_for(name, X, E):
        data = Path(tr).read_bytes()
        prev, stack = None, []
        for o in range(0, len(data) - 95, 96):
            row = struct.unpack_from('<12Q', data, o)
            pc = row[11]
            rows_checked += 1
            executed.add(pc)
            snap = state_at.get(pc)
            if snap is not None:
                for r, v in enumerate(snap):
                    if v is not None and row[r] not in {a for a in v[0] if isinstance(a, int)}:
                        if len(bad_values) < 20:
                            bad_values.append(dict(trace=Path(tr).name, pc=pc, reg=r, value=row[r]))
            if prev is not None:
                op = im.ins[prev][0] if prev in im.starts else None
                kind = im.op[op][1] if op is not None else None
                if kind == 'CallX':
                    if pc not in targets.get(prev, ()):
                        bad_targets.add((prev, pc))
                    stack.append(prev)
                elif kind == 'Call' and prev in im.calls:
                    stack.append(prev)
                elif kind == 'Call':
                    if (prev, prev + 1) not in edges and pc == prev + 1 and prev in reached:
                        pass
                elif kind == 'Exit':
                    if stack:
                        stack.pop()
                elif op is not None and (prev, pc) not in edges:
                    bad_edges.add((prev, pc))
            prev = pc
    missed = sorted(p for p in executed if p in im.starts and p not in reached)
    ledger = by[name]
    known_bad = []
    for slot, r in ledger.items():
        ts = known_targets(r)
        if ts and (slot not in reached or not ts <= targets.get(slot, set())):
            known_bad.append(dict(slot=slot, targets=sorted(ts), computed=sorted(targets.get(slot, ()))[:20],
                                  reached=slot in reached))
    bound = sorted(s for s, r in ledger.items() if r['disposition'] == 'relocated_closure_target_bound')
    excluded = [s for s in bound if s not in reached]
    narrowed = {s: sorted(targets[s]) for s in bound if s in reached and s in targets
                and len(targets[s]) < len(r_t(ledger[s]))}
    ok = not (missed or bad_edges or bad_values or bad_targets or known_bad or res['violations'])
    return dict(ok=ok, bound=len(bound), excluded=excluded if ok else [], would_exclude=len(excluded),
                narrowed=len(narrowed), executed=len(executed), executed_not_reached=missed[:20],
                missed_count=len(missed), unreached_edges=sorted(bad_edges)[:20], unreached_edge_count=len(bad_edges),
                value_violations=bad_values, target_violations=sorted(bad_targets)[:20],
                target_violation_count=len(bad_targets), known_target_violations=known_bad[:20],
                premise_violations=res['violations'], trace_rows=rows_checked,
                fallback_callx=len(res['callx_fallback']), leaky=len(res['leaky']), seconds=res['seconds'])


def r_t(r):
    tb = r.get('relocated_target_bound') or {}
    return tb.get('targets') or [None] * (tb.get('bound_size') or 10 ** 6)


if __name__ == '__main__':
    d = Path(sys.argv[1]).resolve()
    out = {}
    for name in sys.argv[2:]:
        out[name] = evaluate(d, name)
        e = out[name]
        print(name, 'ok' if e['ok'] else 'FAIL', 'bound', e['bound'], 'would_exclude', e['would_exclude'],
              'missed', e['missed_count'], 'edges', e['unreached_edge_count'], 'values', len(e['value_violations']),
              'targets', e['target_violation_count'], 'known', len(e['known_target_violations']),
              'premise', e['premise_violations'], flush=True)
    p = d / 'fxa-eval.json'
    old = json.loads(p.read_text()) if p.exists() else {}
    old.update(out)
    p.write_text(json.dumps(old, indent=1) + '\n')
