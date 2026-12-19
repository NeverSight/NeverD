"""Pipeline: as mainnet fixtures for a program complete (m1/<name>/done.json),
realize them into concolic seeds and run the directed concolic search for
that program (round c3). Runs until every program has been searched."""
import json, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
X = HERE.parent
C = X / 'concolic'
src = HERE / 'm1'
out = C / 'c3'
budget = sys.argv[1] if len(sys.argv) > 1 else '1200'
extra_args = sys.argv[2:] or ['--extra', '--lengths', '--direct']
names = [l.split('\t')[0] for l in open(X / 'programs.tsv')]
out.mkdir(parents=True, exist_ok=True)
started = set()


def work(name):
    subprocess.run([sys.executable, '-B', str(HERE / 'realize_seeds.py'), str(src), name], capture_output=True, text=True)
    p = subprocess.run([sys.executable, '-B', str(C / 'steer.py'), name, '--out', str(out), '--budget', budget, *extra_args],
                       capture_output=True, text=True)
    (out / (name + '.log')).write_text(p.stdout + p.stderr)
    return name, (p.stdout.strip().splitlines() or ['exit %d' % p.returncode])[-1]


with ThreadPoolExecutor(6) as pool:
    futures = []
    while len(started) < len(names):
        for n in names:
            if n not in started and (src / n / 'done.json').exists():
                started.add(n)
                futures.append(pool.submit(work, n))
        done = [f for f in futures if f.done()]
        for f in done:
            futures.remove(f)
            n, line = f.result()
            print(n, line, flush=True)
        time.sleep(20)
    for f in futures:
        n, line = f.result()
        print(n, line, flush=True)
print('pipeline done', flush=True)
