"""Replay each program's round-5 corpus (realizable inputs) on the unmodified
runtime and keep every distinct trace that passes near an open site."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import concurrent.futures as cf, json, subprocess, sys
from pathlib import Path
X = Path(__file__).resolve().parents[1]
A = Path(_SBF_ASSETS)
rows = {l.split('\t')[0]: l.rstrip('\n').split('\t') for l in open(X / 'programs.tsv')}
names = sys.argv[1:] or sorted(p.stem for p in (X / 'projection-r7' / 'keep').glob('*.bin'))


def run(n):
    name, fname, pid, loader, sha = rows[n]
    corpus = X / 'out' / n / 'r7' / 'corpus.jsonl'
    if not corpus.exists():
        return n, 'no corpus'
    out = X / 'projection-r7' / 'traces' / n
    if (out / 'done.json').exists():
        return n, 'done'
    out.mkdir(parents=True, exist_ok=True)
    cmd = [str(X / 'harness/target/release/sbf-explore'), '--so', str(A / fname), '--program-id', pid,
           '--loader', loader, '--out', str(out), '--replay-corpus', str(corpus),
           '--keep-pcs', str(X / 'projection-r7' / 'keep' / (n + '.bin'))]
    p = subprocess.run(cmd, capture_output=True, text=True, cwd=out, timeout=7200)
    line = (p.stdout.strip().splitlines() or ['{}'])[-1]
    (out / 'done.json').write_text(json.dumps(dict(exit=p.returncode, summary=line)) + '\n')
    return n, line


with cf.ThreadPoolExecutor(4) as ex:
    for n, s in ex.map(run, names):
        print(n, s, flush=True)
