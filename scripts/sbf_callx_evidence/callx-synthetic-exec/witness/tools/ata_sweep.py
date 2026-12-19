"""ATA re-derivation sweep over realized mainnet seeds (witness recipe ata_fix).

Realization replaces each signer with our own keypair (and its key in keys, owners and data), but
an account the transaction passed as the original signer's associated token account still sits at
the old ATA address, so Anchor's `associated_token` constraints (error 2009) and similar checks
stop the replay. For every non-signer, non-runtime account owned by a token program whose data is a
token account owned by the payer, the derived fixture moves the account to ATA(payer, token
program, mint). Only addresses of such accounts change, which verify_hits accepts.

For each mainnet source of the program (mainnet/m*/<program>/*.json): realize into
witness/w2/<program>/seeds/<stem>, derive the fixed fixture, replay, and keep the seed and the
fixture only if the replay executes a bound-only site; everything else is deleted at once (disk).
Usage: ata_sweep.py <program>..."""
import glob, hashlib, json, shutil, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
from ts import X  # noqa: E402
W = X / 'witness' / 'w2'
ts.W = W
M = X.parent / 'callx-memory-paths'
B58 = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'
P = 2 ** 255 - 19
D = -121665 * pow(121666, P - 2, P) % P
ATA_PROGRAM = 'ATokenGPvbdGVxr1b2hvZbsiqW5xWH25efTNsLJA8knL'
TOKEN = {'TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA', 'TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb'}


def b58d(s):
    n = 0
    for c in s:
        n = n * 58 + B58.index(c)
    return n.to_bytes(32, 'big')


def on_curve(b):
    y = int.from_bytes(b, 'little') & ((1 << 255) - 1)
    if y >= P:
        return False
    x2 = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    if x2 == 0:
        return True
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P:
        x = x * pow(2, (P - 1) // 4, P) % P
    return (x * x - x2) % P == 0


def pda(seeds, program):
    for bump in range(255, -1, -1):
        h = hashlib.sha256(b''.join(seeds) + bytes([bump]) + program + b'ProgramDerivedAddress').digest()
        if not on_curve(h):
            return h
    raise ValueError


def fix(fx):
    payer = [a['key'] for a in fx['accounts'] if a.get('signer')]
    if not payer:
        return None, []
    pk = payer[0]
    fx2 = json.loads(json.dumps(fx))
    changed = []
    taken = {a['key'] for a in fx2['accounts']}
    keys = [a['key'] for a in fx2['accounts']]
    for i, a in enumerate(fx2['accounts']):
        if a.get('signer') or a.get('known') or a.get('executable') or a['owner'] not in TOKEN or a.get('dup_of') is not None:
            continue
        if keys.count(a['key']) > 1:
            continue  # a meta listed twice: moving one copy would break the duplicate (verify_hits rule)
        data = bytes.fromhex(a['data'])
        if len(data) < 165 or ts.b58e(data[32:64]) != pk:
            continue
        new = ts.b58e(pda([b58d(pk), b58d(a['owner']), data[0:32]], b58d(ATA_PROGRAM)))
        if new != a['key'] and new not in taken:
            changed.append(i)
            taken.add(new)
            a['key'] = new
    return fx2, changed


def main():
    for prog in sys.argv[1:]:
        open_sites = {r['slot'] for r in map(json.loads, open(M / 'final/confirmed.jsonl'))
                      if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
        srcs = [f for f in sorted(glob.glob(str(X / 'mainnet/m*' / prog / '*.json'))) if not f.endswith('done.json')]
        hits, tried = {}, 0
        for src in srcs:
            seed = W / prog / 'seeds' / Path(src).stem
            fresh = not seed.exists()
            try:
                root = ts.realize(prog, src)
            except AssertionError:
                shutil.rmtree(seed, ignore_errors=True)
                continue
            fx2, changed = fix(ts.load(root))
            got = []
            if changed:
                tried += 1
                fp, res, err = ts.derive(prog, root, fx2, 'ata_fix %s' % changed)
                shutil.rmtree(W / prog / 'runs', ignore_errors=True)
                if res:
                    got = sorted({s for s, t, st in res['pairs'] if s in open_sites})
                if got:
                    for s in got:
                        hits.setdefault(s, str(fp))
                else:
                    fp.unlink()
            if not got and fresh and not any(Path(ts.load(f)['derived']['parent']).parent.parent == seed
                                             for f in (W / prog / 'fixtures').glob('*.json')):
                shutil.rmtree(seed, ignore_errors=True)
        if not any((W / prog / 'fixtures').glob('*.json')):
            shutil.rmtree(W / prog, ignore_errors=True)
        print(prog, 'sources', len(srcs), 'fixed', tried, 'open', len(open_sites), 'hit', len(hits), sorted(hits), flush=True)


if __name__ == '__main__':
    main()
