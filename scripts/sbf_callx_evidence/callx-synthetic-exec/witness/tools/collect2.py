"""Write witness/w2/<program>/result.json (steer format) from the derived fixtures, keeping one
fixture per site; remove fixtures that reach no wanted site, every replay output, and the realized
seeds no kept fixture derives from (disk). Kept fixtures keep their whole derivation chain (parent
fixtures and the realized root seed). Wanted sites: the ledger's bound-only sites plus the sites an
earlier result.json of this set already recorded (so a rerun does not drop evidence the ledger
now counts). Records each kept seed's mainnet provenance.
Usage: collect2.py <program>..."""
import json, shutil, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
from ts import X, load, run  # noqa: E402
W = X / 'witness' / 'w2'
ts.W = W
sys.path.insert(0, str(X / 'concolic'))
import steer  # noqa: E402


def chain(fp):
    out = [Path(fp)]
    while True:
        d = load(out[-1])
        if not d.get('derived'):
            return out
        out.append(Path(d['derived']['parent']))


total = 0
for prog in sys.argv[1:]:
    prev = W / prog / 'result.json'
    prior = json.loads(prev.read_text())['hits'] if prev.exists() else {}
    wanted = set(steer.open_sites(prog)) | {int(s) for s in prior}
    hits, keep = {}, set()
    for fp in sorted((W / prog / 'fixtures').glob('*.json')):
        out = W / prog / 'runs' / ('c-' + fp.stem)
        res, err = run(prog, ['--replay', str(fp)], out)
        shutil.rmtree(out, ignore_errors=True)
        assert res, err
        for s, t, st in res['pairs']:
            if s in wanted and str(s) not in hits:
                hits[str(s)] = dict(target=t, step=st, fixture=str(fp), recipe=load(fp)['derived']['recipe'])
                keep.add(fp)
    lineage = set()
    for fp in keep:
        lineage |= set(chain(fp))
    for fp in sorted((W / prog / 'fixtures').glob('*.json')):
        if fp not in lineage:
            fp.unlink()
    shutil.rmtree(W / prog / 'runs', ignore_errors=True)
    needed = {p.parent.parent.name for p in lineage if p.parent.parent.parent.name == 'seeds'}
    for sd in sorted((W / prog / 'seeds').iterdir()):
        if sd.name not in needed:
            shutil.rmtree(sd)
            continue
        for src in sorted((X / 'mainnet').glob('*/%s/%s.json' % (prog, sd.name)), reverse=True):
            (sd / 'source.json').write_text(json.dumps(load(src).get('source', {}), indent=1))
            break
    lost = sorted(set(prior) - set(hits))
    doc = dict(program=prog, open_sites=len(wanted), hits=hits, stats=dict(fixtures=len(keep), seeds=len(needed)),
               method='realized mainnet seeds with derived fixtures (witness recipes: ata_fix, IDL-guided instruction variants)')
    prev.write_text(json.dumps(doc, indent=1) + '\n')
    total += len(hits)
    print(prog, 'hits', sorted(map(int, hits)), 'fixtures', len(keep), 'seeds', len(needed), 'lost', lost, flush=True)
print('total hits', total)
