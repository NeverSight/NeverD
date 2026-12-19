"""Check every executed program slot against the relocated closure's reach.

Sources: explorer coverage bitmaps (one byte per text slot) and LiteSVM
register traces (rows of r0..r10 and pc), kept only when the trace's program
id is the program under test. Any executed slot outside the closure's
reachable ranges falsifies the premise or the analysis.
"""
import bisect, collections, csv, glob, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
out = Path(sys.argv[1])
programs = {}
for line in open(X / 'programs.tsv'):
    name, so, pid, loader, sha = line.rstrip('\n').split('\t')
    programs[name] = pid
report = {}
violations = []
for name, pid in sorted(programs.items()):
    proof = json.loads((out / (name + '.json')).read_text())
    callx = set(json.loads((out / 'callx-slots.json').read_text()).get(name, []))
    released = set(proof['released_slots'])
    ranges = proof['reachable_ranges']
    starts = [r[0] for r in ranges]

    def reached(slot):
        i = bisect.bisect_right(starts, slot) - 1
        return i >= 0 and slot < ranges[i][1]

    executed = set()
    pairs = set()
    maps = 0
    for path in glob.glob(str(X / 'out' / name / '**' / 'pairs.csv'), recursive=True):
        pairs.update((int(r['callx_slot']), int(r['target_slot'])) for r in csv.DictReader(open(path)))
    for path in glob.glob(str(X / 'out' / name / '*' / 'covered.bin')) + \
            glob.glob(str(X / 'out' / name / '*' / '*' / 'covered.bin')):
        data = Path(path).read_bytes()
        executed.update(i for i, b in enumerate(data) if b)
        maps += 1
    traces = skipped = 0
    for path in glob.glob(str(X / 'out' / name / '**' / '*.regs'), recursive=True) + \
            glob.glob(str(M / 'traces' / name / '*.regs')):
        id_path = path[:-len('.regs')] + '.program_id'
        if not os.path.exists(id_path) or open(id_path).read().strip() != pid:
            skipped += 1
            continue
        data = Path(path).read_bytes()
        pcs = [struct.unpack_from('<Q', data, o + 88)[0] for o in range(0, len(data) - 95, 96)]
        executed.update(pcs)
        pairs.update((a, b) for a, b in zip(pcs, pcs[1:]) if a in callx)
        traces += 1
    bad = sorted(s for s in executed if not reached(s))
    unreleased = sorted((a, b) for a, b in pairs if b not in released)
    withheld = set(proof['panic_only_materializations'])
    hit = sorted(withheld & executed)
    if bad or unreleased:
        violations.append((name, len(bad), bad[:20], len(unreleased), unreleased[:20]))
    report[name] = {'coverage_maps': maps, 'traces': traces, 'other_program_traces': skipped,
                    'executed_slots': len(executed), 'outside_reach': len(bad),
                    'callx_pairs': len(pairs), 'callx_sites': len({a for a, _ in pairs}),
                    'targets_not_released': len(unreleased),
                    'panic_only_lddw': len(withheld), 'panic_only_lddw_executed': len(hit)}
total = collections.Counter()
for v in report.values():
    total.update({k: v[k] for k in ('coverage_maps', 'traces', 'executed_slots', 'outside_reach',
                                    'callx_pairs', 'callx_sites', 'targets_not_released',
                                    'panic_only_lddw', 'panic_only_lddw_executed')})
json.dump({'programs': report, 'total': total, 'violations': violations},
          open(out / 'trace-check.json', 'w'), indent=1)
print(dict(total))
print('violations', violations[:10])
