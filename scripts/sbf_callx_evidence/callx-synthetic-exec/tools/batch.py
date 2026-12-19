"""Run the explorer over the frozen corpus in parallel rounds."""
import argparse, concurrent.futures as cf, csv, json, os, subprocess, sys, time, zlib
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--root', required=True)          # callx-synthetic-exec directory
ap.add_argument('--assets', required=True)
ap.add_argument('--round', required=True)
ap.add_argument('--resume-round')
ap.add_argument('--seconds', type=int, default=180)
ap.add_argument('--jobs', type=int, default=8)
ap.add_argument('--only', nargs='*')
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--exe', default='harness/target/release/sbf-explore')
ap.add_argument('--open-only')
ap.add_argument('--extra', default='')
a = ap.parse_args()
root = Path(a.root)
exe = root / a.exe
rows = [l.rstrip('\n').split('\t') for l in open(root / 'programs.tsv')]
if a.only:
    rows = [r for r in rows if r[0] in a.only]
if a.open_only:
    import csv as _csv
    open_names = {r['sample'] for r in _csv.DictReader(open(a.open_only))}
    rows = [r for r in rows if r[0] in open_names]

def run(r):
    name, fname, pid, loader, sha = r
    out = root / 'out' / name / a.round
    out.mkdir(parents=True, exist_ok=True)
    cmd = [str(exe), '--so', str(Path(a.assets) / fname), '--program-id', pid, '--loader', loader,
           '--out', str(out), '--seconds', str(a.seconds), '--seed', str(a.seed + zlib.crc32(name.encode()) % 100000)]
    cmd += a.extra.replace('{name}', name).split()
    if a.resume_round:
        prev = root / 'out' / name / a.resume_round / 'corpus.jsonl'
        if prev.exists():
            cmd += ['--resume', str(prev)]
    t = time.time()
    with open(out / 'stderr.txt', 'w') as err:
        p = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=err, cwd=out)
    return name, p.returncode, time.time() - t

with cf.ThreadPoolExecutor(a.jobs) as ex:
    for name, code, sec in ex.map(run, rows):
        print(f'{name}\texit={code}\t{sec:.0f}s', flush=True)
