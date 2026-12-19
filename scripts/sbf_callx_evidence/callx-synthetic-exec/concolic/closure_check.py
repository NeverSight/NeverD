"""Falsification check of the relocated closure on concolic and mainnet
traces: every executed slot must lie in the certificate's reachable ranges,
every CALLX target in its released set. Reads all traces kept under the
given directories (target program traces only)."""
import bisect, collections, json, sys
from pathlib import Path
import numpy as np
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402
CERT = steer.MP / 'relocated' / 'out7'
roots = [Path(p) for p in sys.argv[1:]]
by = collections.defaultdict(list)
for root in roots:
    for r in root.rglob('*.regs'):
        pid = r.with_suffix('.program_id').read_text().strip() if r.with_suffix('.program_id').exists() else None
        name = next((n for n, row in steer.PROGRAMS.items() if row[2] == pid), None)
        if name:
            by[name].append(r)
report, violations = {}, []
for name, traces in sorted(by.items()):
    cert = json.loads((CERT / (name + '.json')).read_text())
    ranges = cert['reachable_ranges']
    starts = [a for a, b in ranges]
    released = set(cert['released_slots'])
    im = sbfsym.entry.Image(name)
    slots, pairs = set(), set()
    for r in traces:
        P = np.fromfile(r, dtype='<u8').reshape(-1, 12)[:, 11].tolist()
        slots.update(P)
        for t in range(len(P) - 1):
            if im.op[im.ins[P[t]][0]][1] == 'CallX':
                pairs.add((P[t], P[t + 1]))
    outside = [s for s in slots if not (lambda i: i >= 0 and s < ranges[i][1])(bisect.bisect_right(starts, s) - 1)]
    unreleased = [(a, b) for a, b in pairs if b not in released]
    report[name] = dict(traces=len(traces), slots=len(slots), callx_pairs=len(pairs), outside=len(outside), unreleased=len(unreleased))
    if outside or unreleased:
        violations.append(dict(program=name, outside=sorted(outside)[:20], unreleased=sorted(unreleased)[:20]))
out = HERE / 'closure-check.json'
out.write_text(json.dumps(dict(programs=report, violations=violations), indent=1) + '\n')
print(json.dumps(dict(programs=len(report), traces=sum(r['traces'] for r in report.values()),
                      slots=sum(r['slots'] for r in report.values()), pairs=sum(r['callx_pairs'] for r in report.values()),
                      violations=len(violations))))
