"""Second projection pass over the same realizable round-5 traces with larger
budgets (seeds, suffix length, radius), aimed at sites still open."""
import csv, hashlib, json, os, sys
from pathlib import Path
E = Path(sys.argv[1]).resolve()
X = Path(sys.argv[2]).resolve()
names = sys.argv[3:]
os.chdir(E)
sys.path.insert(0, str(E))
import entry       # noqa: E402
import search      # noqa: E402
open_sites = {(r['sample'], int(r['slot'])) for r in csv.DictReader(open(E / 'final' / 'remaining.csv'))}
programs = {l.split('\t')[0]: l.rstrip('\n').split('\t') for l in open(X / 'programs.tsv')}
out = X / 'projection5' / 'search2'
out.mkdir(parents=True, exist_ok=True)
for n in names:
    if (out / (n + '.json')).exists():
        continue
    rows = {}
    for regs in sorted((X / 'projection5' / 'traces' / n / 'traces').glob('*.regs')):
        data = regs.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        assert regs.stem == digest[:16] and regs.with_suffix('.exec.sha256').read_text() == programs[n][4]
        rows[digest] = dict(sample=n, trace=str(regs), trace_sha256=digest, elf_sha256=programs[n][4])
    im = entry.Image(n)
    need = {s for x, s in open_sites if x == n}
    if not need:
        continue
    dist = search.distances(im, need, 900)
    seeds, ctr = search.origins(im, dist, list(rows.values()))
    raw = search.explore(im, seeds[:5000], 1400, dist) if seeds else dict(candidates=[], stats={})
    search.left = open_sites
    hits, stats = search.qualify(im, raw['candidates'])
    hits = [h for h in hits if (n, h['site']) in open_sites]
    (out / (n + '.json')).write_text(json.dumps(dict(sample=n, seeds=len(seeds), trace_count=len(rows), stats=stats,
                                                     candidates=len(raw['candidates']), hits=hits)) + '\n')
    print(n, len(seeds), len(raw['candidates']), len(hits), dict(stats), flush=True)
