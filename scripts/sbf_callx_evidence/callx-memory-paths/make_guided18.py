"""Gather the routes the escape search found that the ordinary route rule
already certifies (fd_collect.py 'ordinary' lists) into guided18 for the
standard screen (checking.py) and certification (certify_memory.py)."""
import json
from pathlib import Path
HERE = Path(__file__).resolve().parent
out = HERE / 'guided18'
out.mkdir(exist_ok=True)
total = 0
for f in sorted((HERE / 'fd1').glob('*.json')):
    d = json.loads(f.read_text())
    cands = d.get('ordinary', [])
    total += len(cands)
    (out / f.name).write_text(json.dumps(dict(sample=d['sample'], candidates=cands, stats=[], scheduled=[c['site'] for c in cands]),
                                         indent=1) + '\n')
print('guided18 candidates', total)
