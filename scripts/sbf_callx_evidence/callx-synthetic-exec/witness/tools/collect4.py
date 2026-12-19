"""Write witness/w4/<program>/result.json (steer format) from the fixtures in witness/w4/<program>/fixtures:
one fixture per open site it reaches (the ledger's bound-only sites); fixtures that reach none are
removed. Fixtures keep their derivation chain by absolute path (parents may live in w2).
Usage: collect4.py <program>..."""
import json, shutil, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ts  # noqa: E402
from ts import X, load, run  # noqa: E402
W = X / 'witness' / 'w4'
sys.path.insert(0, str(X / 'concolic'))
import steer  # noqa: E402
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
    for fp in sorted((W / prog / 'fixtures').glob('*.json')):
        if fp not in keep:
            fp.unlink()
    shutil.rmtree(W / prog / 'runs', ignore_errors=True)
    doc = dict(program=prog, open_sites=len(wanted), hits=hits, stats=dict(fixtures=len(keep)),
               method='realized mainnet seeds with derived fixtures (witness recipes; w4: perena stable-count variants)')
    prev.write_text(json.dumps(doc, indent=1) + '\n')
    print(prog, 'hits', sorted(map(int, hits)), 'fixtures', len(keep), flush=True)
