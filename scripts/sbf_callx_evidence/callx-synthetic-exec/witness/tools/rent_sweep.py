"""Rent sweep (witness recipe rent_fix) over the mainnet seeds of programs with open sites.

chain.py reads the accounts' current state. Many accounts on mainnet now hold fewer lamports than
the rent-exempt minimum of the replayer's Rent sysvar (3,480 lamports per byte-year, two years,
data plus 128 bytes of overhead): 1,424 of 3,914 seeds hold at least one such account. Programs
that check rent exemption (Anchor's `rent_exempt` constraint, explicit `Rent::is_exempt` checks)
then stop where the original transaction went on. The recipe raises every non-signer,
non-runtime account with data to that minimum (lamports of such accounts are state the
transaction sender controls under verify_hits' rule; the cap of 10^15 is far above), after the
signer restoration, pre-transaction signer state, ATA re-derivation and IDL position recipe of
newseeds.py.

Writes into witness/w2 but never deletes a fixture or seed that existed before the sweep; keeps
a new fixture (and its seed) only if its replay executes a bound-only site.
Usage: rent_sweep.py <program>..."""
import glob, json, re, shutil, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
import ata_sweep  # noqa: E402
import pda_fix  # noqa: E402
from ts import X  # noqa: E402
W = X / 'witness' / 'w2'
ts.W = W
M = X.parent / 'callx-memory-paths'


def rent_min(n):
    return (n + 128) * 3480 * 2


def rent_fix(fx):
    ch = []
    for i, a in enumerate(fx['accounts']):
        if a['signer'] or a['known'] or not a['data']:
            continue
        need = rent_min(len(a['data']) // 2)
        if a['lamports'] < need:
            a['lamports'] = need
            ch.append(i)
    return ch


def main():
    for prog in sys.argv[1:]:
        open_sites = {r['slot'] for r in map(json.loads, open(M / 'final/confirmed.jsonl'))
                      if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
        idlp = X / 'witness' / 'idl' / (prog + '.json')
        idl = json.loads(idlp.read_text()) if idlp.exists() else None
        before = set(str(p) for p in W.glob('%s/**/*' % prog))
        hits, tried = {}, 0
        srcs = []
        for sub in sorted(p.name for p in (X / 'mainnet').iterdir() if p.is_dir() and re.fullmatch(r'm\d+', p.name)):
            srcs += [(sub, f) for f in sorted(glob.glob(str(X / 'mainnet' / sub / prog / '*.json'))) if not f.endswith('done.json')]
        for sub, src in srcs:
            d = json.load(open(src))
            use = src
            for suf in ('s', 'p'):
                s2 = X / 'mainnet' / (sub + suf) / prog / Path(src).name
                if s2.exists():
                    use = str(s2)
            if not any(a['signer'] for a in json.load(open(use))['accounts']):
                continue
            if not any(not a['known'] and a['data'] and a['lamports'] < rent_min(len(a['data']) // 2)
                       for a in d['accounts']):
                continue                          # nothing for the recipe to change
            seed = W / prog / 'seeds' / Path(use).stem
            fresh = not seed.exists()
            try:
                root = ts.realize(prog, use)
            except AssertionError:
                if fresh:
                    shutil.rmtree(seed, ignore_errors=True)
                continue
            fx, ch = ata_sweep.fix(ts.load(root))
            if fx is None:
                if fresh:
                    shutil.rmtree(seed, ignore_errors=True)
                continue
            note = 'ata_fix %s' % ch
            if idl:
                fx2, ch2 = pda_fix.fix(fx, idl)
                if fx2 is not None and ch2:
                    fx, note = fx2, note + ' pda_fix %s' % ch2
            rc = rent_fix(fx)
            note += ' rent_fix %s' % rc
            tried += 1
            fp, res, err = ts.derive(prog, root, fx, note)
            got = sorted({s for s, t, st in res['pairs'] if s in open_sites}) if res else []
            shutil.rmtree(W / prog / 'runs', ignore_errors=True)
            if got:
                for s in got:
                    hits.setdefault(s, str(fp))
                print(prog, Path(src).stem, sub, 'hits', got, flush=True)
            else:
                if str(fp) not in before:
                    fp.unlink(missing_ok=True)
                if fresh and str(seed) not in before and not any(
                        Path(ts.load(f)['derived']['parent']).parent.parent == seed
                        for f in (W / prog / 'fixtures').glob('*.json')):
                    shutil.rmtree(seed, ignore_errors=True)
        if (W / prog).exists() and not any((W / prog).rglob('*.json')):
            shutil.rmtree(W / prog, ignore_errors=True)
        print(prog, 'tried', tried, 'open', len(open_sites), 'hit', len(hits), sorted(hits), flush=True)


if __name__ == '__main__':
    main()
