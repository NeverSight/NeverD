"""Projected-trace route search over synthetic LiteSVM traces.

Reuses the callx-coverage projection search (trace branch forks near open
sites -> origin registers and observed scratch words -> suffix routes ->
independent bit-vector check with input minimization). Only three inputs
change: the open-site set (this round's final/remaining.csv), the image class
(captured images of this round) and the trace index (clean replays of
synthetic inputs). Nothing here certifies a result; see certify.py.
"""
import csv, hashlib, json, os, sys
from pathlib import Path

E = Path(sys.argv[1]).resolve()          # callx-memory-paths
X = Path(sys.argv[2]).resolve()          # callx-synthetic-exec
names = sys.argv[3:]
os.chdir(E)
sys.path.insert(0, str(E))
import entry                             # loads callx-coverage common/image
import search                            # callx-coverage projection search

open_sites = {(r['sample'], int(r['slot'])) for r in csv.DictReader(open(E / 'final' / 'remaining.csv'))}
programs = {l.split('\t')[0]: l.rstrip('\n').split('\t') for l in open(X / 'programs.tsv')}
out = X / 'projection-c1' / 'search'
out.mkdir(parents=True, exist_ok=True)

def index_for(n):
    rows = {}
    for regs in sorted((X / 'projection-c1' / 'traces' / n / 'traces').glob('*.regs')):
        data = regs.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        assert regs.stem == digest[:16]
        assert regs.with_suffix('.exec.sha256').read_text() == programs[n][4]
        rows[digest] = dict(sample=n, trace=str(regs), trace_sha256=digest, elf_sha256=programs[n][4])
    return rows

search.left = open_sites
search.ns = {n for n, s in open_sites}
search.out = out
search.Image = entry.Image
for n in names:
    search.index = index_for(n)
    search.process(n)
