"""Probe: derive fixtures from a parent by account-data mutations and report open sites hit.
Usage: mutprobe.py <set> <program> <parent fixture> <acct>:<off>:<hexbytes>[+<acct>:<off>:<hex>...] ..."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import sys, json, shutil
from pathlib import Path
X = Path((_SBF_EVIDENCE + '/callx-synthetic-exec'))
sys.path.insert(0, str(X / 'witness' / 'tools'))
import ts  # noqa
ts.W = X / 'witness' / sys.argv[1]
M = X.parent / 'callx-memory-paths'
prog = sys.argv[2]
parent = Path(sys.argv[3]) if sys.argv[3].startswith('/') else X / sys.argv[3]
wanted = {r['slot'] for r in map(json.loads, open(M / 'final/confirmed.jsonl'))
          if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
base = ts.load(parent)
for spec in sys.argv[4:]:
    fx = json.loads(json.dumps(base))
    for m in spec.split('+'):
        a, off, hx = m.split(':')
        a, off = int(a), int(off)
        d = bytearray.fromhex(fx['accounts'][a]['data'])
        b = bytes.fromhex(hx)
        d[off:off + len(b)] = b
        fx['accounts'][a]['data'] = d.hex()
    fp, res, err = ts.derive(prog, parent, fx, 'account data mutation %s' % spec)
    shutil.rmtree(ts.W / prog / 'runs', ignore_errors=True)
    got = sorted({s for s, t, st in res['pairs'] if s in wanted}) if res else None
    print(spec, fp.name, 'replay failed' if res is None else 'hits %s' % got, flush=True)
