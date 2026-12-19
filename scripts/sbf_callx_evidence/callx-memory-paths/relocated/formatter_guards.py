"""Survey: how many bound-only sites sit behind a branch on a Formatter field.

In each trace, a CALLX that dispatches to three or more distinct targets with
r2 pointing into the stack is taken as the formatting loop's argument call
(core::fmt::write); r2 there is a Formatter. For each bound-only site whose
nearest frontier branch ran in a trace (in the direction away from the site),
the value it compares is traced back to its last load; if that load read a
word inside a known Formatter (first 64 bytes), the site is behind a
Formatter-field guard and the field offset is recorded.
Usage: formatter_guards.py [programs...]"""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
os.chdir(M); sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
import entry  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402

rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
fr = json.load(open(M / 'relocated/out7/frontier.json'))['sites']
names = sys.argv[1:] or sorted({r['sample'] for r in rows if r['disposition'] == 'relocated_closure_target_bound'})
tot, offs, per = collections.Counter(), collections.Counter(), {}
for n in names:
    im = entry.Image(n)
    sites = [r['slot'] for r in rows if r['sample'] == n and r['disposition'] == 'relocated_closure_target_bound']
    want = collections.defaultdict(list)
    for s in sites:
        for e in (fr.get(n, {}).get(str(s)) or {}).get('edges', []):
            if e['kind'] == 'branch':
                want[e['at']].append((s, e['to']))
    traces = traces_for(n, X, M)[:300]
    dispatch = collections.defaultdict(set)
    loaded = {}
    rows_all = []
    for tr in traces:
        data = Path(tr).read_bytes()
        R = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
        rows_all.append(R)
        for i in range(len(R) - 1):
            pc = R[i][11]
            if pc in im.starts and im.op[im.ins[pc][0]][1] == 'CallX':
                dispatch[pc].add(R[i + 1][11])
    loop = {pc for pc, ts in dispatch.items() if len(ts) >= 3}
    fmts = set()
    for R in rows_all:
        for i in range(len(R) - 1):
            if R[i][11] in loop and R[i][2] >> 32 == 2:
                fmts.add(R[i][2])
    guarded = {}
    for R in rows_all:
        for i in range(len(R) - 1):
            pc = R[i][11]
            if pc not in want:
                continue
            op, d, s_, off, imm = im.ins[pc]
            regs = [d] + ([s_] if im.op[op][2] == 'BranchReg' else [])
            for s, toward in want[pc]:
                if R[i + 1][11] == toward or s in guarded:
                    continue
                for reg in regs:
                    for j in range(i - 1, max(0, i - 12), -1):
                        p2 = R[j][11]
                        if p2 not in im.starts:
                            break
                        o2, d2, s2, off2, imm2 = im.ins[p2]
                        if d2 == reg and im.op[o2][1] == 'Load':
                            a = (R[j][s2] + off2) & ((1 << 64) - 1)
                            hit = [a - f for f in fmts if 0 <= a - f < 64]
                            if hit:
                                guarded[s] = hit[0]
                            break
                        if d2 == reg and im.op[o2][1] not in ('Store',) and im.op[o2][2] not in ('BranchImm', 'BranchReg'):
                            if im.op[o2][1] == 'Mov' and im.op[o2][2] == 'DstSrc':
                                reg = s2
                                continue
                            if im.op[o2][2] == 'DstImm' and im.op[o2][1] in ('And', 'RSh', 'LSh'):
                                continue
                            break
    executed = {s for pc in want for s, _ in want[pc] if any(R[i][11] == pc for R in rows_all for i in range(len(R)))}
    per[n] = dict(sites=len(sites), frontier_executed=len(executed), formatter_guarded=len(guarded),
                  offsets=dict(collections.Counter(guarded.values())), formatters=len(fmts))
    tot['sites'] += len(sites)
    tot['frontier_executed'] += len(executed)
    tot['formatter_guarded'] += len(guarded)
    offs.update(guarded.values())
    print(n, per[n], flush=True)
print(dict(tot), offs.most_common(10))
(M / ('relocated/out7/formatter-guards%s.json' % os.environ.get('FG_TAG', ''))).write_text(json.dumps(dict(totals=dict(tot), programs=per), indent=1) + '\n')
