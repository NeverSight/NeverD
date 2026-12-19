"""Compare the relocated batch with the #3033 batch and the standalone run.

Existing kinds must match #3033 byte for byte. Each relocated-closure output
must equal the standalone certificate the checker accepted, in both modes.
"""
import hashlib, json, sys
from pathlib import Path
E = Path(__file__).resolve().parent
run, standalone = E / sys.argv[1], E / sys.argv[2]
old = {(r['sample'], r['mode'], r['kind']): r
       for r in json.loads((E.parent / 'callx-initializer-flow/run-candidate/all-requests.json').read_text())}
rows, identical, different, nonpass = [], 0, [], []
for mode in ('default', 'conditional'):
    rep = json.loads((run / mode / 'report.json').read_text())
    for a in rep['artifacts']:
        for kind, req in a['requests'].items():
            if kind == 'callx-relocated-closure':
                expected = hashlib.sha256((standalone / (a['name'] + '.json')).read_bytes()).hexdigest()
                before = 'standalone'
            else:
                o = old[(a['name'], mode, kind)]
                expected, before = (o.get('output'), o['status'])
            row = dict(sample=a['name'], mode=mode, kind=kind, status=req['process_state'],
                       seconds=req['elapsed_seconds'], before=before,
                       output=req.get('output_sha256'), before_output=expected)
            rows.append(row)
            if req['process_state'] != 'passed' or before not in ('passed', 'standalone'):
                nonpass.append(row)
            elif row['output'] == row['before_output']:
                identical += 1
            else:
                different.append(row)
out = dict(requests=len(rows), passed=sum(r['status'] == 'passed' for r in rows),
           identical=identical, different=different, nonpass=nonpass,
           max_relocated_seconds=max(r['seconds'] for r in rows if r['kind'] == 'callx-relocated-closure'))
(run / 'comparison.json').write_text(json.dumps(out, indent=1) + '\n')
print(json.dumps(dict(out, different=len(different),
                      nonpass=[(r['sample'], r['mode'], r['kind'], r['status'], round(r['seconds'], 3), r['before']) for r in nonpass]),
                 indent=1))
