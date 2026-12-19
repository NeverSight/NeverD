"""Tag-guarded vtable resolution (vtguard.py) for every reachable CALLX that the plain resolution
(vtflow_check.predicted) leaves unknown, its trace check, and the bound-only sites it settles.

For each such CALLX the predicted targets are the methods at the loaded slot of every vtable the
guarded reading admits (a null entry is a skipped call: drop_in_place of a type without drop glue
is null in its vtable and the code tests it before calling). Every executed CALLX among them must
have called only predicted methods (traces: realized explorer runs, mainnet and concolic seeds,
verified witnesses; ipcp_ms.traces_for).

A bound-only site is settled when its prediction is a single method (its target) or no method at
all with every path to the call passing a non-zero test of the loaded entry (null_guarded, as in
vtflow_targets.py): the call never happens.
Usage: vtguard_run.py <program>...  (writes out7/vtguard/<program>.json)"""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
import vtguard  # noqa: E402
from vtflow_check import predicted  # noqa: E402
from vtflow_targets import null_guarded  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402

rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
bound = collections.defaultdict(dict)
for r in rows:
    # bound-only sites, and those an earlier run of this script settled (so a rebuild of the
    # ledger from its output keeps them)
    if r['disposition'] in ('relocated_closure_target_bound', 'vtable_guard_target', 'vtable_guard_unreachable'):
        bound[r['sample']][r['slot']] = r


def run(name):
    p = specdead.Prover(name)
    G = vtguard.Guarded(p)
    im = p.im
    callx = sorted(pc for pc in im.starts if im.op[im.ins[pc][0]][1] == 'CallX' and p.reachable(pc))
    pred, why, plain = {}, collections.Counter(), 0
    for pc in callx:
        if predicted(p, pc) is not None:
            plain += 1
            continue
        G.why = None
        vts = G.vtables(pc)
        if vts is None:
            why[(G.why or '?').split(' ')[0]] += 1
            continue
        f = p.owner(pc)
        treg = im.ins[pc][1] if im.v == 3 else (im.ins[pc][4] & 0xf)
        loads = p._method_loads(f, pc, treg, 0)
        ms, ok = set(), True
        for (lp, br, off) in loads:
            for V in vts:
                w = im.ro(V + off, 8)
                if w is None:
                    ok = False
                elif w:
                    m = im.slot(w)
                    if m is None:
                        ok = False
                    else:
                        ms.add(m)
        if not ok:
            why['slot-not-code'] += 1
            continue
        pred[pc] = dict(methods=sorted(ms), vtables=sorted(vts), loads=[list(x) for x in loads])
    observed = collections.defaultdict(set)
    ntr = 0
    for tr in traces_for(name, X, M):
        ntr += 1
        data = Path(tr).read_bytes()
        prev = None
        for o in range(88, len(data) - 7, 96):
            pc = struct.unpack_from('<Q', data, o)[0]
            if prev is not None and prev in pred:
                observed[prev].add(pc)
            prev = pc
    misses = [(pc, sorted(t - set(pred[pc]['methods']))[:3]) for pc, t in sorted(observed.items())
              if t - set(pred[pc]['methods'])]
    sites = {}
    for s, r in sorted(bound[name].items()):
        if s not in pred:
            continue
        b = r.get('relocated_target_bound') or {}
        bt = set(b.get('targets') or []) if b.get('bound') == 'vtable_slot' else None
        ms = pred[s]['methods']
        rec = dict(targets=ms, vtables=pred[s]['vtables'], within_slot_bound=(bt is None or set(ms) <= bt))
        if not ms:
            rec['null_guarded'] = null_guarded(p, s)
        sites[str(s)] = rec
    return dict(program=name, callx=len(callx), plain_resolved=plain, guarded_resolved=len(pred),
                executed_resolved=len(observed), traces=ntr, misses=misses[:20], miss_count=len(misses),
                unresolved=dict(why), predictions={str(k): v for k, v in pred.items()}, sites=sites,
                bound_only=len(bound[name]))


def main():
    outd = M / 'relocated/out7/vtguard'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = run(n)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1) + '\n')
        settled = {k: v for k, v in r['sites'].items() if len(v['targets']) == 1 or (not v['targets'] and v.get('null_guarded'))}
        print(n, 'callx', r['callx'], 'plain', r['plain_resolved'], 'guarded', r['guarded_resolved'],
              'executed', r['executed_resolved'], 'misses', r['miss_count'], 'bound-only resolved', len(r['sites']),
              'settled', len(settled), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
