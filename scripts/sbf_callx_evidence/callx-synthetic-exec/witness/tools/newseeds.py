"""Realize and replay newly collected mainnet fixtures of a program (mainnet/<subdir>/<program>/),
with the inner-instruction signer restoration (the IDL's signer positions marked before
--realize, as signers_trial.py does; written to mainnet/<subdir>s/) and the ATA re-derivation
(ata_sweep.fix), then, with an IDL, the position recipe (pda_fix.fix: signer-seeded PDAs moved and
emptied, NFT holder amount 1). A source with pre-transaction signer state (mainnet/<subdir>p/, written
by mainnet/prestate.py) is used when present. Keeps a fixture (and its seed) only if its replay
executes a bound-only site.
Usage: newseeds.py <program> <subdir> [idl.json]"""
import glob, hashlib, json, re, shutil, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
import ata_sweep  # noqa: E402
import pda_fix  # noqa: E402
from ts import X  # noqa: E402
W = X / 'witness' / 'w2'
ts.W = W
M = X.parent / 'callx-memory-paths'


def disc(i):
    if 'discriminator' in i:
        return bytes(i['discriminator']).hex()
    return hashlib.sha256(('global:' + re.sub(r'(?<!^)(?=[A-Z])', '_', i['name']).lower()).encode()).hexdigest()[:16]


def main():
    prog, sub = sys.argv[1], sys.argv[2]
    idl = json.load(open(sys.argv[3])) if len(sys.argv) > 3 else None
    by_disc = {disc(i): i for i in idl['instructions']} if idl else {}
    open_sites = {r['slot'] for r in map(json.loads, open(M / 'final/confirmed.jsonl'))
                  if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
    hits = {}
    for src in sorted(glob.glob(str(X / 'mainnet' / sub / prog / '*.json'))):
        if src.endswith('done.json'):
            continue
        d = json.load(open(src))
        ins = by_disc.get(d['data'][:16])
        kind = ins['name'] if ins else d['data'][:16]
        use = src
        pre = X / 'mainnet' / (sub + 'p') / prog / Path(src).name
        if pre.exists():
            use = str(pre)
            d = json.load(open(pre))
        elif not any(a['signer'] for a in d['accounts']):
            idx = [j for j, a in enumerate(ins['accounts']) if a.get('signer') or a.get('isSigner')] if ins else []
            if not idx or max(idx) >= len(d['accounts']):
                print(Path(src).stem, kind, 'inner instruction without a known signer position')
                continue
            for j in idx:
                d['accounts'][j]['signer'] = True
            d['source'] = dict(d['source'], signer_restored=idx,
                               note='inner-instruction signer (a PDA of the calling program) marked as signer before realization, as signers_trial.py does')
            dst = X / 'mainnet' / (sub + 's') / prog / Path(src).name
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(json.dumps(d, indent=1))
            use = str(dst)
        seed = W / prog / 'seeds' / Path(use).stem
        fresh = not seed.exists()
        try:
            root = ts.realize(prog, use)
        except AssertionError:
            shutil.rmtree(seed, ignore_errors=True)
            print(Path(src).stem, kind, 'realize failed')
            continue
        fx, ch = ata_sweep.fix(ts.load(root))
        if fx is None:
            if fresh:
                shutil.rmtree(seed, ignore_errors=True)
            print(Path(src).stem, kind, 'no signer after realization')
            continue
        note = 'ata_fix %s' % ch
        if idl:
            fx2, ch2 = pda_fix.fix(fx, idl)
            if fx2 is not None and ch2:
                fx, note = fx2, note + ' pda_fix %s' % ch2
        fp, res, err = ts.derive(prog, root, fx, note)
        got = sorted({s for s, t, st in res['pairs'] if s in open_sites}) if res else []
        n = ts.pcs_tail(res['traces'][0], 1)[1] if res and res['traces'] else 0
        shutil.rmtree(W / prog / 'runs', ignore_errors=True)
        print(Path(src).stem, kind, d['source'].get('where'), 'steps', n, 'hits', got, flush=True)
        if got:
            for s in got:
                hits.setdefault(s, str(fp))
        else:
            fp.unlink()
            if fresh:
                shutil.rmtree(seed, ignore_errors=True)
    print(prog, sub, 'open', len(open_sites), 'hit', len(hits), sorted(hits))


if __name__ == '__main__':
    main()
