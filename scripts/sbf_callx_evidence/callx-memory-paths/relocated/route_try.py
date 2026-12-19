"""One targeted route search: root function entry -> site, large budget (experiment)."""
import sys, time, json, threading
sys.argv, args = ['x'], sys.argv[1:]
sys.path.insert(0, str(__import__("pathlib").Path(__file__).resolve().parents[1]))
import os
os.environ.setdefault('SLICED_SOLVER', '1')
import repair, z3
name, root, site = args[0], int(args[1]), int(args[2])
steps = int(args[3]) if len(args) > 3 else 300000
secs = int(args[4]) if len(args) > 4 else 1800
def main():
    ex = repair.Exec(name)
    D = repair.route_distance(ex.im, site)
    print('distance from root', D.d0.get(root), flush=True)
    solver = repair.new_solver()
    st = ex.start(root)
    t0 = time.time()
    path, n = repair.search(ex, st, root, site, D, solver, dict(steps=steps, seconds=secs, length=400000))
    print('steps', n, 'seconds', round(time.time() - t0, 1), 'found', path is not None, flush=True)
    if path:
        op, d, s_, off, imm = ex.im.ins[site]
        reg = d if ex.v3 else (imm & 0xf)
        st2 = ex.start(path[0])
        for pc in path[:-1]:
            ex.step(st2, pc)
        tgt = ex.im.slot(st2.regs[reg])
        print('target', tgt, 'length', len(path), flush=True)
        json.dump(dict(sample=name, candidates=[dict(site=site, target=tgt, path=path, root=root, source='targeted')]),
                  open('route-try-%s-%d.json' % (name, site), 'w'))
sys.setrecursionlimit(200000); threading.stack_size(1 << 29)
t = threading.Thread(target=main); t.start(); t.join()
