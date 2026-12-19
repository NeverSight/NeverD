"""Restore PDA signer flags of inner-instruction mainnet seeds by trial.

An inner instruction's accounts signed by the calling program (invoke_signed) are recorded with
signer = false, so a top-level replay stops at the program's signer checks. Per program and
instruction (first data byte, account count): on one seed, try each non-runtime account as the
signer (then a second one) and keep the choice whose replay runs longest (at least 20% more steps
than without); apply it to every seed of that instruction, realize each with the unmodified
replayer (signers become real keypairs, substituted in keys, owners and data) and keep the ones
whose trace executes an open CALLX site."""
import sys, json, glob, collections, shutil
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import ts
from ts import *
sys.path.insert(0, str(X / 'concolic'))
import steer
import numpy as np
from concurrent.futures import ThreadPoolExecutor
ts.W = X / 'witness' / 'w3'
prog = sys.argv[1]
open_now = set(steer.open_sites(prog))
groups = collections.defaultdict(list)
for f in sorted(glob.glob(str(X / 'mainnet' / 'm*' / prog / '*.json'))):
    d = json.load(open(f))
    if 'accounts' not in d or 'source' not in d:
        continue
    if d['source'].get('where', '').startswith('inner') and not any(a['signer'] for a in d['accounts']):
        groups[(d['data'][:2], len(d['accounts']))].append((f, d))
tmp = ts.W / prog / 'trial'
tmp.mkdir(parents=True, exist_ok=True)
pid = PROGRAMS[prog][1]


def steps_of(d, tag):
    p = tmp / (tag + '.json')
    p.write_text(json.dumps(d))
    out = tmp / tag
    res, err = run(prog, ['--realize', str(p)], out)
    n = sum(len(np.fromfile(t, dtype='<u8')) // 12 for t in res['traces']) if res else 0
    pairs = res['pairs'] if res else []
    shutil.rmtree(out, ignore_errors=True)
    p.unlink()
    return n, pairs


def choose(key, items):
    f, d = items[0]
    base, _ = steps_of(d, 'b-%s-%d' % key)
    cand = [i for i, a in enumerate(d['accounts']) if not a['known'] and not a['executable'] and a['key'] != d['payer']]
    best, chosen = base, ()
    for rnd in range(2):
        improved = None
        for i in cand:
            if i in chosen:
                continue
            d2 = json.loads(json.dumps(d))
            for j in chosen + (i,):
                d2['accounts'][j]['signer'] = True
            n, _ = steps_of(d2, 't-%s-%d-%s' % (key[0], key[1], '-'.join(map(str, chosen + (i,)))))
            if n > best * 1.2 and (improved is None or n > improved[0]):
                improved = (n, i)
        if improved is None:
            break
        best, chosen = improved[0], chosen + (improved[1],)
    return key, base, best, chosen


hits = {}
with ThreadPoolExecutor(6) as pool:
    choices = list(pool.map(lambda kv: choose(kv[0], kv[1]), groups.items()))
print(prog, 'instructions', len(groups), 'with a signer choice', sum(1 for c in choices if c[3]), flush=True)
jobs = []
for key, base, best, chosen in choices:
    if not chosen:
        continue
    print('  ', key, 'steps', base, '->', best, 'signers', chosen, 'seeds', len(groups[key]), flush=True)
    for f, d in groups[key]:
        d2 = json.loads(json.dumps(d))
        for j in chosen:
            d2['accounts'][j]['signer'] = True
        d2['source'] = dict(d['source'], signers_restored=list(chosen),
                            signers_restored_from='trial: the signer choice that lets a replay of this instruction run longest')
        jobs.append((f, d2))
srcdir = ts.W / prog / 'src'
srcdir.mkdir(parents=True, exist_ok=True)


def realize_one(item):
    f, d2 = item
    stem = Path(f).stem + '-s'
    p = srcdir / (stem + '.json')
    p.write_text(json.dumps(d2, indent=1))
    out = ts.W / prog / 'seeds' / stem
    shutil.rmtree(out, ignore_errors=True)
    res, err = run(prog, ['--realize', str(p)], out)
    got = [(s, t, st) for s, t, st in (res or {}).get('pairs', []) if s in open_now]
    if not got:
        shutil.rmtree(out, ignore_errors=True)
        p.unlink()
        return None
    (out / 'source.json').write_text(json.dumps(d2['source'], indent=1))
    return stem, got, str(sorted((out / 'fixtures').glob('*.json'))[-1])


with ThreadPoolExecutor(6) as pool:
    for r in pool.map(realize_one, jobs):
        if r:
            stem, got, fxp = r
            for s, t, st in got:
                if str(s) not in hits:
                    hits[str(s)] = dict(target=t, step=st, fixture=fxp, recipe='signers restored')
                    print('HIT', prog, s, t, stem, flush=True)
shutil.rmtree(tmp, ignore_errors=True)
if hits:
    doc = dict(program=prog, open_sites=len(open_now), hits=hits,
               method='inner-instruction mainnet seeds with the calling program\'s signer flags restored (trial)')
    (ts.W / prog / 'result.json').write_text(json.dumps(doc, indent=1) + '\n')
print(prog, 'open-site hits', len(hits), sorted(map(int, hits)), flush=True)
