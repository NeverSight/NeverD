"""For each open site: was any LDDW that releases its function ever executed?"""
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
    if r['disposition'] == 'no_target_or_unreachable_evidence':
        open_by[r['sample']].append(r['slot'])
tot = collections.Counter()
for name in sorted(open_by):
    im = entry.Image(name)
    cert = json.loads((out / (name + '.json')).read_text())
    released = set(cert['released_slots'])
    starts = sorted({im.entry} | set(im.calls.values()) | released | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    rel = guided4.releases(im)
    by_target = collections.defaultdict(set)
    for pc, ts in rel.items():
        for t in ts:
            by_target[t].add(pc)
    executed = set()
    for path in glob.glob(str(X / 'out' / name / '**' / 'covered.bin'), recursive=True):
        executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
    for path in glob.glob(str(X / 'out' / name / '**' / '*.regs'), recursive=True) + glob.glob(str(M / 'traces' / name / '*.regs')):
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
            tot['function_executed'] += 1
        elif mats & executed:
            tot['materialization_executed_function_not'] += 1
        elif mats:
            tot['materialization_never_executed'] += 1
        elif any(c in executed for c in callers.get(f, ())):
            tot['direct_caller_call_executed'] += 1
        else:
            tot['no_materialization_no_executed_call'] += 1
print(dict(tot))
