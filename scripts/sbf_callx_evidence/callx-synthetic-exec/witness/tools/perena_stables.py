"""Probe: perena compound with more stables; each added stable gets fresh constructed accounts
(copies of stable i % old's remaining-account triple, new keys) and the pool's pair entry points at
them (x_mint +144, x_vault +176). Program-id placeholders (None) are kept as they are."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import sys, json, shutil, hashlib
from pathlib import Path
X = Path((_SBF_EVIDENCE + '/callx-synthetic-exec'))
sys.path.insert(0, str(X / 'witness' / 'tools'))
import ts  # noqa
ts.W = X / 'witness' / sys.argv[1]
M = X.parent / 'callx-memory-paths'
prog = 'perena'
wanted = {r['slot'] for r in map(json.loads, open(M / 'final/confirmed.jsonl'))
          if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
parent = X / 'witness/w2/perena/fixtures' / (sys.argv[2] + '.json')
base = ts.load(parent)
first, width = 7, 3
def fresh(tag):
    return ts.b58e(hashlib.sha256(('perena-stable-' + tag).encode()).digest())
def variant(n, wmode):
    fx = json.loads(json.dumps(base))
    d = bytearray.fromhex(fx['accounts'][0]['data'])
    old = d[3893]
    d[3893] = n
    accts = fx['accounts']
    for i in range(old, n):
        src = 152 + 368 * (i % old)
        dst = 152 + 368 * i
        d[dst:dst + 368] = d[src:src + 368]
        d[dst + 233] = i
        trip = []
        for j in range(width):
            k = first + width * (i % old) + j
            a = json.loads(json.dumps(accts[k]))
            if a['executable'] or a['known'] or a['signer']:
                # a None placeholder (the program id) cannot be appended twice: use a fresh copy
                # of stable 0's account in that position
                a = json.loads(json.dumps(accts[first + j]))
            trip.append(a)
        mint_old = trip[2]['key']
        mint_new = fresh('%d-mint' % i)
        for j, a in enumerate(trip):
            nk = mint_new if j == 2 else fresh('%d-%d' % (i, j))
            oldkey = ts.b58d(a['key'])
            for off in (144, 176):
                if bytes(d[dst + off:dst + off + 32]) == oldkey:
                    d[dst + off:dst + off + 32] = ts.b58d(nk)
            a['key'] = nk
            a.pop('dup_of', None)
            ad = bytearray.fromhex(a['data'])
            if j < 2 and len(ad) >= 64 and bytes(ad[:32]) in (ts.b58d(mint_old), ts.b58d(accts[first + 2]['key'])):
                ad[:32] = ts.b58d(mint_new)            # token account: its mint is the new mint
                a['data'] = ad.hex()
            accts.append(a)
    if wmode == 'even':
        w = [10000 // n] * n
        w[-1] += 10000 - sum(w)
        for i in range(10):
            d[3832 + 4 * i:3836 + 4 * i] = (w[i] if i < n else 0).to_bytes(4, 'little')
    fx['accounts'][0]['data'] = d.hex()
    return fx
for n in [int(x) for x in sys.argv[3].split(',')]:
    for wmode in sys.argv[4].split(','):
        fx = variant(n, wmode)
        fp, res, err = ts.derive(prog, parent, fx, 'num_stables %d: pairs copied cyclically (pair_index set, x_mint/x_vault moved to fresh constructed copies of the stable\'s accounts), weights %s' % (n, wmode))
        shutil.rmtree(ts.W / prog / 'runs', ignore_errors=True)
        got = sorted({s for s, t, st in res['pairs'] if s in wanted}) if res else None
        print(n, wmode, fp.name, len(fx['accounts']), 'replay failed: %s' % (err or '')[-300:] if res is None else 'hits %s' % got, flush=True)
