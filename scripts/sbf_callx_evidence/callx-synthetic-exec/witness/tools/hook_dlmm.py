"""DLMM swap2 transfer-hook recipe probe (see hook_orca.py): the input mint (Token-2022) gets a
TransferHook extension; the remaining accounts get one unrelated account in front (hook slices are
parsed before the bin arrays: the bin arrays shift one slot and the last is appended), and the
instruction's RemainingAccountsInfo lists TransferHookX/Y of length 1."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import glob, json, os, shutil, sys
from pathlib import Path
X = Path((_SBF_EVIDENCE + '/callx-synthetic-exec'))
E = X.parent / 'callx-memory-paths'
sys.path.insert(0, str(X / 'witness/tools'))
import ts, ata_sweep, pda_fix
from hook_common import add_hook, HOOK_PROGRAM, OTHER, T22  # noqa
ts.W = Path(sys.argv[1]) if len(sys.argv) > 1 else X / 'witness' / 'w2probe'
prog = 'meteora-dlmm'
idl = json.load(open(X / 'witness/idl/meteora-dlmm.json'))
open_sites = {r['slot'] for r in map(json.loads, open(E / 'final/confirmed.jsonl')) if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
total = {}
for src in sorted(glob.glob(str(X / 'mainnet/m*/meteora-dlmm/*.json'))):
    sub = src.split('/mainnet/')[1].split('/')[0]
    if src.endswith('done.json') or sub.endswith(('s', 'p')):
        continue
    d = json.load(open(src))
    ins = pda_fix.instruction(idl, d['data'])
    if not ins or ins['name'] != 'swap2':
        continue
    raw = bytes.fromhex(d['data'])
    n = int.from_bytes(raw[24:28], 'little')
    if n != 0 or len(raw) != 28:
        print(Path(src).stem, 'existing slices', raw[24:].hex()); continue
    A0 = d['accounts']
    in_mint = bytes.fromhex(A0[4]['data'])[0:32] if len(A0[4]['data']) >= 64 else None
    xm, ym = ts.b58d(A0[6]['key']), ts.b58d(A0[7]['key'])
    if in_mint == xm: mi, st = 6, 0
    elif in_mint == ym: mi, st = 7, 1
    else:
        print(Path(src).stem, 'input mint unknown'); continue
    if A0[mi]['owner'] != T22:
        continue
    use = src
    s2 = X / 'mainnet' / (sub + 's') / prog / Path(src).name
    if s2.exists(): use = str(s2)
    if not any(a['signer'] for a in json.load(open(use))['accounts']):
        print(Path(src).stem, 'no signer'); continue
    try:
        root = ts.realize(prog, use)
    except AssertionError:
        print(Path(src).stem, 'realize failed'); continue
    fx, ch = ata_sweep.fix(ts.load(root))
    if fx is None: continue
    A = fx['accounts']
    nd = add_hook(bytes.fromhex(A[mi]['data']))
    if nd is None:
        print(Path(src).stem, 'hook not addable'); continue
    A[mi]['data'] = nd.hex()
    rest = A[16:]
    if not rest or any(a['signer'] or a['known'] for a in rest):
        print(Path(src).stem, 'no plain remaining accounts'); continue
    moved = [dict(r) for r in rest]
    last = dict(moved[-1])
    # slot 16 takes the unrelated account; slots 17.. take the bin arrays shifted by one
    for k in range(len(rest)):
        tgt = A[16 + k]
        srcacc = dict(key=ts.b58e(OTHER), owner='11111111111111111111111111111111', lamports=0, data='') if k == 0 else moved[k - 1]
        for f in ('key', 'owner', 'lamports', 'data'):
            tgt[f] = srcacc[f]
    A.append(dict(key=last['key'], known=False, owner=last['owner'], lamports=last['lamports'], data=last['data'],
                  executable=False, signer=False, writable=True))
    fx['data'] = (raw[:24] + (1).to_bytes(4, 'little') + bytes([st, 1])).hex()
    note = 'ata_fix %s; transfer_hook_ext mint %d (program id 0x0102..20); one unrelated account in front of the bin arrays (shifted by one, the last appended); remaining-accounts slice TransferHook%s of length 1' % (ch, mi, 'XY'[st])
    fp, res, err = ts.derive(prog, root, fx, note)
    if not res:
        print(Path(src).stem, 'replay failed', err[-300:]); continue
    got = sorted({s for s, t, st_ in res['pairs'] if s in open_sites})
    import numpy as np
    R = np.fromfile(res['traces'][0], dtype='<u8').reshape(-1, 12)
    for s in got:
        total.setdefault(s, str(fp))
    print(Path(src).stem, sub, 'steps', len(R), 'r0', int(R[-1, 0]), 'hits', got, flush=True)
    if not got and not os.environ.get('KEEP'):
        fp.unlink()
    if not os.environ.get('KEEP'):
        shutil.rmtree(ts.W / prog / 'runs', ignore_errors=True)
print(prog, 'open', len(open_sites), 'hit', len(total), sorted(total))
