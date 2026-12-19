"""Whether any function reads the caller's r0 or r6-r9 before writing them.

For every function entry the relocated closure knows (loader entry, direct-call
targets, released code addresses, symbol starts), walk its paths and record
r0/r6-r9 reads that no earlier write on that path defines. A function that
does so could pick up a pointer its caller holds in a callee-saved register;
if none does, a passed-over callback cannot see r6-r9 (or r0) at all.
Writes relocated/<out>/callee-saved.json."""
import json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
os.chdir(M); sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
from ipcp_ms import MS  # noqa: E402
out = Path(sys.argv[1]).resolve()
names = sys.argv[2:] or sorted(p.stem for p in out.glob('*.json') if (M / 'relocated/out7' / p.name).exists()
                                and p.stem not in ('runs', 'certify', 'callx-slots', 'census', 'census-open', 'frontier'))
res = {}
for n in names:
    try:
        cert = json.loads((out / (n + '.json')).read_text())
        released = set(cert['released_slots'])
    except (KeyError, ValueError):
        continue
    a = MS(n, released)
    im = a.im
    entries = {im.entry} | set(im.calls.values()) | released | set(im.functions.values())
    readers = {}
    for f in sorted(entries):
        r = a.reads_before_def(f)
        if r - {0}:
            readers[f] = sorted(r)
    released_readers = {f: r for f, r in readers.items() if f in released}
    res[n] = dict(functions=len(entries), readers=len(readers), released_readers=len(released_readers),
                  examples=dict(list(readers.items())[:5]), released_examples=dict(list(released_readers.items())[:5]))
    print(n, len(entries), 'read r6-r9 before def:', len(readers), 'released:', len(released_readers), flush=True)
(out / 'callee-saved.json').write_text(json.dumps(res, indent=1) + '\n')
