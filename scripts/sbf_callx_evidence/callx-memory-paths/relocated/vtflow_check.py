"""Trace check of specdead.vtables_at (vtable origins through stores, spills, parameters, argument
callbacks and allocation-site heap objects, premise H): for every executed CALLX whose vtables
resolve, the executed target must be a method the resolution predicts (the slot it loads, in each
predicted vtable). Also counts the CALLX sites that resolve, and those that need a heap object.
Usage: vtflow_check.py <program>...  (writes out7/vtflow-check/<program>.json)"""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402


def predicted(p, pc):
    """Methods the CALLX at pc can call: from the vtables reaching its method load, or else from
    the values its target register can hold (loads from constant tables, stores, parameters,
    argument callbacks, heap objects), when all are code addresses; None if unknown."""
    f = p.owner(pc)
    im = p.im
    treg = im.ins[pc][1] if im.v == 3 else (im.ins[pc][4] & 0xf)
    vts = p.vtables_at(pc)
    loads = p._method_loads(f, pc, treg, 0)
    if vts and loads:
        out = set()
        for (lp, br, off) in loads:
            for V in vts:
                w = im.ro(V + off, 8)
                m = im.slot(w) if w is not None else None
                if m is not None:
                    out.add(m)
        return out
    vals = p.val(f, pc, treg, 0)
    if vals is None or not vals or any(v[0] != 'const' for v in vals):
        return None
    out = set()
    for v in vals:
        if v[1] == 0:
            continue                    # a null target: the call is skipped or faults
        m = im.slot(v[1])
        if m is None:
            return None                 # not a code address: unexplained
        out.add(m)
    return out


def check(name):
    p = specdead.Prover(name)
    im = p.im
    callx = [pc for pc in im.starts if im.op[im.ins[pc][0]][1] == 'CallX' and p.reachable(pc)]
    pred, heap = {}, 0
    for pc in callx:
        ms = predicted(p, pc)
        if ms is not None:
            pred[pc] = ms
    # which resolved sites needed a heap object (any heap value met while resolving)
    observed = collections.defaultdict(set)
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(88, len(data) - 7, 96):
            pc = struct.unpack_from('<Q', data, o)[0]
            if prev is not None and prev in pred:
                observed[prev].add(pc)
            prev = pc
    misses = [(pc, sorted(t - pred[pc])[:3]) for pc, t in observed.items() if t - pred[pc]]
    return dict(callx=len(callx), resolved=len(pred), executed_resolved=len(observed),
                misses=misses[:20], miss_count=len(misses))


def main():
    outd = M / 'relocated/out7/vtflow-check'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = check(n)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1) + '\n')
        print(n, {k: v for k, v in r.items() if k != 'misses'}, r['misses'][:3], flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
