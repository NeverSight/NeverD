"""Compare a batch's outputs with the recorded #3033 batch, request by request."""
import json, sys
from pathlib import Path
E = Path(__file__).resolve().parent
run = E / sys.argv[1]
old = {(r['sample'], r['mode'], r['kind']): r
       for r in json.loads((E.parent / 'callx-initializer-flow/run-candidate/all-requests.json').read_text())}
rows, identical, different, nonpass = [], 0, [], []
for mode in ('default', 'conditional'):
    rep = json.loads((run / mode / 'report.json').read_text())
    for a in rep['artifacts']:
        for kind, req in a['requests'].items():
            o = old[(a['name'], mode, kind)]
            row = dict(sample=a['name'], mode=mode, kind=kind, status=req['process_state'],
                       seconds=req['elapsed_seconds'], before=o['status'],
                       output=req.get('output_sha256'), before_output=o.get('output'))
            rows.append(row)
            if req['process_state'] != 'passed' or o['status'] != 'passed':
                nonpass.append(row)
            elif row['output'] == row['before_output']:
                identical += 1
            else:
                different.append(row)
out = dict(requests=len(rows), passed=sum(r['status'] == 'passed' for r in rows),
           identical=identical, different=different, nonpass=nonpass)
(run / 'comparison.json').write_text(json.dumps(out, indent=1) + '\n')
print(json.dumps(dict(out, different=len(different),
                      nonpass=[(r['sample'], r['mode'], r['kind'], r['status'], round(r['seconds'], 3), r['before']) for r in nonpass]),
                 indent=1))
