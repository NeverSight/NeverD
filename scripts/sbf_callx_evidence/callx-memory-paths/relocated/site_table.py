"""Per-site table for the bound-only sites: reach kind (no_panic/via_panic/dispatch),
census kind, owner, shape, outstanding proof, bound size. Writes out7/site-table.json."""
import collections, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M)); os.chdir(M)
import entry  # noqa: E402
rows = [json.loads(l) for l in open('final/confirmed.jsonl')]
b = [r for r in rows if r['disposition'] == 'relocated_closure_target_bound']
census = json.load(open('relocated/out7/census-open-now.json'))['sites']
shapes = json.load(open('relocated/out7/owner-shapes.json'))
shape_of = {(p, s): k for k, v in shapes.items() for (p, s, o, off, kind) in v}
by = collections.defaultdict(list)
for r in b:
    by[r['sample']].append(r)
out = {}
for n, rs in sorted(by.items()):
    im = entry.Image(n)
    sinks = set(json.load(open('relocated/out7/' + n + '.json'))['panic_sinks'])
    def reach(enter):
        seen, todo = {im.entry}, [im.entry]
        while todo:
            u = todo.pop(); nx = list(im.after.get(u, ()))
            if u in im.calls and (enter or im.calls[u] not in sinks):
                nx.append(im.calls[u])
            for v in nx:
                if v not in seen:
                    seen.add(v); todo.append(v)
        return seen
    full, nop = reach(True), reach(False)
    for r in rs:
        s = r['slot']
        tb = r['relocated_target_bound']
        c = census.get(n, {}).get(str(s), {})
        out.setdefault(n, {})[s] = dict(
            reach='no_panic' if s in nop else 'via_panic' if s in full else 'dispatch',
            census=c.get('kind'), owner=c.get('owner'), shape=shape_of.get((n, s)),
            outstanding=r.get('outstanding_proof'), bound=tb.get('bound'), size=len(tb.get('targets', [])))
    print(n, len(rs), flush=True)
Path('relocated/out7/site-table.json').write_text(json.dumps(out) + '\n')
