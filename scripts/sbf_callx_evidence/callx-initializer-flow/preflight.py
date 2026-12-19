from initflow import *
import time
identity()
assert all(fh(assets[n])==o['sha256'] for n,o in manifest.items())
assert len(manifest)==72 and len(both)==533
print(fh(worker),len(todo),len(names),len(both),flush=True)
stats=Counter((r['field_byte'],r['dereference_offsets'],r['reg'],bool(r['direct_callers'])) for r in csv.DictReader(open(V/'final/remaining-origins.csv')) if (r['sample'],int(r['slot'])) in todo)
print(stats.most_common(14),flush=True)
save(D/'start.json',dict(prior=baseline,worker=fh(worker),open=len(todo),programs=len(names),intersect=len(both),full=len(ledger)))
