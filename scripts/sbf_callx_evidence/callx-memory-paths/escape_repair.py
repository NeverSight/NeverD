"""Route repair under the frame-discipline premise (guided17).

Same as repair.py's default mode (re-execute every rejected candidate of the
earlier guided, numeric and revisit groups from its root, find the first
infeasible branch and search a feasible continuation to the site), but the
symbolic executor keeps unexposed route frames across passed-over callbacks
and stores through undetermined addresses (oracle_probe.Escape), as the
worker's --assume-frame-discipline replay does. Results are candidates only;
fd_collect-style checks and certify_fd.py decide. Usage: escape_repair.py <out> [programs...]"""
import collections, glob, json, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repair  # noqa: E402
import oracle_probe  # noqa: E402

if __name__ == '__main__':
    out = HERE / sys.argv[1]
    names = sys.argv[2:]
    out.mkdir(exist_ok=True)
    rows = {(json.loads(l)['sample'], json.loads(l)['slot']): json.loads(l)['disposition']
            for l in open(HERE / 'final/confirmed.jsonl')}
    groups = ['guided', 'guided2', 'guided3', 'guided4', 'guided5', 'guided6', 'guided7', 'guided8', 'guided9',
              'guided10', 'guided11', 'guided12', 'guided13', 'guided14', 'guided16', 'numeric', 'revisit']
    by = collections.defaultdict(lambda: collections.defaultdict(list))
    for g in groups:
        for f in glob.glob(str(HERE / g / '*.json')):
            try:
                d = json.load(open(f))
            except ValueError:
                continue
            n = d.get('sample') or Path(f).stem
            for c in d.get('candidates', []):
                if rows.get((n, c['site'])) == 'relocated_closure_target_bound':
                    by[n][c['site']].append(c)
    budget = dict(steps=40000, seconds=45, length=20000)
    for n in sorted(by):
        if names and n not in names:
            continue
        dest = out / (n + '.json')
        if dest.exists():
            continue
        ex = oracle_probe.Escape(n)
        cands, log = [], {}
        for site, cs in sorted(by[n].items()):
            t0 = time.time()
            got, tries = repair.repair_site(ex, site, cs, budget)
            log[str(site)] = dict(tries=tries, seconds=round(time.time() - t0, 1), found=got is not None)
            if got:
                cands.append(got)
        dest.write_text(json.dumps(dict(sample=n, candidates=cands, stats=[log], scheduled=sorted(by[n])), indent=1) + '\n')
        print(n, len(by[n]), len(cands), flush=True)
