"""How close existing executions came to each open site."""
import bisect, collections, glob, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
out = Path(sys.argv[1]).resolve()
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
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
per = {}
for name in sorted(open_by):
    cert = json.loads((out / (name + '.json')).read_text())
    im = entry.Image(name)
    executed = set()
    for path in glob.glob(str(X / 'out' / name / '**' / 'covered.bin'), recursive=True):
        executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
    for path in glob.glob(str(X / 'out' / name / '**' / '*.regs'), recursive=True) + glob.glob(str(M / 'traces' / name / '*.regs')):
        idp = path[:-5] + '.program_id'
        if os.path.exists(idp) and open(idp).read().strip() == programs[name]:
            data = Path(path).read_bytes()
            executed.update(struct.unpack_from('<Q', data, o + 88)[0] for o in range(0, len(data) - 95, 96))
    released = set(cert['released_slots'])
    starts = sorted({im.entry} | set(im.calls.values()) | released | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    ends = {f: (starts[i + 1] if i + 1 < len(starts) else len(im.ins)) for i, f in enumerate(starts)}
    c = collections.Counter()
    for s in open_by[name]:
        f = owner(s)
        if s in executed:
            c['site_executed'] += 1
        elif f in executed:
            c['function_entered'] += 1
        elif any(p in executed for p in range(f, ends[f])):
            c['function_partly'] += 1
        else:
            c['function_never'] += 1
    per[name] = dict(c, executed=len(executed))
    tot.update(c)
print(dict(tot))
json.dump(per, open(out / 'proximity.json', 'w'), indent=1)
for n, v in sorted(per.items(), key=lambda kv: -kv[1].get('function_entered', 0))[:12]:
    print(n, v)
