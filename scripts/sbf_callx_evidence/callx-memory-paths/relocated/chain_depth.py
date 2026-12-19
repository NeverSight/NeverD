"""Distance from each bound-only site's owner function to executed code,
walking backward over direct calls and code-address materializations
(a function is entered from the function that calls it or that materializes
its address or a vtable holding it)."""
import bisect, collections, glob, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
os.chdir(M); sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
import entry, guided4  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
census = json.load(open('relocated/out7/census-open-now.json'))['sites']
dist_tot = collections.Counter(); kind_tot = collections.Counter(); rows = {}
for name, ss in sorted(census.items()):
    im = entry.Image(name)
    cert = json.load(open('relocated/out7/%s.json' % name))
    released = set(cert['released_slots'])
    starts = sorted({im.entry} | set(im.calls.values()) | released | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    executed = set()
    for path in glob.glob(str(X / 'out' / name / '**' / 'covered.bin'), recursive=True):
        executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
    for path in traces_for(name, X, M):
        data = Path(path).read_bytes()
        executed.update(struct.unpack_from('<Q', data, o + 88)[0] for o in range(0, len(data) - 95, 96))
    exec_f = {owner(p) for p in executed if p in im.starts}
    preds = collections.defaultdict(set)
    for c, f in im.calls.items():
        preds[f].add((owner(c), 'call'))
    for pc, ts in guided4.releases(im).items():
        for t in ts:
            preds[t].add((owner(pc), 'materialize'))
    for s, v in ss.items():
        f = v['owner']
        seen = {f: (0, ())}; q = collections.deque([f]); found = None
        while q:
            u = q.popleft(); d, kinds = seen[u]
            if u in exec_f:
                found = (d, kinds); break
            for p, k in preds.get(u, ()):
                if p not in seen:
                    seen[p] = (d + 1, kinds + (k,)); q.append(p)
        if found is None:
            dist_tot['none'] += 1; continue
        d, kinds = found
        dist_tot[d] += 1
        kind_tot['%d:%s' % (d, '>'.join(kinds))] += 1
        rows.setdefault(name, {})[s] = dict(depth=d, kinds=kinds)
print('depth to executed function:', sorted(dist_tot.items(), key=lambda kv: str(kv[0])))
for k, c in kind_tot.most_common(15): print(c, k)
json.dump(rows, open('relocated/out7/chain-depth.json', 'w'))
