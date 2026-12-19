"""Build concolic seeds from position-instruction derivations (pda_fix + pre-state): realize into
witness/w2seeds/<program>/seeds, derive (ata_fix + pda_fix), replay, and copy each derived fixture
(with its `derived` chain) plus its program trace into concolic/seeds-w2/<program>/<hash>/.
Keeps only runs that execute more than MIN steps. Usage: mk_w2seeds.py <program> <subdir> <idl> [min_steps]"""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import glob, json, os, shutil, sys
from pathlib import Path
import numpy as np
X = Path((_SBF_EVIDENCE + '/callx-synthetic-exec'))
sys.path.insert(0, str(X / 'witness/tools'))
import ts, ata_sweep, pda_fix
ts.W = X / 'witness' / 'w2seeds'
prog, sub, idlp = sys.argv[1], sys.argv[2], sys.argv[3]
MIN = int(sys.argv[4]) if len(sys.argv) > 4 else 20000
idl = json.load(open(idlp))
pid = ts.PROGRAMS[prog][1]
dst = X / 'concolic' / 'seeds-w2' / prog
n = 0
for src in sorted(glob.glob(str(X / 'mainnet' / sub / prog / '*.json'))):
    if src.endswith('done.json'): continue
    use = src
    for suf in ('s', 'p'):
        s2 = X / 'mainnet' / (sub + suf) / prog / Path(src).name
        if s2.exists(): use = str(s2)
    if not any(a['signer'] for a in json.load(open(use))['accounts']): continue
    try:
        root = ts.realize(prog, use)
    except AssertionError:
        continue
    fx, ch = ata_sweep.fix(ts.load(root))
    if fx is None: continue
    fx2, ch2 = pda_fix.fix(fx, idl)
    if fx2 is None: fx2, ch2 = fx, []
    fp, res, err = ts.derive(prog, root, fx2, 'ata_fix %s pda_fix %s' % (ch, ch2))
    if not res or not res['traces']:
        continue
    tr = max(res['traces'], key=lambda t: t.stat().st_size)
    steps = tr.stat().st_size // 96
    if steps < MIN:
        continue
    h = fp.stem
    d = dst / h
    (d / 'fixtures').mkdir(parents=True, exist_ok=True)
    (d / 'traces').mkdir(parents=True, exist_ok=True)
    shutil.copy(fp, d / 'fixtures' / fp.name)
    shutil.copy(tr, d / 'traces' / tr.name)
    shutil.copy(tr.with_suffix('.program_id'), d / 'traces' / tr.with_suffix('.program_id').name)
    n += 1
    print(prog, Path(src).stem, 'steps', steps, '->', d, flush=True)
shutil.rmtree(ts.W / prog / 'runs', ignore_errors=True)
print(prog, 'seeds', n)
