"""Hand-derived witness fixtures for the token-swap family (helpers)."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import hashlib, json, subprocess, sys
from pathlib import Path
import numpy as np
X = Path((_SBF_EVIDENCE + '/callx-synthetic-exec'))
REPLAYER = X / 'harness/target/release/sbf-explore'
ASSETS = Path(_SBF_ASSETS)
W = X / 'witness' / 'w1'
PROGRAMS = {}
for line in open(X / 'programs.tsv'):
    n, f, pid, loader, sha = line.rstrip('\n').split('\t')
    PROGRAMS[n] = (f, pid, loader, sha)
B58 = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'

def b58d(s):
    n = 0
    for c in s:
        n = n * 58 + B58.index(c)
    b = n.to_bytes(32, 'big')
    return b

def b58e(b):
    n = int.from_bytes(b, 'big')
    s = ''
    while n:
        n, r = divmod(n, 58)
        s = B58[r] + s
    pad = len(b) - len(b.lstrip(b'\0'))
    return '1' * pad + s

def run(prog, args, out):
    f, pid, loader, sha = PROGRAMS[prog]
    out.mkdir(parents=True, exist_ok=True)
    p = subprocess.run([str(REPLAYER), '--so', str(ASSETS / f), '--program-id', pid, '--loader', loader,
                        '--out', str(out)] + args, capture_output=True, text=True, cwd=out, timeout=300)
    if p.returncode:
        return None, p.stderr[-2000:]
    doc = json.loads(p.stdout.strip().splitlines()[-1])
    traces = [out / 'traces' / (t + '.regs') for t in doc['traces']
              if (out / 'traces' / (t + '.program_id')).read_text().strip() == pid]
    return dict(pairs=[tuple(x) for x in doc['pairs']], traces=traces), p.stderr[-2000:]

def realize(prog, src):
    src = Path(src)
    out = W / prog / 'seeds' / src.stem
    if not (out / 'fixtures').is_dir():
        res, err = run(prog, ['--realize', str(src)], out)
        assert res, err
    return sorted((out / 'fixtures').glob('*.json'))[-1]

def load(p):
    return json.loads(Path(p).read_text())

def derive(prog, parent, fx, note):
    fx = json.loads(json.dumps(fx))
    fx.pop('derived', None)
    blob = json.dumps(fx, sort_keys=True).encode()
    h = hashlib.sha256(blob).hexdigest()[:16]
    fx['derived'] = dict(parent=str(Path(parent).resolve()), recipe=note)
    fp = W / prog / 'fixtures' / (h + '.json')
    fp.parent.mkdir(parents=True, exist_ok=True)
    fp.write_text(json.dumps(fx, indent=1))
    res, err = run(prog, ['--replay', str(fp)], W / prog / 'runs' / h)
    return fp, res, err

def pcs_tail(regs, n=40):
    R = np.fromfile(regs, dtype='<u8').reshape(-1, 12)
    return R[-n:, 11].tolist(), len(R)

def acct(fx, key):
    for i, a in enumerate(fx['accounts']):
        if a['key'] == key:
            return i
    return None
