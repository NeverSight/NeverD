"""Compare a batch with the previous release batch (run-relocated) request by request.

Every request of every kind in both modes must have the same process state, and
a passed request must have the byte-identical output digest. Timeouts and other
non-passing requests are listed with their elapsed time; they are not filled
from the earlier batch. Usage: compare_batches.py <run> [<previous run>]"""
import json, sys
from pathlib import Path
E = Path(__file__).resolve().parent
run = E / sys.argv[1]
before = E / (sys.argv[2] if len(sys.argv) > 2 else 'run-relocated')


def requests(folder):
    out = {}
    for mode in ('default', 'conditional'):
        rep = json.loads((folder / mode / 'report.json').read_text())
        for a in rep['artifacts']:
            for kind, req in a['requests'].items():
                out[(a['name'], mode, kind)] = req
    return out


new, old = requests(run), requests(before)
assert set(new) == set(old), 'request sets differ'
rows, identical, different, nonpass = [], 0, [], []
for key in sorted(new):
    a, b = new[key], old[key]
    row = dict(sample=key[0], mode=key[1], kind=key[2], status=a['process_state'], before_status=b['process_state'],
               seconds=a['elapsed_seconds'], output=a.get('output_sha256'), before_output=b.get('output_sha256'))
    rows.append(row)
    if a['process_state'] != 'passed' or b['process_state'] != 'passed':
        nonpass.append(row)
    elif row['output'] == row['before_output']:
        identical += 1
    else:
        different.append(row)
out = dict(run=run.name, previous=before.name, requests=len(rows), passed=sum(r['status'] == 'passed' for r in rows),
           identical=identical, different=different, nonpass=nonpass,
           max_seconds=max(r['seconds'] for r in rows))
(run / 'comparison.json').write_text(json.dumps(out, indent=1) + '\n')
print(json.dumps(dict(out, different=len(different),
                      nonpass=[(r['sample'], r['mode'], r['kind'], r['status'], r['before_status'], round(r['seconds'], 3))
                               for r in nonpass]), indent=1))
