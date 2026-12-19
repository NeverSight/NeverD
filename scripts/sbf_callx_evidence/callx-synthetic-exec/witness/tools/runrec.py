import sys; sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from recipes import *
if True:
    import os
    if os.environ.get('FEES'):
        sys.modules['recipes'].FEES = [int(v) for v in os.environ['FEES'].split(',')]
    import glob
    from collections import Counter
    prog, recipe = sys.argv[1], sys.argv[2]
    sites = set(map(int, sys.argv[3].split(',')))
    srcs = [f for f in sorted(glob.glob(str(X / 'mainnet/m1' / prog / '*.json'))) + sorted(glob.glob(str(X / 'mainnet/m2' / prog / '*.json')))
            if json.load(open(f)).get('data', '')[:2] == '01']
    hit = {}
    for src in srcs[:int(sys.argv[4]) if len(sys.argv) > 4 else 6]:
        try:
            fp, res, err = getattr(sys.modules["recipes"], recipe)(prog, src)
        except Exception as e:
            print(Path(src).stem, 'skip', repr(e)[:200]); continue
        if not res:
            print(Path(src).stem, 'replay failed', err[-300:]); continue
        got = {s: (t, st) for s, t, st in res['pairs'] if s in sites}
        tail = pcs_tail(res['traces'][0], 6) if res['traces'] else None
        print(Path(src).stem, fp.name, 'hits', got, 'tail', tail)
        for s, v in got.items():
            hit.setdefault(s, (v, str(fp)))
        if set(hit) == sites:
            break
    print(prog, recipe, 'hit', sorted(hit), 'missing', sorted(sites - set(hit)))
