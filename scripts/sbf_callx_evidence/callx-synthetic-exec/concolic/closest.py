"""For a search output, show where the closest run stopped approaching the open sites."""
import json, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbfsym, steer as search
name, out = sys.argv[1], Path(sys.argv[2])
s = search.Search(name, out, 0, 0, 0, 0)
runs = sorted((out / 'runs').glob('*/traces/*.regs')) + [r for f, r in search.realized_seeds(name)]
best = None
for r in runs:
    R = sbfsym.load_trace(r)
    pcs = R[:, 11]
    for t in range(len(pcs)):
        d = s.dist.get(int(pcs[t]))
        if d is not None and (best is None or d < best[0]):
            best = (d, t, int(pcs[t]), r)
d, t, pc, r = best
print('closest distance', d, 'at step', t, 'pc', pc, r)
im = s.im
R = sbfsym.load_trace(r)
# Walk forward from the closest step: show the next branches and whether the other side is closer.
for k in range(t, min(t + 400, len(R) - 1)):
    p = int(R[k, 11])
    op, dd, ss, off, imm = im.ins[p]
    nm, kind, form = im.op[op][:3]
    if form in ('BranchImm', 'BranchReg'):
        nxt = int(R[k + 1, 11])
        other = p + 1 + off if nxt == p + 1 else p + 1
        print(k, p, nm, 'd=%d s=%d imm=%d' % (dd, ss, imm), 'regs', hex(int(R[k, dd])), hex(int(R[k, ss])),
              'taken->', nxt, s.dist.get(nxt), 'other->', other, s.dist.get(other))
    if kind == 'Exit' and k > t + 50:
        break
