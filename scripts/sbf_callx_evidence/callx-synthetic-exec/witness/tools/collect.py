"""Write witness/w1/<program>/result.json (steer format) from the derived fixtures, keeping
one fixture per open site; remove fixtures that reach no open site, and all replay outputs."""
import sys, json, shutil
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from ts import *
sys.path.insert(0, str(X / 'concolic'))
import steer
SITES = {'dexlab': [6587, 6694, 6702, 8391, 8405, 9742, 12011], 'fluxbeam': [6728, 6831, 6841, 8398, 8411, 9961, 12142],
         'orca-v2': [7291, 7394, 7408, 8639, 8652, 9646, 11052], 'penguin': [4067, 4077], 'saros-amm': [1570, 10440, 10449],
         'stepn': [8257, 8270]}
total = 0
for prog, want in SITES.items():
    open_now = steer.open_sites(prog)
    assert set(want) <= set(open_now), (prog, set(want) - set(open_now))
    hits, keep = {}, set()
    for fp in sorted((W / prog / 'fixtures').glob('*.json')):
        res, err = run(prog, ['--replay', str(fp)], W / prog / 'runs' / ('c-' + fp.stem))
        assert res, err
        for s, t, st in res['pairs']:
            if s in open_now and str(s) not in hits:
                hits[str(s)] = dict(target=t, step=st, fixture=str(fp), recipe=load(fp)['derived']['recipe'])
                keep.add(fp)
    for fp in sorted((W / prog / 'fixtures').glob('*.json')):
        if fp not in keep:
            fp.unlink()
    shutil.rmtree(W / prog / 'runs', ignore_errors=True)
    # provenance of each realized seed, as realize_seeds.py records it
    for sd in (W / prog / 'seeds').iterdir():
        for src in (X / 'mainnet').glob('*/%s/%s.json' % (prog, sd.name)):
            (sd / 'source.json').write_text(json.dumps(load(src).get('source', {}), indent=1))
            break
    doc = dict(program=prog, open_sites=len(open_now), hits=hits, stats=dict(fixtures=len(keep)),
               method='hand-derived from realized mainnet seeds (witness recipes)')
    (W / prog / 'result.json').write_text(json.dumps(doc, indent=1) + '\n')
    total += len(hits)
    print(prog, 'hits', sorted(map(int, hits)), 'missing targets', sorted(set(want) - set(map(int, hits))), 'fixtures', len(keep))
print('total open-site hits', total)
