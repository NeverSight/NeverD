"""Per-site execution proximity for the bound-only sites of the current ledger
(argv[2] names the output: census-open-<label>.json; includes concolic seeds,
mainnet seeds and concolic round traces).

Writes out7/census-open.json: for each open site, its owner function, whether
execution entered that function, reached any slot in it, executed a direct
call to it or a materialization that releases it."""
import bisect, collections, glob, json, os, struct, sys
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
rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
open_by = collections.defaultdict(list)
for r in rows:
    if r['disposition'] == 'relocated_closure_target_bound':
        open_by[r['sample']].append(r['slot'])
sites, tot = {}, collections.Counter()
for name in sorted(open_by):
    im = entry.Image(name)
    cert = json.loads((out / (name + '.json')).read_text())
    released = set(cert['released_slots'])
    starts = sorted({im.entry} | set(im.calls.values()) | released | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    ends = {f: (starts[i + 1] if i + 1 < len(starts) else len(im.ins)) for i, f in enumerate(starts)}
    rel = guided4.releases(im)
    by_target = collections.defaultdict(set)
    for pc, ts in rel.items():
        for t in ts:
            by_target[t].add(pc)
    executed = set()
    for path in glob.glob(str(X / 'out' / name / '**' / 'covered.bin'), recursive=True):
        executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
    extra = [str(p) for d in ('concolic/seeds', 'concolic/seeds-mainnet', 'concolic/c3', 'concolic/c4', 'concolic/verify-c2',
                              'concolic/verify-t-dexlab', 'concolic/t-dexlab') for p in (X / d / name).glob('**/*.regs')] \
        + [str(p) for p in (X / 'concolic').glob('verify-*/replay/%s/**/*.regs' % name)]
    for path in glob.glob(str(X / 'out' / name / '**' / '*.regs'), recursive=True) + glob.glob(str(M / 'traces' / name / '*.regs')) + extra:
        idp = path[:-5] + '.program_id'
        if os.path.exists(idp) and open(idp).read().strip() == programs[name]:
            data = Path(path).read_bytes()
            executed.update(struct.unpack_from('<Q', data, o + 88)[0] for o in range(0, len(data) - 95, 96))
    callers = collections.defaultdict(set)
    for c, f in im.calls.items():
        callers[f].add(c)
    for s in open_by[name]:
        f = owner(s)
        mats = by_target.get(f, set())
        if f in executed:
            k = 'function_entered'
        elif any(p in executed for p in range(f, ends[f])):
            k = 'function_partly'
        elif mats & executed:
            k = 'materialization_executed'
        elif any(c in executed for c in callers.get(f, ())):
            k = 'direct_call_executed'
        elif mats:
            k = 'materialization_never_executed'
        else:
            k = 'direct_calls_never_executed'
        tot[k] += 1
        sites.setdefault(name, {})[str(s)] = dict(owner=f, kind=k, executed_in_function=sum(p in executed for p in range(f, ends[f])),
                                                  function_size=ends[f] - f, direct_callers=len(callers.get(f, ())), materializations=len(mats))
owners = collections.Counter((n, v['owner']) for n, ss in sites.items() for v in ss.values())
(out / ('census-open-%s.json' % (sys.argv[2] if len(sys.argv) > 2 else 'base'))).write_text(json.dumps(dict(totals=dict(tot), owners=len(owners), sites=sites), indent=1) + '\n')
print(dict(tot), 'owner functions', len(owners), 'top', owners.most_common(8))
