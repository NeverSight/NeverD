"""perena recipes (IDL-guided, idl from the program's public on-chain IDL account) on realized
mainnet seeds. Writes derived fixtures under witness/w2/perena/:
  - remove_liquidity from mainnet/m3 (LP-mint signature history), ata_fix'd;
  - from that fixture (same account layout and flags), with the pool's owner and whitelisted_adder
    set to the payer: compound, add_liquidity (generous max_amounts_in, no swaps) and
    remove_all_liquidity (no arguments);
  - swap_exact_out / swap_exact_out_hinted from ata_fix'd swap_exact_in seeds (same layout): a
    small exact_amount_out, a generous max_amount_in, the seed's in/out indices.
Keeps the fixtures that execute a bound-only site; collect2.py then writes result.json.
Usage: perena_recipes.py <idl.json>"""
import glob, json, shutil, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
from ts import X  # noqa: E402
import ata_sweep  # noqa: E402
W = X / 'witness' / 'w2'
ts.W = W
M = X.parent / 'callx-memory-paths'
prog = 'perena'
idl = json.load(open(sys.argv[1]))
DISC = {i['name']: bytes(i['discriminator']).hex() for i in idl['instructions']}
wanted = {r['slot'] for r in map(json.loads, open(M / 'final/confirmed.jsonl'))
          if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
prev = W / prog / 'result.json'
if prev.exists():
    wanted |= {int(s) for s in json.loads(prev.read_text())['hits']}
u64 = lambda v: v.to_bytes(8, 'little').hex()


def go(parent, fx, note, keep_anyway=False):
    fp, res, err = ts.derive(prog, parent, fx, note)
    shutil.rmtree(W / prog / 'runs', ignore_errors=True)
    got = sorted({s for s, t, st in res['pairs'] if s in wanted}) if res else None
    print(note, 'replay failed' if res is None else 'hits %s' % got, flush=True)
    if not got and not keep_anyway:
        fp.unlink()
        return None
    return fp


# remove_liquidity (m3) + ata_fix, then the liquidity variants
for src in sorted(glob.glob(str(X / 'mainnet/m3' / prog / '*.json'))):
    if src.endswith('done.json'):
        continue
    root = ts.realize(prog, src)
    fx, changed = ata_sweep.fix(ts.load(root))
    base_fp = go(root, fx, 'ata_fix %s' % changed)
    if base_fp is None:
        continue
    base = ts.load(base_fp)
    payer = [a['key'] for a in base['accounts'] if a['signer']][0]
    for k in ('compound', 'add_liquidity', 'remove_all_liquidity'):
        fx = json.loads(json.dumps(base))
        p = bytes.fromhex(fx['accounts'][0]['data'])
        fx['accounts'][0]['data'] = (p[:72] + ata_sweep.b58d(payer) + ata_sweep.b58d(payer) + p[136:]).hex()
        fx['data'] = DISC[k] + ((u64(10 ** 12) * 10 + u64(0) + '00' + '00' * 10 + u64(0) * 10) if k == 'add_liquidity' else '')
        go(base_fp, fx, '%s from remove_liquidity (pool owner = whitelisted adder = payer)' % k)
    break

# exact-out swaps from realized swap_exact_in seeds
done = 0
for src in sorted(glob.glob(str(X / 'mainnet/m*' / prog / '*.json'))):
    if src.endswith('done.json') or json.load(open(src)).get('data', '')[:16] != DISC['swap_exact_in']:
        continue
    root = ts.realize(prog, src)
    fx, changed = ata_sweep.fix(ts.load(root))
    if fx is None:
        continue
    d = bytes.fromhex(fx['data'])
    for k in ('swap_exact_out', 'swap_exact_out_hinted'):
        fx2 = json.loads(json.dumps(fx))
        tail = '' if k == 'swap_exact_out' else u64(0) * 10 + '00' * 10
        fx2['data'] = DISC[k] + bytes([d[8], d[9]]).hex() + u64(1000) + u64(10 ** 12) + tail
        go(root, fx2, '%s from swap_exact_in (ata_fix %s)' % (k, changed))
    done += 1
    if done >= 3:
        break
