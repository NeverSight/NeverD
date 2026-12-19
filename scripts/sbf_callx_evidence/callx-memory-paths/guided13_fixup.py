"""Give every guided13 file the base-round fields the screener checks: the base
ledger digest, the base open sites as 'considered' (candidates stay limited to
sites still open), and an empty file for programs with no open site left."""
from entry import *
OUT = E / 'guided13'
for n in names:
    f = OUT / (n + '.json')
    doc = rd(f) if f.exists() else dict(sample=n, candidates=[], stats=[], scheduled=[])
    still_open = doc.get('considered', [])
    doc.update(sample=n, sha256=manifest[n]['sha256'], previous=prior['ledger_sha256'],
               considered=sorted(s for m, s in todo if m == n), still_open=still_open)
    assert all((n, c['site']) in todo for c in doc['candidates'])
    save(f, doc)
print(len(names), sum(len(rd(OUT / (n + '.json'))['candidates']) for n in names))
