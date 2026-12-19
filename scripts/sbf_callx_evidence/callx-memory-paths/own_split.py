"""Gather owner-rooted routes and split them by what the native worker needs.

Reads owner-*-<program>-paths.json (owner_probe.py), writes candidates to
<cands>/<program>.json, and after certify_fd.py has run on them (label
<label>) writes the routes whose control (no premise) also gives the target
to guided<N>/ for the standard screen and certification. Usage:
  own_split.py gather <cands>
  own_split.py split <label> <guided-dir>"""
import glob, json, re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def gather(cands):
    out = HERE / cands
    out.mkdir(exist_ok=True)
    rows = {(json.loads(l)['sample'], json.loads(l)['slot']): json.loads(l)['disposition']
            for l in open(HERE / 'final/confirmed.jsonl')}
    per = {}
    pairs = []
    for res in glob.glob(str(HERE / 'owner*.json')):
        rp = Path(res)
        if rp.name.endswith('-paths.json') or 'nosaved' in rp.name:
            continue
        for n in json.load(open(rp)):
            pf = HERE / ('%s-%s-paths.json' % (rp.stem, n))
            if pf.exists():
                pairs.append((n, pf))
    attempted = set()
    for pf in glob.glob(str(HERE / 'own*c-positive' / '*.json')):
        d = json.load(open(pf))
        for it in d['items']:
            attempted.add((d['sample'], it['site'], it['root'], it['steps']))
    for n, f in pairs:
        for s, v in json.load(open(f)).items():
            if v.get('target') is None or rows.get((n, int(s))) != 'relocated_closure_target_bound':
                continue
            if (n, int(s), v['root'], len(v['path'])) in attempted:
                continue
            per.setdefault(n, {})[int(s)] = dict(site=int(s), target=v['target'], path=v['path'], root=v['root'],
                                                source='owner-root')
    total = 0
    for n, cs in sorted(per.items()):
        cands_n = sorted(cs.values(), key=lambda c: c['site'])
        total += len(cands_n)
        (out / (n + '.json')).write_text(json.dumps(dict(sample=n, candidates=cands_n, stats=[],
                                                         scheduled=[c['site'] for c in cands_n]), indent=1) + '\n')
    print('programs', len(per), 'candidates', total)


def split(label, guided):
    out = HERE / guided
    out.mkdir(exist_ok=True)
    tally = dict(premise=0, ordinary=0, rejected=0)
    for f in sorted((HERE / (label + '-positive')).glob('*.json')):
        pos = json.load(open(f))
        ctl = json.load(open(HERE / (label + '-control') / f.name))
        cands_src = {c['site']: c for c in json.load(open(HERE / pos['cands'] / f.name))['candidates']} \
            if 'cands' in pos else None
        ordinary = []
        for p, c in zip(pos['items'], ctl['items']):
            assert p['site'] == c['site']
            if p['certified']:
                tally['premise'] += 1
            elif (p['result'] or {}).get('target_slot') == p['target'] and (c['result'] or {}).get('target_slot') == p['target']:
                tally['ordinary'] += 1
                ordinary.append(p['site'])
            else:
                tally['rejected'] += 1
        src = json.load(open(HERE / sys.argv[4] / f.name)) if len(sys.argv) > 4 else None
        cands = [c for c in (src['candidates'] if src else []) if c['site'] in ordinary]
        (out / f.name).write_text(json.dumps(dict(sample=pos['sample'], candidates=cands, stats=[],
                                                  scheduled=[c['site'] for c in cands]), indent=1) + '\n')
    print(json.dumps(tally))


if __name__ == '__main__':
    if sys.argv[1] == 'gather':
        gather(sys.argv[2])
    else:
        split(sys.argv[2], sys.argv[3])
