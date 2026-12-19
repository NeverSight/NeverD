"""Where did runs that entered a function with open sites leave the way to
them? For each such function, take the deepest run (smallest call-stack
aware distance to an open site inside the function or its callees) and
report the branch where it turned away: symbolic or concrete, its condition,
and the operand origins."""
import collections, json, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402
import stuck  # noqa: E402

name, rounds = sys.argv[1], [Path(p) for p in sys.argv[2:] if not p.startswith('--')]
s = steer.Search(name, Path('/tmp/unused'), 0, 0, 0, 0, extra=True, lengths=True, direct='--direct' in sys.argv)
D = s.distance
runs = [(Path(f), r) for f, r in steer.realized_seeds(name)]
for rd in rounds:
    for r in sorted((rd / name / 'runs').glob('*/traces/*.regs')):
        runs.append((rd / name / 'fixtures' / (r.parent.parent.name + '.json'), r))
best = None
for fx, r in runs:
    if r.with_suffix('.program_id').read_text().strip() != s.pid:
        continue
    R = sbfsym.load_trace(r)
    b = D.trace_best(R)
    if best is None or b < best[0]:
        best = (b, fx, r)
b, fx, r = best
print('deepest run', b, r)
R = sbfsym.load_trace(r)
conc = sbfsym.Concolic(name, json.loads(Path(fx).read_text()), R, s.pid, extra=True, lengths=True).run()
sym = {x[0]: x for x in conc.branches}
# Recompute per-step distance with the live stack and find the step of the minimum.
im = s.im
rets, node, bestt = [steer.INF], None, None
vals = []
for t, pc in enumerate(R[:, 11].tolist()):
    v = min(D.d0.get(pc, steer.INF), D.dx.get(pc, steer.INF) + 1 + rets[-1])
    vals.append(v)
    kind = im.op[im.ins[pc][0]][1]
    if (kind == 'Call' and pc in im.calls) or kind == 'CallX':
        rs = pc + 1
        rets.append(min(D.d0.get(rs, steer.INF), D.dx.get(rs, steer.INF) + 1 + rets[-1]))
    elif kind == 'Exit' and len(rets) > 1:
        rets.pop()
conc_turn = s.turning(conc, R)
print('turn', getattr(s, 'turn', None), 'decision branch indices', conc_turn[:10])
if getattr(s, 'turn', None):
    t, pc, other, d_other, d_taken = s.turn
    x = im.render(pc)
    op, d, s_, off, imm = im.ins[pc]
    print('turned away at step', t, 'pc', pc, x[1], 'd=%d s=%d imm=%s' % (x[2], x[3], x[5]),
          'values %x %x' % (int(R[t, d]), int(R[t, s_])), 'symbolic' if t in sym else 'concrete',
          'other', other, d_other, 'taken', d_taken)
    if t in sym:
        print('  condition:', str(sym[t][2])[:400])
    else:
        print('  operand origins:', stuck.origin(im, R, t, d, conc.layout),
              stuck.origin(im, R, t, s_, conc.layout) if im.op[op][2] == 'BranchReg' else '')
    for k in range(t - 25, t + 1):
        y = im.render(int(R[k, 11]))
        print('   ', k, y[0], y[1], 'd=%d s=%d off=%d imm=%s' % (y[2], y[3], y[4], y[5]), '->%s' % y[6] if y[6] is not None else '')
