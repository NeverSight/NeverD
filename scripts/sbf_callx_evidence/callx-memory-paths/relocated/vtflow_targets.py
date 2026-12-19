"""Target sets of bound-only CALLX sites from the demand-driven vtable-origin resolution
(specdead.vtables_at: stores, spills, parameters through callers, argument callbacks, and
allocation-site heap objects under premise H). For each bound-only site of the ledger whose method
load resolves, the predicted targets are the methods at the loaded slot of every vtable that can
reach the load. Checked against the traces by vtflow_check.py (0 misses).
Usage: vtflow_targets.py <program>...  (writes out7/vtflow-targets/<program>.json)"""
import collections, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
from vtflow_check import predicted  # noqa: E402

rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
bound = collections.defaultdict(list)
for r in rows:
    # bound-only sites, and those an earlier run of this script already settled (so a rebuild of
    # the ledger from its output keeps them)
    if r['disposition'] in ('relocated_closure_target_bound', 'vtable_flow_target', 'vtable_flow_unreachable'):
        bound[r['sample']].append(r)


def null_guarded(p, pc):
    """Is the CALLX at pc reached only when its target register is non-zero: every predecessor
    path leaves a test of that register against 0 on its non-zero edge, with no redefinition of
    the register in between?"""
    im = p.im
    f = p.owner(pc)
    treg = im.ins[pc][1] if im.v == 3 else (im.ins[pc][4] & 0xf)
    seen, todo = set(), [(q, pc) for q in p.preds(pc)]
    while todo:
        q, nxt = todo.pop()
        if (q, nxt) in seen:
            continue
        seen.add((q, nxt))
        op, d, s_, off, imm = im.ins[q]
        kind = im.op[op]
        if kind[2] == 'BranchImm' and d == treg and imm == 0 and kind[1] in ('Eq', 'Ne'):
            taken = q + 1 + off
            nonzero = (q + 1) if kind[1] == 'Eq' else taken
            if nxt == nonzero and nxt != (taken if kind[1] == 'Eq' else q + 1):
                continue                        # this path passed the non-zero test
            return False
        if treg in p.writes_reg(q) or q == f:
            return False
        todo.extend((r, q) for r in p.preds(q))
        if len(seen) > 5000:
            return False
    return True


def run(name):
    p = specdead.Prover(name)
    out = {}
    for r in bound[name]:
        s = r['slot']
        ms = predicted(p, s)
        if ms is None:
            continue
        b = r.get('relocated_target_bound') or {}
        bt = set(b.get('targets') or []) if b.get('bound') == 'vtable_slot' else None
        rec = dict(targets=sorted(ms), within_slot_bound=(bt is None or set(ms) <= bt),
                   vtables=sorted(p.vtables_at(s) or []))
        if not ms:
            rec['null_guarded'] = null_guarded(p, s)
        out[str(s)] = rec
    return dict(bound_only=len(bound[name]), resolved=len(out), singletons=sum(1 for v in out.values() if len(v['targets']) == 1),
                sites=out)


def main():
    outd = M / 'relocated/out7/vtflow-targets'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = run(n)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1) + '\n')
        print(n, r['bound_only'], r['resolved'], r['singletons'], flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
