"""Whirlpool swap_v2 transfer-hook recipe probe: for realized swap_v2 seeds whose input mint is
Token-2022, add a TransferHook extension (arbitrary program id) to that mint and pass a
TransferHookA/B remaining-accounts slice of one unrelated account, so the deposit transfer's
add_extra_accounts_for_execute_cpi fails with TransferHookError::IncorrectAccount (a
ProgramError::Custom) before any CPI. Usage: hook_orca.py [W dir]"""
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
E = X.parent / 'callx-memory-paths'
sys.path.insert(0, str(X / 'witness/tools'))
import ts, ata_sweep, pda_fix
ts.W = Path(sys.argv[1]) if len(sys.argv) > 1 else X / 'witness' / 'w2probe'
prog = 'orca-whirlpool'
idl = json.load(open(X / 'witness/idl/orca-whirlpool.json'))
T22 = 'TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb'
from hook_common import add_hook, OTHER, T22  # noqa: E402
open_sites = {r['slot'] for r in map(json.loads, open(E / 'final/confirmed.jsonl')) if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
def main():
  total = {}
  for src in sorted(glob.glob(str(X / 'mainnet/m*/orca-whirlpool/*.json'))):
    sub = src.split('/mainnet/')[1].split('/')[0]
    if src.endswith('done.json') or sub.endswith(('s', 'p')):
        continue
    d = json.load(open(src))
    ins = pda_fix.instruction(idl, d['data'])
    if not ins or ins['name'] != 'swap_v2':
        continue
    raw = bytes.fromhex(d['data'])
    a_to_b = raw[41] == 1
    mi = 5 if a_to_b else 6
    if d['accounts'][mi]['owner'] != T22:
        continue
    # existing remaining-accounts info
    rest = raw[42:]
    slices = []
    if rest and rest[0] == 1:
        n = int.from_bytes(rest[1:5], 'little')
        slices = [(rest[5 + 2 * k], rest[6 + 2 * k]) for k in range(n)]
    fixed = 15
    if sum(l for t, l in slices) != len(d['accounts']) - fixed:
        print(Path(src).stem, 'remaining accounts do not match slices', slices, len(d['accounts'])); continue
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
        print(Path(src).stem, 'mint has a hook already or is not a mint'); continue
    A[mi]['data'] = nd.hex()
    w = bytearray(bytes.fromhex(A[4]['data'])); w[261:269] = bytes(8); A[4]['data'] = bytes(w).hex()
    slices2 = slices + [(0 if a_to_b else 1, 1)]
    fx['data'] = (raw[:42] + bytes([1]) + len(slices2).to_bytes(4, 'little') + b''.join(bytes([t, l]) for t, l in slices2)).hex()
    A.append(dict(key=ts.b58e(OTHER), known=False, owner='11111111111111111111111111111111', lamports=0, data='',
                  executable=False, signer=False, writable=False))
    note = 'ata_fix %s; whirlpool reward_last_updated_timestamp 0; transfer_hook_ext mint %d (program id 0x0102..20); remaining-accounts slice TransferHook%s of one unrelated appended account' % (ch, mi, 'A' if a_to_b else 'B')
    fp, res, err = ts.derive(prog, root, fx, note)
    if not res:
        print(Path(src).stem, 'replay failed', err[-300:]); continue
    got = sorted({s for s, t, st in res['pairs'] if s in open_sites})
    n = ts.pcs_tail(res['traces'][0], 1)[1] if res['traces'] else 0
    for s in got:
        total.setdefault(s, str(fp))
    print(Path(src).stem, sub, 'a_to_b', a_to_b, 'steps', n, 'hits', got, flush=True)
    if not got and not os.environ.get('KEEP'):
        fp.unlink()
    if not os.environ.get('KEEP'):
        shutil.rmtree(ts.W / prog / 'runs', ignore_errors=True)
    print(prog, 'open', len(open_sites), 'hit', len(total), sorted(total))


if __name__ == '__main__':
    main()
