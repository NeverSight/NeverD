"""Execution frontier of each bound-only site.

Backward search from the site over instructions never executed, through
direct calls to callers. Where an executed instruction precedes an unexecuted
one, record the edge: a conditional branch never taken in that direction, an
executed instruction whose next slot never ran (a call that never returned
or a run that stopped), or a materialization that ran while the function it releases never did.
A function entered only by dispatch is continued from the LDDWs that
materialize it; one without any is a dispatch-only entry.
Writes out7/frontier.json."""
import collections, glob, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
out = Path(sys.argv[1]).resolve()
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
import guided4  # noqa: E402  (releases())
programs = {}
for line in open(X / 'programs.tsv'):
    name, so, pid, loader, sha = line.rstrip('\n').split('\t')
    programs[name] = pid
census = json.loads((out / 'census-open.json').read_text())['sites']
result, totals = {}, collections.Counter()
for name in sorted(census):
    im = entry.Image(name)
    executed = set()
    for path in glob.glob(str(X / 'out' / name / '**' / 'covered.bin'), recursive=True):
        executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
    for path in glob.glob(str(X / 'out' / name / '**' / '*.regs'), recursive=True) + glob.glob(str(M / 'traces' / name / '*.regs')):
        idp = path[:-5] + '.program_id'
        if os.path.exists(idp) and open(idp).read().strip() == programs[name]:
            data = Path(path).read_bytes()
            executed.update(struct.unpack_from('<Q', data, o + 88)[0] for o in range(0, len(data) - 95, 96))
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)
    materializers = collections.defaultdict(list)
    for pc, ts in guided4.releases(im).items():
        for t in ts:
            materializers[t].append(pc)
    per = {}
    for s in map(int, census[name]):
        dist, todo, edges = {s: 0}, collections.deque([s]), []
        while todo:
            u = todo.popleft()
            preds = list(im.pred.get(u, [])) + callers.get(u, [])
            if not im.pred.get(u) and not callers.get(u) and u != im.entry:
                # Entered only by dispatch: continue from the LDDWs that
                # materialize this function's address or a vtable holding it.
                preds = materializers.get(u, [])
                if not preds:
                    edges.append(dict(kind='dispatch_only_entry', at=u, distance=dist[u]))
            for p in preds:
                if p in executed:
                    op, d, s_, off, imm = im.ins[p]
                    kind, form = im.op[op][1], im.op[op][2]
                    if op == 0x18 and u not in im.after.get(p, ()):
                        k = 'materialized_not_dispatched'
                    elif form in ('BranchImm', 'BranchReg'):
                        k = 'branch'
                    elif p in im.calls and im.calls[p] == u:
                        k = 'call'      # cannot happen unless coverage is partial
                    elif kind in ('Call', 'CallX'):
                        k = 'call_never_returned'
                    else:
                        k = 'stopped'
                    edges.append(dict(kind=k, at=p, to=u, distance=dist[u] + 1))
                elif p not in dist:
                    dist[p] = dist[u] + 1
                    todo.append(p)
        best = min((e['distance'] for e in edges), default=None)
        per[str(s)] = dict(edges=sorted(edges, key=lambda e: e['distance'])[:40], nearest=best,
                           kinds=dict(collections.Counter(e['kind'] for e in edges)), searched=len(dist))
        totals['sites'] += 1
        totals['with_' + (min(edges, key=lambda e: e['distance'])['kind'] if edges else 'none')] += 1
    result[name] = per
(out / 'frontier.json').write_text(json.dumps(dict(totals=dict(totals), sites=result), indent=1) + '\n')
print(dict(totals))
