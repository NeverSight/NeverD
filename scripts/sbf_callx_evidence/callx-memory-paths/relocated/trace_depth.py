"""Deepest call depth each program's traces reach (depth = (r10 - 0x200001000) / frame stride);
the abstract interpretation's AIRELMIN is set one above it per program.
Usage: trace_depth.py <program>...   (prints '<program> max depth <d> ...')"""
import collections, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
import os; os.chdir(M)
import entry  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
for n in sys.argv[1:]:
    im = entry.Image(n)
    stride = 0x2000 if im.v == 0 else 0x1000
    mx, hist = 0, collections.Counter()
    for tr in traces_for(n, X, M):
        data = Path(tr).read_bytes()
        for o in range(0, len(data) - 95, 96):
            d = (struct.unpack_from('<Q', data, o + 80)[0] - 0x200001000) // stride
            hist[d] += 1
            mx = max(mx, d)
    print(n, 'max depth', mx, sorted(hist.items())[-5:], flush=True)
