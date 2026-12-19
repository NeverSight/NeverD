"""Duplicate-account sweep (witness recipe dup_meta): list one constructed account twice.

Native programs borrow account data with RefCell::borrow_mut (panicking on a second live borrow);
a transaction may list the same account in two positions (verify_hits accepts a duplicate meta
that repeats an account of the fixture in place of a constructed, non-signing one, keeping that
position's flags). The program then borrows one RefCell twice and panics; the panic message
formats the BorrowError/BorrowMutError and the panic info.

For each realized mainnet seed (mainnet/m*/<program>/*.json, realized into witness/w2): for each
ordered pair (i, j) of writable, non-signer, non-runtime accounts, replace j by a duplicate of i,
replay, keep the fixture if the replay executes a bound-only site.
Usage: dupsweep.py <program> [max seeds]"""
import glob, json, shutil, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
from ts import X  # noqa: E402
W = X / 'witness' / 'w2'
ts.W = W
M = X.parent / 'callx-memory-paths'


def main():
    prog = sys.argv[1]
    nmax = int(sys.argv[2]) if len(sys.argv) > 2 else 6
    open_sites = {r['slot'] for r in map(json.loads, open(M / 'final/confirmed.jsonl'))
                  if r['sample'] == prog and r['disposition'] == 'relocated_closure_target_bound'}
    srcs = [f for f in sorted(glob.glob(str(X / 'mainnet/m*' / prog / '*.json'))) if not f.endswith('done.json')]
    hits, tried = {}, 0
    for src in srcs[:nmax]:
        seed = W / prog / 'seeds' / Path(src).stem
        fresh = not seed.exists()
        try:
            root = ts.realize(prog, src)
        except AssertionError:
            shutil.rmtree(seed, ignore_errors=True)
            continue
        fx = ts.load(root)
        acc = fx['accounts']
        cand = [i for i, a in enumerate(acc) if a.get('writable') and not a.get('signer') and not a.get('known')
                and not a.get('executable') and a.get('dup_of') is None]
        kept = False
        for i in cand:
            for j in cand:
                if i == j or acc[i]['key'] == acc[j]['key']:
                    continue
                fx2 = json.loads(json.dumps(fx))
                b = fx2['accounts'][j]
                for k in ('key', 'owner', 'lamports', 'data'):
                    b[k] = acc[i][k]
                b['dup_of'] = i
                tried += 1
                fp, res, err = ts.derive(prog, root, fx2, 'dup_meta: account %d listed again at %d' % (i, j))
                shutil.rmtree(W / prog / 'runs', ignore_errors=True)
                got = sorted({s for s, t, st in res['pairs'] if s in open_sites}) if res else []
                if got:
                    kept = True
                    for s in got:
                        hits.setdefault(s, str(fp))
                    print(Path(src).stem, 'dup %d->%d' % (i, j), 'hits', got, flush=True)
                else:
                    fp.unlink()
        if not kept and fresh:
            shutil.rmtree(seed, ignore_errors=True)
    print(prog, 'pairs tried', tried, 'open', len(open_sites), 'hit', len(hits), sorted(hits), flush=True)


if __name__ == '__main__':
    main()
