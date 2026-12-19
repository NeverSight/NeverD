"""Run the directed concolic search over every program with open sites."""
import json, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import steer  # noqa: E402

out = Path(sys.argv[1])
budget = sys.argv[2] if len(sys.argv) > 2 else '900'
jobs = int(sys.argv[3]) if len(sys.argv) > 3 else 8
extra = sys.argv[4:]
out.mkdir(parents=True, exist_ok=True)
names = [n for n in sorted(steer.PROGRAMS) if steer.open_sites(n) and steer.realized_seeds(n)]


def one(name):
    if (out / name / 'result.json').exists():
        return name, 'done'
    p = subprocess.run([sys.executable, '-B', str(HERE / 'steer.py'), name, '--out', str(out), '--budget', budget, *extra],
                       capture_output=True, text=True)
    (out / (name + '.log')).write_text(p.stdout + p.stderr)
    return name, p.stdout.strip().splitlines()[-1] if p.stdout.strip() else 'exit %d' % p.returncode


with ThreadPoolExecutor(jobs) as pool:
    for name, line in pool.map(one, names):
        print(name, line, flush=True)
hits = {}
for r in sorted(out.glob('*/result.json')):
    doc = json.loads(r.read_text())
    hits[r.parent.name] = len(doc['hits'])
print(json.dumps(dict(programs=len(names), hits=sum(hits.values()), by_program={k: v for k, v in hits.items() if v})))
